/*
 * Adreno 510: its command processor started with the a530 microcode, behind its SMMU with memory mapped one to one, and
 * asked to write a word into memory. After gpu_probe(). The sequence is Linux's a5xx_hw_init() with the A510's values
 * (256 KB GMEM, bank bit 14, no power management processor, no zap shader). All memory here is in the shim's window.
 */
#ifndef GPU_BYPASS
#define GPU_BYPASS	0	/* 1: its memory accesses go out as they are, untranslated */
#endif
#ifndef GPU_TRYALL
#define GPU_TRYALL 0
#endif
#define GMMU		0x01f00000UL
#define G_PT		0x50000000UL		/* the SMMU's level 1 table: 1 GB blocks */
#define G_RING		0x50010000UL		/* 16 KB */
#define G_SCRATCH	0x50020000UL
#ifdef GPU_ON
#define G_PM4		0x23800000UL		/* for XNU (gpu_fw=), which is not given this memory */
#define G_PFP		0x23810000UL
#else
#define G_PM4		0x50030000UL
#define G_PFP		0x50040000UL
#endif
__asm__("	.section .rodata\n	.balign 16\ngpu_pm4: .incbin \"a530_pm4.fw\", 4\ngpu_pm4_end:\n	.balign 16\ngpu_pfp: .incbin \"a530_pfp.fw\", 4\ngpu_pfp_end:\n	.text\n");
extern const uint8_t gpu_pm4[], gpu_pm4_end[], gpu_pfp[], gpu_pfp_end[];
static uint32_t g_n;
static void gw(uint32_t reg, uint32_t v) { w32(GPU_REG(reg), v); __asm__ volatile("dsb sy"); }
static void gw64(uint32_t reg, uint64_t v) { gw(reg, (uint32_t)v); gw(reg + 1, (uint32_t)(v >> 32)); }
static uint32_t gpar(uint32_t v) { v ^= v >> 16; v ^= v >> 8; v ^= v >> 4; return (0x9669u >> (v & 15)) & 1; }
static void gemit(uint32_t v) { w32(G_RING + 4 * g_n, v); g_n = (g_n + 1) & 4095; }
static void gpkt7(uint32_t op, uint32_t n) { gemit(7u << 28 | n | gpar(n) << 15 | op << 16 | gpar(op) << 23); }
static int gkick(void)
{
	__asm__ volatile("dsb sy");
	gw(0x807, g_n);
	for (int i = 0; i < 200000; i++) { if (r32(GPU_REG(0x806)) == g_n) return 1; delay_us(1); }
	return 0;
}
static void gstate(const char *when)
{
	note(when);
	say("gpu:   RPTR, WPTR ", (uint64_t)r32(GPU_REG(0x806)) << 32 | r32(GPU_REG(0x807))); say("gpu:   RBBM_STATUS ", r32(GPU_REG(0x4f5)));
	say("gpu:   INT_0_STATUS ", r32(GPU_REG(0x4e1))); say("gpu:   CP_INTERRUPT_STATUS ", r32(GPU_REG(0xb18))); say("gpu:   CP_HW_FAULT ", r32(GPU_REG(0xb1a)));
	say("gpu:   SMMU sGFSR ", r32(GMMU + 0x48)); say("gpu:   CB0 FSR ", r32(GMMU + 0x8058));
	say("gpu:   CB0 FAR ", (uint64_t)r32(GMMU + 0x8064) << 32 | r32(GMMU + 0x8060)); say("gpu:   CB0 FSYNR0 ", r32(GMMU + 0x8068));
}
/* TrustZone sets up what only it may of the GPU's SMMU (Linux: qcom_scm_restore_sec_cfg(18, context), its secure-id in the device tree) */
static void gpu_smmu_secure(void)
{
	static uint32_t legacy[16] __attribute__((aligned(64)));
	static const uint32_t conv[] = { 0x42000000, 0x02000000, 0xc2000000, 0x82000000 };
	for (unsigned i = 0; i < 4; i++) {
		/* is-call-available(0x02000c02), and the call itself */
		say("gpu: scm convention ", conv[i]); say("gpu:   available ", smc(conv[i] | 0x601, 1, 0x02000c02, 0));
		uint64_t r = smc(conv[i] | 0xc02, 2, 18, 0);
		say("gpu:   restore_sec_cfg(18, 0) ", r);
		if ((uint32_t)r == 0) return;
	}
	/* the older way: x0 1, x1 a word of ours, x2 a command buffer: length, buffer offset, response offset, id, arguments */
	legacy[0] = 4 * 4 + 2 * 4 + 3 * 4; legacy[1] = 16; legacy[2] = 24; legacy[3] = 0xc << 10 | 2; legacy[4] = 18; legacy[5] = 0;
	__asm__ volatile("dsb sy");
	static uint32_t word;
	say("gpu: legacy scm ", smc(1, (uint64_t)&word, (uint64_t)legacy, 0)); say("gpu:   response ", (uint64_t)legacy[6] << 32 | legacy[8]);
}
static void gpu_firmware(void)
{
	memcpy((void *)G_PM4, gpu_pm4, (size_t)(gpu_pm4_end - gpu_pm4)); memcpy((void *)G_PFP, gpu_pfp, (size_t)(gpu_pfp_end - gpu_pfp));
	__asm__ volatile("dsb sy");
}
static void gpu_cp(void)
{
	if (r32(GPU_REG(0x3000)) != 0x20060000)
		return;
	gpu_smmu_secure();
	say("gpu: SMMU sCR0 ", r32(GMMU)); say("gpu: SMMU IDR0, IDR1 ", (uint64_t)r32(GMMU + 0x20) << 32 | r32(GMMU + 0x24));
	say("gpu: SMR0, S2CR0 ", (uint64_t)r32(GMMU + 0x800) << 32 | r32(GMMU + 0xc00)); say("gpu: SMR1, S2CR1 ", (uint64_t)r32(GMMU + 0x804) << 32 | r32(GMMU + 0xc04));
	say("gpu: CB0 SCTLR ", r32(GMMU + 0x8000));
	memset((void *)G_PT, 0, 4096); memset((void *)G_RING, 0, 16384); memset((void *)G_SCRATCH, 0, 4096);
	for (uint64_t gb = 0; gb < 4; gb++) *(volatile uint64_t *)(G_PT + 8 * gb) = gb << 30 | 1 << 10 | 2 << 8 | 1 << 6 | 1;
	gpu_firmware();
/* (a write the firmware does not allow comes back as an SError: masked here, it shows as pending in ISR_EL1; taken once, unmasked, by
 * a vector that only returns would clear it: here the first offender is enough, so each is tried in an order that puts ours first) */
#define SW(o, v) do { uint64_t isr; w32(GMMU + (o), (v)); __asm__ volatile("dsb sy; isb; mrs %0, isr_el1" : "=r"(isr)); \
	if ((isr >> 8 & 1) && !gserr) { gserr = (o) | 1u << 31; say("gpu: SERROR PENDING after writing SMMU ", (o)); } } while (0)
	uint32_t gserr = 0;
	{ uint64_t isr; __asm__ volatile("dsb sy; isb; mrs %0, isr_el1" : "=r"(isr)); say("gpu: ISR_EL1 before ", isr); }
	say("gpu: CBAR0 found ", r32(GMMU + 0x1000));
	SW(0x8000, 0); SW(0x8010, 7u << 15 | 1); SW(0x8030, 1u << 31 | 1u << 23); SW(0x8038, 0x44); SW(0x803c, 0);
	SW(0x8020, (uint32_t)G_PT); SW(0x8024, 0); SW(0x8028, 0); SW(0x802c, 0); SW(0x8058, 0xffffffff); SW(0x8610, 0); SW(0x87f0, 1);
	SW(0x8000, GPU_BYPASS ? 0x40 : 7);	/* (EAE: long descriptors for 32 bits of address; CBA2R's 64-bit form is not given to us) */
	say("gpu: TLB synced ", (uint32_t)gpu_poll(GMMU + 0x87f4, 1, 0));
	say("gpu: SMR0, S2CR0 now ", (uint64_t)r32(GMMU + 0x800) << 32 | r32(GMMU + 0xc00)); say("gpu: CBAR0, SCTLR now ", (uint64_t)r32(GMMU + 0x1000) << 32 | r32(GMMU + 0x8000));
	say("gpu: IDR2, CBA2R0 ", (uint64_t)r32(GMMU + 0x28) << 32 | r32(GMMU + 0x1800)); say("gpu: TCR2, MAIR0 ", (uint64_t)r32(GMMU + 0x8010) << 32 | r32(GMMU + 0x8038));
	say("gpu: sGFSYNR0, sACR ", (uint64_t)r32(GMMU + 0x50) << 32 | r32(GMMU + 0x10));
	say("gpu: TTBR0, TCR now ", (uint64_t)r32(GMMU + 0x8020) << 32 | r32(GMMU + 0x8030));

	if (GPU_TRYALL) { SW(0x1000, 1u << 16); SW(0x800, 1u << 31 | 0x400u << 16); SW(0xc00, 0); SW(0x1800, 1); }
	gw(0x3049, 3);						/* VBIF_ROUND_ROBIN_QOS_ARB */
	gw(0x46f, 0xffffffff); gw(0x93, 1);			/* RBBM_PERFCTR_GPU_BUSY_MASKED, RBBM_AHB_CNTL0 */
	gw(0xe96, 2); gw64(0xe89, 0x0001ffffffff0000ull); gw64(0xe87, 0x0001ffffffff0000ull);	/* UCHE: ways, trap, write-through */
	gw64(0xe8b, 0x100000); gw64(0xe8d, 0x100000 + 0x40000 - 1);	/* GMEM: 256 KB at 1 MB */
	gw(0x825, 0x20); gw(0x826, 0x20); gw(0x820, 0x40000030); gw(0x81f, 0x20100d0a);		/* CP: MEQ, MERCIU, ROQ 2, ROQ 1 */
	gw(0xd00, 0x200u << 11 | 0x200u << 22);			/* PC_DBG_ECO_CNTL */
	gw(0xe81, 1u << 29); gw(0x833, 0x02000000); gw(0x94, 0xa6ffffff); gw(0x95, 0x3f);
	gw(0xf02, 1u << 7); gw(0xcc6, 1u << 1);			/* TPL1_MODE_CNTL, RB_MODE_CNTL: highest bank bit 14 */
	gw(0xf803, 0); gw64(0xf800, 0); gw(0xf802, 0);		/* no trusted memory */
	static const uint16_t mode[] = { 0x860, 0xbc1, 0xc81, 0xcc5, 0xd01, 0xe05, 0xe41, 0xe61, 0xe80, 0xec1, 0xf01, 0xf810 };
	for (unsigned i = 0; i < sizeof(mode) / 2; i++) gw(mode[i], 1);	/* every block in 64-bit mode */
	gw64(0x838, G_PM4); gw64(0x835, G_PFP); gw64(0x800, G_RING); gw(0x802, 11u | 2u << 8 | 1u << 27);
	g_n = 0;
	gpkt7(0x48, 8); gemit(0x2f); gemit(3); gemit(0x20000000); gemit(0); gemit(0); gemit(1); gemit(0); gemit(0);	/* CP_ME_INIT */
	gpkt7(0x3d, 3); gemit((uint32_t)G_SCRATCH); gemit(0); gemit(0xc0ffee01);		/* CP_MEM_WRITE */
	gpkt7(0x10, 0);
	gw(0x832, 0);						/* CP_PFP_ME_CNTL: run */
	int read = gkick();
	delay_us(1000);
	gstate(read ? "gpu: the ring was read" : "gpu: the ring was NOT read");
	uint32_t got = r32(G_SCRATCH);
	say("gpu: scratch (want c0ffee01) ", got);
	if (got != 0xc0ffee01) return;
	note("gpu: COMMAND PROCESSOR WORKS");
	/* out of secure mode: no zap shader on this GPU, so the trust register is written (Linux: RBBM_SECVID_TRUST_CNTL 0) */
	say("gpu: SECVID_TRUST_CNTL ", r32(GPU_REG(0xf400)));
	gw(0xf400, 0);
	say("gpu: SECVID_TRUST_CNTL now ", r32(GPU_REG(0xf400)));
	gpkt7(0x3d, 3); gemit((uint32_t)G_SCRATCH + 8); gemit(0); gemit(0x5ec0de00);
	read = gkick(); delay_us(1000);
	say("gpu: marker (want 5ec0de00) ", r32(G_SCRATCH + 8));
	/* a picture: a 2D solid fill of 1024 x 1024 in the framebuffer comes next */
	gstate("gpu: at the end");
}