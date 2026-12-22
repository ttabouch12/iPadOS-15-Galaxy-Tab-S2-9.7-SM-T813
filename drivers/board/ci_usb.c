/*
 * USB networking for the Galaxy Tab S2 (MSM8976): its USB 2.0 controller (ChipIdea, 0x78db000) in device mode, as a CDC-NCM
 * network adapter to the computer the cable goes to -- en1 here, 192.168.7.2/24; the computer sets 192.168.7.1. Windows 10
 * (2004 and later) and 11 bind their own UsbNcm driver, Linux and macOS theirs. Boot-arg usb_net=1.
 *
 * The controller: the EHCI-style registers ChipIdea's device mode has (queue heads, transfer descriptors, ENDPT* registers;
 * Linux drivers/usb/chipidea/udc.c), Qualcomm's own around it (ci_hdrc_msm.c: the PHY's reset, AHB mode, TX FIFO and ULPI
 * fixes, session valid forced on) and the PHY's tuning through the ULPI viewport (Samsung's board file:
 * qcom,hsusb-otg-phy-init-seq, value then register). The NCM function's descriptors and NTB16 framing follow the CDC NCM
 * 1.0 specification, as lavender-ios16's patch 0213 did them for its DWC3 controller. Polled by a thread: no interrupt line.
 * shortcut: one transfer each way at a time (one frame per NTB); several when throughput matters.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include <sys/socket.h>
#include <sys/kpi_mbuf.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>
#include <sys/board/net.h>

#include "kernel.h"
#include "board.h"
#include "log.h"

HAKIOS_DEFINE_SAY(ml_get_interrupts_enabled())

#include "mmio.h"
#include "time.h"

void hakios_ci_usb_init(void);
extern void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);
extern int hakios_net_set_ipv4(unsigned unit, uint32_t address, uint32_t mask);

#define USB_BASE        0x078db000u
#define GCC_BASE        0x01800000u
#define UNIT            1                       /* en1 (en0 is the radio's) */

/* ChipIdea's registers, from the controller's base (capability registers at 0x100, operational at 0x140) */
#define USBCMD          0x140
#define USBSTS          0x144
#define USBINTR         0x148
#define DEVICEADDR      0x154
#define ENDPTLISTADDR   0x158
#define ULPI_VIEWPORT   0x170
#define PORTSC          0x184
#define USBMODE         0x1a8
#define ENDPTSETUPSTAT  0x1ac
#define ENDPTPRIME      0x1b0
#define ENDPTFLUSH      0x1b4
#define ENDPTSTAT       0x1b8
#define ENDPTCOMPLETE   0x1bc
#define ENDPTCTRL(n)    (0x1c0 + 4 * (n))
/* Qualcomm's, beside them (ci_hdrc_msm.c, from base + 0x200) */
#define HS_PHY_CTRL     0x240
#define HS_PHY_AHB_MODE 0x098     /* this controller: msm_hsusb_hw.h USB_AHBMODE (0x298 is the newer layout) */
#define HS_PHY_GENCONFIG 0x09c    /* USB_GENCONFIG */
#define HS_PHY_GENCONFIG_2 0x0a0  /* USB_GENCONFIG2: SESS_VLD_CTRL_EN bit 7 */

#define CMD_RS          (1u << 0)
#define CMD_RST         (1u << 1)
#define CMD_SUTW        (1u << 13)
#define CMD_SESS_VLD    (1u << 25)
#define STS_URI         (1u << 6)
#define STS_PCI         (1u << 2)

/* the DMA memory: queue heads (2 KB aligned, 64 bytes each, two an endpoint: OUT then IN), descriptors, buffers */
#define QH(ep, in)      ((ep) * 2 + (in))
#define QH_SIZE         64
#define DTD(ep, in)     (0x200 + 32 * QH(ep, in))
#define EP0_BUF         0x400                   /* 1 KB: control data */
#define RX_BUF          0x1000                  /* 4 KB: one OUT NTB */
#define TX_BUF          0x2000                  /* 4 KB: one IN NTB */
#define NOTIFY_BUF      0x3000
#define DMA_SIZE        0x4000
#define NTB_MAX         0x800

#define EP_DATA         1                       /* bulk 0x81 IN, 0x01 OUT */
#define EP_NOTIFY       2                       /* interrupt 0x82 IN */

extern void hakios_net_say_state(unsigned unit);        /* board/net.c */

static struct {
	vm_offset_t regs, gcc;
	uint8_t *dma;
	uint64_t dma_pa;
	bool configured, link, tx_busy, notify_busy;
	uint8_t data_alt, notify_stage, address;
	uint16_t ntb_seq;
	uint32_t resets, rx_frames, tx_frames, bad_ntb;
	lck_mtx_t *lock;
} u;
static LCK_GRP_DECLARE(ci_lck_grp, "hakios-usb");

static inline uint32_t ur(uint32_t off) { return rd(u.regs + off); }
static inline void uw(uint32_t off, uint32_t v) { wr(u.regs + off, v); }

static void
flush(uint32_t off, uint32_t len)
{
	FlushPoC_DcacheRegion((vm_offset_t)(u.dma + off), len);
}

static void le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void le32(uint8_t *p, uint32_t v) { le16(p, (uint16_t)v); le16(p + 2, (uint16_t)(v >> 16)); }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | (uint32_t)rd16(p + 2) << 16; }

/* ---- descriptors ---- */
static const uint8_t dev_desc[18] = {
	18, 1, 0x00, 0x02, 0x02, 0x00, 0x00, 64, 0x09, 0x12, 0x01, 0x00, 0x00, 0x01, 1, 2, 3, 1,   /* CDC, VID 1209 PID 0001 */
};
static const uint8_t cfg_desc[86] = {
	9, 2, 86, 0, 2, 1, 0, 0x80, 250,
	9, 4, 0, 0, 1, 0x02, 0x0d, 0x00, 0,                     /* comm: CDC NCM */
	5, 0x24, 0x00, 0x10, 0x01,                              /* header 1.10 */
	5, 0x24, 0x06, 0, 1,                                    /* union */
	13, 0x24, 0x0f, 4, 0, 0, 0, 0, 0xea, 0x05, 0, 0, 0,     /* Ethernet: MAC string 4, segment 1514 */
	6, 0x24, 0x1a, 0x00, 0x01, 0x00,                        /* NCM 1.00 */
	7, 5, 0x82, 0x03, 16, 0, 9,                             /* notify: interrupt IN */
	9, 4, 1, 0, 0, 0x0a, 0x00, 0x01, 0,                     /* data alt 0 */
	9, 4, 1, 1, 2, 0x0a, 0x00, 0x01, 0,                     /* data alt 1 */
	7, 5, 0x81, 0x02, 0x40, 0x00, 0,                        /* bulk IN 64: full speed (usb_fs, the default) */
	7, 5, 0x01, 0x02, 0x40, 0x00, 0,                        /* bulk OUT 64 */
};
static const char *const strings[] = { NULL, "HakiOS", "Galaxy Tab S2 iPadOS (USB NCM)", "T813", "02005E77EE01" };
static const uint8_t our_mac[6] = { 0x02, 0x00, 0x5e, 0x77, 0xee, 0x02 };

static uint32_t
string_desc(unsigned i, uint8_t *out)
{
	uint32_t n = 2;

	if (i == 0) {
		out[0] = 4; out[1] = 3; out[2] = 0x09; out[3] = 0x04;
		return 4;
	}
	if (i >= sizeof(strings) / sizeof(strings[0])) {
		return 0;
	}
	for (const char *s = strings[i]; *s && n < 126; s++) {
		out[n++] = (uint8_t)*s;
		out[n++] = 0;
	}
	out[0] = (uint8_t)n;
	out[1] = 3;
	return n;
}

/* ---- transfers ---- */

/* one descriptor on endpoint EP (IN or OUT), LEN bytes at OFF of the DMA memory, and the endpoint primed */
static void
queue(unsigned ep, bool in, uint32_t off, uint32_t len)
{
	uint8_t *qh = u.dma + QH(ep, in) * QH_SIZE, *td = u.dma + DTD(ep, in);
	uint64_t pa = u.dma_pa + off;

	bzero(td, 32);
	le32(td + 0, 1);                                         /* next: none */
	le32(td + 4, len << 16 | 1u << 15 | 1u << 7);           /* total, IOC, active */
	for (unsigned i = 0; i < 5; i++) {
		le32(td + 8 + 4 * i, (uint32_t)((pa & ~0xfffull) + 0x1000ull * i) | (i == 0 ? (uint32_t)(pa & 0xfff) : 0));
	}
	le32(qh + 8, (uint32_t)(u.dma_pa + DTD(ep, in)));       /* overlay: next dTD */
	le32(qh + 12, 0);                                       /* overlay token: clear active/halt */
	if (in) {
		flush(off, len ? len : 1);
	}
	flush(DTD(ep, in), 32);
	flush(QH(ep, in) * QH_SIZE, QH_SIZE);
	__builtin_arm_dsb(0xf);
	uw(ENDPTPRIME, 1u << (ep + (in ? 16 : 0)));
}

/* bytes the last descriptor on EP did not move */
static uint32_t
left(unsigned ep, bool in)
{
	flush(DTD(ep, in), 32);
	return rd32(u.dma + DTD(ep, in) + 4) >> 16 & 0x7fff;
}

static void
qh_setup(unsigned ep, bool in, unsigned maxpkt, bool ios)
{
	uint8_t *qh = u.dma + QH(ep, in) * QH_SIZE;

	bzero(qh, QH_SIZE);
	le32(qh + 0, maxpkt << 16 | (ios ? 1u << 15 : 0) | (ep != 0 ? 1u << 29 : 0));   /* ZLT off for the data endpoints */
	le32(qh + 8, 1);
	flush(QH(ep, in) * QH_SIZE, QH_SIZE);
}

static void
stall_ep0(void)
{
	uw(ENDPTCTRL(0), ur(ENDPTCTRL(0)) | 1u << 0 | 1u << 16);
}

static void
notify(void)
{
	uint8_t *n = u.dma + NOTIFY_BUF;
	const uint32_t rate = 480000000u / 2;

	bzero(n, 16);
	n[0] = 0xa1;
	if (u.notify_stage == 1) {                              /* CONNECTION_SPEED_CHANGE, then NETWORK_CONNECTION */
		n[1] = 0x2a; n[6] = 8;
		le32(n + 8, rate); le32(n + 12, rate);
		queue(EP_NOTIFY, true, NOTIFY_BUF, 16);
	} else {
		n[1] = 0x00; n[2] = 1;
		queue(EP_NOTIFY, true, NOTIFY_BUF, 8);
	}
	u.notify_busy = true;
}

static void
endpoints_on(void)
{
	qh_setup(EP_DATA, false, 64, false);
	qh_setup(EP_DATA, true, 64, false);
	qh_setup(EP_NOTIFY, true, 16, false);
	/* bulk both ways, toggles reset; interrupt IN */
	uw(ENDPTCTRL(EP_DATA), 1u << 7 | 1u << 6 | 2u << 2 | 1u << 23 | 1u << 22 | 2u << 18);
	uw(ENDPTCTRL(EP_NOTIFY), 1u << 23 | 1u << 22 | 3u << 18 | 2u << 2);
	u.configured = true;
	queue(EP_DATA, false, RX_BUF, NTB_MAX);
}

static void
bus_reset(void)
{
	uw(ENDPTSETUPSTAT, ur(ENDPTSETUPSTAT));
	uw(ENDPTCOMPLETE, ur(ENDPTCOMPLETE));
	uw(ENDPTFLUSH, 0xffffffffu);
	for (unsigned i = 0; i < 100 && ur(ENDPTFLUSH) != 0; i++) {
		spin_us(10);
	}
	uw(DEVICEADDR, 0);
	uw(ENDPTCTRL(EP_DATA), 0);
	uw(ENDPTCTRL(EP_NOTIFY), 0);
	u.configured = false;
	u.data_alt = 0;
	u.notify_stage = 0;
	u.tx_busy = u.notify_busy = false;
	u.ntb_seq = 0;
	if (u.link) {
		u.link = false;
		hakios_net_link_state_unit(UNIT, false);
	}
	u.resets++;
}

/* NCM class requests (CDC NCM 1.0, 6.2); false: stall */
static bool
ncm_request(uint8_t req, uint16_t value, uint16_t length, uint8_t *d, uint32_t *n)
{
	switch (req) {
	case 0x80:                      /* GET_NTB_PARAMETERS */
		bzero(d, 28);
		le16(d, 28); le16(d + 2, 1); le32(d + 4, NTB_MAX); le16(d + 8, 4); le16(d + 12, 4);
		le32(d + 16, NTB_MAX); le16(d + 20, 4); le16(d + 24, 4);
		*n = 28;
		return true;
	case 0x83:                      /* GET_NTB_FORMAT */
		d[0] = d[1] = 0;
		*n = 2;
		return true;
	case 0x84:
		return value == 0;      /* SET_NTB_FORMAT: NTB16 */
	case 0x85:                      /* GET_NTB_INPUT_SIZE */
		le32(d, NTB_MAX);
		*n = 4;
		return true;
	case 0x86: case 0x43:           /* SET_NTB_INPUT_SIZE, SET_ETHERNET_PACKET_FILTER */
		return true;
	default:
		return length == 0;
	}
}

/* en1's addresses once the computer has taken the function: 192.168.7.2/24, and 169.254.7.2/16 (a Windows computer gives
 * itself 169.254.x.y there with no DHCP, so it reaches the tablet with no address set by an administrator) */
static void
addresses(__unused void *p, __unused wait_result_t w)
{
	delay_for_interval(200, NSEC_PER_MSEC);
	say("usb: the computer has taken the network function (NCM): en1 up, 192.168.7.2: %d, 169.254.7.2: %d\n",
	    hakios_net_set_ipv4(UNIT, 0xc0a80702u, 0xffffff00u), hakios_net_set_ipv4(UNIT, 0xa9fe0702u, 0xffff0000u));
}

static void
setup(void)
{
	uint8_t s[8], *d = u.dma + EP0_BUF;
	uint32_t n = 0;
	bool ok = true;

	/* the setup packet out of queue head 0, under the tripwire (a new SETUP may overwrite it meanwhile) */
	do {
		uw(USBCMD, ur(USBCMD) | CMD_SUTW);
		flush(0, QH_SIZE);
		memcpy(s, u.dma + 0x28, 8);
	} while (!(ur(USBCMD) & CMD_SUTW));
	uw(USBCMD, ur(USBCMD) & ~CMD_SUTW);
	uw(ENDPTSETUPSTAT, 1);

	uint8_t type = s[0], req = s[1];
	uint16_t value = rd16(s + 2), index = rd16(s + 4), length = rd16(s + 6);
	bool in = (type & 0x80) != 0;
	static unsigned told;

	if (told++ < 24) {      /* (the first requests of the computer: what it asks, t3_usb) */
		say("usb: setup %02x %02x value %#x index %#x length %u\n", type, req, value, index, length);
	}

	if ((type & 0x60) == 0x20) {
		ok = ncm_request(req, value, length, d, &n);
	} else if ((type & 0x60) != 0) {
		ok = false;
	} else if (req == 6) {                                  /* GET_DESCRIPTOR */
		switch (value >> 8) {
		case 1: memcpy(d, dev_desc, sizeof(dev_desc)); n = sizeof(dev_desc); break;
		case 2: memcpy(d, cfg_desc, sizeof(cfg_desc)); n = sizeof(cfg_desc); break;
		case 3: n = string_desc(value & 0xff, d); ok = n != 0; break;
		default: ok = false; break;
		}
	} else if (req == 5) {                                  /* SET_ADDRESS: taken at the status stage's end (USBADRA) */
		uw(DEVICEADDR, (uint32_t)(value & 0x7f) << 25 | 1u << 24);
		u.address = (uint8_t)value;
	} else if (req == 9) {                                  /* SET_CONFIGURATION */
		if (value == 1) {
			endpoints_on();
		} else {
			bus_reset();
		}
	} else if (req == 8) {                                  /* GET_CONFIGURATION */
		d[0] = u.configured; n = 1;
	} else if (req == 11) {                                 /* SET_INTERFACE */
		if (index == 1) {
			u.data_alt = (uint8_t)value;
			u.ntb_seq = 0;
			if (value == 1 && u.configured) {
				u.notify_stage = 1;
				notify();
				if (!u.link) {
					u.link = true;
					hakios_net_link_state_unit(UNIT, true);
					thread_t thread;

					/* (not from here: the address' first ARP waits for this very thread to send it) */
					if (kernel_thread_start(addresses, NULL, &thread) == KERN_SUCCESS) {
						thread_deallocate(thread);
					}
				}
			}
		}
	} else if (req == 10) {                                 /* GET_INTERFACE */
		d[0] = index == 1 ? u.data_alt : 0; n = 1;
	} else if (req == 0) {                                  /* GET_STATUS */
		d[0] = d[1] = 0; n = 2;
	}
	if (!ok) {
		stall_ep0();
		return;
	}
	if (in) {
		n = n > length ? length : n;
		queue(0, true, EP0_BUF, n);                     /* data IN, then the status stage OUT */
		queue(0, false, EP0_BUF + 0x200, 0);

	} else if (length != 0) {
		queue(0, false, EP0_BUF, length);               /* data OUT (ignored), then status IN */
		queue(0, true, EP0_BUF + 0x200, 0);
	} else {
		queue(0, true, EP0_BUF + 0x200, 0);             /* status IN */
	}
}

/* ---- the network ---- */

/*
 * The computer's address, by DHCP: 192.168.7.1/24 to whoever asks on this cable (no router, no name server: its way to the
 * Internet stays its own). Without it a Windows computer takes a 169.254 address, which another interface of its may own
 * the route to (Tailscale's did, 22.12), and one set by hand wants an administrator. Told true: the frame was for this.
 */
extern void hakios_t813_to_twrp(void);           /* battery_guard.c */
static bool send_frame(mbuf_t packet, const uint8_t *bytes, size_t length, bool wait);

static bool
dhcp(const uint8_t *f, uint32_t length)
{
	static uint8_t r[14 + 20 + 8 + 300];
	const uint8_t *ip = f + 14, *q, *end = f + length;
	uint8_t kind = 0, *o;
	uint32_t sum = 0;

	if (length < 14 + 20 + 8 + 240 || f[12] != 0x08 || f[13] != 0 || ip[0] != 0x45 || ip[9] != 17 || ip[22] != 0 || ip[23] != 67) {
		return false;
	}
	q = ip + 28;
	if (q[0] != 1 || q[236] != 99 || q[237] != 130 || q[238] != 83 || q[239] != 99) {
		return false;
	}
	for (const uint8_t *p = q + 240; p + 2 < end && *p != 255; p += *p == 0 ? 1 : 2 + p[1]) {
		if (*p == 53) {
			kind = p[2];
			break;
		}
	}
	if (kind != 1 && kind != 3) {                           /* DISCOVER, REQUEST */
		return true;
	}
	bzero(r, sizeof(r));
	memset(r, 0xff, 6);
	memcpy(r + 6, our_mac, 6);
	r[12] = 0x08;
	uint8_t *h = r + 14, *u8 = h + 20, *b = u8 + 8;
	const uint16_t whole = sizeof(r) - 14;

	h[0] = 0x45; h[2] = (uint8_t)(whole >> 8); h[3] = (uint8_t)whole; h[8] = 64; h[9] = 17;
	h[12] = 192; h[13] = 168; h[14] = 7; h[15] = 2;
	memset(h + 16, 0xff, 4);
	for (unsigned i = 0; i < 20; i += 2) {
		sum += (uint32_t)h[i] << 8 | h[i + 1];
	}
	sum = (sum & 0xffff) + (sum >> 16);
	sum = ~((sum & 0xffff) + (sum >> 16));
	h[10] = (uint8_t)(sum >> 8); h[11] = (uint8_t)sum;
	u8[1] = 67; u8[3] = 68; u8[4] = (uint8_t)((whole - 20) >> 8); u8[5] = (uint8_t)(whole - 20);
	b[0] = 2; b[1] = 1; b[2] = 6;
	memcpy(b + 4, q + 4, 4);                                /* xid */
	b[10] = q[10]; b[11] = q[11];                           /* flags */
	b[16] = 192; b[17] = 168; b[18] = 7; b[19] = 1;         /* yours */
	b[20] = 192; b[21] = 168; b[22] = 7; b[23] = 2;
	memcpy(b + 28, q + 28, 16);                             /* its hardware address */
	b[236] = 99; b[237] = 130; b[238] = 83; b[239] = 99;
	o = b + 240;
	static const uint8_t options[] = { 54, 4, 192, 168, 7, 2, 51, 4, 0, 1, 0x51, 0x80, 1, 4, 255, 255, 255, 0, 255 };

	*o++ = 53; *o++ = 1; *o++ = kind == 1 ? 2 : 5;          /* OFFER, ACK */
	memcpy(o, options, sizeof(options));
	say("usb: DHCP: the computer %s; 192.168.7.1 %s: %s\n", kind == 1 ? "asks for an address" : "takes it", kind == 1 ? "offered" : "is its",
	    send_frame(NULL, r, sizeof(r), false) ? "sent" : "NOT SENT (it asks again)");
	return true;
}

#include "probe.h"

static void
ntb_in(const uint8_t *b, uint32_t len)
{
	if (len < 12 || rd32(b) != 0x484d434eu || rd16(b + 4) != 12) {
		u.bad_ntb++;
		return;
	}
	uint32_t blk = rd16(b + 8), ndp = rd16(b + 10);

	blk = blk == 0 || blk > len ? len : blk;
	for (unsigned t = 0; ndp != 0 && t < 8; t++) {
		if (ndp < 12 || (ndp & 3) || ndp + 8 > blk || rd32(b + ndp) != 0x304d434eu) {
			u.bad_ntb++;
			return;
		}
		uint32_t ndp_len = rd16(b + ndp + 4);
		if (ndp_len < 16 || ndp + ndp_len > blk) {
			u.bad_ntb++;
			return;
		}
		for (uint32_t e = ndp + 8; e + 4 <= ndp + ndp_len; e += 4) {
			uint32_t at = rd16(b + e), dlen = rd16(b + e + 2);

			if (at == 0 || dlen == 0) {
				break;
			}
			if (at + dlen > blk || dlen > HAKIOS_NET_FRAME_MAX) {
				u.bad_ntb++;
				break;
			}
			u.rx_frames++;
			/* "HAKIOS-TWRP" to UDP port 7777, from the computer on this cable: back into TWRP (shim/totwrp.ps1) */
			if (dlen >= 42 + 11 && b[at + 12] == 0x08 && b[at + 13] == 0 && b[at + 14] == 0x45 && b[at + 23] == 17 &&
			    b[at + 36] == (7777 >> 8) && b[at + 37] == (7777 & 0xff) && memcmp(b + at + 42, "HAKIOS-TWRP", 11) == 0) {
				hakios_t813_to_twrp();
			}
			if (!probe_command(b + at, dlen) && !dhcp(b + at, dlen)) {
				hakios_net_input_unit(UNIT, b + at, dlen);
			}
		}
		ndp = rd16(b + ndp + 6);
	}
}

/* a frame, PACKET or BYTES; `wait`: not from the USB thread, which is who ends the frame before it */
static bool
send_frame(mbuf_t packet, const uint8_t *bytes, size_t length, bool wait)
{
	uint8_t *b = u.dma + TX_BUF;
	size_t total = 28 + length;

	if (length > HAKIOS_NET_FRAME_MAX) {
		return false;
	}
	lck_mtx_lock(u.lock);
	for (unsigned i = 0; wait && u.tx_busy && i < 2000; i++) {      /* (the one buffer: the frame before it waits up to 20 ms) */
		lck_mtx_unlock(u.lock);
		delay_for_interval(10, NSEC_PER_USEC);
		lck_mtx_lock(u.lock);
	}
	if (!u.configured || u.data_alt != 1 || u.tx_busy) {
		lck_mtx_unlock(u.lock);
		return false;
	}
	if (packet != NULL) {
		mbuf_copydata(packet, 0, length, b + 28);
	} else {
		memcpy(b + 28, bytes, length);
	}
	if (total % 64 == 0) {
		b[total++] = 0;                                 /* (instead of a zero-length packet) */
	}
	le32(b, 0x484d434eu); le16(b + 4, 12); le16(b + 6, u.ntb_seq++); le16(b + 8, (uint16_t)total); le16(b + 10, 12);
	le32(b + 12, 0x304d434eu); le16(b + 16, 16); le16(b + 18, 0); le16(b + 20, 28); le16(b + 22, (uint16_t)length);
	le16(b + 24, 0); le16(b + 26, 0);
	u.tx_busy = true;
	u.tx_frames++;
	queue(EP_DATA, true, TX_BUF, (uint32_t)total);
	lck_mtx_unlock(u.lock);
	return true;
}

static bool
transmit(mbuf_t packet, size_t length)
{
	return send_frame(packet, NULL, length, true);
}

static const struct hakios_net_link usb_link = {
	.name = "usb-ncm", .unit = UNIT, .address = { 0x02, 0x00, 0x5e, 0x77, 0xee, 0x02 }, .wireless = false, .up = false,
	.transmit = transmit, .poll = NULL,
};

/* ---- the controller ---- */

static bool
ulpi_write(uint8_t reg, uint8_t value)
{
	uw(ULPI_VIEWPORT, 1u << 30 | 1u << 29 | (uint32_t)reg << 16 | value);
	for (unsigned i = 0; i < 1000; i++) {
		if (!(ur(ULPI_VIEWPORT) & 1u << 30)) {
			return true;
		}
		spin_us(1);
	}
	return false;
}

/* ULPI read (viewport: run, register; data in bits 15:8), -1 when the PHY does not answer */
static int
ulpi_read(uint8_t reg)
{
	uw(ULPI_VIEWPORT, 1u << 30 | (uint32_t)reg << 16);
	for (unsigned i = 0; i < 1000; i++) {
		uint32_t v = ur(ULPI_VIEWPORT);

		if (!(v & 1u << 30)) {
			return (int)((v >> 8) & 0xff);
		}
		spin_us(1);
	}
	return -1;
}

static bool
controller_start(void)
{
	static const uint8_t init_seq[][2] = { { 0x73, 0x80 }, { 0x58, 0x81 }, { 0x1b, 0x82 } };    /* value, register */
	bool ok = true;

	/* clocks (GCC: msm-clocks-hwio-8976.h) and the block's reset */
	wr(u.gcc + 0x41008, rd(u.gcc + 0x41008) | 1);           /* USB_HS_AHB_CBCR */
	wr(u.gcc + 0x41004, rd(u.gcc + 0x41004) | 1);           /* USB_HS_SYSTEM_CBCR */
	wr(u.gcc + 0x4102c, rd(u.gcc + 0x4102c) | 1);           /* USB2A_PHY_SLEEP_CBCR */
	wr(u.gcc + 0x41030, rd(u.gcc + 0x41030) | 1);           /* USB_HS_PHY_CFG_AHB_CBCR */
	sleep_ms(1);
	wr(u.gcc + 0x41000, rd(u.gcc + 0x41000) | 1);           /* USB_HS_BCR */
	sleep_ms(10);
	wr(u.gcc + 0x41000, rd(u.gcc + 0x41000) & ~1u);
	sleep_ms(2);
	say("usb: clocks ahb %#x system %#x (rcgr %#x %#x)\n", rd(u.gcc + 0x41008), rd(u.gcc + 0x41004), rd(u.gcc + 0x41010),
	    rd(u.gcc + 0x41014));
	uw(USBCMD, CMD_RST);
	for (unsigned i = 0; i < 1000 && (ur(USBCMD) & CMD_RST); i++) {
		spin_us(10);
	}
	if (ur(USBCMD) & CMD_RST) {
		say("usb: the controller does not come out of its reset\n");
		return false;
	}
	/* ci_hdrc_msm.c: the PHY's power-on reset, AHB mode, TX FIFO idle, ULPI fix, session valid forced */
	uw(HS_PHY_CTRL, ur(HS_PHY_CTRL) | 1);
	spin_us(12);
	uw(HS_PHY_CTRL, ur(HS_PHY_CTRL) & ~1u);
	uw(HS_PHY_AHB_MODE, 0x8);
	uw(HS_PHY_GENCONFIG, ur(HS_PHY_GENCONFIG) & ~(1u << 4));
	uw(HS_PHY_GENCONFIG_2, (ur(HS_PHY_GENCONFIG_2) & ~(1u << 19)) | 1u << 7);
	uw(USBMODE, 2 | 1u << 3);                               /* device, setup lockout off */
	/* the PHY on ULPI (PORTSC PTS = 2): phy-msm-usb.c msm_otg_reset() writes 0x80000000; out of reset it read 0xc0000005
	 * (PTS 3, serial): the PHY was never spoken to and the host saw nothing (t3_usb 21.12) */
	uw(PORTSC, (ur(PORTSC) & ~(3u << 30)) | 2u << 30);
	{
		uint32_t fs = 1;

		/* full speed only (PORTSC PFSC), usb_fs=0 to try high speed: there the answer was primed and never sent (t3 21.12) */
		(void)PE_parse_boot_argn("usb_fs", &fs, sizeof(fs));
		if (fs != 0) {
			uw(PORTSC, ur(PORTSC) | 1u << 24);
		}
	}
	delay_for_interval(10, NSEC_PER_MSEC);
	for (unsigned i = 0; i < 3; i++) {
		ok &= ulpi_write(init_seq[i][1], init_seq[i][0]);
	}
	/* "PHY won't pull D+ high unless it detects Vbus valid" (phy-msm-usb.c): VBUS sensed by the PMIC, not the PHY, so
	 * MISC_A's VBUSVLDEXTSEL | VBUSVLDEXT (ULPI 0x96, set register 0x97) tell it VBUS is there (t3_usb: CCS 0, no reset) */
	ok &= ulpi_write(0x97, 0x03);
	/* OTG Control read 0x07 (D+ and D- pull-downs on, as a host's): a device's D+ pull-up is not seen over them; off (clear 0x0c) */
	ok &= ulpi_write(0x0c, 0x06);
	say("usb: controller %#x (id), PHY tuned %s, PORTSC %#x\n", ur(0x000), ok ? "" : "PARTLY (the ULPI viewport did not answer)",
	    ur(PORTSC));
	bzero(u.dma, DMA_SIZE);
	qh_setup(0, false, 64, true);
	qh_setup(0, true, 64, true);
	uw(ENDPTLISTADDR, (uint32_t)u.dma_pa);
	uw(USBINTR, 0);
	uw(USBSTS, 0xffffffffu);
	uw(USBCMD, (ur(USBCMD) & ~(0xffu << 16)) | CMD_SESS_VLD | CMD_RS);     /* (interrupt threshold 0), session valid, run: pull-up on */
	return true;
}

static void
usb_thread(__unused void *p, __unused wait_result_t w)
{
	uint64_t said = 0;
	unsigned idle = 0;

	if (!controller_start()) {
		return;
	}
	say("usb: waiting for a computer\n");
	probe_start();
	for (;;) {
		uint32_t sts = ur(USBSTS), done;
		bool busy = false;

		if (sts) {
			uw(USBSTS, sts);
		}
		if (sts & STS_URI) {
			bus_reset();
			busy = true;
		}
		if (ur(ENDPTSETUPSTAT) & 1) {
			setup();
			busy = true;
		}
		if ((done = ur(ENDPTCOMPLETE)) != 0) {
			uw(ENDPTCOMPLETE, done);
			busy = true;
			if (done & 1u << EP_DATA) {                     /* an OUT NTB */
				uint32_t got = NTB_MAX - left(EP_DATA, false);

				flush(RX_BUF, NTB_MAX);
				ntb_in(u.dma + RX_BUF, got);
				if (u.configured) {
					queue(EP_DATA, false, RX_BUF, NTB_MAX);
				}
			}
			if (done & 1u << (16 + EP_DATA)) {
				lck_mtx_lock(u.lock);
				u.tx_busy = false;
				lck_mtx_unlock(u.lock);
			}
			if (done & 1u << (16 + EP_NOTIFY)) {
				u.notify_busy = false;
				if (u.notify_stage == 1) {
					u.notify_stage = 2;
					notify();
				}
			}
		}
		if (mach_absolute_time() - said > 15ull * 24000000ull) {        /* (a line every 30 s) */
			said = mach_absolute_time();
			say("usb: PORTSC %#x, address %u, %s, frames in %u out %u, bad NTBs %u, resets %u\n", ur(PORTSC), u.address,
			    u.link ? "NCM up" : u.configured ? "configured" : "not configured", u.rx_frames, u.tx_frames, u.bad_ntb, u.resets);
			hakios_net_say_state(UNIT);
			say("usb: USBCMD %#x USBSTS %#x OTGSC %#x; ULPI vendor %#x%02x func %#x otg %#x misc_a %#x line state %#x\n",
			    ur(USBCMD), ur(USBSTS), ur(0x1a4), ulpi_read(1), ulpi_read(0), ulpi_read(0x04), ulpi_read(0x0a), ulpi_read(0x96),
			    ulpi_read(0x15));
		}
		if (busy) {
			idle = 0;
		} else if (++idle < 200) {
			delay_for_interval(50, NSEC_PER_USEC);
		} else {
			delay_for_interval(1, NSEC_PER_MSEC);
		}
	}
}

void
hakios_ci_usb_init(void)
{
	uint32_t on = 0;
	vm_offset_t va = 0;
	thread_t thread;

	if (!hakios_board_has(HAKIOS_HAS_SDHCI_MSM8976) || !PE_parse_boot_argn("usb_net", &on, sizeof(on)) || on == 0) {
		return;
	}
	u.regs = ml_io_map(USB_BASE, 0x1000);
	u.gcc = ml_io_map(GCC_BASE, 0x80000);
	if (kmem_alloc_contig(kernel_map, &va, DMA_SIZE, 0x7ff, 0, 0, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) !=
	    KERN_SUCCESS || u.regs == 0 || u.gcc == 0) {
		say("usb: no memory or registers: off\n");
		return;
	}
	u.dma = (uint8_t *)va;
	u.dma_pa = kvtophys(va);
	if ((u.dma_pa & 0x7ff) != 0 || u.dma_pa >> 32 != 0) {
		say("usb: the DMA memory at %#llx is not 2 KB aligned below 4 GB: off\n", u.dma_pa);
		return;
	}
	u.lock = lck_mtx_alloc_init(&ci_lck_grp, LCK_ATTR_NULL);
	if (!hakios_net_attach(&usb_link)) {
		say("usb: en1 is taken: off\n");
		return;
	}
	if (kernel_thread_start(usb_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}