/*
 * The Wi-Fi chip (AR6320 = QCA6174, SDIO) behind the third SDHCI controller: its supplies and WLAN_EN as
 * msm8976-sec-gts210vewifi-eur-r02.dtsi has them, then the SDIO commands that make it say who it is.
 * Commands polled, 400 kHz, one data line. Included by shim.c under WIFI_PROBE.
 */
#define WHC	0x07a24900UL
#define WCORE	0x07a24000UL
#define WRCG	0x01839004UL

static void w_pin(unsigned n, uint32_t cfg) { w32(0x01000000UL + n * 0x1000, cfg); }
static void w_out(unsigned n, int on) { w32(0x01000004UL + n * 0x1000, on ? 2 : 0); }

static int w_wait(uintptr_t a, uint32_t mask, uint32_t want, unsigned us)
{
	for (unsigned i = 0; i < us; i += 10) { if ((r32(a) & mask) == want) return 1; delay_us(10); }
	return 0;
}
static void w_power_answer(void)
{
	uint32_t asked = 0;
	for (unsigned i = 0; i < 500 && (asked = r32(WCORE + 0xdc) & 15) == 0; i++) delay_us(10);
	for (unsigned i = 0; i < 10 && (r32(WCORE + 0xdc) & asked); i++) { w32(WCORE + 0xe4, asked); delay_us(10); }
	if (asked) w32(WCORE + 0xe8, (asked & 3 ? 5 : 0) | (asked & 12 ? 4 : 0));
}
/* response: 0 none, 2 = R4 (no checks), 0x1a = R1/R5/R6, 0x1b = with busy. -1: no answer */
static int w_cmd(unsigned index, uint32_t arg, unsigned kind, uint32_t *out)
{
	uint32_t st = 0;
	if (!w_wait(WHC + 0x24, 1, 0, 10000)) { say("  wifi: command line busy ", r32(WHC + 0x24)); return -1; }
	w32(WHC + 0x30, ~0u); w32(WHC + 0x08, arg); w32(WHC + 0x0c, (index << 8 | kind) << 16);
	for (unsigned i = 0; i < 20000 && !((st = r32(WHC + 0x30)) & 0x8001); i++) delay_us(10);
	if (out) *out = r32(WHC + 0x10);
	if ((st & 0x8000) || !(st & 1)) {
		say("  wifi: no answer to command ", index); say("    status ", st);
		w32(WHC + 0x2c, r32(WHC + 0x2c) | 6u << 24); w_wait(WHC + 0x2c, 6u << 24, 0, 10000); w32(WHC + 0x30, ~0u);
		return -1;
	}
	return 0;
}
static int w_read(unsigned f, unsigned a)		/* CMD52 */
{
	uint32_t r;
	return w_cmd(52, f << 28 | a << 9, 0x1a, &r) || (r & 0xcb00) ? -1 : (int)(r & 0xff);
}
static void wifi_probe(void)
{
	uint32_t r = 0, rca;

	note("wifi: supplies, WLAN_EN, the third SDHCI controller");
	for (unsigned n = 39; n <= 44; n++) say("  pin as found ", n << 16 | r32(0x01000000UL + n * 0x1000));
	say("  gpio 66 ", r32(0x01042000)); say("  gpio 8 ", r32(0x01008000)); say("  gpio 34 ", r32(0x01022000));
	w_out(34, 0); w_pin(34, 1 << 9 | 3 << 6);
	w_out(66, 1); w_pin(66, 1 << 9); delay_us(5000);
	w_out(8, 1); w_pin(8, 1 << 9); delay_us(5000);
	for (unsigned n = 39; n <= 43; n++) w_pin(n, 4 << 6 | 2 << 2 | 3);	/* function 2, 10 mA, pulled up */
	w_pin(44, 7 << 6 | 2 << 2);						/* the clock: 16 mA, no pull */
	w32(0x0183901c, r32(0x0183901c) | 1); w32(0x01839018, r32(0x01839018) | 1);
	if (!w_wait(0x0183901c, 1u << 31, 0, 10000)) { say("  wifi: the bus clock stays off ", r32(0x0183901c)); return; }
	say("  host version ", r32(WHC + 0xfc)); say("  capabilities ", r32(WHC + 0x40));
	w32(WCORE + 0x78, r32(WCORE + 0x78) | 1 | 1u << 13);
	w32(WHC + 0x2c, 1u << 24); if (!w_wait(WHC + 0x2c, 1u << 24, 0, 100000)) { note("  wifi: no reset"); return; }
	w_power_answer();
	w32(WHC + 0x10c, 0xa9c | 3u << 15);			/* pads at 1.8 V */
	w32(WHC + 0x100, r32(WHC + 0x100) | 1u << 30); w32(WHC + 0x100, r32(WHC + 0x100) | 1u << 29);
	w32(WHC + 0x28, 0x0b << 8); w_power_answer();		/* on, 1.8 V; one line */
	w32(WHC + 0x30, ~0u); w32(WHC + 0x34, 0xffff0033); w32(WHC + 0x38, 0);
	/* 400 kHz: 19.2 MHz / 12 / 4, as sdhci_card.h's set_clock(0, 23, 1, 4) */
	w32(WRCG + 8, 1); w32(WRCG + 12, ~3u); w32(WRCG + 16, ~4u); w32(WRCG + 4, 23 | 2u << 12);
	w32(WRCG, r32(WRCG) | 1); w_wait(WRCG, 1, 0, 10000);
	w32(WHC + 0x2c, 0x0e0001); if (!w_wait(WHC + 0x2c, 2, 2, 100000)) { note("  wifi: no clock"); return; }
	w32(WHC + 0x2c, 0x0e0005);
	w_out(34, 1); delay_us(50000);				/* WLAN_EN */
	(void)w_cmd(0, 0, 0, 0); delay_us(2000);
	if (w_cmd(5, 0, 2, &r)) return;
	say("  wifi: SDIO answer (functions, voltages) ", r);
	for (int i = 0; i < 100; i++) { if (w_cmd(5, 0x00ffff80, 2, &r) || (r >> 31)) break; delay_us(10000); }
	say("  wifi: ready ", r);
	if (w_cmd(3, 0, 0x1a, &rca)) return;
	if (w_cmd(7, rca & 0xffff0000, 0x1b, &r)) return;
	say("  wifi: CCCR revision ", (uint64_t)(int64_t)w_read(0, 0)); say("  wifi: capabilities ", (uint64_t)(int64_t)w_read(0, 8));
	unsigned at = w_read(0, 9) | w_read(0, 10) << 8 | w_read(0, 11) << 16;
	say("  wifi: CIS at ", at);
	for (int i = 0; i < 16; i++) {
		int t = w_read(0, at), n;
		if (t < 0 || t == 0xff) break;
		if (t == 0) { at++; continue; }
		n = w_read(0, at + 1);
		if (t == 0x20) say("  wifi: IT IS maker << 16 | model: ", (uint64_t)(w_read(0, at + 2) | w_read(0, at + 3) << 8) << 16 | w_read(0, at + 4) | w_read(0, at + 5) << 8);
		at += 2 + n;
	}
	note("wifi: probe done");
}
