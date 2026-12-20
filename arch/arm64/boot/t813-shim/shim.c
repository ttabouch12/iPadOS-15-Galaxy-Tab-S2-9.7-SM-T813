/*
 * t813 shim: Samsung LK -> this -> HakiOS loader.efi -> XNU, on the Galaxy Tab S2 9.7 (SM-T813, MSM8976).
 *
 * LK boots this as the boot.img kernel (EL1, MMU and caches off, at 0x20080000). The shim:
 *   - switches LK's splash framebuffer to 2048x1536 32 bpp BGRX and starts a spare core (MPIDR 0x3) that kicks the
 *     dual-DSI command-mode panel every frame (the hardware autorefresh only drives one half of this panel);
 *   - puts the XNUP payload (kernel, ramdisk, cmdline) at PAYLOAD_BASE;
 *   - relocates loader.efi (PE32+) and calls its efi_main with the small UEFI the loader needs: GOP on the
 *     framebuffer, a text console drawn on it, the memory map, pages and pool, a timer, the time, reset.
 * Everything runs with the MMU off, so the shim and the loader are built with -mstrict-align.
 */
#include <stdint.h>
#include <stddef.h>
#include "efi.h"
#include "font8x8_basic.h"

#define LINK_BASE	0x20080000UL
#define FB_BASE		0x26000000UL	/* in the low RAM block (out of LK's splash buffer at 0xa8000000): the pipes are pointed
				 * here, so all RAM from 0x40500000 to 0xe0000000 is XNU's (a hole over the carve-outs) */
#define FB_W		2048
#define FB_H		1536
#define FB_STRIDE	8192
#define RGB0		0x01a15000UL	/* MDSS source pipes: left and right half */
#define RGB1		0x01a17000UL
#define CTL0		0x01a02000UL	/* CTL1 = CTL0 + 0x200 */
#define PS_HOLD		0x004ab000UL	/* writing 0 resets the SoC (PSCI SYSTEM_RESET is not honoured here) */
#define PAYLOAD_BASE	0x24000000UL	/* the loader is built with the same -DPAYLOAD_BASE */
#define LOADER_DEST	0x30000000UL	/* loader.efi is relocated here */
#define POOL_BASE	0x31000000UL	/* pages and pool for the loader */
#define POOL_END	0x40000000UL
#define WIN_BASE	0x40500000UL	/* the free memory in the map: System RAM 0x40500000 - 0xdfffffff given as ONE range; the
				 * firmware's carve-outs 0x84700000 - 0x8e600000 in it are a hole the kernel leaves alone
				 * (boot-args memhole_start=0x84000000 memhole_end=0x90000000); the loader takes 0x42000000 - 0xe0000000 */
#define WIN_END		0xe0000000UL
#define KICK_MPIDR	0x3

#define EFI_UNSUPPORTED		(EFI_ERROR_BIT | 3)
#define EFI_NOT_READY		(EFI_ERROR_BIT | 6)
#define EFI_OUT_OF_RESOURCES	(EFI_ERROR_BIT | 9)
#define EFI_NOT_FOUND		(EFI_ERROR_BIT | 14)

extern char _start[], _image_end[];
extern const uint8_t loader_efi[], loader_efi_end[], payload_bin[], payload_bin_end[];
extern void kick_entry(void);
extern volatile uint32_t kick_frames, kick_frames_limit;
#ifndef AUTO_RETURN_S
#define AUTO_RETURN_S	600	/* an XNU run ends with the refresher core rebooting into TWRP */
#endif

/* ------------------------------------------------------------------ basics */
void *memcpy(void *d, const void *s, size_t n)
{
	uint8_t *dd = d;
	const uint8_t *ss = s;
	if ((((uintptr_t)dd | (uintptr_t)ss) & 7) == 0) {
		for (; n >= 8; n -= 8, dd += 8, ss += 8)
			*(uint64_t *)dd = *(const uint64_t *)ss;
	}
	while (n--)
		*dd++ = *ss++;
	return d;
}

void *memset(void *d, int c, size_t n)
{
	uint8_t *dd = d;
	if (((uintptr_t)dd & 7) == 0 && c == 0) {
		for (; n >= 8; n -= 8, dd += 8)
			*(uint64_t *)dd = 0;
	}
	while (n--)
		*dd++ = (uint8_t)c;
	return d;
}

void *memmove(void *d, const void *s, size_t n)
{
	uint8_t *dd = d;
	const uint8_t *ss = s;
	if (dd <= ss || dd >= ss + n)
		return memcpy(d, s, n);
	while (n--)
		dd[n] = ss[n];
	return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
	const uint8_t *x = a, *y = b;
	for (; n; n--, x++, y++)
		if (*x != *y)
			return *x - *y;
	return 0;
}

static inline void w32(uintptr_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static inline uint32_t r32(uintptr_t a) { return *(volatile uint32_t *)a; }
static inline uint64_t ticks(void) { uint64_t t; __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(t)); return t; }
static void delay_us(uint64_t us) { uint64_t end = ticks() + us * 192 / 10; while (ticks() < end) { } }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }
static void wr64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }

static uint64_t smc(uint64_t fn, uint64_t a1, uint64_t a2, uint64_t a3)
{
	register uint64_t x0 __asm__("x0") = fn, x1 __asm__("x1") = a1, x2 __asm__("x2") = a2, x3 __asm__("x3") = a3;
	__asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) : :
	    "memory", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17");
	return x0;
}

/* ------------------------------------------------------------------ RAM console: read back in TWRP after a warm reset */
/* ramoops@40400000 (1 MB): one 256 KB dmesg record, then the console zone, ftrace, pmsg. A persistent_ram_buffer
 * header ("DBGC", start, size) and the text; after a warm reset TWRP's kernel shows it as
 * /sys/fs/pstore/console-ramoops-0. */
#define RAMLOG_BASE	0x40440000UL
#define RAMLOG_CAP	(0x40000 - 12)
static void ramlog_init(void)
{
	w32(RAMLOG_BASE, 0x43474244);
	w32(RAMLOG_BASE + 4, 0);
	w32(RAMLOG_BASE + 8, 0);
}
static void ramlog_putc(uint32_t ch)
{
	uint32_t at = r32(RAMLOG_BASE + 4), size = r32(RAMLOG_BASE + 8);
	if (at >= RAMLOG_CAP)
		at = 0;
	*(volatile uint8_t *)(RAMLOG_BASE + 12 + at) = (uint8_t)(ch < 128 ? ch : '?');
	w32(RAMLOG_BASE + 4, at + 1 == RAMLOG_CAP ? 0 : at + 1);
	if (size < RAMLOG_CAP)
		w32(RAMLOG_BASE + 8, size + 1);
}

/* ------------------------------------------------------------------ framebuffer console (landscape, 16x16 cells) */
#define CELL	16
#define COLS	(FB_W / CELL)
#define ROWS	(FB_H / CELL)
static int con_col, con_row;
static uint32_t con_fg = 0x00ffffff;
#define SHIM_COLOR	0x00ffd040	/* the shim's own lines; the loader's are white */

static void fb_fill(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t c)
{
	for (uint32_t j = y; j < y + h; j++) {
		volatile uint32_t *p = (volatile uint32_t *)(FB_BASE + (uint64_t)j * FB_STRIDE) + x;
		for (uint32_t i = 0; i < w; i++)
			p[i] = c;
	}
}

static void con_putc(uint32_t ch)
{
	if (ch != '\r' && ch != '\t')
		ramlog_putc(ch);
	if (ch == '\r') {
		con_col = 0;
		return;
	}
	if (ch == '\n' || con_col >= COLS) {
		con_col = 0;
		if (++con_row >= ROWS)
			con_row = 0;	/* wrap to the top, clearing as it goes */
		fb_fill(0, con_row * CELL, FB_W, CELL, 0);
		if (ch == '\n')
			return;
	}
	if (ch == '\t') {
		do
			con_putc(' ');
		while (con_col % 4);
		return;
	}
	const uint8_t *g = (const uint8_t *)font8x8_basic[ch < 128 ? ch : '?'];
	uint32_t x0 = con_col * CELL, y0 = con_row * CELL;
	for (int y = 0; y < 8; y++) {
		volatile uint32_t *p = (volatile uint32_t *)(FB_BASE + (uint64_t)(y0 + 2 * y) * FB_STRIDE) + x0;
		for (int x = 0; x < 8; x++) {
			uint32_t c = (g[y] >> x) & 1 ? con_fg : 0;	/* font8x8: bit 0 is the leftmost pixel */
			p[2 * x] = c;
			p[2 * x + 1] = c;
			p[FB_W + 2 * x] = c;
			p[FB_W + 2 * x + 1] = c;
		}
	}
	con_col++;
}

static void con_puts(const char *s) { while (*s) con_putc((uint8_t)*s++); }

static void con_hex(uint64_t v)
{
	con_puts("0x");
	int started = 0;
	for (int i = 60; i >= 0; i -= 4) {
		int d = (v >> i) & 0xf;
		if (d || started || i == 0) {
			con_putc("0123456789abcdef"[d]);
			started = 1;
		}
	}
}

static void say(const char *s, uint64_t v)
{
	uint32_t fg = con_fg;
	con_fg = SHIM_COLOR;
	con_puts(s);
	con_hex(v);
	con_putc('\n');
	con_fg = fg;
}

/*
 * MSM8976 A53 cluster (c0) on its own PLL (clock-cpu-8976.c a53ss_sr_pll + clock-pll.c sr_pll_clk_enable): the boot
 * loader leaves the PLL off and the cores on the RCG's other source. Rate = 19.2 MHz x L (early output, mux source 5).
 * Above 902.4 MHz the PLL keeps vco mode 0 and CONFIG_CTL 0x00341600. Boot-arg-free: A53_L 0 leaves the clock alone.
 */
#ifndef A53_L
#define A53_L		52	/* 998.4 MHz; the supply (PM8950 S5) is 1.05 V at boot */
#endif
#define A53_PLL		0x0b116000UL
#define A53_RCG		0x0b111050UL
static uint32_t s6_raw, s5_now;	/* a53_supply(): VDD_MX as found, S5 as set, for the log */
static uint32_t a53_mhz10;	/* the rate set, in tenths of MHz, for the log */
/* pll: its base; rcg: the mux it feeds (source 5 = the PLL's early output); clear, set: USER_CTL; cfg: CONFIG_CTL */
static int cpu_pll(uintptr_t pll, uintptr_t rcg, uint32_t L, uint32_t clear, uint32_t set, uint32_t cfg)
{
	int n;

	if (L == 0)
		return 0;
	w32(pll + 0x0, 0);					/* MODE: off, in reset */
	w32(pll + 0x10, (r32(pll + 0x10) & ~clear) | set);
	w32(pll + 0x14, cfg);
	w32(pll + 0x4, L);
	w32(pll + 0x8, 0);					/* M */
	w32(pll + 0xc, 1);					/* N */
	__asm__ volatile("dsb sy");
	w32(pll + 0x0, 1u << 1);				/* BYPASSNL, 10 us, RESET_N, 50 us at least, then the lock */
	__asm__ volatile("dsb sy");
	delay_us(10);
	w32(pll + 0x0, (1u << 2) | (1u << 1));
	__asm__ volatile("dsb sy");
	delay_us(100);
	for (n = 0; n < 500 && !(r32(pll + 0x1c) & (1u << 16)); n++)
		delay_us(1);
	if (!(r32(pll + 0x1c) & (1u << 16)))
		return -1;					/* not locked: the cores stay where they are */
	w32(pll + 0x0, (1u << 2) | (1u << 1) | (1u << 0));	/* | OUTCTRL */
	__asm__ volatile("dsb sy");
	/* CFG: source 5 (the PLL), its divider in halves less one: over 4, 3, 2, 1.5, 1, so the load on the supply comes in steps */
	static const uint8_t div[] = { 7, 5, 3, 2, 1 };
	for (const uint8_t *d = div; d < div + 5; d++) {
		w32(rcg + 0x4, (5u << 8) | *d);
		__asm__ volatile("dsb sy");
		w32(rcg, r32(rcg) | 1);				/* CMD: update */
		for (n = 0; n < 500 && (r32(rcg) & 1); n++)
			delay_us(1);
		if (r32(rcg) & 1)
			break;
		delay_us(50);
	}
	return r32(rcg) & 1 ? -2 : 1;
}
static int a53_clock(uint32_t L)
{
	int r = cpu_pll(A53_PLL, A53_RCG, L, (3u << 20) | (7u << 12) | (3u << 8), (1u << 8) | (1u << 3) | 1u, 0x00341600);

	if (r == 1)
		a53_mhz10 = L * 192;
	return r;
}
/* the A72s (c1: a72ss_hf_pll) and the interconnect between the clusters (cci_sr_pll), from the same file */
#ifndef A72_L
#define A72_L		0	/* 91 = 1747.2 MHz (speed bin 0's most), 72 = 1382.4; 0: left as found */
#endif
#ifndef CCI_L
#define CCI_L		0	/* 32 = 614.4 MHz, the table's most */
#endif
#define A72_PLL		0x0b016000UL
#define A72_RCG		0x0b011050UL
#define CCI_PLL		0x0b1d0000UL
#define CCI_RCG		0x0b1d1050UL
static int a72_clock(uint32_t L)
{
	return cpu_pll(A72_PLL, A72_RCG, L, (3u << 28) | (1u << 12) | (3u << 8), (1u << 20) | (1u << 8) | (1u << 3) | 1u, 0x04e0405d);
}
static int cci_clock(uint32_t L)
{
	return cpu_pll(CCI_PLL, CCI_RCG, L, (3u << 20) | (7u << 12) | (3u << 8), (1u << 20) | (1u << 8) | (1u << 3) | 1u, 0x00141400);
}

static void note(const char *s)
{
	uint32_t fg = con_fg;
	con_fg = SHIM_COLOR;
	con_puts(s);
	con_putc('\n');
	con_fg = fg;
}

static int auto_return_ok;
static void reboot_to_twrp(void);

static void stop(const char *why)
{
	con_fg = 0x00ff5050;
	con_puts("t813 shim: stopped: ");
	con_puts(why);
	con_putc('\n');
	if (auto_return_ok) {
		delay_us(8000000);
		reboot_to_twrp();
	}
	for (;;)
		__asm__ volatile("wfi");
}

static int auto_return_ok;
static void reboot_to_twrp(void);

void exception_report(uint64_t n, uint64_t esr, uint64_t elr, uint64_t far, uint64_t spsr)
{
	con_fg = 0x00ff5050;
	con_puts("\n*** exception (vector ");
	con_hex(n);
	con_puts(") esr ");
	con_hex(esr);
	con_puts(" elr ");
	con_hex(elr);
	con_puts(" far ");
	con_hex(far);
	con_puts(" spsr ");
	con_hex(spsr);
	con_putc('\n');
	if (auto_return_ok) {
		delay_us(3000000);
		reboot_to_twrp();
	}
	for (;;)
		__asm__ volatile("wfi");
}

/* ------------------------------------------------------------------ back to TWRP by itself */
/* What Linux's msm-poweroff does for "reboot recovery": 0x77665502 in IMEM's restart reason, which LK reads; IMEM
 * survives only a warm reset, so the PMIC's PS_HOLD reset is set to warm first (qpnp_pon_reset_config, over SPMI). */
#define IMEM_RESTART_REASON	0x0860065cUL
#define RECOVERY_MAGIC		0x77665502
#define SPMI_CORE		0x0200f000UL	/* qcom,spmi-pmic-arb v2: "core", "chnls", "obsrvr"; EE 0 */
#define SPMI_CHNLS		0x02400000UL
#define SPMI_OBSRVR		0x02c00000UL
static int auto_return_ok;			/* 0 when LK ignored the magic last time: never loop */

static int spmi_chnl(unsigned sid, unsigned periph)
{
	unsigned ppid = (sid & 0xf) << 8 | (periph & 0xff);
	for (int c = 0; c < 512; c++)			/* PMIC_ARB_REG_CHNL(c): channel -> SID and peripheral */
		if (((r32(SPMI_CORE + 0x800 + 4 * (uint64_t)c) >> 8) & 0xfff) == ppid)
			return c;
	return -1;
}
static int spmi_wait(uintptr_t chan)
{
	for (int i = 0; i < 100000; i++) {
		uint32_t s = r32(chan + 0x08);		/* STATUS: DONE, FAILURE, DENIED, DROPPED */
		if (s & 1)
			return (s & 0xe) ? -(int)s : 0;
		delay_us(1);
	}
	return -100;
}
static int spmi_read(unsigned sid, unsigned addr, uint8_t *v)
{
	int c = spmi_chnl(sid, addr >> 8);
	if (c < 0)
		return -200;
	uintptr_t chan = SPMI_OBSRVR + 0x8000UL * (uint64_t)c;
	w32(chan + 0x00, 1u << 27 | (addr & 0xff) << 4);	/* EXT_READL, one byte */
	int rc = spmi_wait(chan);
	if (rc == 0)
		*v = (uint8_t)r32(chan + 0x18);
	return rc;
}
static int spmi_write(unsigned sid, unsigned addr, uint8_t v)
{
	int c = spmi_chnl(sid, addr >> 8);
	if (c < 0)
		return -200;
	uintptr_t chan = SPMI_CHNLS + 0x8000UL * (uint64_t)c;
	w32(chan + 0x10, v);					/* WDATA0 */
	w32(chan + 0x00, 0u << 27 | (addr & 0xff) << 4);	/* EXT_WRITEL, one byte */
	return spmi_wait(chan);
}
static int pon_warm_reset(void)				/* PM8950 (SID 0) PON at 0x800 */
{
	uint8_t rev2, v;
	int rc = spmi_read(0, 0x801, &rev2);		/* REVISION2 */
	if (rc)
		return rc;
	unsigned en = rev2 == 0x00 ? 0x85a : 0x85b;	/* PON_REV2_VALUE: reset enable in PS_HOLD_RST_CTL, else CTL2 */
	if ((rc = spmi_read(0, en, &v)) || (rc = spmi_write(0, en, v & ~0x80)))
		return rc;
	delay_us(500);					/* 10 sleep clocks, with margin */
	if ((rc = spmi_read(0, 0x85a, &v)) || (rc = spmi_write(0, 0x85a, (v & ~0x0f) | 0x01)))	/* WARM_RESET */
		return rc;
	if ((rc = spmi_read(0, en, &v)) || (rc = spmi_write(0, en, v | 0x80)))
		return rc;
	return 0;
}
static void reboot_to_twrp(void)
{
	note("t813 shim: rebooting into TWRP (restart reason 0x77665502, PMIC warm reset, PS_HOLD)");
	w32(IMEM_RESTART_REASON, RECOVERY_MAGIC);
	say("  PMIC warm reset set: ", (uint64_t)(int64_t)pon_warm_reset());
	delay_us(200000);
	__asm__ volatile("dsb sy");
	w32(PS_HOLD, 0);
	for (;;)
		__asm__ volatile("wfi");
}

/* XNU's own log (loader_log, found through struct loader_live: arch/arm64/kernel/loader_return.c), for a run whose
 * kernel did not come as far as writing the RAM console itself (boot-arg ramlog). The kernel's caches are on and this
 * core's are off: each line is cleaned to memory before it is read. */
#define XNU_VA_BASE	0xfffffff007004000UL
#define XNU_PA_BASE	0x45004000UL		/* "kernel loaded at pa": the loader's choice, the same every run */
static uint64_t cleaned64(uint64_t pa)
{
	__asm__ volatile("dc civac, %0; dsb sy" : : "r"(pa));
	return *(volatile uint64_t *)pa;
}
static uint32_t ramlog_before;			/* characters in the RAM console when XNU was started */
static void kernel_log_dump(void)
{
	uint64_t live = 0;
	if (r32(RAMLOG_BASE + 8) > ramlog_before + 4096)
		return;				/* the loader says less than that: the kernel wrote there itself */
	for (uint64_t pa = XNU_PA_BASE; pa < XNU_PA_BASE + 0x1800000 && !live; pa += 8)
		if (*(volatile uint64_t *)pa == 0x214556494c554e58UL)	/* "XNULIVE!" */
			live = pa;
	if (!live) {
		note("t813 shim: no XNULIVE! record in the kernel");
		return;
	}
	uint64_t log = cleaned64(live + 16) - XNU_VA_BASE + XNU_PA_BASE;
	uint32_t len = (uint32_t)cleaned64((cleaned64(live + 24) - XNU_VA_BASE + XNU_PA_BASE) & ~7UL);
	say("t813 shim: heartbeats of the kernel ", cleaned64(live + 8));
	say("t813 shim: the kernel's log at ", log);
	say("  its length (or a neighbour's word) ", len);
	for (uint64_t at = 0, quiet = 0; at < 0x30000 && quiet < 512; at += 8) {
		uint64_t w = cleaned64(log + at);
		quiet = w ? 0 : quiet + 1;
		for (int i = 0; i < 8; i++)
			if (w >> (8 * i) & 0xff)
				ramlog_putc(w >> (8 * i) & 0xff);
	}
	ramlog_putc('\n');
}

/* The microSD card powered afresh: PM8950's LDO 11 (the card) and 12 (its signals), SID 1, both at 2.95 V as TWRP's
 * kernel has LDO 11 (VSET 0x60 of range 0; nothing else hangs on either). Off first: a card TWRP switched to 1.8 V
 * signals answers no more to 3 V ones until it has lost its power. */
#define SD_POWER_WRITE	0	/* 1: the LDOs written over SPMI. not needed; the one build that did (12:36, 20 Dec) boot-looped, cause not proven */
static void sd_power(void)
{
	static const unsigned ldo[2] = { 0x4a00, 0x4b00 };
	uint8_t v[2][4] = { { 0 } };
	int rc = 0;
#if SD_POWER_WRITE
	for (int i = 0; i < 2; i++)
		rc |= spmi_write(1, ldo[i] + 0x46, 0);
	delay_us(100000);
	for (int i = 0; i < 2; i++) {
		rc |= spmi_write(1, ldo[i] + 0x40, 0);
		rc |= spmi_write(1, ldo[i] + 0x41, 0x60);
		rc |= spmi_write(1, ldo[i] + 0x46, 0x80);
	}
	delay_us(20000);
#endif
	for (int i = 0; i < 2; i++) {
		rc |= spmi_read(1, ldo[i] + 0x08, &v[i][0]);
		spmi_read(1, ldo[i] + 0x40, &v[i][1]);
		spmi_read(1, ldo[i] + 0x41, &v[i][2]);
		spmi_read(1, ldo[i] + 0x46, &v[i][3]);
	}
	say("  SD card supplies: writes ", (uint64_t)(int64_t)rc);
	say("    LDO 11 status, range, voltage, enable ", v[0][0] << 24 | v[0][1] << 16 | v[0][2] << 8 | v[0][3]);
	say("    LDO 12 status, range, voltage, enable ", v[1][0] << 24 | v[1][1] << 16 | v[1][2] << 8 | v[1][3]);
}

/* the panel's picture into the RAM console, for whoever was not there to see it: every 8th pixel of every 8th row, four
 * bits a colour, two characters a pixel ('0' + 6 bits); D:\ios-port\shim\shot.py makes a PNG of it */
static void screen_shot(void)
{
#ifdef SHOT
	note("SHOT<");
	for (uint32_t y = 4; y < FB_H; y += 8) {
		for (uint32_t x = 4; x < FB_W; x += 8) {
			uint32_t p = r32(FB_BASE + (uint64_t)y * FB_STRIDE + x * 4);
			uint32_t v = (p >> 20 & 15) << 8 | (p >> 12 & 15) << 4 | (p >> 4 & 15);
			ramlog_putc('0' + (v >> 6)); ramlog_putc('0' + (v & 63));
		}
		ramlog_putc('\n');
	}
	note(">SHOT");
#endif
}

/* on the refresher core, when its frame limit (kick_frames[1]) is reached: the run is over, back to TWRP */
void kick_return(void)
{
	note("t813 shim: run time is up");
	{	/* the two cluster supplies as one value each (sid << 16 | range << 8 | vset), so no other line can split them */
		uint8_t r = 0, v = 0;
		for (unsigned sid = 0; sid <= 1; sid++) if (spmi_read(sid, 0x2041, &v) == 0 && spmi_read(sid, 0x2040, &r) == 0) say("t813 shim: S5 ", (sid << 16) | (r << 8) | v);
		say("t813 shim: S6 type, range, vset at start ", s6_raw); say("t813 shim: S5 vset set ", s5_now); say("t813 shim: A53 MHz x10 at end ", a53_mhz10);
		if (spmi_read(5, 0x1741, &v) == 0 && spmi_read(5, 0x1740, &r) == 0) say("t813 shim: S2 ", (5u << 16) | (r << 8) | v);
	}
	{	/* CPU clocks and cluster supplies, read only (the boot's own lines are gone from the ring by now) */
		uint8_t v = 0;
		/* (MSM8976 msm8976.dtsi qcom,cpu-clock-8976: A53 = c0: PLL 0xb116000, RCG 0xb111050 (CMD, CFG +4: src 10:8, div 4:0);
		 * A72 = c1: PLL 0xb016000, RCG 0xb011050). One value each: mode << 16 | L, and cmd << 16 | cfg. */
		say("t813 shim: A53 pll ", (r32(0x0b116000) << 16) | (r32(0x0b116004) & 0xffff));
		say("t813 shim: A53 rcg ", (r32(0x0b111050) << 16) | (r32(0x0b111054) & 0xffff));
		say("t813 shim: A72 pll ", (r32(0x0b016000) << 16) | (r32(0x0b016004) & 0xffff));
		say("t813 shim: A72 rcg ", (r32(0x0b011050) << 16) | (r32(0x0b011054) & 0xffff));
		for (unsigned sid = 0; sid <= 1; sid++) { if (spmi_read(sid, 0x2040, &v) == 0) say("t813 shim: pm8950 s5 range ", v); if (spmi_read(sid, 0x2041, &v) == 0) { say("t813 shim: pm8950 s5 vset ", v); say("t813 shim: pm8950 sid ", sid); } if (spmi_read(sid, 0x2005, &v) == 0) say("t813 shim: pm8950 s5 subtype ", v); }
		for (unsigned sid = 4; sid <= 5; sid++) {
			if (spmi_read(sid, 0x1740, &v) == 0) say("t813 shim: pm8004 s2 range (sid in next) ", v); if (spmi_read(sid, 0x1705, &v) == 0) say("t813 shim: pm8004 s2 subtype ", v);
			if (spmi_read(sid, 0x1741, &v) == 0) { say("t813 shim: pm8004 s2 vset ", v); say("t813 shim: pm8004 sid ", sid); }
		}
	}
	kernel_log_dump();
	screen_shot();
	reboot_to_twrp();
}

/* ------------------------------------------------------------------ display */
static void display_init(void)
{
	uint32_t unpack = r32(RGB0 + 0x34);
	w32(RGB0 + 0x30, 0x000236ff);			/* SSPP FORMAT: 32 bpp, memory B,G,R,X */
	w32(RGB1 + 0x30, 0x000236ff);
	w32(RGB0 + 0x34, (unpack & 0x00ffffff) | 0x03000000);	/* UNPACK: 4 components */
	w32(RGB1 + 0x34, (unpack & 0x00ffffff) | 0x03000000);
	w32(RGB0 + 0x14, (uint32_t)FB_BASE);		/* SRC0_ADDR: scan out our buffer, not LK's splash */
	w32(RGB1 + 0x14, (uint32_t)FB_BASE);
	w32(RGB0 + 0x24, FB_STRIDE);			/* YSTRIDE0 */
	w32(RGB1 + 0x24, FB_STRIDE);
	fb_fill(0, 0, FB_W, FB_H, 0);
	__asm__ volatile("dsb sy");
	w32(CTL0 + 0x18, 0x20048);			/* FLUSH CTL0: RGB0 | LM0 | CTL */
	w32(CTL0 + 0x218, 0x20090);			/* FLUSH CTL1: RGB1 | LM1 | CTL */
	__asm__ volatile("dsb sy");
}

/* ------------------------------------------------------------------ the UEFI the loader sees */
static uint64_t pool_next = POOL_BASE;
struct claim { uint64_t base, end; };
static struct claim claims[8];			/* AllocateAddress requests inside the window */
static int nclaims;

static efi_status EFIAPI bs_unsupported(void) { return EFI_UNSUPPORTED; }
static efi_status EFIAPI bs_ok(void) { return 0; }

static uint64_t pool_take(uint64_t bytes, uint64_t align, uint64_t max)
{
	uint64_t at = (pool_next + align - 1) & ~(align - 1);
	if (at + bytes > POOL_END || at + bytes - 1 > max)
		return 0;
	pool_next = at + bytes;
	return at;
}

static efi_status EFIAPI bs_allocate_pages(int type, int mem_type, uint64_t pages, uint64_t *addr)
{
	uint64_t bytes = pages << 12;
	if (type == AllocateAddress) {
		uint64_t at = *addr;
		if (at < WIN_BASE || at + bytes > WIN_END || nclaims == 8)
			return EFI_NOT_FOUND;
		for (int i = 0; i < nclaims; i++)
			if (at < claims[i].end && at + bytes > claims[i].base)
				return EFI_NOT_FOUND;
		claims[nclaims].base = at;
		claims[nclaims].end = at + bytes;
		nclaims++;
		return 0;
	}
	uint64_t at = pool_take(bytes, 0x1000, type == AllocateMaxAddress ? *addr : ~0UL);
	if (at == 0)
		return EFI_OUT_OF_RESOURCES;
	*addr = at;
	return 0;
}

static efi_status EFIAPI bs_allocate_pool(int type, uint64_t size, void **buf)
{
	uint64_t at = pool_take(size, 16, ~0UL);
	if (at == 0)
		return EFI_OUT_OF_RESOURCES;
	*buf = (void *)at;
	return 0;
}

static efi_status EFIAPI bs_free(void) { return 0; }

static efi_memory_descriptor *map_add(efi_memory_descriptor *d, uint32_t type, uint64_t base, uint64_t end)
{
	if (end <= base)
		return d;
	d->type = type;
	d->pad = 0;
	d->phys_start = base;
	d->virt_start = base;
	d->pages = (end - base) >> 12;
	d->attribute = 0xf;			/* UC | WC | WT | WB */
	return d + 1;
}

static efi_status EFIAPI bs_get_memory_map(uint64_t *size, void *map, uint64_t *key, uint64_t *desc_size,
    uint32_t *desc_ver)
{
	efi_memory_descriptor tmp[24], *d = tmp;
	/* the RAM Linux reports here (0x20000000 - 0xdfffffff, carve-outs left out), by what it holds now */
	d = map_add(d, 1, 0x20200000UL, LOADER_DEST);	/* this shim, its refresher core, LK's leftovers */
	d = map_add(d, 2, LOADER_DEST, POOL_END);	/* the loader and its pages and pool */
	struct claim c[8];
	int n = nclaims;
	for (int i = 0; i < n; i++)
		c[i] = claims[i];
	for (int i = 1; i < n; i++)			/* by address */
		for (int j = i; j > 0 && c[j].base < c[j - 1].base; j--) {
			struct claim t = c[j];
			c[j] = c[j - 1];
			c[j - 1] = t;
		}
	uint64_t at = WIN_BASE;
	for (int i = 0; i < n; i++) {
		d = map_add(d, EfiConventionalMemory, at, c[i].base);
		d = map_add(d, EfiLoaderData, c[i].base, c[i].end);
		at = c[i].end;
	}
	d = map_add(d, EfiConventionalMemory, at, WIN_END);
	uint64_t need = (uint64_t)(d - tmp) * sizeof(efi_memory_descriptor);
	if (desc_size)
		*desc_size = sizeof(efi_memory_descriptor);
	if (desc_ver)
		*desc_ver = 1;
	if (key)
		*key = 1;
	if (*size < need || map == NULL) {
		*size = need;
		return EFI_BUFFER_TOO_SMALL;
	}
	memcpy(map, tmp, need);
	*size = need;
	return 0;
}

static efi_gop_mode_info gop_info = {
	.version = 0, .width = FB_W, .height = FB_H,
	.pixel_format = 1,				/* PixelBlueGreenRedReserved8BitPerColor */
	.pixels_per_scanline = FB_STRIDE / 4,
};
static efi_gop_mode gop_mode = {
	.max_mode = 1, .mode = 0, .info = &gop_info, .info_size = sizeof(efi_gop_mode_info),
	.fb_base = FB_BASE, .fb_size = (uint64_t)FB_STRIDE * FB_H,
};
static efi_status EFIAPI gop_query(struct efi_gop *self, uint32_t mode, uint64_t *size, efi_gop_mode_info **info)
{
	if (mode != 0)
		return EFI_UNSUPPORTED;
	*size = sizeof(gop_info);
	*info = &gop_info;
	return 0;
}
static efi_status EFIAPI gop_set(struct efi_gop *self, uint32_t mode) { return mode == 0 ? 0 : EFI_UNSUPPORTED; }
static efi_gop gop = { .query_mode = gop_query, .set_mode = gop_set, .blt = (void *)bs_unsupported, .mode = &gop_mode };
static const efi_guid gop_guid = EFI_GOP_GUID;
static uint8_t gop_handle_obj, image_handle_obj;

static int is_gop(const efi_guid *g) { return g != NULL && memcmp(g, &gop_guid, sizeof(efi_guid)) == 0; }

static efi_status EFIAPI bs_handle_protocol(efi_handle h, const efi_guid *guid, void **iface)
{
	if (is_gop(guid) && h == &gop_handle_obj) {
		*iface = &gop;
		return 0;
	}
	return EFI_UNSUPPORTED;
}

static efi_status EFIAPI bs_locate_protocol(const efi_guid *guid, void *registration, void **iface)
{
	if (is_gop(guid)) {
		*iface = &gop;
		return 0;
	}
	return EFI_NOT_FOUND;
}

static efi_status EFIAPI bs_locate_handle_buffer(int type, const efi_guid *guid, void *key, uint64_t *count,
    efi_handle **buf)
{
	if (!is_gop(guid))
		return EFI_NOT_FOUND;
	efi_handle *h;
	if (bs_allocate_pool(EfiLoaderData, sizeof(efi_handle), (void **)&h) != 0)
		return EFI_OUT_OF_RESOURCES;
	h[0] = &gop_handle_obj;
	*count = 1;
	*buf = h;
	return 0;
}

static efi_status EFIAPI bs_stall(uint64_t us) { delay_us(us); return 0; }
static efi_status EFIAPI bs_watchdog(uint64_t t, uint64_t c, uint64_t s, char16 *d) { return 0; }
static efi_status EFIAPI bs_create_event(uint32_t type, uint64_t tpl, void *f, void *ctx, void **event)
{
	static uint8_t events[16];
	static int next;
	*event = &events[next++ & 15];
	return 0;
}
static efi_status EFIAPI bs_create_event_ex(uint32_t type, uint64_t tpl, void (EFIAPI *f)(void *, void *),
    const void *ctx, const efi_guid *group, void **event)
{
	return bs_create_event(type, tpl, (void *)f, (void *)ctx, event);
}
static efi_status EFIAPI bs_check_event(void *event) { return EFI_NOT_READY; }
static efi_status EFIAPI bs_exit_boot_services(efi_handle image, uint64_t key) { return 0; }

static efi_status EFIAPI rt_get_time(struct efi_time *t, void *cap)
{
	memset(t, 0, sizeof(*t));
	t->year = 2026;
	t->month = 12;
	t->day = 20;
	t->hour = 12;
	t->timezone = 0x7ff;
	return 0;
}

static void EFIAPI rt_reset_system(int type, efi_status status, uint64_t size, void *data)
{
	note("t813 shim: reset requested: PS_HOLD");
	delay_us(500000);
	w32(PS_HOLD, 0);
	for (;;)
		__asm__ volatile("wfi");
}

static efi_status EFIAPI con_output(struct efi_text_output *self, const char16 *s)
{
	while (*s)
		con_putc(*s++);
	return 0;
}
static efi_status EFIAPI con_test(struct efi_text_output *self, const char16 *s) { return 0; }
static efi_status EFIAPI con_query(struct efi_text_output *self, uint64_t mode, uint64_t *cols, uint64_t *rows)
{
	*cols = COLS;
	*rows = ROWS;
	return 0;
}
static efi_status EFIAPI con_set_mode(struct efi_text_output *self, uint64_t mode) { return 0; }
static efi_status EFIAPI con_attr(struct efi_text_output *self, uint64_t attr) { return 0; }
static efi_status EFIAPI con_clear(struct efi_text_output *self)
{
	fb_fill(0, 0, FB_W, FB_H, 0);
	con_col = con_row = 0;
	return 0;
}
static efi_status EFIAPI con_cursor(struct efi_text_output *self, uint64_t col, uint64_t row)
{
	con_col = (int)(col < COLS ? col : 0);
	con_row = (int)(row < ROWS ? row : 0);
	return 0;
}
static efi_status EFIAPI con_enable(struct efi_text_output *self, uint8_t visible) { return 0; }
static int32_t con_mode[6] = { 1, 0, 0x07, 0, 0, 0 };	/* max_mode, mode, attribute, column, row, visible */
static efi_text_output con = {
	.reset = (void *)bs_ok, .output_string = con_output, .test_string = con_test, .query_mode = con_query,
	.set_mode = con_set_mode, .set_attribute = con_attr, .clear_screen = con_clear,
	.set_cursor_position = con_cursor, .enable_cursor = con_enable, .mode = con_mode,
};

static efi_boot_services bs;
static efi_runtime_services rt;
static efi_system_table st;
static const char16 vendor[] = { 't', '8', '1', '3', ' ', 's', 'h', 'i', 'm', 0 };

static void tables_init(void)
{
	void **p;
	/* every service the loader does not use answers "unsupported" rather than jumping to 0 */
	for (p = (void **)&bs.raise_tpl; p < (void **)(&bs + 1); p++)
		*p = (void *)bs_unsupported;
	for (p = (void **)&rt.get_time; p < (void **)(&rt + 1); p++)
		*p = (void *)bs_unsupported;
	bs.hdr.signature = 0x56524553544f4f42ULL;	/* "BOOTSERV" */
	bs.hdr.revision = (2 << 16) | 70;
	bs.hdr.header_size = sizeof(bs);
	bs.allocate_pages = bs_allocate_pages;
	bs.free_pages = (void *)bs_free;
	bs.get_memory_map = bs_get_memory_map;
	bs.allocate_pool = bs_allocate_pool;
	bs.free_pool = (void *)bs_free;
	bs.create_event = (void *)bs_create_event;
	bs.signal_event = (void *)bs_ok;
	bs.close_event = (void *)bs_ok;
	bs.check_event = (void *)bs_check_event;
	bs.handle_protocol = bs_handle_protocol;
	bs.exit_boot_services = bs_exit_boot_services;
	bs.stall = bs_stall;
	bs.set_watchdog_timer = bs_watchdog;
	bs.locate_handle_buffer = bs_locate_handle_buffer;
	bs.locate_protocol = bs_locate_protocol;
	bs.create_event_ex = bs_create_event_ex;
	rt.hdr.signature = 0x56524553544e5552ULL;	/* "RUNTSERV" */
	rt.hdr.revision = (2 << 16) | 70;
	rt.hdr.header_size = sizeof(rt);
	rt.get_time = rt_get_time;
	rt.reset_system = rt_reset_system;
	st.hdr.signature = 0x5453595320494249ULL;	/* "IBI SYST" */
	st.hdr.revision = (2 << 16) | 70;
	st.hdr.header_size = sizeof(st);
	st.vendor = (char16 *)vendor;
	st.revision = 0x00010000;
	st.con_out_handle = &gop_handle_obj;
	st.con_out = &con;
	st.std_err = &con;
	st.rt = &rt;
	st.bs = &bs;
}

/* ------------------------------------------------------------------ PE32+ relocation */
typedef efi_status (EFIAPI *efi_entry_fn)(efi_handle, efi_system_table *);

static efi_entry_fn pe_load(const uint8_t *img, uint64_t size, uint8_t *dest)
{
	if (rd16(img) != 0x5a4d)
		stop("loader.efi: no MZ header");
	uint32_t pe = rd32(img + 0x3c);
	if (rd32(img + pe) != 0x00004550 || rd16(img + pe + 4) != 0xaa64)
		stop("loader.efi: not a PE32+ image for AArch64");
	uint16_t nsec = rd16(img + pe + 6), optsz = rd16(img + pe + 20);
	const uint8_t *opt = img + pe + 24;
	if (rd16(opt) != 0x20b)
		stop("loader.efi: not PE32+");
	uint32_t entry = rd32(opt + 16), image_size = rd32(opt + 56), headers = rd32(opt + 60);
	uint64_t image_base = rd64(opt + 24);
	uint32_t ndirs = rd32(opt + 108);
	memset(dest, 0, image_size);
	memcpy(dest, img, headers);
	const uint8_t *sec = opt + optsz;
	for (int i = 0; i < nsec; i++, sec += 40) {
		uint32_t vsize = rd32(sec + 8), va = rd32(sec + 12), raw = rd32(sec + 16), rawoff = rd32(sec + 20);
		uint32_t n = raw < vsize || vsize == 0 ? raw : vsize;
		if (va + n > image_size || rawoff + n > size)
			stop("loader.efi: a section lies outside the image");
		memcpy(dest + va, img + rawoff, n);
	}
	uint64_t delta = (uint64_t)dest - image_base;
	if (ndirs > 5 && delta != 0) {
		uint32_t rva = rd32(opt + 112 + 5 * 8), rsize = rd32(opt + 112 + 5 * 8 + 4);
		uint8_t *p = dest + rva, *end = p + rsize;
		while (p + 8 <= end) {
			uint32_t page = rd32(p), bsize = rd32(p + 4);
			if (bsize < 8)
				break;
			for (uint32_t i = 8; i + 2 <= bsize; i += 2) {
				uint16_t e = rd16(p + i);
				if (e >> 12 == 10)		/* IMAGE_REL_BASED_DIR64 */
					wr64(dest + page + (e & 0xfff), rd64(dest + page + (e & 0xfff)) + delta);
				else if (e >> 12 != 0)
					stop("loader.efi: a relocation type other than DIR64");
			}
			p += bsize;
		}
	}
	__asm__ volatile("dsb sy; ic iallu; dsb sy; isb");
	return (efi_entry_fn)(dest + entry);
}


/* ------------------------------------------------------------------ touch probe: Synaptics RMI4 on I2C done by hand */
#define TOUCH_PROBE	0
#define TLMM		0x01000000UL
#define GPIO_CFG(n)	(TLMM + (uint64_t)(n) * 0x1000)	/* [1:0] pull (3 up), [5:2] function (0 GPIO), [8:6] drive, [9] OE */
#define GPIO_IO(n)	(TLMM + (uint64_t)(n) * 0x1000 + 4)	/* [0] in, [1] out */
#define TS_VDD_EN	69		/* synaptics,vdd_en */
#define TS_IRQ		65		/* synaptics,irq_gpio, active low */
#define TS_IO_EN	21		/* synaptics,io_en: the controller's I/O supply */
#define TS_ADDR		0x20
#define I2C_HALF	5		/* us: about 100 kHz */
static int pin_sda = 110, pin_scl = 111;	/* pmx_i2c_7 (BLSP2 QUP2): gpio110, gpio111 */

static void pin_release(int n) { w32(GPIO_CFG(n), 0x3 | (2 << 6)); }	/* input with pull-up: the line goes high */
static void pin_low(int n) { w32(GPIO_IO(n), 0); w32(GPIO_CFG(n), 0x3 | (2 << 6) | (1 << 9)); }
static int pin_get(int n) { return r32(GPIO_IO(n)) & 1; }
static void scl_high(void)
{
	pin_release(pin_scl);
	for (int i = 0; i < 2000 && !pin_get(pin_scl); i++)	/* clock stretching */
		delay_us(1);
	delay_us(I2C_HALF);
}
static void i2c_start(void)
{
	pin_release(pin_sda);
	scl_high();
	pin_low(pin_sda);
	delay_us(I2C_HALF);
	pin_low(pin_scl);
	delay_us(I2C_HALF);
}
static void i2c_stop(void)
{
	pin_low(pin_sda);
	delay_us(I2C_HALF);
	scl_high();
	pin_release(pin_sda);
	delay_us(I2C_HALF);
}
static int i2c_wbyte(uint8_t b)			/* 1: acknowledged */
{
	for (int i = 7; i >= 0; i--) {
		if (b >> i & 1)
			pin_release(pin_sda);
		else
			pin_low(pin_sda);
		delay_us(I2C_HALF);
		scl_high();
		pin_low(pin_scl);
	}
	pin_release(pin_sda);
	delay_us(I2C_HALF);
	scl_high();
	int nack = pin_get(pin_sda);
	pin_low(pin_scl);
	delay_us(I2C_HALF);
	return !nack;
}
static uint8_t i2c_rbyte(int ack)
{
	uint8_t b = 0;
	pin_release(pin_sda);
	for (int i = 0; i < 8; i++) {
		delay_us(I2C_HALF);
		scl_high();
		b = (uint8_t)(b << 1 | pin_get(pin_sda));
		pin_low(pin_scl);
	}
	if (ack)
		pin_low(pin_sda);
	delay_us(I2C_HALF);
	scl_high();
	pin_low(pin_scl);
	pin_release(pin_sda);
	delay_us(I2C_HALF);
	return b;
}
static int i2c_read(uint8_t addr, uint8_t reg, uint8_t *buf, int n)
{
	i2c_start();
	if (!i2c_wbyte((uint8_t)(addr << 1)) || !i2c_wbyte(reg)) {
		i2c_stop();
		return -1;
	}
	i2c_start();
	if (!i2c_wbyte((uint8_t)(addr << 1 | 1))) {
		i2c_stop();
		return -1;
	}
	for (int i = 0; i < n; i++)
		buf[i] = i2c_rbyte(i < n - 1);
	i2c_stop();
	return 0;
}
static int i2c_write(uint8_t addr, uint8_t reg, uint8_t v)
{
	i2c_start();
	int ok = i2c_wbyte((uint8_t)(addr << 1)) && i2c_wbyte(reg) && i2c_wbyte(v);
	i2c_stop();
	return ok ? 0 : -1;
}
static int i2c_probe(uint8_t addr)
{
	i2c_start();
	int ok = i2c_wbyte((uint8_t)(addr << 1));
	i2c_stop();
	return ok;
}
static void con_byte(uint8_t b)
{
	con_putc("0123456789abcdef"[b >> 4]);
	con_putc("0123456789abcdef"[b & 15]);
}

static void pin_show(const char *what, int n)
{
	con_puts("    ");
	con_puts(what);
	con_puts(" gpio");
	con_byte((uint8_t)n);
	con_puts("(hex) cfg ");
	con_hex(r32(GPIO_CFG(n)));
	con_puts(" io ");
	con_hex(r32(GPIO_IO(n)));
	con_putc('\n');
}

static void touch_probe(void)
{
	con_fg = SHIM_COLOR;
	con_puts("touch probe v3 (vdd_en 69 + io_en 21): raw TLMM state (cfg: [1:0] pull 3=up, [5:2] function 0=GPIO, [9] output on; io: [0] in, [1] out)\n");
	pin_show("as LK left it: sda", 110);
	pin_show("scl", 111);
	pin_show("vdd_en", TS_VDD_EN);
	pin_show("irq", TS_IRQ);
	/* power on as Samsung's synaptics_power_ctrl() does: vdd_en, 500 us, io_en (the controller's I/O rail: without it
	 * its pins clamp SDA, SCL and the interrupt line low), then SYNAPTICS_POWER_MARGIN_TIME (150 ms) before the bus */
	pin_show("io_en", TS_IO_EN);
	w32(GPIO_IO(TS_VDD_EN), 2);
	w32(GPIO_CFG(TS_VDD_EN), (2 << 6) | (1 << 9));		/* output, 1 */
	delay_us(500);
	w32(GPIO_IO(TS_IO_EN), 2);
	w32(GPIO_CFG(TS_IO_EN), (2 << 6) | (1 << 9));		/* output, 1 */
	w32(GPIO_CFG(TS_IRQ), 0x3 | (2 << 6));			/* input, pull-up */
	pin_release(110);
	pin_release(111);
	delay_us(200000);
	pin_show("vdd_en driven 1", TS_VDD_EN);
	pin_show("io_en driven 1", TS_IO_EN);
	pin_show("200 ms after power on: sda", 110);
	pin_show("scl", 111);
	pin_show("irq", TS_IRQ);
	pin_low(110);
	delay_us(100);
	pin_show("sda driven 0", 110);
	pin_release(110);
	delay_us(100);
	pin_show("sda released", 110);
	int found = 0;
	for (int order = 0; order < 2 && !found; order++) {
		pin_sda = order ? 111 : 110;
		pin_scl = order ? 110 : 111;
		pin_release(pin_sda);
		pin_release(pin_scl);
		delay_us(100);
		for (int i = 0; i < 9; i++) {			/* clock out a controller stuck in a byte */
			pin_low(pin_scl);
			delay_us(I2C_HALF);
			scl_high();
		}
		i2c_stop();
		con_puts("  sda gpio");
		con_byte((uint8_t)pin_sda);
		con_puts("(hex) scl gpio");
		con_byte((uint8_t)pin_scl);
		con_puts(" lines ");
		con_putc('0' + pin_get(pin_sda));
		con_putc('0' + pin_get(pin_scl));
		if (!pin_get(pin_sda) || !pin_get(pin_scl)) {
			con_puts(": a line is held low, no scan\n");
			continue;
		}
		con_puts(": answers at");
		for (int a = 0x08; a < 0x78; a++)
			if (i2c_probe((uint8_t)a)) {
				con_puts(" ");
				con_byte((uint8_t)a);
				if (a == TS_ADDR)
					found = 1;
			}
		con_putc('\n');
	}
	if (!found) {
		con_puts("  no controller at 0x20\n");
		con_fg = 0x00ffffff;
		return;
	}
	int f01_page = 0, f12_page = -1, f11_page = -1;
	uint8_t f01_data = 0, f01_query = 0, f12_data = 0, f11_data = 0;
	for (int page = 0; page < 4; page++) {
		i2c_write(TS_ADDR, 0xff, (uint8_t)page);
		for (int at = 0xe9; at >= 0x0a; at -= 6) {
			uint8_t e[6];
			if (i2c_read(TS_ADDR, (uint8_t)at, e, 6) != 0 || e[5] == 0 || e[5] == 0xff)
				break;
			con_puts("  F");
			con_byte(e[5]);
			con_puts(" page ");
			con_byte((uint8_t)page);
			con_puts(" query ");
			con_byte(e[0]);
			con_puts(" command ");
			con_byte(e[1]);
			con_puts(" control ");
			con_byte(e[2]);
			con_puts(" data ");
			con_byte(e[3]);
			con_puts(" interrupts ");
			con_byte(e[4] & 7);
			con_putc('\n');
			if (e[5] == 0x01) {
				f01_page = page;
				f01_data = e[3];
				f01_query = e[0];
			} else if (e[5] == 0x12) {
				f12_page = page;
				f12_data = e[3];
			} else if (e[5] == 0x11) {
				f11_page = page;
				f11_data = e[3];
			}
		}
	}
	uint8_t q[21];
	i2c_write(TS_ADDR, 0xff, (uint8_t)f01_page);
	if (i2c_read(TS_ADDR, f01_query, q, 21) == 0) {
		con_puts("  F01 product id: ");
		for (int i = 11; i < 21 && q[i] >= 0x20 && q[i] < 0x7f; i++)
			con_putc(q[i]);
		con_putc('\n');
	}
	int page2d = f12_page >= 0 ? f12_page : f11_page;
	uint8_t data2d = f12_page >= 0 ? f12_data : f11_data;
	if (page2d < 0) {
		con_puts("  no 2D sensor function (F11/F12)\n");
		con_fg = 0x00ffffff;
		return;
	}
	con_fg = 0x0040ff40;
	con_puts("  TOUCH THE SCREEN NOW (25 s): raw data of the 2D sensor function when it changes\n");
	con_fg = SHIM_COLOR;
	uint8_t last[16] = { 0 }, d[16], st;
	uint64_t end = ticks() + 25ULL * 19200000, next = 0;
	int lines = 0;
	while (ticks() < end && lines < 40) {
		if (pin_get(TS_IRQ) != 0 && ticks() < next) {	/* nothing pending: look again every 50 ms anyway */
			delay_us(2000);
			continue;
		}
		next = ticks() + 960000;
		i2c_write(TS_ADDR, 0xff, (uint8_t)f01_page);
		i2c_read(TS_ADDR, (uint8_t)(f01_data + 1), &st, 1);	/* F01 interrupt status: reading clears it */
		i2c_write(TS_ADDR, 0xff, (uint8_t)page2d);
		if (i2c_read(TS_ADDR, data2d, d, 16) != 0)
			continue;
		if (memcmp(d, last, 16) == 0)
			continue;
		memcpy(last, d, 16);
		con_puts("  int ");
		con_byte(st);
		con_puts(" irq ");
		con_putc('0' + pin_get(TS_IRQ));
		con_puts(" :");
		for (int i = 0; i < 16; i++) {
			con_putc(' ');
			con_byte(d[i]);
		}
		if (f12_page >= 0) {
			con_puts("   F12 finger0 x ");
			con_hex(d[1] | d[2] << 8);
			con_puts(" y ");
			con_hex(d[3] | d[4] << 8);
		}
		con_putc('\n');
		lines++;
		delay_us(100000);
	}
	con_puts("touch probe done\n");
	con_fg = 0x00ffffff;
}
/*
 * The A53s' supply, PM8950 S5 (SID 1, 0x2000), raised before their clock: FTS2.5 range 0, 80 mV + 5 mV a step, 25 mV at a
 * time. Never above 1.165 V (msm8976-regulator.dtsi: the regulator's maximum and the CPR's ceiling), and never above
 * the memory rail VDD_MX (S6, 0x2300, the RPM's: only read), which the cores' SRAM needs at their voltage or over it.
 * Gives the PLL's L for what was reached: 1401.6 MHz at 1.165 V, 1190.4 at 1.10 V, 998.4 at the boot loader's 1.05 V.
 */
#define FTS_UV(v)	(80000 + 5000 * (uint32_t)(v))
static uint32_t a53_supply(void)
{
	uint8_t type = 0, range = 1, mx = 0, v = 0, back = 0;
	uint32_t target = (1165000 - 80000) / 5000;

	if (spmi_read(1, 0x2305, &type) || spmi_read(1, 0x2340, &range) || spmi_read(1, 0x2341, &mx))
		return 52;
	s6_raw = (uint32_t)type << 16 | (uint32_t)range << 8 | mx;
	if (type != 9 || range != 0)
		return 52;				/* another kind of regulator: its voltage is not known, nothing raised */
	if (mx < target)
		target = mx;
	if (spmi_read(1, 0x2005, &type) || type != 9 || spmi_read(1, 0x2040, &range) || range != 0 || spmi_read(1, 0x2041, &v))
		return 52;
	while (v < target) {
		v = target - v > 5 ? v + 5 : target;
		if (spmi_write(1, 0x2041, v))
			break;
		delay_us(100);
	}
	if (spmi_read(1, 0x2041, &back))
		return 52;
	s5_now = back;
	delay_us(200);
	return FTS_UV(back) >= 1160000 ? 73 : FTS_UV(back) >= 1100000 ? 62 : 52;
}
/* The A72s' supply, PM8004 S2 (SID 5, 0x1700), the same way; gives the microvolts reached, 0 for none. After a53_supply(). */
static uint32_t a72_supply(uint32_t uv)
{
	uint8_t type = 0, range = 1, v = 0;
	uint32_t target = (uv - 80000) / 5000, mx = s6_raw & 0xff;

	if (mx == 0 || uv > 1165000 || spmi_read(5, 0x1705, &type) || type != 9 || spmi_read(5, 0x1740, &range) || range != 0 ||
	    spmi_read(5, 0x1741, &v) || mx < target)
		return 0;
	if (spmi_read(5, 0x1745, &type) == 0)
		say("t813 shim: S2 mode was ", type);
	(void)spmi_write(5, 0x1745, 0x80);				/* forced PWM: no low-power mode under these cores */
	while (v < target) {
		v = target - v > 5 ? v + 5 : target;
		if (spmi_write(5, 0x1741, v))
			return 0;
		delay_us(100);
	}
	if (spmi_read(5, 0x1741, &v) || v < target)
		return 0;
	delay_us(200);
	return FTS_UV(v);
}
#include "rpm.c"
#include "gpu_probe.c"
#include "gpu_cp.c"
#ifdef WIFI_PROBE
#include "wifi_probe.c"
#endif
#ifdef CCTEST
#include "cct.c"
#endif
/* ------------------------------------------------------------------ main */
void shim_main(uint64_t dtb, uint64_t here)
{
	uint32_t reason = r32(IMEM_RESTART_REASON);
	ramlog_init();
	{
		uint32_t cfg0 = r32(A53_RCG + 0x4);
		int r = a53_clock(A53_L ? a53_supply() : 0);

		say("t813 shim: A53 rcg cfg before ", cfg0);
		say("t813 shim: A53 clock result ", (uint32_t)r);
		say("t813 shim: A53 MHz x10 ", a53_mhz10);
	}
	/* (the A72s' clock is raised only once they run: the firmware powers their cluster up at a voltage of its own) */
	say("t813 shim: CCI rcg cfg before ", r32(CCI_RCG + 4)); say("t813 shim: A72 rcg cfg before ", r32(A72_RCG + 4));
	say("t813 shim: CCI clock result ", (uint32_t)cci_clock(CCI_L));
	display_init();
	/* CPU clocks as the boot loader left them (read only): MSM8976 C0 (A53) and C1 (A72) PLLs, their muxes;
	 * MHz = L x 19.2 when the mux (bits 10:8) selects source 3 (the PLL's main output) */
	say("t813 shim: c0 pll mode ", r32(0x0b014000)); say("t813 shim: c0 pll L ", r32(0x0b014004));
	say("t813 shim: c0 pll status ", r32(0x0b01401c)); say("t813 shim: c0 mux ", r32(0x0b011050));
	say("t813 shim: c1 pll mode ", r32(0x0b016000)); say("t813 shim: c1 pll L ", r32(0x0b016004));
	say("t813 shim: c1 pll status ", r32(0x0b01601c)); say("t813 shim: c1 mux ", r32(0x0b111050));
	uint64_t on = smc(0xc4000003, KICK_MPIDR, (uint64_t)kick_entry, 0);	/* PSCI CPU_ON: the refresher */
	con_row = 0;
	note("t813 shim: Samsung LK -> HakiOS loader -> XNU (Galaxy Tab S2 SM-T813, MSM8976)");
	say("  running at ", here);
	say("  LK device tree at ", dtb);
	say("  image end ", (uint64_t)_image_end);
	say("  IMEM restart reason at start ", reason);
	auto_return_ok = reason != RECOVERY_MAGIC;
	if (!auto_return_ok)
		note("  (LK did not take the recovery magic last time: no automatic return to TWRP in this run)");
	if (here != LINK_BASE)
		stop("LK did not load the shim at its link address 0x20080000");
	if (auto_return_ok) {
		/* whatever goes wrong from here on ends in TWRP: LK finds the magic after any warm reset, and the refresher core
		 * makes one when the time is up, XNU started or not */
		w32(IMEM_RESTART_REASON, RECOVERY_MAGIC);
		kick_frames_limit = AUTO_RETURN_S * 60;
		say("  PMIC warm reset set: ", (uint64_t)(int64_t)pon_warm_reset());
	}
	delay_us(50000);
	say("  refresher core 3: CPU_ON returned ", on);
	say("  refresher frames after 50 ms: ", kick_frames);
#ifdef CCTEST
#ifdef WIFI_PROBE
	wifi_probe(); reboot_to_twrp();
#endif
	kick_frames_limit = 90 * 60;
	rpm_fast();
#ifndef NOCCT
	cct_run();
#endif
	gpu_probe();
	gpu_cp();
	if (auto_return_ok)
		reboot_to_twrp();
	stop("cluster coherency test done");
#endif
#if TOUCH_PROBE
	touch_probe();
	stop("touch probe build: take a photo of this screen, then reboot to TWRP (Vol Up + Home + Power)");
#endif

#ifdef GPU_ON
	rpm_fast();				/* the buses: the GPU reaches memory over the SysMM NoC, left at 185 MHz */
	gpu_probe();				/* its power and clocks; XNU's driver (gpu=1 gpu_fw=0x21830000) does the rest */
	gpu_smmu_secure();
	gpu_firmware();
#endif
	sd_power();
	uint64_t psize = (uint64_t)(payload_bin_end - payload_bin);
	if (rd32(payload_bin) != 0x50554e58)		/* "XNUP" */
		stop("payload: no XNUP magic");
	memcpy((void *)PAYLOAD_BASE, payload_bin, psize);
	say("  payload copied to 0xd0000000, bytes ", psize);

	tables_init();
	efi_entry_fn entry = pe_load(loader_efi, (uint64_t)(loader_efi_end - loader_efi), (uint8_t *)LOADER_DEST);
	say("  loader.efi relocated to 0x30000000, entry ", (uint64_t)entry);
#ifdef AUTO_RETURN_S
	if (auto_return_ok) {
		kick_frames_limit = AUTO_RETURN_S * 60;
		say("  back to TWRP after seconds: ", AUTO_RETURN_S);
	}
#endif
	note("  calling efi_main");
	ramlog_before = r32(RAMLOG_BASE + 8);
	efi_status s = entry(&image_handle_obj, &st);
	say("t813 shim: efi_main returned ", s);
	stop("the loader came back");
}