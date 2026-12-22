/*
 * The Adreno 510 of the MSM8976 (Galaxy Tab S2), included by adreno.c: the fifth generation's start, for the same service,
 * addresses and ring. It has no GMU, no RPMh and no zap shader: the boot loader (arch/arm64/boot/t813-shim, gpu_probe.c)
 * has given it its supply, power switches and clocks, and has put the microcode (the tablet's own a530_pm4.fw and
 * a530_pfp.fw, without their first word) into memory this kernel does not manage, at the boot-arg gpu_fw=. What is written
 * here is Linux's a5xx_hw_init() for this GPU: 256 KB of GMEM, highest bank bit 14.
 */
#define A5_FENCE_EVENT          4u              /* CACHE_FLUSH_TS */
#define A5_PM4_ADDRESS          0x01100000u     /* where the 3D core sees its microcode */
#define A5_PFP_ADDRESS          0x01110000u
#define A5_FW_SIZE              0x8000u         /* room for each; gpu_fw: the first, the second 64 KB above it */
#define A5_CP_RB_RPTR           GPU_WORD(0x0806)
#define A5_CP_RB_WPTR           GPU_WORD(0x0807)
#define A5_CP_PFP_ME_CNTL       GPU_WORD(0x0832)
#define A5_RBBM_STATUS          GPU_WORD(0x04f5)
#define A5_VBIF_VERSION         GPU_WORD(0x3000)

static const struct adreno_board_profile a5_profile = {
	.board = "Galaxy Tab S2", .model = "Adreno 510", .firmware_directory = "", .chip_id = 0x05010000, .gmem_bytes = 0x40000,
	.highest_bank_bit = 14,
};

static struct gpu_block a5_pm4, a5_pfp, a5_nowhere;

static void
a5_put(uint32_t number, uint32_t value)
{
	wr(gpu.base + GPU_WORD(number), value);
}

static void
a5_put64(uint32_t number, uint64_t value)
{
	a5_put(number, (uint32_t)value);
	a5_put(number + 1, (uint32_t)(value >> 32));
}

static void
a5_report(const char *why)
{
	uint32_t context = smmu_context(&core_space), fsr = rd(smmu.base + context + SMMU_CB_FSR);

	printf("adreno5: %s: submission %u is the last, the core has done %u; ring read up to %u of %u; status %#x, interrupts %#x; "
	    "command processor: fault %#x, interrupts %#x; first buffer %#x%08x, %u words to go, second %#x%08x, %u\n", why, gpu_fence,
	    *(volatile uint32_t *)(core_scratch.memory + GPU_FENCE_AT), rd(gpu.base + A5_CP_RB_RPTR), ring_at, rd(gpu.base + A5_RBBM_STATUS),
	    rd(gpu.base + GPU_WORD(0x4e1)), rd(gpu.base + GPU_WORD(0xb1a)), rd(gpu.base + GPU_WORD(0xb18)), rd(gpu.base + GPU_WORD(0xb20)),
	    rd(gpu.base + GPU_WORD(0xb1f)), rd(gpu.base + GPU_WORD(0xb21)), rd(gpu.base + GPU_WORD(0xb23)), rd(gpu.base + GPU_WORD(0xb22)),
	    rd(gpu.base + GPU_WORD(0xb24)));
	if (fsr & ~0x600u) {
		printf("adreno5: the SMMU has refused %#x%08x (%#x, %#x)\n", rd(smmu.base + context + 0x64), rd(smmu.base + context + 0x60), fsr,
		    rd(smmu.base + context + 0x68));
		wr(smmu.base + context + SMMU_CB_FSR, SMMU_FSR_ALL);
	}
}

/*
 * Context 0 of the GPU's SMMU with the core's tables. Only the context's own page is ours: which stream goes there, and
 * the context's kind (CBAR, CBA2R), are the firmware's, set as they are needed, and a write to them comes back as an
 * SError. CBA2R says 32 bits, so: the long descriptors of 32-bit ARM (EAE), which are the same tables entered at level 1
 * for 4 GB of addresses, all this driver gives out.
 */
static bool
a5_space_on(void)
{
	vm_offset_t cb = smmu.base + smmu_context(&core_space);
	uint64_t root = core_space.tables[0].phys;

	for (uint32_t i = 0; i < core_space.table_count; i++) {
		to_memory((vm_offset_t)core_space.tables[i].table, 4096);
	}
	wr(cb + SMMU_CB_SCTLR, 0);
	wr(cb + SMMU_CB_TCR2, 7u << 15 | 1u);
	wr(cb + SMMU_CB_TCR, 1u << 31 | 1u << 23);      /* EAE, EPD1 */
	wr(cb + SMMU_CB_MAIR0, SMMU_MAIR0);
	wr(cb + SMMU_CB_MAIR1, 0);
	wr(cb + SMMU_CB_TTBR0, (uint32_t)root);
	wr(cb + SMMU_CB_TTBR0 + 4, (uint32_t)(root >> 32));
	wr(cb + SMMU_CB_TTBR1, 0);
	wr(cb + SMMU_CB_TTBR1 + 4, 0);
	wr(cb + SMMU_CB_FSR, SMMU_FSR_ALL);
	wr(cb + SMMU_CB_TLBIASID, 0);
	wr(cb + SMMU_CB_TLBSYNC, 1);
	for (int i = 0; i < 1000 && (rd(cb + SMMU_CB_TLBSTATUS) & 1); i++) {
		spin_us(10);
	}
	{       /* boot-arg gpu_actlr=N: the context's auxiliary control (MMU-500: 1 caches what it merges, 2 prefetches) */
		uint32_t actlr = 0;

		if (PE_parse_boot_argn("gpu_actlr", &actlr, sizeof(actlr))) {
			printf("adreno5: the SMMU context's ACTLR was %#x", rd(cb + 4));
			wr(cb + 4, actlr);
			printf(", is %#x\n", rd(cb + 4));
		}
	}
	wr(cb + SMMU_CB_SCTLR, 7);                      /* AFE, TRE, on; a fault is recorded and the core goes on */
	if ((rd(cb + SMMU_CB_SCTLR) & 1) == 0 || rd(cb + SMMU_CB_TTBR0) != (uint32_t)root) {
		printf("adreno5: the SMMU's context does not take our tables\n");
		return false;
	}
	return true;
}

/* The ring let run, and the core's word awaited in the scratch page at `at`: 100 ms at most. */
static bool
a5_run(const char *what, uint32_t at, uint32_t word)
{
	volatile uint32_t *seen = (volatile uint32_t *)(core_scratch.memory + at);

	ring_send();
	for (int i = 0; i < 10000; i++) {
		to_memory((vm_offset_t)seen, 4);
		if (*seen == word) {
			return true;
		}
		spin_us(10);
	}
	printf("adreno5: the core does not %s: %#x\n", what, *seen);
	a5_report(what);
	return false;
}

/*
 * The core's units without their clocks while they have nothing to do (Samsung's adreno_a5xx.c: a510_hwcg_regs, a5xx_hwcg_init()):
 * without this all of it ran all the time, in a tablet whose processors are held back for its heat. Boot-arg gpu_cg=0: not.
 */
static void
a5_clock_gating(void)
{
	static const struct { uint16_t reg; uint32_t value; } gates[] = {
		{ 0x68, 0x2222222 }, { 0x69, 0x2222222 }, { 0x6c, 0x2222220 }, { 0x6d, 0x2222220 }, { 0x70, 0xf3cf },
		{ 0x71, 0xf3cf }, { 0x74, 0x80 }, { 0x75, 0x80 }, { 0x4a, 0x22222222 }, { 0x4b, 0x22222222 },
		{ 0x4e, 0x22222222 }, { 0x4f, 0x22222222 }, { 0x52, 0x2222 }, { 0x53, 0x2222 }, { 0xb0, 0x77777777 },
		{ 0xb1, 0x77777777 }, { 0xb4, 0x77777777 }, { 0xb5, 0x77777777 }, { 0xb8, 0x7777 }, { 0xb9, 0x7777 },
		{ 0xa4, 0x11111111 }, { 0xa5, 0x11111111 }, { 0xa8, 0x11111111 }, { 0xa9, 0x11111111 }, { 0xac, 0x1111 },
		{ 0xad, 0x1111 }, { 0x5a, 0x22222222 }, { 0x5b, 0x22222222 }, { 0x5c, 0x22222222 }, { 0x5d, 0x222222 },
		{ 0x5e, 0x444444 }, { 0x5f, 0x2 }, { 0x78, 0x22222222 }, { 0x79, 0x22222222 }, { 0x7c, 0x222222 },
		{ 0x7d, 0x222222 }, { 0x82, 0x22220 }, { 0x83, 0x22220 }, { 0x8a, 0x5522222 }, { 0x8b, 0x505555 },
		{ 0x86, 0x4040404 }, { 0x87, 0x4040404 }, { 0x80, 0x7444044 }, { 0x8c, 0x2 }, { 0x8d, 0x2 },
		{ 0x81, 0x10011 }, { 0x63, 0x4222222 }, { 0x60, 0x2222222 }, { 0x91, 0x2222 }, { 0x64, 0x0 },
		{ 0x62, 0x4104004 }, { 0x90, 0x0 }, { 0x66, 0x0 }, { 0x65, 0x4000 }, { 0x61, 0x200 },
		{ 0x92, 0x2222 }, { 0x67, 0xaaa8aa00 }, { 0x533, 0x182 },
	};
	uint32_t on = 1;

	if (PE_parse_boot_argn("gpu_cg", &on, sizeof(on)) && on == 0) {
		return;
	}
	for (unsigned i = 0; i < sizeof(gates) / sizeof(gates[0]); i++) {
		wr(gpu.base + 4 * gates[i].reg, gates[i].value);
	}
	printf("adreno5: clock gating on (%#x)\n", rd(gpu.base + 4 * 0x67));
}

static void
a5_start(void)
{
	static const uint16_t mode_64[] = {
		0x860, 0xbc1, 0xc81, 0xcc5, 0xd01, 0xe05, 0xe41, 0xe61, 0xe80, 0xec1, 0xf01, 0xf810,
	};                      /* CP VSC GRAS RB PC HLSQ VFD VPC UCHE SP TPL1, RBBM_SECVID_TSB */
	uint32_t wanted = 0, version;
	uint64_t firmware = 0;
	vm_offset_t from;

	if (!PE_parse_boot_argn("gpu", &wanted, sizeof(wanted)) || wanted == 0) {
		return;
	}
	if (!PE_parse_boot_argn("gpu_fw", &firmware, sizeof(firmware)) || firmware == 0) {
		printf("adreno5: the boot loader names no microcode (gpu_fw=): the GPU is not started\n");
		return;
	}
	a5 = true;
	quiet = true;
	gpu.phys = 0x01c00000;
	smmu.phys = 0x01f00000;
	smmu.size = 0x10000;
	smmu_page = 0x1000;
	smmu_pages = 8;
	need(&gpu);
	need(&smmu);
	version = rd(gpu.base + A5_VBIF_VERSION);
	if (version != 0x20060000) {
		printf("adreno5: the GPU does not answer as an Adreno 510 (%#x): not started\n", version);
		return;
	}
	gpu_profile = &a5_profile;
	if (!block_new(&core_space, &core_ring, CORE_RING_ADDRESS, CORE_RING_SIZE, PTE_CORE) ||
	    !block_new(&core_space, &core_scratch, CORE_SCRATCH_ADDRESS, 4096, PTE_CORE)) {
		return;
	}
	if (!block_new(&core_space, &a5_pm4, A5_PM4_ADDRESS, A5_FW_SIZE, PTE_CORE | PTE_READ_ONLY) ||
	    !block_new(&core_space, &a5_pfp, A5_PFP_ADDRESS, A5_FW_SIZE, PTE_CORE | PTE_READ_ONLY) ||
	    !block_new(&core_space, &a5_nowhere, 0, 4096, PTE_CORE)) {
		return;
	}
	from = ml_io_map(firmware, 0x20000);
	for (uint32_t at = 0; at < A5_FW_SIZE; at += 4) {
		*(uint32_t *)(a5_pm4.memory + at) = rd(from + at);
		*(uint32_t *)(a5_pfp.memory + at) = rd(from + 0x10000 + at);
	}
	printf("adreno5: microcode: %#x, %#x\n", *(uint32_t *)a5_pm4.memory, *(uint32_t *)a5_pfp.memory);
	to_memory(a5_pm4.memory, A5_FW_SIZE);
	to_memory(a5_pfp.memory, A5_FW_SIZE);
	/* (the core reads at address 0 as it starts, and a fault there stops it: 2 MB of one page of ours) */
	for (uint32_t at = 4096; at < 0x200000; at += 4096) {
		if (!space_map(&core_space, at, kvtophys(a5_nowhere.memory), PTE_CORE)) {
			return;
		}
	}
	if (!a5_space_on()) {
		return;
	}
	core_space_is_on = true;

	a5_put(0x3049, 3);                              /* VBIF_ROUND_ROBIN_QOS_ARB */
	a5_put(0x46f, 0xffffffff);                      /* RBBM_PERFCTR_GPU_BUSY_MASKED */
	a5_put(0x93, 1);                                /* RBBM_AHB_CNTL0: bus errors reported */
	a5_put(0xe96, 2);                               /* UCHE_CACHE_WAYS */
	a5_put64(0xe89, 0x0001ffffffff0000ull);         /* UCHE_TRAP_BASE */
	a5_put64(0xe87, 0x0001ffffffff0000ull);         /* UCHE_WRITE_THRU_BASE */
	a5_put64(0xe8b, 0x00100000);                    /* UCHE_GMEM_RANGE */
	a5_put64(0xe8d, 0x00100000 + 0x40000 - 1);
	a5_put(0x825, 0x20);                            /* CP_MEQ_THRESHOLDS, MERCIU_SIZE, ROQ_THRESHOLDS */
	a5_put(0x826, 0x20);
	a5_put(0x820, 0x40000030);
	a5_put(0x81f, 0x20100d0a);
	a5_put(0xd00, 0x200u << 11 | 0x200u << 22);     /* PC_DBG_ECO_CNTL */
	a5_put(0xe81, 1u << 29);                        /* UCHE_MODE_CNTL */
	a5_put(0x833, 0x02000000);                      /* CP_CHICKEN_DBG */
	a5_clock_gating();
	a5_put(0x94, 0xa6ffffff);                       /* RBBM_AHB_CNTL1, 2 */
	a5_put(0x95, 0x3f);
	a5_put(0xf02, 1u << 7);                         /* TPL1_MODE_CNTL, RB_MODE_CNTL: highest bank bit 14 */
	a5_put(0xcc6, 1u << 1);
	a5_put(0xf803, 0);                              /* RBBM_SECVID_TSB: none */
	a5_put64(0xf800, 0);
	a5_put(0xf802, 0);
	for (unsigned i = 0; i < sizeof(mode_64) / sizeof(mode_64[0]); i++) {
		a5_put(mode_64[i], 1);
	}
	a5_put64(0x838, A5_PM4_ADDRESS);                /* CP_ME_INSTR_BASE, CP_PFP_INSTR_BASE */
	a5_put64(0x835, A5_PFP_ADDRESS);
	a5_put64(0x800, CORE_RING_ADDRESS);             /* CP_RB_BASE, CP_RB_CNTL */
	a5_put(0x802, CP_RB_CNTL_VALUE);
	ring_at = ring_sent = 0;
	a5_put(0x832, 0);

	ring_command(CP_ME_INIT, 8);
	ring(0x2f);
	ring(3);
	ring(0x20000000);
	ring(0);
	ring(0);
	ring(1);                                        /* (the A510's: Linux's a5xx_me_init) */
	ring(0);
	ring(0);
	ring_command(CP_MEM_WRITE, 3);
	ring(CORE_SCRATCH_ADDRESS);
	ring(0);
	ring(0xc0ffee01);
	if (!a5_run("take its first commands", 0, 0xc0ffee01)) {
		return;
	}
	/* out of secure mode, now that the command processor is set up (RBBM_SECVID_TRUST_CNTL: there is no zap shader for this one) */
	a5_put(0xf400, 0);
	ring_command(CP_MEM_WRITE, 3);
	ring(CORE_SCRATCH_ADDRESS + 8);
	ring(0);
	ring(0x5ec0de00);
	if (!a5_run("go on out of secure mode", 8, 0x5ec0de00)) {
		return;
	}
	core_runs = true;
	gpu_free[0].start = GPU_ADDRESSES_START;
	gpu_free[0].size = GPU_ADDRESSES_SIZE;
	gpu_free_count = 1;
	bzero((void *)core_scratch.memory, 4096);
	to_memory(core_scratch.memory, 4096);
	PE_parse_boot_argn("gpu_exact", &gpu_exact, sizeof(gpu_exact));
	PE_parse_boot_argn("gpu_log", &gpu_log, sizeof(gpu_log));
	PE_parse_boot_argn("gpu_va", &gpu_va, sizeof(gpu_va));
	core_khz = 200000;
	gpu_kept = true;
	printf("adreno5: the Adreno 510 takes commands: it stays on for the system to draw with (HakiosGPU)\n");
	HakiosGPUStart();
}

/* hakios_gpu_submit() from the count's check on: as Linux's a5xx_submit(), for one ring and nothing that preempts it. */
static uint32_t
a5_submit(const uint64_t *addresses, const uint32_t *words, uint32_t count)
{
	uint32_t wanted = 28 + 4 * count, room = 0;

	for (int i = 0; i < 20000; i++) {
		room = (rd(gpu.base + A5_CP_RB_RPTR) + RING_WORDS - ring_at - 1) % RING_WORDS;
		if (room >= wanted) {
			break;
		}
		sleep_us(100);
	}
	if (room < wanted) {
		return 0;
	}
	gpu_times();
	if (++gpu_fence == 0) {
		gpu_fence = 1;
	}
	ring_time(gpu_fence, 0);
	for (uint32_t i = 0; i < count; i++) {
		ring_command(CP_INDIRECT_BUFFER, 3);
		ring((uint32_t)addresses[i]);
		ring((uint32_t)(addresses[i] >> 32));
		ring(words[i]);
	}
	ring_command(0x6c, 5);                          /* CP_SET_RENDER_MODE: back to what the next one expects */
	for (int i = 0; i < 5; i++) {
		ring(0);
	}
	/* (idle before the fence is written, always: the display's processor copy began while the last of the picture was still on
	 * its way to memory, steps of 32 pixels along a triangle's edge on the panel, 21.12) */
	ring_command(CP_WAIT_FOR_IDLE, 0);
	ring_time(gpu_fence, 1);
	ring_command(CP_EVENT_WRITE, 4);
	ring(A5_FENCE_EVENT);
	ring(CORE_SCRATCH_ADDRESS + GPU_FENCE_AT);
	ring(0);
	ring(gpu_fence);
	ring_send();
	/* (in the log's end too, whatever of it is kept: that the core draws, and how long it works) */
	if (gpu_fence <= 4 || gpu_fence % 256 == 0) {
		static uint64_t ticks;
		static uint32_t count;

		printf("adreno5: %u submissions, the core has done %u; %llu us each lately\n", gpu_fence,
		    *(volatile uint32_t *)(core_scratch.memory + GPU_FENCE_AT),
		    gpu_timed_count > count ? (gpu_ticks - ticks) * 10 / 192 / (gpu_timed_count - count) : 0);
		ticks = gpu_ticks;
		count = gpu_timed_count;
	}
	return gpu_fence;
}

/* whether the 3D core works on something now, for the live look (probe.h) */
bool hakios_gpu_busy(void);

bool
hakios_gpu_busy(void)
{
	return gpu.base != 0 && (rd(gpu.base + A5_RBBM_STATUS) & 0xfffffffeu) != 0;
}

