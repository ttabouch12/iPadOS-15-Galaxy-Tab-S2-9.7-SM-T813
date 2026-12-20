/*
 * Adreno 510 (MSM8976): power and clocks on, then its registers read. Addresses: msm-clocks-hwio-8976.h, msm-gdsc-8916.dtsi,
 * msm8976-gpu.dtsi, msm8976-regulator.dtsi (VDD_GFX = PM8004 S5, SID 5, 0x2000). 200 MHz = GPLL0 (800) / 4; its corner 2
 * allows up to 865 mV (CPR ceiling 865 mV); nothing above that is set here.
 */
#define GCC(o)		(0x01800000UL + (o))
#define GPU_REG(d)	(0x01c00000UL + (d) * 4UL)
static int gpu_poll(uintptr_t a, uint32_t mask, uint32_t want)
{
	for (int i = 0; i < 1000; i++) { if ((r32(a) & mask) == want) return 1; delay_us(10); }
	return 0;
}
static int gpu_branch(const char *name, uint32_t off)
{
	w32(GCC(off), r32(GCC(off)) | 1);
	int ok = gpu_poll(GCC(off), 1u << 31, 0);
	say(name, (uint64_t)(uint32_t)ok << 32 | r32(GCC(off)));
	return ok;
}
static void gpu_probe(void)
{
	static const uint8_t at[7] = { 0x04, 0x05, 0x08, 0x40, 0x41, 0x45, 0x46 };
	uint8_t s[7] = { 0 };
	int ok = 1;

	for (int i = 0; i < 7; i++) if (spmi_read(5, 0x2000 + at[i], &s[i])) ok = 0;
	say("gpu: S5 read ok ", (uint32_t)ok); say("gpu: S5 type, subtype, status ", (uint64_t)s[0] << 16 | s[1] << 8 | s[2]);
	say("gpu: S5 range, vset, mode, enable ", (uint64_t)s[3] << 24 | s[4] << 16 | s[5] << 8 | s[6]);
	say("gpu: gdsc gx ", r32(GCC(0x5901c))); say("gpu: gdsc cx ", r32(GCC(0x5904c))); say("gpu: rcg cfg ", r32(GCC(0x59004)));
	say("gpu: gpll0 ", r32(GCC(0x21000))); say("gpu: smmu votes ", r32(GCC(0x4500c)));
	if (!ok || s[1] != 9 || s[3] != 0) { note("gpu: S5 is not a range 0 FTS2.5: nothing touched"); return; }
	if (!(s[6] & 0x80) || FTS_UV(s[4]) > 865000 || FTS_UV(s[4]) < 800000) {
		if (spmi_write(5, 0x2041, (865000 - 80000) / 5000)) { note("gpu: S5 voltage write failed"); return; }
		delay_us(200);
		if (spmi_write(5, 0x2046, 0x80)) { note("gpu: S5 enable failed"); return; }
		delay_us(1000);
		spmi_read(5, 0x2041, &s[4]); spmi_read(5, 0x2046, &s[6]); spmi_read(5, 0x2008, &s[2]);
		say("gpu: S5 now vset, enable, status ", (uint64_t)s[4] << 16 | s[6] << 8 | s[2]);
		if (!(s[6] & 0x80)) return;
	}
	/* the core's clock source: GPLL0 (source 1) over 4, its root forced on (bit 1) for the power switch */
	w32(GCC(0x45000), r32(GCC(0x45000)) | 1);
	w32(GCC(0x59004), 1u << 8 | 7);
	w32(GCC(0x59000), r32(GCC(0x59000)) | 3);
	say("gpu: rcg updated ", (uint32_t)gpu_poll(GCC(0x59000), 1, 0)); say("gpu: rcg cmd ", r32(GCC(0x59000)));
	w32(GCC(0x4500c), r32(GCC(0x4500c)) | 1u << 2 | 1u << 3 | 1u << 13 | 1u << 19);
	/* CX, then GX (gdsc.c: SW_COLLAPSE off, PWR_ON awaited; CLK_DIS_WAIT 5 for GX) */
	w32(GCC(0x5904c), r32(GCC(0x5904c)) & ~3u);
	int cx = gpu_poll(GCC(0x5904c), 1u << 31, 1u << 31);
	say("gpu: gdsc cx ", (uint64_t)(uint32_t)cx << 32 | r32(GCC(0x5904c)));
	say("gpu: gpll0 status ", r32(GCC(0x2101c))); say("gpu: gx misc ", r32(GCC(0x5b00c)));
	w32(GCC(0x5b00c), r32(GCC(0x5b00c)) & ~1u);		/* GX_DOMAIN_MISC: the IO clamp off (clock-gcc-8976.c's probe) */
	w32(GCC(0x59024), r32(GCC(0x59024)) | 1);
	delay_us(50);
	w32(GCC(0x5901c), (r32(GCC(0x5901c)) & ~(0xf003u)) | 5u << 12);
	int gx = gpu_poll(GCC(0x5901c), 1u << 31, 1u << 31);
	say("gpu: gdsc gx ", (uint64_t)(uint32_t)gx << 32 | r32(GCC(0x5901c)));
	if (!cx || !gx) { note("gpu: no power"); return; }
	ok = gpu_branch("gpu: ahb ", 0x59028);
	ok &= gpu_branch("gpu: gfx3d ", 0x59020);
	ok &= gpu_branch("gpu: timer ", 0x59040);
	ok &= gpu_branch("gpu: aon ", 0x59044);
	ok &= gpu_branch("gpu: bimc_gfx ", 0x59048);
	say("gpu: tcu ", r32(GCC(0x12020))); say("gpu: tbu ", r32(GCC(0x12010))); say("gpu: gtcu ahb ", r32(GCC(0x12044)));
	if (!ok) { note("gpu: a clock is off: registers not read"); return; }
	note("gpu: reading its registers");
	say("gpu: RBBM_STATUS ", r32(GPU_REG(0x4f5)));
	say("gpu: VBIF_VERSION ", r32(GPU_REG(0x3000)));
	uint32_t a = r32(GPU_REG(0x4d2));
	delay_us(1000);
	uint32_t b = r32(GPU_REG(0x4d2));
	say("gpu: always-on counter ", (uint64_t)a << 32 | b);
	note(a != b ? "gpu: ALIVE" : "gpu: the counter stands still");
}