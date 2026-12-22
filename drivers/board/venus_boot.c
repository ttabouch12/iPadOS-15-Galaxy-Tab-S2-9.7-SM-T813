/*
 * Hardware video decode on the Galaxy Tab S2, step 1 (boot-arg venus_boot=1): the video core (Venus, MSM8976) started
 * with its own signed firmware (fw/venus-v1.mdt and .b02-.b04 of the small image, from the tablet's apnhlos partition),
 * as Linux's PIL does it (drivers/soc/qcom/mdt_loader.c, qcom_scm PAS calls, Samsung's msm8976.dtsi qcom,venus@1de0000):
 * its power domain and clocks on, the header to TrustZone (PAS id 9), a place of 5 MB for it, the loaded segments
 * where the header says (relocated: all three are), then "authenticate and reset". Nothing more yet: the video core's
 * messages (HFI) are step 2. Every step is said, prefixed "venus:".
 */
#include <kern/clock.h>
#include <kern/cpu_data.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>

#include "kernel.h"
#include "board.h"
#include "log.h"

HAKIOS_DEFINE_SAY(ml_get_interrupts_enabled())

#include "mmio.h"
#include "scm.h"
#include "mdt.h"

extern const uint8_t *hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out);   /* board/image.c */
extern void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);
void hakios_venus_boot(void);

#define GCC_BASE                0x01800000u
#define GDSC_VENUS              0x4c018         /* (msm-gdsc dtsi: 0x184c018, 0x184c028) */
#define GDSC_VENUS_CORE0        0x4c028
#define VENUS0_VCODEC0_CBCR     0x4c01c         /* clock-gcc-8976.c */
#define VENUS0_AHB_CBCR         0x4c020
#define VENUS0_AXI_CBCR         0x4c024
#define VENUS0_CORE0_VCODEC0_CBCR 0x4c02c
#define VENUS_TBU_CBCR          0x12014
#define APCS_CLOCK_BRANCH_ENA_VOTE 0x45004      /* bits 0, 1, 2: crypto AHB, AXI, core (TrustZone's hashing) */
#define PAS_VENUS               9
#define VENUS_REGION            0x500000u       /* venus_mem: 5 MB, below 0x90000000 */
#define MAX_SEGMENTS            8

static vm_offset_t gcc;

/* a GDSC on: SW_COLLAPSE (bit 0) off, then PWR_ON (bit 31) */
static bool
gdsc_on(uint32_t off)
{
	wr(gcc + off, rd(gcc + off) & ~1u);
	for (unsigned i = 0; i < 1000; i++) {
		if (rd(gcc + off) & 1u << 31) {
			return true;
		}
		delay_for_interval(10, NSEC_PER_USEC);
	}
	return false;
}

/* a branch clock on: CLK_ENABLE (bit 0), then CLK_OFF (bit 31) clear */
static bool
branch_on(uint32_t off)
{
	wr(gcc + off, rd(gcc + off) | 1u);
	for (unsigned i = 0; i < 1000; i++) {
		if (!(rd(gcc + off) & 1u << 31)) {
			return true;
		}
		delay_for_interval(10, NSEC_PER_USEC);
	}
	return false;
}

static int
pas(const char *what, uint64_t function, uint64_t arguments, uint64_t a, uint64_t b, uint64_t *answer)
{
	/* (the 32-bit SMC convention: TrustZone answers that one, not the 64-bit, snd_probe.c's tz_probe 21.12) */
	int r = hakios_scm_call(SCM_SIP | function, arguments, a, b, 0, answer);

	say("venus: TrustZone, %s: %d, answer %#llx\n", what, r, *answer);
	return r != 0 ? r : (int)*answer;
}

/* the end of what TrustZone says for itself: Qualcomm's diagnostic area (msm8976.dtsi qcom,tz-log@08600720: there, where it is;
 * tz_log.c struct tzdbg_t: the ring's place and length are words 7 and 8, the ring begins with its wrap count and position) */
static void
tz_log(void)
{
	static char text[1600];
	vm_offset_t imem = ml_io_map(0x08600000, 0x1000), area;
	uint32_t at, ring, length, position, n = 0;

	if (imem == 0 || (at = rd(imem + 0x720)) < 0x80000000u || at >= 0x90000000u || (area = ml_io_map(at & ~0xfffu, 0x10000)) == 0) {
		say("venus: TrustZone's log: not found (%#x)\n", imem != 0 ? rd(imem + 0x720) : 0);
		return;
	}
	area += at & 0xfff;
	ring = rd(area + 28);
	length = rd(area + 32);
	if (ring >= 0xe000 || length < 64 || length > 0xe000 || (ring & 3) != 0) {
		say("venus: TrustZone's log at %#x: %#x %#x, ring %#x of %#x\n", at, rd(area), rd(area + 4), ring, length);
		return;
	}
	position = rd(area + ring) >> 16;
	length -= 4;
	for (uint32_t i = 700; i > 0; i--) {
		uint32_t o = ring + 4 + (position + length - i) % length;
		char c = (char)(rd(area + (o & ~3u)) >> 8 * (o & 3));

		if (c == '\n' || c == '\r' || (c >= ' ' && c < 127)) {
			text[n++] = c == '\r' ? ' ' : c;
		}
		if (c == '\n' || n == 180 || i == 1) {
			text[n] = 0;
			if (n > 1) {
				say("venus: tz> %s%s", text, c == '\n' ? "" : "\n");
			}
			n = 0;
		}
	}
}

/*
 * TrustZone maps the video core's firmware in page tables of its own, in memory the kernel gives it once (Linux:
 * qcom_iommu.c qcom_iommu_sec_ptbl_init(), qcom_scm.c, service 0xc). Without it "authenticate and start" ends in -2, no memory.
 */
#define PAGE_TABLES             0x8f000000u     /* in the hole: TrustZone's from here on */
#define SCM_MP_RESTORE_SEC_CFG  SCM_CALL(0xc, 2)
#define SCM_MP_PTBL_SIZE        SCM_CALL(0xc, 3)
#define SCM_MP_PTBL_INIT        SCM_CALL(0xc, 4)

static void
page_tables(void)
{
	uint64_t bytes = 0, answer = 0;
	int r = hakios_scm_call(SCM_SIP | SCM_MP_PTBL_SIZE, 1, 0, 0, 0, &bytes);
	vm_offset_t at;

	say("venus: TrustZone's page tables want %#llx bytes (%d)\n", bytes, r);
	if (r != 0 || bytes == 0 || bytes > 0x400000 || (at = ml_io_map(PAGE_TABLES, 0x400000)) == 0) {
		return;
	}
	FlushPoC_DcacheRegion(at, 0x400000);
	for (uint32_t i = 0; i < bytes; i += 4) {
		wr(at + i, 0);
	}
	__builtin_arm_dsb(0xf);
	r = hakios_scm_call(SCM_SIP | SCM_MP_PTBL_INIT, 3 | 2 << 4, PAGE_TABLES, bytes, 0, &answer);
	say("venus: TrustZone's page tables at %#x: %d, answer %#llx\n", PAGE_TABLES, r, answer);
	r = hakios_scm_call(SCM_SIP | SCM_MP_RESTORE_SEC_CFG, 2, 17, 0, 0, &answer);
	say("venus: the SMMU's secure configuration (17): %d, answer %#llx\n", r, answer);
}

/* one try: the header, the place (0: memory of the kernel's), the image, and the start */
static bool
venus_try(const uint8_t *header, uint64_t size, uint32_t count, uint64_t lowest, uint32_t place, uint32_t bytes)
{
	struct elf_segment segment;
	vm_offset_t meta = 0, region = 0;
	uint64_t answer = 0, region_pa = place;
	uint32_t differ = 0;

	if (kmem_alloc_contig(kernel_map, &meta, round_page(size), PAGE_MASK, 0x90000000 >> PAGE_SHIFT, 0,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return false;
	}
	if (place != 0) {
		region = ml_io_map(place, VENUS_REGION);
	} else if (kmem_alloc_contig(kernel_map, &region, VENUS_REGION, PAGE_MASK, 0x84000000 >> PAGE_SHIFT, 0xff,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) == KERN_SUCCESS) {
		region_pa = kvtophys(region);
	}
	if (region == 0) {
		say("venus: no memory for the place\n");
		return false;
	}
	memcpy((void *)meta, header, size);
	FlushPoC_DcacheRegion(meta, round_page(size));
	__builtin_arm_dsb(0xf);
	if (pas("the header (init image)", SCM_PAS_INIT_IMAGE, SCM_VALUE_AND_BUFFER, PAS_VENUS, kvtophys(meta), &answer) != 0) {
		return false;
	}
	answer = 0;
	int r = hakios_scm_call(SCM_SIP | SCM_PAS_MEM_SETUP, SCM_THREE_VALUES, PAS_VENUS, region_pa, bytes, &answer);

	say("venus: TrustZone, the place %#llx, %#x bytes: %d, answer %#llx\n", region_pa, bytes, r, answer);
	if (r != 0 || answer != 0) {
		return false;
	}
	FlushPoC_DcacheRegion(region, VENUS_REGION);
	__builtin_arm_dsb(0xf);
	for (uint32_t at = 0; at < VENUS_REGION; at += 4) {
		wr(region + at, 0);
	}
	for (int pass = 0; pass < 2; pass++) {                  /* written, then read back against the files */
		for (uint32_t i = 0; i < count; i++) {
			char name[24];
			uint64_t got = 0;
			const uint8_t *data;

			mdt_segment(header, i, &segment);
			if (!mdt_loaded(&segment) || segment.file_size == 0) {
				continue;
			}
			snprintf(name, sizeof(name), "venus-v1.b%02u", i);
			if ((data = hakios_image_file("fw", name, &got, NULL)) == NULL || got < segment.file_size) {
				say("venus: %s missing or short\n", name);
				return false;
			}
			for (uint32_t at = 0; at < segment.file_size; at += 4) {
				vm_offset_t to = region + (segment.paddr - lowest) + at;
				uint32_t word = 0;

				memcpy(&word, data + at, segment.file_size - at < 4 ? segment.file_size - at : 4);
				if (pass == 0) {
					wr(to, word);
				} else {
					differ += rd(to) != word;
				}
			}
		}
		__builtin_arm_dsb(0xf);
		FlushPoC_DcacheRegion(region, VENUS_REGION);
		__builtin_arm_dsb(0xf);
	}
	say("venus: the image is there, %u words differ\n", differ);
	uint64_t function = SCM_SIP | SCM_PAS_AUTH_AND_RESET;
	uint32_t resumed = 0;

	/*
	 * A call this long is preempted by interrupts and made again with its session -- which is this processor's: resumed on
	 * another, TrustZone does not know it (-2, five boots). So no other thread and no other processor until it is over;
	 * the interrupts are taken.
	 */
	disable_preemption();
	{
		register uint64_t x0 __asm__("x0"), x1 __asm__("x1"), x2 __asm__("x2"), x3 __asm__("x3"), x4 __asm__("x4"), x5 __asm__("x5"),
		    x6 __asm__("x6"), x7 __asm__("x7");

		x0 = function; x6 = 0;
		for (;; resumed++) {
			x1 = SCM_ONE_VALUE; x2 = PAS_VENUS; x3 = x4 = x5 = x7 = 0;
			__asm__ volatile ("smc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3), "+r" (x4), "+r" (x5), "+r" (x6), "+r" (x7) :
			    : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
			if (x0 != SCM_INTERRUPTED || resumed > 1000000) {
				break;
			}
		}
		r = (int32_t)x0;
		answer = x1;
	}
	enable_preemption();
	say("venus: TrustZone, authenticate and start: %d, answer %#llx, interrupted %u times\n", r, answer, resumed);
	r = r != 0 ? r : (int)answer;
	if (r != 0) {
		tz_log();
	}
	return r == 0;
}

/*
 * Step 2: the messages (HFI, version 1XX: Linux drivers/media/platform/qcom/venus/hfi_venus.c). Three queues in memory both see:
 * commands to the video core, messages from it, its debug lines; each a ring of 32-bit words with a header whose read and
 * write indices count words. The video core's non-secure SMMU context is off (nothing of ours has turned it on), so its
 * addresses are the physical ones; the place is inside the range Samsung gives that context (0x5dc00000 up).
 */
#define VIDC                    0x01d00000u
#define VIDC_CPU_CS             0xd2000
#define VIDC_CPU_IC             0xdf000
#define VIDC_WRAPPER            0xe0000
#define HFI_PLACE               0x8f100000u     /* 3 MB: SHARED_QSIZE */
#define HFI_PLACE_SIZE          0x300000u
#define HFI_TABLE               (24 + 3 * 56)   /* the table's header, three queues' */
#define HFI_QUEUE               (1024 * 50 * 16)
#define HFI_SFR                 0x259000u       /* what the video core says as it dies (the queues' size, to 4 KB) */

static vm_offset_t vidc, hfi;
static uint32_t hq(unsigned q, unsigned word) { return 24 + q * 56 + word * 4; }
enum { HQ_STATUS, HQ_START, HQ_TYPE, HQ_SIZE, HQ_PKT, HQ_DROPS, HQ_RX_WM, HQ_TX_WM, HQ_RX_REQ, HQ_TX_REQ, HQ_RX_IRQ, HQ_TX_IRQ, HQ_READ, HQ_WRITE };

static void
hfi_send(const uint32_t *packet)
{
	uint32_t words = packet[0] / 4, at = rd(hfi + hq(0, HQ_WRITE));

	for (uint32_t i = 0; i < words; i++) {
		wr(hfi + HFI_TABLE + at * 4, packet[i]);
		at = (at + 1) % (HFI_QUEUE / 4);
	}
	__builtin_arm_dsb(0xf);
	wr(hfi + hq(0, HQ_WRITE), at);
	__builtin_arm_dsb(0xf);
	wr(vidc + VIDC_CPU_IC + 0x18, 1u << 15);                /* CPU_IC_SOFTINT: the host has something */
}

/* the next packet of queue Q (1 messages, 2 debug) into P, at most MOST words: its words, 0 for none */
static uint32_t
hfi_receive(unsigned q, uint32_t *p, uint32_t most)
{
	uint32_t r = rd(hfi + hq(q, HQ_READ)), w = rd(hfi + hq(q, HQ_WRITE)), base = HFI_TABLE + q * HFI_QUEUE, words;

	if (r == w || r >= HFI_QUEUE / 4) {
		return 0;
	}
	words = rd(hfi + base + r * 4) / 4;
	if (words == 0 || words > HFI_QUEUE / 4) {
		wr(hfi + hq(q, HQ_READ), w);                    /* (nonsense: all of it dropped) */
		return 0;
	}
	for (uint32_t i = 0; i < words; i++) {
		if (i < most) {
			p[i] = rd(hfi + base + (r + i) % (HFI_QUEUE / 4) * 4);
		}
	}
	wr(hfi + hq(q, HQ_READ), (r + words) % (HFI_QUEUE / 4));
	__builtin_arm_dsb(0xf);
	return words < most ? words : most;
}

/* what comes in MS milliseconds, said; true when a message of type WANTED came */
static bool
hfi_wait(uint32_t wanted, unsigned ms)
{
	static uint32_t p[256];
	uint32_t n;
	bool came = false;

	for (unsigned i = 0; i < ms && !came; i++) {
		uint32_t status = rd(vidc + VIDC_WRAPPER + 0x0c);

		if (status != 0) {
			wr(vidc + VIDC_CPU_CS + 0x1c, 1);
			wr(vidc + VIDC_WRAPPER + 0x14, status);
		}
		while ((n = hfi_receive(2, p, 255)) != 0) {
			p[n] = 0;
			say("venus: debug: %.200s\n", n > 4 ? (const char *)&p[4] : "(short)");
		}
		while ((n = hfi_receive(1, p, 255)) != 0) {
			p[n] = 0;
			say("venus: message %#x, %u words: %#x %#x %#x %#x %#x %#x\n", p[1], n, p[2], p[3], n > 4 ? p[4] : 0, n > 5 ? p[5] : 0,
			    n > 6 ? p[6] : 0, n > 7 ? p[7] : 0);
			if (p[1] == 0x20003 || p[1] == 0x20005) {       /* a property: the firmware's version, text */
				say("venus: the firmware's version: %.120s\n", (const char *)&p[4]);
			}
			came = came || p[1] == wanted;
		}
		delay_for_interval(1, NSEC_PER_MSEC);
	}
	return came;
}

static bool
hfi_open(void)
{
	static const uint32_t init[] = { 12, 0x10001, 1 };              /* HFI_CMD_SYS_INIT, HFI_VIDEO_ARCH_OX */
	static const uint32_t version[] = { 16, 0x10006, 1, 6 };        /* HFI_CMD_SYS_GET_PROPERTY: HFI_PROPERTY_SYS_IMAGE_VERSION */
	uint32_t status = 0;

	if ((vidc = ml_io_map(VIDC, 0x100000)) == 0 || (hfi = ml_io_map(HFI_PLACE, HFI_PLACE_SIZE)) == 0) {
		return false;
	}
	FlushPoC_DcacheRegion(hfi, HFI_PLACE_SIZE);
	for (uint32_t i = 0; i < HFI_PLACE_SIZE; i += 4) {
		wr(hfi + i, 0);
	}
	wr(hfi + 4, HFI_TABLE); wr(hfi + 8, 24); wr(hfi + 12, 56); wr(hfi + 16, 3); wr(hfi + 20, 3);
	for (unsigned q = 0; q < 3; q++) {
		wr(hfi + hq(q, HQ_STATUS), 1);
		wr(hfi + hq(q, HQ_START), HFI_PLACE + HFI_TABLE + q * HFI_QUEUE);
		wr(hfi + hq(q, HQ_TYPE), 0x01010000 | q);
		wr(hfi + hq(q, HQ_SIZE), HFI_QUEUE / 4);
		wr(hfi + hq(q, HQ_RX_WM), 1);
		wr(hfi + hq(q, HQ_TX_WM), 1);
		wr(hfi + hq(q, HQ_RX_REQ), q != 2);
	}
	wr(hfi + HFI_SFR, 4096);
	__builtin_arm_dsb(0xf);

	wr(vidc + 0xe0020, 0x05555556); wr(vidc + 0xe0024, 0x05555556); wr(vidc + 0x80124, 3);          /* qcom,reg-presets */
	wr(vidc + VIDC_CPU_CS + 0x64, HFI_PLACE);               /* UC_REGION_ADDR, _SIZE */
	wr(vidc + VIDC_CPU_CS + 0x68, HFI_PLACE_SIZE);
	wr(vidc + VIDC_CPU_CS + 0x54, HFI_PLACE);               /* the table; 1: it is there */
	wr(vidc + VIDC_CPU_CS + 0x50, 1);
	wr(vidc + VIDC_CPU_CS + 0x5c, HFI_PLACE + HFI_SFR);
	wr(vidc + VIDC_WRAPPER + 0x10, 0x8);
	wr(vidc + VIDC_CPU_CS + 0x58, 1);
	wr(vidc + VIDC_CPU_CS + 0x48, 1);                       /* VIDC_CTRL_INIT: go */
	for (unsigned i = 0; i < 100 && status == 0; i++) {
		status = rd(vidc + VIDC_CPU_CS + 0x4c);
		delay_for_interval(1, NSEC_PER_MSEC);
	}
	say("venus: hardware %#x, the firmware's state %#x (1: ready), CPU %#x\n", rd(vidc + VIDC_WRAPPER), status, rd(vidc + VIDC_WRAPPER + 0x2014));
	if ((status & 0xfe) != 0 || status == 0) {
		say("venus: it does not come up; its last words: %#x %#x %#x %#x\n", rd(hfi + HFI_SFR), rd(hfi + HFI_SFR + 4), rd(hfi + HFI_SFR + 8),
		    rd(hfi + HFI_SFR + 12));
		return false;
	}
	hfi_send(init);
	if (!hfi_wait(0x20001, 1000)) {
		say("venus: no answer to SYS_INIT: command queue read %u of %u, interrupt %#x\n", rd(hfi + hq(0, HQ_READ)), rd(hfi + hq(0, HQ_WRITE)),
		    rd(vidc + VIDC_WRAPPER + 0x0c));
		return false;
	}
	say("venus: THE VIDEO CORE ANSWERS: SYS_INIT DONE\n");
	hfi_send(version);
	(void)hfi_wait(0, 200);
	return true;
}

/*
 * Step 3 (boot-arg venus_test=1): a film decoded. fw/venus-test.vec: "VEC1", width, height, frames, the FNV-1a of each frame's
 * NV12 as a reference decoder gives it, the access units' lengths, the access units (H.264, main profile). What comes out of
 * the video core must be the same to the bit. Buffers in the hole XNU leaves alone (0x90000000 up, RAM of Android's).
 */
#define FILM_PLACE              0x90000000u
#define FILM_PLACE_SIZE         0x08000000u
#define SID                     0x1001u
#define IN_BUFFERS              4u
#define IN_SIZE                 0x100000u

static uint32_t msg[256];

/* the next message in MS milliseconds: its words, 0 for none */
static uint32_t
hfi_next(unsigned ms)
{
	for (unsigned i = 0; i < ms * 5; i++) {
		uint32_t status = rd(vidc + VIDC_WRAPPER + 0x0c), n;

		if (status != 0) {
			wr(vidc + VIDC_CPU_CS + 0x1c, 1);
			wr(vidc + VIDC_WRAPPER + 0x14, status);
		}
		while ((n = hfi_receive(2, msg, 255)) != 0) {
			char *text = (char *)&msg[6];           /* (size, type, kind, length, time; hfi_msg_sys_debug_pkt) */

			msg[n] = 0;
			for (char *c = text; n > 6 && *c != 0; c++) {
				*c = *c == '\n' || *c == '\r' ? ' ' : *c;
			}
			say("venus: debug: %.300s\n", n > 6 ? text : "(short)");
		}
		if ((n = hfi_receive(1, msg, 255)) != 0) {
			msg[n] = 0;
			return n;
		}
		delay_for_interval(200, NSEC_PER_USEC);
	}
	return 0;
}

/* ... of TYPE, whatever else comes said */
static bool
hfi_expect(uint32_t type, const char *what)
{
	for (unsigned i = 0; i < 20 && hfi_next(1000) != 0; i++) {
		if (msg[1] == type) {
			if (msg[0] >= 16 && type != 0x221009 && msg[3] != 0) {
				say("venus: %s: error %#x\n", what, msg[3]);
				return false;
			}
			return true;
		}
		say("venus: (%s) message %#x: %#x %#x %#x %#x\n", what, msg[1], msg[2], msg[3], msg[4], msg[5]);
	}
	say("venus: %s: NO ANSWER\n", what);
	return false;
}

static void
property(uint32_t type, uint32_t a, uint32_t b, uint32_t c, unsigned words)
{
	const uint32_t p[] = { 20 + 4 * words, 0x11001, SID, 1, type, a, b, c };

	hfi_send(p);
	if (hfi_next(5) != 0) {                                 /* (no answer to a property that is taken) */
		say("venus: property %#x (%#x, %#x, %#x): message %#x, event %#x, error %#x\n", type, a, b, c, msg[1], msg[3], msg[4]);
	}
}

static uint32_t film_next;

/* BYTES of the place, 1 MB apart or 4 KB for the small: where */
static uint32_t
film_take(uint32_t bytes)
{
	uint32_t at = film_next;

	film_next += (bytes + 0xffff) & ~0xffffu;
	return film_next > FILM_PLACE + FILM_PLACE_SIZE ? 0 : at;
}

static void
decode_test(__unused void *parameter, __unused wait_result_t w)
{
	uint64_t size = 0, began, each[8] = { 0 };
	const uint8_t *file = hakios_image_file("fw", "venus-test.vec", &size, NULL), *unit;
	const uint32_t *head = (const uint32_t *)(uintptr_t)file, *want, *lengths;
	uint32_t width, height, frames, stride, rows, in_count = 0, out_count = 0, out_size = 0, in[IN_BUFFERS], out[24], sent = 0, got = 0, good = 0;
	uint32_t busy = 0, first_bad = ~0u;
	vm_offset_t place;

	if (file == NULL || size < 16 || head[0] != 0x31434556) {
		say("venus: fw/venus-test.vec: not there\n");
		return;
	}
	width = head[1]; height = head[2]; frames = head[3];
	want = head + 4; lengths = want + frames;
	unit = (const uint8_t *)(lengths + frames);
	stride = (width + 127) & ~127u;
	rows = (height + 31) & ~31u;
	if ((place = ml_io_map(FILM_PLACE, FILM_PLACE_SIZE)) == 0) {
		say("venus: the film's place is not mapped\n");
		return;
	}
	film_next = FILM_PLACE;

	{ const uint32_t p[] = { 24, 0x10005, 1, 1, 0x18, 1 }; hfi_send(p); }   /* HFI_PROPERTY_SYS_DEBUG_CONFIG: errors, to the queue */
	{ const uint32_t p[] = { 20, 0x10007, SID, 2, 2 }; hfi_send(p); }       /* a session: a decoder, H.264 */
	if (!hfi_expect(0x20006, "the session")) {
		return;
	}
	property(0x1003, 2, 2, 0, 2);                           /* UNCOMPRESSED_FORMAT_SELECT: out, NV12 */
	property(0x1001, 1, width, height, 3);                  /* FRAME_SIZE: in (this firmware refuses the pictures': they follow) */
	property(0x201008, 2, 0x1000003, 0, 2);                         /* BUFFER_ALLOC_MODE: out, dynamic: each picture's memory comes with its FILL_BUFFER */
	for (int round = 0; round < 2; round++) {
		const uint32_t ask[] = { 20, 0x211009, SID, 1, 0x202001 };      /* BUFFER_REQUIREMENTS */

		hfi_send(ask);
		if (!hfi_expect(0x221009, "the buffers it wants")) {
			return;
		}
		for (uint32_t o = 5; o + 8 <= msg[0] / 4; o += 8) {
			const uint32_t type = msg[o], bytes = msg[o + 1], least = msg[o + 4], actual = msg[o + 5];

			if (round == 0) {
				if (type == 1) {
					in_count = least > IN_BUFFERS ? least : IN_BUFFERS;
				} else if (type == 2) {
					out_count = least + 2;
				}
				continue;
			}
			say("venus: buffers of type %#x: %u of %#x bytes (at least %u)\n", type, actual, bytes, least);
			if (type == 2) {
				out_size = bytes;
			}
			if (bytes != 0 && (type == 4 || type == 5 || type >= 0x1000001)) {
				for (uint32_t i = 0; i < (actual ? actual : 1); i++) {
					const uint32_t p[] = { 36, 0x11002, SID, type, bytes, 0, bytes, 1, film_take(bytes) };

					if (p[8] != 0) {
						hfi_send(p);
					}
				}
			}
		}
		if (round == 0) {
			if (in_count > IN_BUFFERS || out_count == 0 || out_count > 24) {
				say("venus: %u in, %u out: more than this test has\n", in_count, out_count);
				return;
			}
			property(0x201001, 1, in_count, 0, 2);          /* BUFFER_COUNT_ACTUAL */
			property(0x201001, 2, out_count, 0, 2);
		}
	}
	property(0x20100c, 2, out_size, 0, 2);                  /* BUFFER_SIZE_ACTUAL: without it "load resources without sufficient buffers" */
	for (uint32_t i = 0; i < IN_BUFFERS; i++) {
		in[i] = film_take(IN_SIZE);
	}
	for (uint32_t i = 0; i < out_count; i++) {
		out[i] = film_take(out_size);

		if (out[i] == 0) {
			say("venus: the film's place is too small\n");
			return;
		}
	}
	{ const uint32_t p[] = { 12, 0x211001, SID }; hfi_send(p); }
	if (!hfi_expect(0x221001, "its resources loaded")) {
		return;
	}
	{ const uint32_t p[] = { 12, 0x211002, SID }; hfi_send(p); }
	if (!hfi_expect(0x221002, "the start")) {
		return;
	}
	say("venus: decoding %ux%u, %u frames: %u buffers in, %u out of %#x bytes\n", width, height, frames, IN_BUFFERS, out_count, out_size);
	for (uint32_t i = 0; i < out_count; i++) {
		const uint32_t p[] = { 44, 0x211005, SID, 0, 0, out_size, 0, i, out[i], 0, 0 };

		hfi_send(p);
	}
	began = mach_absolute_time();
	while (got < frames) {
		while (sent < frames && busy != (1u << IN_BUFFERS) - 1) {
			unsigned i = (unsigned)__builtin_ctz(~busy);
			uint32_t length = lengths[sent];

			for (uint32_t at = 0; at < length; at += 4) {
				uint32_t word = 0;

				memcpy(&word, unit + at, length - at < 4 ? length - at : 4);
				wr(place + (in[i] - FILM_PLACE) + at, word);
			}
			unit += length;
			const uint32_t p[] = { 60, 0x211004, SID, 0, sent * 33333, sent + 1 == frames ? 1u : 0u, 0, 0, 0, IN_SIZE, length, i, in[i], 0, 0 };

			__builtin_arm_dsb(0xf);
			hfi_send(p);
			busy |= 1u << i;
			sent++;
		}
		if (hfi_next(2000) == 0) {
			say("venus: nothing for 2 s: %u in, %u out of %u\n", sent, got, frames);
			break;
		}
		if (msg[1] == 0x221007) {                       /* an input buffer is done with */
			if (msg[6] < IN_BUFFERS) {
				busy &= ~(1u << msg[6]);
			}
			if (msg[3] != 0) {
				say("venus: input %u: error %#x\n", msg[6], msg[3]);
			}
		} else if (msg[1] == 0x221008) {                /* a picture */
			uint32_t tag = msg[21], h = 2166136261u;

			if (msg[13] == 0 || tag >= out_count) {
				if (msg[8] & 1) {
					break;                  /* (the end) */
				}
				continue;
			}
			if (got < 8) {
				each[got] = mach_absolute_time() - began;
			}
			if (got < 2) {
				say("venus: picture %u: %ux%u, error %#x, flags %#x, %#x bytes at +%#x, buffer %u\n", got, msg[15], msg[16], msg[5], msg[8],
				    msg[13], msg[14], tag);
			}
			for (uint32_t y = 0; y < height * 3 / 2; y++) {
				vm_offset_t line = place + (out[tag] - FILM_PLACE) + (uint64_t)stride * (y < height ? y : rows + y - height);

				for (uint32_t x = 0; x < width; x += 4) {
					h = (h ^ rd(line + x)) * 16777619u;
				}
			}
			if (h == want[got]) {
				good++;
			} else if (first_bad == ~0u) {
				first_bad = got;
				say("venus: picture %u differs: %#x, wanted %#x\n", got, h, want[got]);
			}
			got++;
			const uint32_t p[] = { 44, 0x211005, SID, 0, 0, out_size, 0, tag, out[tag], 0, 0 };

			hfi_send(p);
		} else if (msg[1] == 0x21001) {
			say("venus: event %#x: %#x %#x %#x %#x\n", msg[3], msg[4], msg[5], msg[6], msg[7]);
			if (msg[3] == 1 || msg[3] == 2) {
				break;
			}
			if (msg[3] == 0x1000003 && msg[4] == 0x1000001) {
				/* a new sequence, and the buffers do for it: it stands still until told to go on */
				const uint32_t p[] = { 12, 0x21100d, SID };

				hfi_send(p);
			}
		} else {
			say("venus: message %#x: %#x %#x\n", msg[1], msg[2], msg[3]);
		}
	}
	{
		uint64_t ns, first, eighth;

		absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
		absolutetime_to_nanoseconds(each[0], &first);
		absolutetime_to_nanoseconds(each[7], &eighth);
		say("venus: FILM: %u of %u pictures out, %u THE SAME TO THE BIT as the reference; %llu ms with the checking (first after %llu us, "
		    "eighth after %llu us)\n", got, frames, good, ns / 1000000, first / 1000, eighth / 1000);
	}
}

void
hakios_venus_boot(void)
{
	uint32_t on = 0, count;
	uint64_t size = 0, lowest = ~0ull, highest = 0;
	const uint8_t *header;
	struct elf_segment segment;
	bool ok;

	if (!hakios_board_has(HAKIOS_HAS_SDHCI_MSM8976) || !PE_parse_boot_argn("venus_boot", &on, sizeof(on)) || on == 0) {
		return;
	}
	if ((gcc = ml_io_map(GCC_BASE, 0x80000)) == 0) {
		say("venus: GCC not mapped\n");
		return;
	}
	/* (said before each: a step that stops the tablet is the last one said; t9 21.12 died here with an SError) */
	say("venus: GDSC venus %#x core0 %#x, vote %#x: venus GDSC on\n", rd(gcc + GDSC_VENUS), rd(gcc + GDSC_VENUS_CORE0),
	    rd(gcc + APCS_CLOCK_BRANCH_ENA_VOTE));
	ok = gdsc_on(GDSC_VENUS);
	say("venus: core0 GDSC on\n");
	ok = gdsc_on(GDSC_VENUS_CORE0) && ok;
	say("venus: crypto clocks voted\n");
	wr(gcc + APCS_CLOCK_BRANCH_ENA_VOTE, rd(gcc + APCS_CLOCK_BRANCH_ENA_VOTE) | 7u);
	say("venus: ahb\n");
	ok = branch_on(VENUS0_AHB_CBCR) && ok;
	say("venus: axi\n");
	ok = branch_on(VENUS0_AXI_CBCR) && ok;
	say("venus: vcodec\n");
	ok = branch_on(VENUS0_VCODEC0_CBCR) && ok;
	say("venus: core0 vcodec\n");
	ok = branch_on(VENUS0_CORE0_VCODEC0_CBCR) && ok;
	say("venus: power and clocks %s (GDSC %#x %#x, vcodec %#x, ahb %#x, axi %#x)\n", ok ? "on" : "NOT ALL ON", rd(gcc + GDSC_VENUS),
	    rd(gcc + GDSC_VENUS_CORE0), rd(gcc + VENUS0_VCODEC0_CBCR), rd(gcc + VENUS0_AHB_CBCR), rd(gcc + VENUS0_AXI_CBCR));

	header = hakios_image_file("fw", "venus-v1.mdt", &size, NULL);
	count = header != NULL ? mdt_segment_count(header, size, MAX_SEGMENTS, VENUS_REGION) : 0;
	if (count == 0) {
		say("venus: fw/venus-v1.mdt missing or not a header (%llu bytes)\n", size);
		return;
	}
	for (uint32_t i = 0; i < count; i++) {
		mdt_segment(header, i, &segment);
		if (mdt_loaded(&segment)) {
			lowest = segment.paddr < lowest ? segment.paddr : lowest;
			highest = segment.paddr + segment.memory_size > highest ? segment.paddr + segment.memory_size : highest;
		}
	}
	if (highest <= lowest || highest - lowest > VENUS_REGION) {
		say("venus: the segments span %#llx-%#llx: more than the 5 MB place\n", lowest, highest);
		return;
	}
	say("venus: %u segments, %#llx bytes from %#llx\n", count, highest - lowest, lowest);
	/* the ways, until one is taken: Linux's (the exact size), with TrustZone's hashing clock at 100 MHz as Samsung's PIL sets it,
	 * then other places and kinds of memory */
	static const struct { const char *what; uint32_t place, size; bool clock; } ways[] = {
		/* where Samsung's kernel puts it (TWRP, 22.12: "venus: loading from 0x8e100000 to 0x8e600000", the end of the carve-out
		 * before the RAM at 0x8e600000): TrustZone has no protection to give elsewhere (-2, five places) */
		{ "the carve-out", 0x8e100000u, VENUS_REGION, false },
		{ "the carve-out, crypto at 100 MHz", 0x8e100000u, VENUS_REGION, true },
	};

	page_tables();
	for (unsigned w = 0; w < sizeof(ways) / sizeof(ways[0]); w++) {
		say("venus: way %u: %s\n", w, ways[w].what);
		if (ways[w].clock) {
			/* CRYPTO_CMD_RCGR: gpll0 (source 1) / 10; clock-gcc-8976.c ftbl_crypto_clk_src */
			wr(gcc + 0x16008, 1u << 8 | 15u);
			wr(gcc + 0x16004, rd(gcc + 0x16004) | 1u);
			delay_for_interval(100, NSEC_PER_USEC);
		}
		say("venus: crypto RCG %#x %#x, clocks %#x %#x %#x\n", rd(gcc + 0x16004), rd(gcc + 0x16008), rd(gcc + 0x1601c), rd(gcc + 0x16020),
		    rd(gcc + 0x16024));
		if (venus_try(header, size, count, lowest, ways[w].place, ways[w].size != 0 ? ways[w].size : (uint32_t)(highest - lowest))) {
			say("venus: THE VIDEO CORE IS STARTED WITH ITS OWN FIRMWARE (%s)\n", ways[w].what);
			uint32_t film = 0;
			thread_t thread;

			if (hfi_open() && PE_parse_boot_argn("venus_test", &film, sizeof(film)) && film != 0 &&
			    kernel_thread_start(decode_test, NULL, &thread) == KERN_SUCCESS) {
				thread_deallocate(thread);
			}
			return;
		}
	}
}
