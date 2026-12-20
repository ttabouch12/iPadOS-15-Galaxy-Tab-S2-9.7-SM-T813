/*
 * Cluster coherency test (-DCCTEST=1): before XNU, three A53s and the four A72s share memory with MMU and caches on and
 * try locks, atomic adds and handing lines over. Answers one question: is it the hardware (as the firmware sets it up) or
 * XNU that corrupts memory when both clusters run? Everything it uses is in the shim's own image, all of it off again after.
 */
#define CCT_N		7
#define CCT_PHASES	5
#define CCT_LOOPS	100000
static const uint32_t cct_mpidr[CCT_N] = { 0x0, 0x1, 0x2, 0x100, 0x101, 0x102, 0x103 };
/* who takes part: A53s, A72s, one of each, two of each, all */
static const uint32_t cct_who[CCT_PHASES] = { 0x07, 0x78, 0x09, 0x1b, 0x7f };
uint64_t cct_l1[512] __attribute__((aligned(4096)));
static uint64_t cct_l2[512] __attribute__((aligned(4096)));
uint8_t cct_stacks[CCT_N][4096] __attribute__((aligned(4096)));
struct cct_line { volatile uint64_t v[8]; } __attribute__((aligned(64)));
static struct cct_line cct_lock, cct_atomic, cct_data[16], cct_ring[64], cct_turn;
static struct cct_line cct_arrive[CCT_PHASES], cct_leave[CCT_PHASES], cct_bad[CCT_N], cct_lost;
static struct { volatile uint64_t midr, ectlr, ectlr_after, l2ctlr, esr, ticks[CCT_PHASES], done; uint64_t pad[6]; } cct_core[CCT_N] __attribute__((aligned(64)));
static volatile uint64_t cct_go __attribute__((aligned(64)));
volatile uint64_t cct_esr __attribute__((aligned(64)));
static uint64_t cct_result[CCT_PHASES][4];
void cct_mmu_on(void); void cct_mmu_off(uint64_t from, uint64_t to); void cct_entry(void);
__asm__(
"	.text\n	.balign 2048\ncct_vectors:\n"
"	.rept 16\n	.balign 128\n	b cct_fault\n	.endr\n"
"cct_fault:	msr tpidr_el0, x9\n	msr tpidrro_el0, x10\n	mrs x9, esr_el1\n	ldr x10, =cct_esr\n	str x9, [x10]\n"
"	mrs x9, elr_el1\n	add x9, x9, #4\n	msr elr_el1, x9\n	mrs x9, tpidr_el0\n	mrs x10, tpidrro_el0\n	eret\n"
"	.global cct_entry\ncct_entry:	msr daifset, #0xf\n	ldr x1, =0x30d00800\n	msr sctlr_el1, x1\n	ldr x1, =cct_vectors\n	msr vbar_el1, x1\n	isb\n"
"	ldr x1, =cct_stacks\n	add x2, x0, #1\n	add x1, x1, x2, lsl #12\n	mov sp, x1\n	bl cct_secondary\n1:	wfi\n	b 1b\n"
"	.global cct_mmu_on\ncct_mmu_on:	ldr x1, =0xff\n	msr mair_el1, x1\n	ldr x1, =0x803520\n	msr tcr_el1, x1\n	ldr x1, =cct_l1\n	msr ttbr0_el1, x1\n"
"	isb\n	tlbi vmalle1\n	ic iallu\n	dsb sy\n	isb\n	ldr x1, =0x30d01805\n	msr sctlr_el1, x1\n	isb\n	ret\n"
/* (registers only from the moment the cache is off until it is written back) */
"	.global cct_mmu_off\ncct_mmu_off:	ldr x2, =0x30d00800\n	dsb sy\n	msr sctlr_el1, x2\n	isb\n"
"1:	dc civac, x0\n	add x0, x0, #64\n	cmp x0, x1\n	b.lo 1b\n	dsb sy\n	tlbi vmalle1\n	ic iallu\n	dsb sy\n	isb\n	ret\n	.ltorg\n");

static uint64_t cct_now(void) { uint64_t t; __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(t)); return t; }
static uint64_t cct_add(volatile uint64_t *p, uint64_t n)
{
	uint64_t v; uint32_t f;
	__asm__ volatile("1: ldaxr %0, %2\n add %0, %0, %3\n stlxr %w1, %0, %2\n cbnz %w1, 1b" : "=&r"(v), "=&r"(f), "+Q"(*p) : "r"(n));
	return v;
}
static int cct_wait(volatile uint64_t *p, uint64_t atleast)
{
	uint64_t end = cct_now() + 19200000UL * 20;
	while (__atomic_load_n(p, __ATOMIC_ACQUIRE) < atleast) if (cct_now() > end) { cct_add(&cct_lost.v[0], 1); return -1; }
	return 0;
}
static void cct_work(unsigned me)
{
	for (unsigned ph = 0; ph < CCT_PHASES; ph++) {
		unsigned n = 0, rank = 0;
		for (unsigned i = 0; i < CCT_N; i++) if (cct_who[ph] >> i & 1) { if (i == me) rank = n; n++; }
		cct_add(&cct_arrive[ph].v[0], 1);
		if (cct_wait(&cct_arrive[ph].v[0], CCT_N)) return;
		uint64_t t = cct_now();
		if (cct_who[ph] >> me & 1) {
			for (unsigned i = 0; i < CCT_LOOPS; i++) {
				uint32_t mine, f;
				cct_add(&cct_atomic.v[0], 1);
				/* a ticket lock, as XNU's: take a number, wait for it, add one to 16 lines without atomics */
				mine = (uint32_t)cct_add(&cct_lock.v[0], 1) - 1; (void)f;
				uint64_t end = cct_now() + 19200000UL * 8;
				while ((uint32_t)__atomic_load_n(&cct_lock.v[1], __ATOMIC_ACQUIRE) != mine)
					if (cct_now() > end) { cct_add(&cct_lost.v[1], 1); return; }
				uint64_t first = cct_data[0].v[0];
				for (unsigned l = i & 3; l < 16; l += 4) {
					if (l == (i & 3)) first = cct_data[l].v[0];
					if (cct_data[l].v[0] != first || cct_data[l].v[7] != first) cct_bad[me].v[0]++;
					cct_data[l].v[0] = first + 1; cct_data[l].v[7] = first + 1;
				}
				__atomic_store_n(&cct_lock.v[1], mine + 1, __ATOMIC_RELEASE);
			}
			/* a ring of lines handed from core to core with plain store-release / load-acquire */
			for (uint64_t i = 0; i < 20000; i++) {
				uint64_t turn = i * n + rank, base = (uint64_t)ph << 40, end = cct_now() + 19200000UL * 8;
				while (__atomic_load_n(&cct_turn.v[0], __ATOMIC_ACQUIRE) != (base | turn))
					if (cct_now() > end) { cct_add(&cct_lost.v[2], 1); return; }
				struct cct_line *l = &cct_ring[turn & 63], *before = &cct_ring[(turn - 1) & 63];
				for (unsigned w = 0; turn && w < 8; w++) if (before->v[w] != (base | (turn - 1)) + w) cct_bad[me].v[1]++;
				for (unsigned w = 0; w < 8; w++) l->v[w] = (base | turn) + w;
				uint64_t next = turn + 1 == 20000UL * n ? (uint64_t)(ph + 1) << 40 : (base | (turn + 1));
				__atomic_store_n(&cct_turn.v[0], next, __ATOMIC_RELEASE);
			}
		}
		cct_core[me].ticks[ph] = cct_now() - t;
		cct_add(&cct_leave[ph].v[0], 1);
		if (cct_wait(&cct_leave[ph].v[0], CCT_N)) return;
		if (me == 0) {
			cct_result[ph][0] = cct_atomic.v[0]; cct_result[ph][1] = cct_data[0].v[0] + cct_data[1].v[0] + cct_data[2].v[0] + cct_data[3].v[0];
			for (unsigned i = 0; i < CCT_N; i++) { cct_result[ph][2] += cct_bad[i].v[0]; cct_result[ph][3] += cct_bad[i].v[1]; }
		}
	}
}
static void cct_look(unsigned me)
{
	uint64_t v;
	__asm__ volatile("mrs %0, midr_el1" : "=r"(v)); cct_core[me].midr = v;
	__asm__ volatile("mrs %0, s3_1_c15_c2_1" : "=r"(v)); cct_core[me].ectlr = v;	/* CPUECTLR_EL1: bit 6 = SMPEN */
	__asm__ volatile("mrs %0, s3_1_c11_c0_2" : "=r"(v)); cct_core[me].l2ctlr = v;
}
void cct_secondary(uint64_t me)
{
	cct_look((unsigned)me);
	while (!cct_go) ;			/* every cache stays off until core 0 is done without its own: no stale line anywhere */
	__asm__ volatile("dsb sy");
	cct_mmu_on();
	cct_work((unsigned)me);
	cct_add(&cct_core[me].done, 1);
	cct_mmu_off((uint64_t)cct_stacks[me], (uint64_t)cct_stacks[me] + 4096);
	smc(0x84000002, 0, 0, 0);		/* CPU_OFF: XNU starts it again */
}
static void cct_run(void)
{
	uint64_t from = 0x20080000, to = ((uint64_t)_image_end + 4095) & ~4095UL, old, on[CCT_N] = { 0 };

	cct_l1[0] = (uint64_t)cct_l2 | 3;
	for (unsigned i = 256; i < 288; i++) cct_l2[i] = (uint64_t)i << 21 | 1 << 10 | 3 << 8 | 1;	/* 0x20000000, 64 MB, write-back */
	__asm__ volatile("mrs %0, vbar_el1; msr vbar_el1, %1; isb" : "=&r"(old) : "r"((uint64_t)({ uint64_t a; __asm__("ldr %0, =cct_vectors" : "=r"(a)); a; })));
	cct_look(0);
	for (unsigned i = 1; i < CCT_N; i++) on[i] = smc(0xc4000003, cct_mpidr[i], (uint64_t)cct_entry, i);
	note("cct: cores started");
	{
		uint8_t v = 0;
		uint64_t end = ticks() + 19200000;

		for (unsigned i = 1; i < CCT_N; i++) while (!*(volatile uint64_t *)&cct_core[i].l2ctlr && ticks() < end) ;
		spmi_read(5, 0x1741, &v);
		say("cct: S2 vset with the A72s on ", v);
		uint32_t s2 = A72_L ? a72_supply(A72_L > 72 ? 1165000 : 1050000) : 0;
		say("cct: S2 uV ", s2);
		say("cct: A72 clock result ", s2 ? (uint32_t)a72_clock(A72_L) : 0);
		delay_us(10000);
	}
	for (uint64_t a = from; a < to; a += 64) __asm__ volatile("dc ivac, %0" :: "r"(a));
	__asm__ volatile("dsb sy; isb");
	cct_go = 1;
	__asm__ volatile("dsb sy");
	cct_mmu_on();
	cct_work(0);
	uint64_t end = cct_now() + 19200000UL * 2;
	for (unsigned i = 1; i < CCT_N; i++) while (!cct_add(&cct_core[i].done, 0) && cct_now() < end) ;
	cct_mmu_off(from, to);
	delay_us(20000);
	__asm__ volatile("msr vbar_el1, %0; isb" :: "r"(old));
	for (unsigned i = 0; i < CCT_N; i++) {
		say("cct: core ", cct_mpidr[i]); say("cct:   CPU_ON ", on[i]); say("cct:   midr ", cct_core[i].midr);
		say("cct:   cpuectlr ", cct_core[i].ectlr); say("cct:   l2ctlr ", cct_core[i].l2ctlr); say("cct:   done ", cct_core[i].done);
		for (unsigned p = 0; p < CCT_PHASES; p++) say("cct:   us ", cct_core[i].ticks[p] * 10 / 192);
	}
	uint64_t want = 0;
	for (unsigned p = 0; p < CCT_PHASES; p++) {
		for (unsigned i = 0; i < CCT_N; i++) if (cct_who[p] >> i & 1) want += CCT_LOOPS;
		say("cct: phase, who ", (uint64_t)p << 16 | cct_who[p]); say("cct:   adds wanted ", want); say("cct:   adds ", cct_result[p][0]);
		say("cct:   under the lock ", cct_result[p][1]); say("cct:   lines torn ", cct_result[p][2]); say("cct:   handed over wrong ", cct_result[p][3]);
	}
	say("cct: lost at the barriers ", cct_lost.v[0]); say("cct: lost at the lock ", cct_lost.v[1]); say("cct: lost in the ring ", cct_lost.v[2]); say("cct: last exception ", cct_esr);
}