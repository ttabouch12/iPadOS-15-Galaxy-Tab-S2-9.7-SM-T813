/*
 * The clock speed of the processor cores the kernel runs on: the feature "cpufreq-epss", on every Snapdragon since
 * the SDM845.
 *
 *   cpufreq=1      every group of cores that has a core of ours is asked for the top row of its table
 *
 * The boot loader leaves each group of cores at a modest frequency and expects the operating
 * system to ask for more. That is one register write: the hardware (EPSS on the SM8350 and every
 * chip after it, the OSM's firmware on the SDM845 to the SM8250) has a table of frequencies per
 * group and switches the clock source and the supply voltage by itself when told which row is
 * wanted. There is no reason for us ever to want less than the
 * top row, for every group that has a core of ours in it (one core, unless boot-arg cpus=N
 * says more).
 *
 * Register layouts: board/cpufreq_hw.h (Linux drivers/cpufreq/qcom-cpufreq-hw.c, both of its variants). A group
 * whose hardware is not in charge of its clock (the block's enable bit clear) is left alone, as Linux leaves it.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/board/input.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>  /* xnu-12377: the KMA flags and kmem_alloc moved to the internal header */

#include "kernel.h"
#include "board.h"
#include "cpufreq_hw.h"
#include "kconfig.h"
#include "log.h"
#include "mmio.h"
#include "time.h"

extern void hakios_tl(const char *format, ...) __printflike(1, 2);   /* the kernel's log beside the console (input.c) */

/* (the loader's log as well: this runs early, and the kernel's own log of a run keeps only its end) */
extern void hakios_t813_to_twrp(void);           /* battery_guard.c */
#define tell hakios_say

/*
 * Where the block is, which layout it has and which cores each of its groups ("domains") has is the board's
 * data (board/board.h; soc.dtsi, cpufreq { }): on the two phones this was written for, three EPSS groups of
 * 0x1000 at 0x18591000 -- four small cores, three big, one biggest.
 */
#define CPUFREQ_GROUPS          HAKIOS_CPU_GROUPS

static const struct cpufreq_hw_layout *layout = &cpufreq_hw_layouts[HAKIOS_CPUFREQ_EPSS];  /* (the board's, at the start) */

/* a group's block mapped, or 0 when the hardware is not in charge of the group's clock (Linux refuses such a group too) */
static vm_offset_t
domain_map(uint32_t domain)
{
	const struct hakios_board *board = hakios_board();
	vm_offset_t base = ml_io_map(cpufreq_hw_domain(board, domain), cpufreq_hw_map_size(board));

	return (rd(base + layout->enable) & 1) ? base : 0;
}

/*
 * the top row of a group's table (it ends by repeating its last row), and its frequency; and, for the log, each row's core
 * count as one digit (CPUFREQ_HW_CORE_COUNT: rows of count 1 are the ones Linux keeps out as turbo), "4441" for four rows
 */
static uint32_t
table_top(vm_offset_t base, uint32_t *top_khz, char counts[CPUFREQ_HW_ROWS + 1])
{
	uint32_t top = 0;

	*top_khz = 0;
	counts[0] = 0;
	for (uint32_t row = 0; row < CPUFREQ_HW_ROWS; row++) {
		uint32_t entry = rd(base + cpufreq_hw_row(layout, row));
		uint32_t khz = cpufreq_hw_khz(entry);

		if (row > 0 && khz <= *top_khz) {
			break;
		}
		top = row;
		*top_khz = khz;
		counts[row] = (char)('0' + CPUFREQ_HW_CORE_COUNT(entry));
		counts[row + 1] = 0;
	}
	return top;
}

/* How fast a simple loop runs, in thousands of iterations per millisecond. */
static uint32_t
loop_speed(void)
{
	volatile uint64_t sink = 0;
	uint64_t start = mach_absolute_time(), nanos;

	for (uint32_t i = 0; i < 2000000; i++) {
		sink += i;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - start, &nanos);
	return nanos ? (uint32_t)(2000000ULL * 1000 / nanos) : 0;
}

/*
 * The group of the core with that number in its MPIDR (the device tree's "reg": the number is the second
 * field), by the board's data; -1 for a core the board's groups do not reach.
 */
static int
domain_of(uint32_t phys_id)
{
	return hakios_board_cpu_group_of((phys_id >> 8) & 0xff);
}

static void
raise_domain(uint32_t domain, uint32_t cores)
{
	uint32_t top = 0, top_khz = 0, was;
	char counts[CPUFREQ_HW_ROWS + 1];
	bool turbo = false;
	vm_offset_t base;

	base = domain_map(domain);
	if (base == 0) {
		tell("cpufreq: group %u (%u of our cores): the hardware is not in charge of its clock: left alone\n", domain, cores);
		return;
	}
	top = table_top(base, &top_khz, counts);
	was = rd(base + layout->perf_state);
	wr(base + layout->perf_state, top);
	sleep_ms(20);
	tell("cpufreq: group %u (%u of our cores): row %u -> %u of the frequency table, %u MHz\n", domain, cores, was, top,
	    top_khz / 1000);
	/* (only looked at: whether the top rows are ones Linux would leave out, which a phone's log is to tell) */
	for (unsigned i = 0; counts[i] != 0; i++) {
		turbo |= counts[i] == '0' + CPUFREQ_HW_TURBO;
	}
	tell("cpufreq: group %u: the rows' core counts %s%s\n", domain, counts, turbo ? " (1: a row Linux leaves out as turbo)" : "");
}

/*
 * The L3 cache's clock, for a look (boot-arg l3=1: raised to its top row; l3_probe=1: its table, the block's words that
 * are not 0, and a load chasing through 2 MB -- past L2, inside L3 -- before and after). Its EPSS block, the device
 * tree's epss_l3_cpu ("qcom,lahaina-epss-l3-cpu", reg 0x18590000 0x4000), sits just before the cores' groups and has
 * their layout: the table at +0x100 (300-1516 MHz here), the row wanted at +0x320 (upstream Linux's sc7280/sm8250
 * epss-l3), which the boot loader leaves at row 0. Raising it changed nothing measured: the chase 7.28 ns against 7.21
 * after, SpringBoard's turn after a tap on an icon 188-193 ms against 190-230 (logs/182753-run.log in hakios-sm7325;
 * a first look, 8.11 against 6.83, did not come again). So it is left where the boot loader put it.
 */
#define L3_EPSS                 0x18590000
#define L3_CHASE_BYTES          (2u << 20)
#define L3_CHASE_STEPS          (1u << 20)

static uint64_t
l3_chase_ns(vm_offset_t buffer)
{
	uint64_t began, t = 0;
	volatile uint64_t *at = (volatile uint64_t *)buffer;

	for (uint32_t i = 0; i < L3_CHASE_STEPS / 8; i++) {
		at = (volatile uint64_t *)(uintptr_t)*at;       /* (warm) */
	}
	began = mach_absolute_time();
	for (uint32_t i = 0; i < L3_CHASE_STEPS; i++) {
		at = (volatile uint64_t *)(uintptr_t)*at;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - began, &t);
	(void)at;
	return t * 100 / L3_CHASE_STEPS;        /* hundredths of a ns a load */
}

static void
l3_raise(void)
{
	const struct cpufreq_hw_layout *l3 = &cpufreq_hw_layouts[HAKIOS_CPUFREQ_EPSS];  /* (EPSS's, on either kind of chip) */
	uint32_t enabled = 0, probe = 0, top = 0, top_khz = 0, was, lines = L3_CHASE_BYTES / 64, seed = 12345;
	vm_offset_t base, buffer = 0;
	char line[600];
	int used = 0;

	PE_parse_boot_argn("l3", &enabled, sizeof(enabled));
	PE_parse_boot_argn("l3_probe", &probe, sizeof(probe));
	if (enabled == 0 && probe == 0) {
		return;
	}
	if (hakios_board()->cpufreq.epss != L3_EPSS + 0x1000) {
		tell("l3: not this SoC's layout (the cores' EPSS at %#x): left alone\n", hakios_board()->cpufreq.epss);
		return;
	}
	base = ml_io_map(L3_EPSS, 0x1000);
	for (uint32_t row = 0; row < CPUFREQ_HW_ROWS; row++) {
		uint32_t khz = cpufreq_hw_khz(*(volatile uint32_t *)(base + cpufreq_hw_row(l3, row)));

		if (row > 0 && khz <= top_khz) {
			break;
		}
		top = row;
		top_khz = khz;
		used += snprintf(line + used, sizeof(line) - (size_t)used, " %u:%u", row, khz / 1000);
	}
	if (probe) {
		tell("l3: frequency table (row:MHz)%s\n", line);
		used = 0;
		for (uint32_t off = 0; off < 0x400 && used < (int)sizeof(line) - 24; off += 4) {
			uint32_t w;

			if (off >= 0x100 && off < 0x300) {
				continue;
			}
			w = *(volatile uint32_t *)(base + off);
			if (w != 0) {
				used += snprintf(line + used, sizeof(line) - (size_t)used, " %x=%x", off, w);
			}
		}
		tell("l3: words not 0:%s\n", line);
		if (kmem_alloc(kernel_map, &buffer, L3_CHASE_BYTES, KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_DIAG) == KERN_SUCCESS) {
			/* a random cycle through every 64-byte line: each load waits for the one before */
			static uint32_t perm[L3_CHASE_BYTES / 64];

			for (uint32_t i = 0; i < lines; i++) perm[i] = i;
			for (uint32_t i = lines - 1; i > 0; i--) {
				uint32_t j, t;

				seed = seed * 1103515245u + 12345u;
				j = (seed >> 8) % (i + 1);
				t = perm[i]; perm[i] = perm[j]; perm[j] = t;
			}
			for (uint32_t i = 0; i < lines; i++) {
				*(uint64_t *)(buffer + 64ull * perm[i]) = buffer + 64ull * perm[(i + 1) % lines];
			}
			tell("l3: a load through 2 MB: %llu/100 ns\n", l3_chase_ns(buffer));
		}
	}
	was = *(volatile uint32_t *)(base + l3->perf_state);
	if (enabled != 0) {
		*(volatile uint32_t *)(base + l3->perf_state) = top;
		delay_for_interval(20, NSEC_PER_MSEC);
		tell("l3: row %u -> %u of its frequency table, %u MHz\n", was, top, top_khz / 1000);
	}
	if (buffer != 0) {
		if (enabled != 0) {
			tell("l3: a load through 2 MB now: %llu/100 ns\n", l3_chase_ns(buffer));
		}
		kmem_free(kernel_map, buffer, L3_CHASE_BYTES);
	}
}

/*
 * The system cache (LLCC: between the cores' L3 and the memory, shared with the GPU and the rest; Linux
 * drivers/soc/qcom/llcc-qcom.c with sc7280's table, the device tree's "qcom,sc7280-llcc" at 0x9200000, 0x9280000
 * and the broadcast block at 0x9600000). Nothing here programmed it: whether the processors' slice is in use is
 * whatever the boot loader left. Boot-arg llcc=1: a look (the block's version, its banks, each slice's attributes
 * and state); llcc=2: the processors' slice (1) and the one of the SMMU's table walks (13) programmed as Linux does
 * and activated, the GPU's two (11, 12) programmed only (activating those is the GPU's own business), and a load
 * chasing through 1-6 MB before and after. The slices activated here are taken back on the way to the loader.
 * What it found here (logs/194716-run.log in hakios-sm7325): version 2.0, two banks, no slice programmed or active.
 * With the processors' slice on, the kernel's chase through 3 MB took 20.7 ns a load against 25.8 (1-2 MB and 4-6 MB
 * the same), but nothing else measured moved: SpringBoard's turn after a tap on an icon 180-190 ms against 196-197,
 * the gap before the opening animation 225-233 ms against 192-242. So it is left off, as the L3's clock is.
 */
#define LLCC_BANK0              0x09200000
#define LLCC_BCAST              0x09600000
#define LLCC_SIZE               0x58000
#define LLCC_HW_INFO            0x30000         /* (broadcast) the version: 0xMMmmpp00 */
#define LLCC_STATUS0            0x3000c         /* (a bank) [31:28] the number of banks */
#define LLCC_ACT_CTRL(n)        ((n) * 0x1000)  /* [0] trigger, [2:1] opcode: 1 activate, 2 deactivate */
#define LLCC_ACT_STATUS(n)      (4 + (n) * 0x1000)      /* [0] active, [1] inactive */
#define LLCC_ATTR0(n)           (0x21000 + 8 * (n))     /* [15:0] reserved ways, [31:16] bonus ways */
#define LLCC_ATTR1(n)           (0x21004 + 8 * (n))     /* [1:0] mode, [2] probe target, [3] fixed, [6:4] priority, [31:16] lines a bank */
#define LLCC_DIS_CAP_ALLOC      0x21f00
#define LLCC_PCB_ACT            0x21f04         /* a bit a slice: kept through a power collapse */
#define LLCC_WRSC_EN            0x21f20
#define LLCC_WRSC_CACHEABLE_EN  0x21f2c
#define LLCC_CHASE_MAX          (6u << 20)

static const struct llcc_slice {
	uint8_t id, priority, fixed, retain, activate;
	uint16_t kb;
} llcc_slices[] = {
	{ 1, 1, 0, 1, 1, 768 },         /* CPUSS: the processors */
	{ 11, 1, 1, 1, 0, 256 },        /* GPUHTW: the GPU's SMMU table walks */
	{ 12, 1, 0, 1, 0, 512 },        /* GPU */
	{ 13, 1, 1, 0, 1, 256 },        /* MMUHWT: the system SMMU's table walks */
};
static vm_offset_t llcc_bcast;
static bool llcc_activated;

static void
llcc_chain(vm_offset_t buffer, uint32_t *perm, uint32_t bytes)
{
	uint32_t lines = bytes / 64, seed = 12345;

	for (uint32_t i = 0; i < lines; i++) perm[i] = i;
	for (uint32_t i = lines - 1; i > 0; i--) {
		uint32_t j, t;

		seed = seed * 1103515245u + 12345u;
		j = (seed >> 8) % (i + 1);
		t = perm[i]; perm[i] = perm[j]; perm[j] = t;
	}
	for (uint32_t i = 0; i < lines; i++) {
		*(uint64_t *)(buffer + 64ull * perm[i]) = buffer + 64ull * perm[(i + 1) % lines];
	}
}

static void
llcc_chase_all(vm_offset_t buffer, uint32_t *perm, const char *when)
{
	static const uint32_t sizes[] = { 1u << 20, 2u << 20, 3u << 20, 4u << 20, 6u << 20 };
	char line[200];
	int used = 0;

	for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		llcc_chain(buffer, perm, sizes[i]);
		used += snprintf(line + used, sizeof(line) - (size_t)used, " %u KB %llu/100 ns,", sizes[i] >> 10,
		    l3_chase_ns(buffer));
	}
	tell("llcc: a load chasing through%s %s\n", line, when);
}

static bool
llcc_act(uint32_t id, bool activate)
{
	volatile uint32_t *ctrl = (volatile uint32_t *)(llcc_bcast + LLCC_ACT_CTRL(id));
	volatile uint32_t *status = (volatile uint32_t *)(llcc_bcast + LLCC_ACT_STATUS(id));
	uint32_t opcode = activate ? 1u << 1 : 2u << 1, waiting_for = activate ? 2u : 1u;

	*ctrl = opcode | 1;             /* the trigger up, then down (Linux: llcc_update_act_ctrl()) */
	*ctrl = opcode;
	for (int i = 0; i < 2000; i++) {        /* (reads only, no delay: this runs with interrupts off as well) */
		if ((*status & waiting_for) == 0) {
			return true;
		}
	}
	return false;
}

static void
llcc_setup(void)
{
	uint32_t mode = 0, version, banks;
	vm_offset_t bank0, buffer = 0;
	uint32_t *perm = NULL;

	PE_parse_boot_argn("llcc", &mode, sizeof(mode));
	if (mode == 0) {
		return;
	}
	/* (an SM8250's OSM is where an SM7325's EPSS is, and its slices are not these) */
	if (hakios_board()->cpufreq.epss != L3_EPSS + 0x1000 || hakios_board()->cpufreq.block != HAKIOS_CPUFREQ_EPSS) {
		tell("llcc: not this SoC (the cores' %s at %#x): left alone\n", layout->name, hakios_board()->cpufreq.epss);
		return;
	}
	llcc_bcast = ml_io_map(LLCC_BCAST, LLCC_SIZE);
	bank0 = ml_io_map(LLCC_BANK0, LLCC_SIZE);
	version = *(volatile uint32_t *)(llcc_bcast + LLCC_HW_INFO);
	banks = *(volatile uint32_t *)(bank0 + LLCC_STATUS0) >> 28;
	tell("llcc: version %#x, %u banks; kept through power collapse %#x, writes' slices %#x/%#x, no capacity %#x\n",
	    version, banks, *(volatile uint32_t *)(llcc_bcast + LLCC_PCB_ACT), *(volatile uint32_t *)(llcc_bcast + LLCC_WRSC_EN),
	    *(volatile uint32_t *)(llcc_bcast + LLCC_WRSC_CACHEABLE_EN), *(volatile uint32_t *)(llcc_bcast + LLCC_DIS_CAP_ALLOC));
	for (uint32_t id = 0; id < 32; id++) {
		uint32_t a0 = *(volatile uint32_t *)(llcc_bcast + LLCC_ATTR0(id)), a1 = *(volatile uint32_t *)(llcc_bcast + LLCC_ATTR1(id));
		uint32_t st = *(volatile uint32_t *)(llcc_bcast + LLCC_ACT_STATUS(id));

		if (a0 != 0 || a1 != 0 || (st & 1) != 0) {
			tell("llcc: slice %2u: %s, ways %#x+%#x, priority %u%s, %u KB\n", id, st & 1 ? "ACTIVE" : st & 2 ? "inactive" : "state 0",
			    a0 & 0xffff, a0 >> 16, (a1 >> 4) & 7, a1 & 8 ? " fixed" : "", (a1 >> 16) * 64 * (banks ? banks : 1) / 1024);
		}
	}
	if (mode != 2) {
		return;
	}
	if (version >= 0x04010000 || banks == 0 || banks > 4) {
		tell("llcc: not the block this was written for: left alone\n");
		return;
	}
	if (kmem_alloc(kernel_map, &buffer, LLCC_CHASE_MAX, KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_DIAG) != KERN_SUCCESS ||
	    kmem_alloc(kernel_map, (vm_offset_t *)&perm, LLCC_CHASE_MAX / 64 * sizeof(uint32_t), KMA_KOBJECT | KMA_DATA,
	    VM_KERN_MEMORY_DIAG) != KERN_SUCCESS) {
		if (buffer != 0) {
			kmem_free(kernel_map, buffer, LLCC_CHASE_MAX);
		}
		buffer = 0;
	}
	if (buffer != 0) {
		llcc_chase_all(buffer, perm, "before");
	}
	for (unsigned i = 0; i < sizeof(llcc_slices) / sizeof(llcc_slices[0]); i++) {
		const struct llcc_slice *s = &llcc_slices[i];
		uint32_t lines = s->kb * 1024u / banks / 64, bit = 1u << s->id;

		*(volatile uint32_t *)(llcc_bcast + LLCC_ATTR1(s->id)) = (uint32_t)s->fixed << 3 | (uint32_t)s->priority << 4 | lines << 16;
		*(volatile uint32_t *)(llcc_bcast + LLCC_ATTR0(s->id)) = 0x3fu << 16;
		*(volatile uint32_t *)(llcc_bcast + LLCC_DIS_CAP_ALLOC) &= ~bit;
		*(volatile uint32_t *)(llcc_bcast + LLCC_PCB_ACT) = (*(volatile uint32_t *)(llcc_bcast + LLCC_PCB_ACT) & ~bit) |
		    (s->retain ? bit : 0);
		if (version >= 0x02000000) {
			*(volatile uint32_t *)(llcc_bcast + LLCC_WRSC_EN) &= ~bit;
		}
		if (version >= 0x02010000) {
			*(volatile uint32_t *)(llcc_bcast + LLCC_WRSC_CACHEABLE_EN) &= ~bit;
		}
		if (s->activate) {
			bool done = llcc_act(s->id, true);

			llcc_activated = llcc_activated || done;
			tell("llcc: slice %u (%u KB) activated: %s, state %#x\n", s->id, s->kb, done ? "yes" : "NO",
			    *(volatile uint32_t *)(llcc_bcast + LLCC_ACT_STATUS(s->id)));
		}
	}
	if (buffer != 0) {
		llcc_chase_all(buffer, perm, "after");
		kmem_free(kernel_map, buffer, LLCC_CHASE_MAX);
		kmem_free(kernel_map, (vm_offset_t)perm, LLCC_CHASE_MAX / 64 * sizeof(uint32_t));
	}
}

/* On the way back to the loader (interrupts off): the slices activated above, deactivated. */
static void
llcc_quiesce(void)
{
	if (!llcc_activated) {
		return;
	}
	llcc_activated = false;
	for (unsigned i = 0; i < sizeof(llcc_slices) / sizeof(llcc_slices[0]); i++) {
		if (llcc_slices[i].activate) {
			(void)llcc_act(llcc_slices[i].id, false);
		}
	}
	tell("llcc: the slices activated at boot deactivated for the loader\n");
}

/*
 * The small cores parked while the big ones have room (boot-arg park_small=0: not). The scheduler of this kernel
 * (Clutch, on a configuration without SMT) treats every core alike, so the window server's and SpringBoard's threads
 * landed on the Cortex-A55s as often as anywhere, some two and a half times slower than on a Cortex-A78 -- the 16.5
 * kernel made each small core the SMT sibling of a big one, which Clutch refuses ("The clutch scheduler does not
 * support CONFIG_SCHED_SMT"). Measured on the phone (rc.jobs.fps, the 0.7 s after each gesture): with the three small
 * cores, 47.8 frames a second on the home screen's pages and 19 gaps of 50 ms or more; with cpus=4, the big ones alone,
 * 51.5 and 6 (logs/110921-run.log, logs/112454-run.log). The small cores are not taken away, though: they are left out
 * of the scheduler's recommended cores (as Apple's performance controller does with cores it wants idle) while the big
 * ones have time to spare, and recommended again as soon as every big core was busy for most of PARK_MS -- a build or
 * a burst of compiles gets all seven, a gesture the four. The scheduler's own failsafe gives every core back to a
 * real-time thread that would otherwise wait.
 */
#define PARK_MS                 8               /* how often the big cores' load is looked at */
#define PARK_BUSY               85              /* % busy of the least busy big core: every big core is taken */
#define PARK_CALM               60              /* % busy of the least busy big core under which the small ones go again */
#define PARK_CALM_TIMES         8               /* ... that many looks in a row (64 ms) */
extern void sched_perfcontrol_update_recommended_cores(uint32_t recommended_cores);
extern bool ml_cpu_idle_time(int cpu_id, uint64_t *idle);    /* osfmk/arm64/machine_routines.c (patches/0002) */

static struct {
	uint32_t looks, unparked, parks;        /* since the last line in the log */
} park_stat;
static bool park_wanted;

/*
 * The speed of each group of cores by its load (boot-arg cpu_gov=0: every group at its top row all along, as
 * before). With cpufreq=1 every group was raised to its top row and kept there: idle cores too stood at the top
 * row's voltage, and the SoC ran at 81-86 C on rc.jobs.fps (its thermal lines, logs/140658-run.log), where its
 * own limits hardware held the big cores to 2131 of 2400 MHz and the prime to 2208. Now, at every look (PARK_MS),
 * each group the kernel has all of is set to the lowest row of its table that covers what its busiest core did
 * at the speed it had, with GOV_HEADROOM_PCT to spare: up at once, to the top at once from GOV_UP_BUSY, and down
 * only after GOV_DOWN_LOOKS looks wanted it, to the most any of them wanted. A group with a core the kernel has
 * not got -- the small one, whose core 0 is the loader's, serving the flash while the kernel runs -- stays at
 * its top row. Not with thermal=2, which holds the rows back itself. At the run's end every group is put back
 * at its top row (hakios_ddr_quiesce, on every way back).
 */
#define GOV_HEADROOM_PCT        125
#define GOV_UP_BUSY             90
#define GOV_DOWN_LOOKS          4
#define GOV_ROWS                40
/*
 * And while the interface moves -- a finger on the screen, or a frame shown (hakios_cpufreq_hint(): the touch driver's
 * samples, the display's swaps) in the last GOV_HINT_MS -- no governed group below GOV_HINT_PCT of its top speed. By
 * load alone a frame's work came in bursts of a few milliseconds every 8.3, half the look busy or less, and the governor
 * held the big cores at 691-806 MHz between gestures and well into each: on the home screen's pages a frame in six
 * came 26 ms or more after the one before, the cores' rows at the bottom in the thermal lines of those seconds
 * (tour warm2, 25.11). Up at the next look (PARK_MS) after the hint, down as before once the hints stop.
 */
#define GOV_HINT_MS             200
/*
 * The top speed itself: the Control Center opened and closed for 120 s, the floor changed every 10 s in the same boot
 * (sysctl, tour govab, 27.11): at 100 % 62.1 frames a second and 11 seconds of 41 under 55; at 80 % 59.9 and 19 of 52 --
 * SpringBoard's main thread works the whole of each frame of the opening (19-20 ms of every 20) and goes as fast as its
 * core. The panel's thermal limits (LMh) still have the last word on a hot phone.
 */
#define GOV_HINT_PCT            100
/* (boot-arg gov_hint_pct=N and sysctl kern.hakios.gov_hint_pct: another floor while the interface moves, 0 to 100 -- for
 * an A/B in one boot, the governor taking a change at its next look) */
static uint32_t gov_hint_pct = GOV_HINT_PCT;
SYSCTL_DECL(_kern_hakios);
SYSCTL_UINT(_kern_hakios, OID_AUTO, gov_hint_pct, CTLFLAG_RW | CTLFLAG_LOCKED, &gov_hint_pct, 0,
    "the governed groups' floor while the interface moves, in % of their top speed");
static uint64_t gov_hint_at;            /* mach_absolute_time() of the last hint */
static uint64_t gov_hint_span;          /* GOV_HINT_MS in absolute time */
static uint32_t gov_hinted;             /* looks under a hint since the last line in the log */
static struct gov_group {
	vm_offset_t base;               /* 0: not governed */
	uint32_t rows, khz[GOV_ROWS], top, row, down_looks, down_most;
	uint32_t cores;                 /* the kernel's cores in it, by cpu number */
	uint32_t hint_row;              /* the lowest row while the interface moves (gov_hint_pct) */
	uint32_t hint_pct;              /* ...for that floor */
	uint64_t looks_at[GOV_ROWS];    /* (for the log: how many looks at each row) */
} gov[CPUFREQ_GROUPS];
static bool gov_on;

/* the lowest row of G at gov_hint_pct of its top speed or more */
static void
gov_hint_row(struct gov_group *g)
{
	const uint32_t pct = MIN(gov_hint_pct, 100u);

	for (g->hint_row = 0; g->hint_row < g->top && g->khz[g->hint_row] < g->khz[g->top] / 100 * pct; g->hint_row++) {
	}
	g->hint_pct = pct;
}

static void
gov_set(struct gov_group *g, uint32_t row)
{
	if (row != g->row) {
		wr(g->base + layout->perf_state, row);
		g->row = row;
	}
}

/* the groups the kernel has every core of: their tables, and the governor on (cpufreq=1 has raised them) */
static void
gov_start(void)
{
	const ml_topology_info_t *topology = ml_get_topology_info();
	const struct hakios_board *board = hakios_board();
	uint32_t on = 1, thermal = 1, had[CPUFREQ_GROUPS] = { 0 };

	PE_parse_boot_argn("cpu_gov", &on, sizeof(on));
	PE_parse_boot_argn("thermal", &thermal, sizeof(thermal));
	if (!on || thermal >= 2) {
		printf("cpufreq: every group at its top row (%s)\n", !on ? "cpu_gov=0" : "thermal=2 holds them back itself");
		return;
	}
	for (unsigned int i = 0; i < topology->num_cpus && i < 32; i++) {
		int d = domain_of(topology->cpus[i].phys_id);

		if (d >= 0) {
			gov[d].cores |= 1u << i;
			had[d]++;
		}
	}
	for (uint32_t d = 0; d < CPUFREQ_GROUPS; d++) {
		struct gov_group *g = &gov[d];
		uint32_t top_khz = 0;

		if (had[d] == 0 || had[d] != board->cpufreq.domain_cores[d]) {
			continue;               /* (none of ours, or a core of the loader's in it) */
		}
		g->base = domain_map(d);
		if (g->base == 0) {
			continue;               /* (not the hardware's: raise_domain() has said so) */
		}
		for (uint32_t row = 0; row < GOV_ROWS && row < CPUFREQ_HW_ROWS; row++) {
			uint32_t khz = cpufreq_hw_khz(rd(g->base + cpufreq_hw_row(layout, row)));

			if (row > 0 && khz <= top_khz) {
				break;
			}
			g->khz[row] = top_khz = khz;
			g->rows = row + 1;
		}
		g->top = g->rows - 1;
		PE_parse_boot_argn("gov_hint_pct", &gov_hint_pct, sizeof(gov_hint_pct));
		gov_hint_row(g);
		/* (an index into khz[] and looks_at[]: never past the table, whatever the register reads; Linux bounds it too) */
		g->row = MIN(rd(g->base + layout->perf_state), g->top);
		gov_on = true;
		printf("cpufreq: group %u (cores %#x) by its load: %u rows, %u to %u MHz; %u MHz at least while the interface moves\n", d,
		    g->cores, g->rows, g->khz[0] / 1000, g->khz[g->top] / 1000, g->khz[g->hint_row] / 1000);
	}
}

/* The interface moves: a touch sample, a frame shown (see GOV_HINT_MS). Any context but an interrupt's; cheap. */
void
hakios_cpufreq_hint(void)
{
	os_atomic_store(&gov_hint_at, mach_absolute_time(), relaxed);
}

/* a look: BUSY the share of the last look each core was busy, in percent */
static void
gov_look(const uint32_t *busy)
{
	const uint64_t hint = os_atomic_load(&gov_hint_at, relaxed);
	const bool moving = hint != 0 && mach_absolute_time() - hint < gov_hint_span;

	gov_hinted += moving;
	for (uint32_t d = 0; d < CPUFREQ_GROUPS; d++) {
		struct gov_group *g = &gov[d];
		uint32_t most = 0, want, need;

		if (g->base == 0) {
			continue;
		}
		for (unsigned int i = 0; i < 32; i++) {
			if ((g->cores >> i) & 1) {
				most = MAX(most, busy[i]);
			}
		}
		/* what the busiest core did, at the speed it had, with room to spare */
		need = (uint32_t)((uint64_t)g->khz[g->row] * most * GOV_HEADROOM_PCT / 10000);
		for (want = 0; want < g->top && g->khz[want] < need; want++) {
		}
		if (most >= GOV_UP_BUSY) {
			want = g->top;
		}
		if (g->hint_pct != MIN(gov_hint_pct, 100u)) {
			gov_hint_row(g);
		}
		if (moving && want < g->hint_row) {
			want = g->hint_row;
		}
		if (want >= g->row) {
			gov_set(g, want);
			g->down_looks = 0;
			g->down_most = 0;
		} else {
			g->down_most = MAX(g->down_most, want);
			if (++g->down_looks >= GOV_DOWN_LOOKS) {
				gov_set(g, g->down_most);
				g->down_looks = 0;
				g->down_most = 0;
			}
		}
		g->looks_at[g->row]++;
	}
}

/* (every way back to the loader, interrupts off: each governed group at its top row again) */
static void
gov_quiesce(void)
{
	for (uint32_t d = 0; d < CPUFREQ_GROUPS; d++) {
		if (gov[d].base != 0) {
			wr(gov[d].base + layout->perf_state, gov[d].top);
		}
	}
	gov_on = false;
}

static void
park_thread(void *arg __unused, wait_result_t wr __unused)
{
	const ml_topology_info_t *topology = ml_get_topology_info();
	uint64_t idle_before[MAX_CPUS] = { 0 }, then = mach_absolute_time(), said = then, ten;
	uint32_t big = 0, all = 0, calm = 0;
	bool parked;

	for (unsigned int i = 0; i < topology->num_cpus && i < MAX_CPUS && i < 32; i++) {
		all |= 1u << i;
		if (topology->cpus[i].l2_access_penalty == 0) {
			big |= 1u << i;
		}
	}
	const bool parking = park_wanted && big != all && big != 0;

	if (!parking && !gov_on) {
		return;
	}
	nanoseconds_to_absolutetime(10 * NSEC_PER_SEC, &ten);
	nanoseconds_to_absolutetime(GOV_HINT_MS * NSEC_PER_MSEC, &gov_hint_span);
	parked = parking;
	if (parking) {
		sched_perfcontrol_update_recommended_cores(big);
		park_stat.parks++;
		printf("cpufreq: small cores %#x parked while the big ones (%#x) have room (park_small=0: not)\n", all & ~big, big);
	}
	for (;;) {
		uint64_t now, least = 100;
		uint32_t busy_of[32] = { 0 };

		delay_for_interval(PARK_MS, NSEC_PER_MSEC);
		now = mach_absolute_time();
		for (unsigned int i = 0; i < topology->num_cpus && i < MAX_CPUS && i < 32; i++) {
			uint64_t idle = 0, busy;

			if (!ml_cpu_idle_time((int)i, &idle)) {
				continue;
			}
			busy = (now - then) > (idle - idle_before[i]) ? (now - then) - (idle - idle_before[i]) : 0;
			idle_before[i] = idle;
			busy_of[i] = (uint32_t)MIN(100, 100 * busy / (now - then));
			if ((big >> i) & 1) {
				least = MIN(least, 100 * busy / (now - then));
			}
		}
		then = now;
		park_stat.looks++;
		if (gov_on) {
			gov_look(busy_of);
		}
		if (!parking) {
			/* (no parking: the governor alone) */
		} else if (parked && least >= PARK_BUSY) {
			sched_perfcontrol_update_recommended_cores(all);
			parked = false;
			calm = 0;
			park_stat.unparked++;
		} else if (!parked) {
			calm = least < PARK_CALM ? calm + 1 : 0;
			if (calm >= PARK_CALM_TIMES) {
				sched_perfcontrol_update_recommended_cores(big);
				parked = true;
				park_stat.parks++;
			}
		}
		if (now - said >= ten) {
			char rows[96] = "";
			size_t at = 0;

			/* (and how many looks each governed group spent at each row, its top last: "g1 0:12 7:30 ...") */
			for (uint32_t d = 0; gov_on && d < CPUFREQ_GROUPS && at < sizeof(rows) - 16; d++) {
				if (gov[d].base == 0) {
					continue;
				}
				at += (size_t)snprintf(rows + at, sizeof(rows) - at, " g%u", d);
				for (uint32_t r = 0; r < gov[d].rows && at < sizeof(rows) - 12; r++) {
					if (gov[d].looks_at[r] != 0) {
						at += (size_t)snprintf(rows + at, sizeof(rows) - at, " %u:%llu", r, gov[d].looks_at[r]);
					}
				}
				memset(gov[d].looks_at, 0, sizeof(gov[d].looks_at));
			}
			/* (and how often programs read the timer themselves: each one a trap to the EL0 vector's 24 MHz answer, locore.s) */
			extern uint64_t hakios_tb_emulated;
			static uint64_t tb_said;
			uint64_t tb_now = hakios_tb_emulated, tb_ns;

			absolutetime_to_nanoseconds(now - said, &tb_ns);
			hakios_tl("tl: k %u looks (%u while the interface moved), %u times the small cores taken, %u times parked again, %s now;%s; "
			    "timer reads trapped: %llu/s\n",
			    park_stat.looks, gov_hinted, park_stat.unparked, park_stat.parks, !parking ? "never parked" : parked ? "parked" : "taken",
			    rows, tb_ns >= 1000000 ? (tb_now - tb_said) * 1000ull / (tb_ns / 1000000ull) : 0ull);
			tb_said = tb_now;
			gov_hinted = 0;
			memset(&park_stat, 0, sizeof(park_stat));
			said = now;
		}
	}
}

static void
park_start(void)
{
	uint32_t on = 1;
	thread_t thread;

	PE_parse_boot_argn("park_small", &on, sizeof(on));
	park_wanted = on != 0;
	if ((park_wanted || gov_on) && kernel_thread_start(park_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

/* every group back at its top row and the cache slices as the boot loader left them, for the loader (hakios_ddr_quiesce) */
void
hakios_cpufreq_quiesce(void)
{
	if (gov_on) {
		gov_quiesce();
	}
	llcc_quiesce();
}

/*
 * The Cortex-A72s of the MSM8976 (Galaxy Tab S2). The firmware starts them on the 19.2 MHz crystal and their supply,
 * PM8004 S2 (SPMI SID 5, 0x1700, FTS2.5: 80 mV + 5 mV a step), at 1.0 V; the boot loader cannot raise them, since they are
 * powered up only when this kernel starts them. Here, once they run: the supply first, 25 mV at a time, then the cluster's
 * own PLL, then the mux onto it with a divider that comes down in steps (clock-cpu-8976.c: a72ss_hf_pll, a72ssmux source 5).
 * boot-arg a72=L: 19.2 MHz x L at most, 72 to 94 (1804.8 MHz): a72_levels, while the interface moves and the chip is cool enough.
 */
#define A72_SPMI_CORE   0x0200f000ull
#define A72_SPMI_CHNLS  0x02400000ull
#define A72_SPMI_OBSRVR 0x02c00000ull
#define A72_PLL         0x0b016000ull
#define A72_RCG         0x0b011000ull           /* + 0x50 */
#define FTS_STEPS(uv)   (((uv) - 80000u) / 5000u)

static uint32_t
a72_rd(vm_offset_t a)
{
	return *(volatile uint32_t *)a;
}

static void
a72_wr(vm_offset_t a, uint32_t v)
{
	*(volatile uint32_t *)a = v;
	__asm__ volatile ("dsb sy" ::: "memory");
}

static bool
a72_poll(vm_offset_t a, uint32_t mask, uint32_t want, unsigned us)
{
	for (unsigned i = 0; i < us; i++) {
		if ((a72_rd(a) & mask) == want) {
			return true;
		}
		delay(1);
	}
	return false;
}

/* The MSM8976's temperatures (TSENS, eleven sensors: msm-tsens.c, msm8976.dtsi; two calibration points a sensor in the fuses, at 30
 * and 120 degrees). */
static vm_offset_t a72_mux;
static int a72_code30[11], a72_code120[11];

static int
soc_tenths(unsigned *which)
{
	static vm_offset_t tm;
	int most = -1000;

	if (tm == 0) {
		static const struct { uint8_t word, shift; } one[] = {
			{ 0, 8 }, { 0, 20 }, { 1, 0 }, { 1, 12 }, { 2, 8 }, { 2, 20 }, { 3, 0 }, { 3, 12 }, { 4, 3 }, { 4, 15 },
		}, two[] = {
			{ 0, 14 }, { 0, 26 }, { 1, 6 }, { 1, 18 }, { 2, 14 }, { 2, 26 }, { 3, 6 }, { 3, 18 }, { 4, 9 }, { 4, 21 }, { 5, 1 },
		};
		vm_offset_t fuse = ml_io_map(0x000a4000, 0x1000);
		uint32_t f[6], base1, base2;

		for (unsigned i = 0; i < 6; i++) {
			f[i] = a72_rd(fuse + 0x218 + 4 * i);
		}
		base1 = f[0] & 0xff;
		base2 = f[2] & 0xff;
		for (unsigned i = 0; i < 11; i++) {
			uint32_t a = i < 10 ? f[one[i].word] >> one[i].shift & 0x3f : f[4] >> 27 | (f[5] & 1) << 5;

			a72_code30[i] = (int)((base1 + a) << 2);
			a72_code120[i] = (int)((base2 + (f[two[i].word] >> two[i].shift & 0x3f)) << 2);
			if (a72_code120[i] - a72_code30[i] < 200 || a72_code120[i] - a72_code30[i] > 400) {
				a72_code30[i] = 500;
				a72_code120[i] = 788;
			}
		}
		tell("soc: temperature fuses: mode %u, sensor 0 codes %d %d\n", f[4] & 7, a72_code30[0], a72_code120[0]);
		tm = ml_io_map(0x004a8000, 0x2000);
	}
	for (unsigned i = 0; i < 11; i++) {
		uint32_t s = a72_rd(tm + 0x1044 + 4 * i);
		int t = 300 + ((int)(s & 0x3ff) - a72_code30[i]) * 900 / (a72_code120[i] - a72_code30[i]);

		if ((s >> 14 & 1) != 0 && t > most) {
			most = t;
			*which = i;
		}
	}
	return most;
}

/*
 * What the A72s run at: Samsung's own table's voltages for this tablet, read from its regulator while its kernel ran (22.12.2026:
 * 0.895 V at 883 MHz, 1.005 at 1382, 1.085 at 1613, 1.155 at 1805, hot), 45 mV added for a cold chip, which needs more. All of them at
 * 1.15 V all the time took the chip past 105 degrees, where the firmware pulls its reset (the time reads 0, everything panics).
 */
static const struct a72_level { uint32_t l, mv; } a72_levels[] = { { 0, 950 }, { 72, 1050 }, { 84, 1130 }, { 94, 1165 } };
#define A72_LEVELS      (sizeof(a72_levels) / sizeof(a72_levels[0]))
static vm_offset_t a72_out, a72_pll;
static uint32_t a72_step;               /* the supply's step now: 80 mV and 5 mV each */

static bool
a72_volts(uint32_t mv)
{
	const uint32_t target = FTS_STEPS(mv * 1000);

	if (a72_step == 0) {
		a72_step = FTS_STEPS(1000000);
	}
	while (a72_step != target) {
		a72_step = a72_step < target ? MIN(a72_step + 5, target) : MAX(a72_step - 5, target);
		/* (the bus is shared: a write that lost it to another master is made again) */
		for (unsigned tries = 0;; tries++) {
			a72_wr(a72_out + 0x10, a72_step);
			a72_wr(a72_out, 0x41 << 4);
			if (a72_poll(a72_out + 0x08, 1, 1, 10000) && (a72_rd(a72_out + 0x08) & 0xe) == 0) {
				break;
			}
			if (tries == 20) {
				tell("a72: the supply did not take step %#x: status %#x\n", a72_step, a72_rd(a72_out + 0x08));
				a72_step = 0;           /* (unknown: written from the start next time) */
				return false;
			}
			delay(200);
		}
		delay(40);
	}
	delay(100);
	return true;
}

static bool
a72_source(uint32_t cfg)
{
	a72_wr(a72_mux + 4, cfg);
	a72_wr(a72_mux, a72_rd(a72_mux) | 1);
	return a72_poll(a72_mux, 1, 0, 500);
}

/* from one level to another: over 800 MHz (GPLL0), as the PLL is set anew; the voltage first on the way up, last on the way down */
static bool
a72_go(unsigned from, unsigned to)
{
	const uint32_t l = a72_levels[to].l;

	if (to > from && !a72_volts(a72_levels[to].mv)) {
		return false;
	}
	if (!a72_source(4u << 8 | 1)) {
		return false;
	}
	if (l != 0) {
		a72_wr(a72_pll, 0);
		a72_wr(a72_pll + 0x4, l);
		a72_wr(a72_pll, 1u << 1);
		delay(10);
		a72_wr(a72_pll, 1u << 2 | 1u << 1);
		delay(60);
		if (!a72_poll(a72_pll + 0x1c, 1u << 16, 1u << 16, 500)) {
			return false;           /* (at 800 MHz then) */
		}
		a72_wr(a72_pll, 1u << 2 | 1u << 1 | 1u);
		if (!a72_source(5u << 8 | 2)) {
			return false;
		}
		delay(20);
		if (!a72_source(5u << 8 | 1)) {
			return false;
		}
	}
	return to > from || a72_volts(a72_levels[to].mv);
}

/*
 * The Cortex-A53s, which the boot shim leaves at 1305.6 MHz and 1.145 V: back at the boot loader's 800 MHz and 1.05 V while they have
 * little to do. Supply: PM8950 S5 (SID 1, 0x2000), over the same bus; PLL 0xb116000 stays set, only the mux is moved.
 */
static vm_offset_t a53_out, a53_mux;
static uint32_t a53_step, a53_top;

static bool
a53_volts(uint32_t target)
{
	while (a53_step != target) {
		const uint32_t step = a53_step < target ? MIN(a53_step + 5, target) : MAX(a53_step - 5, target);

		for (unsigned tries = 0;; tries++) {
			a72_wr(a53_out + 0x10, step);
			a72_wr(a53_out, 0x41 << 4);
			if (a72_poll(a53_out + 0x08, 1, 1, 10000) && (a72_rd(a53_out + 0x08) & 0xe) == 0) {
				break;
			}
			if (tries == 20) {
				return false;
			}
			delay(200);
		}
		a53_step = step;
		delay(40);
	}
	delay(100);
	return true;
}

static bool
a53_source(uint32_t cfg)
{
	a72_wr(a53_mux + 4, cfg);
	a72_wr(a53_mux, a72_rd(a53_mux) | 1);
	return a72_poll(a53_mux, 1, 0, 500);
}

static bool
a53_go(bool fast)
{
	if (fast) {
		return a53_volts(a53_top) && a53_source(5u << 8 | 2) && a53_source(5u << 8 | 1);
	}
	return a53_source(4u << 8 | 1) && a53_volts(FTS_STEPS(1050000));
}

static void
a53_find(void)
{
	vm_offset_t core = ml_io_map(A72_SPMI_CORE, 0x1000), in, mux = ml_io_map(0x0b111000, 0x1000) + 0x50;
	uint32_t channel, on = 1;

	PE_parse_boot_argn("a53_gov", &on, sizeof(on));
	for (channel = 0; on && channel < 512; channel++) {
		if (((a72_rd(core + 0x800 + 4 * channel) >> 8) & 0xfff) == 0x120) {
			break;
		}
	}
	if (!on || channel == 512 || (a72_rd(mux + 4) & 0x71f) != (5u << 8 | 1)) {
		tell("a53: left as they are (channel %u, source %#x)\n", channel, a72_rd(mux + 4));
		return;
	}
	in = ml_io_map(A72_SPMI_OBSRVR + 0x8000ull * channel, 0x1000);
	a72_wr(in, 1u << 27 | 0x41 << 4);
	if (!a72_poll(in + 0x08, 1, 1, 10000) || (a72_rd(in + 0x08) & 0xe) != 0) {
		return;
	}
	a53_top = a53_step = a72_rd(in + 0x18) & 0xff;
	if (a53_top < FTS_STEPS(1100000) || a53_top > FTS_STEPS(1165000)) {
		tell("a53: their supply is at step %#x: left as they are\n", a53_top);
		return;
	}
	a53_out = ml_io_map(A72_SPMI_CHNLS + 0x8000ull * channel, 0x1000);
	a53_mux = mux;
}

/* the 3D core at 300 or 480 MHz (GPLL4 over 4 or 2.5), its supply as the shim set it */
static void
gpu_cool(bool cool)
{
	static vm_offset_t rcg;

	if (rcg == 0) {
		rcg = ml_io_map(0x01859000, 0x1000);
	}
	if ((a72_rd(rcg + 4) & 0x700) == 5u << 8) {
		a72_wr(rcg + 4, 5u << 8 | (cool ? 7 : 4));
		a72_wr(rcg, a72_rd(rcg) | 1);
	}
}

volatile uint32_t hakios_soc_hot;       /* the display's refresh at half its rate (MiniIOMobileFramebuffer.cpp refreshRest()) */

volatile int hakios_soc_tenths;                 /* for the live look (probe.h) */
volatile unsigned hakios_a72_mhz, hakios_a53_mhz, hakios_gpu_mhz;

static void
a72_guard(void *argument, __unused wait_result_t result)
{
	/*
	 * a level is not used from this temperature on. (Until 22.12.2026 102, 95 and 90 degrees: every run peaked at 95 to 103, and
	 * the firmware pulls its reset at 105 -- a join of a Wi-Fi network on top of that ended one so.)
	 */
	static const int over[A72_LEVELS] = { 2000, 900, 800, 740 };
	unsigned hot = 0;
	const unsigned most = (unsigned)(uintptr_t)argument;
	unsigned at = 1, cap = most, ticks = 0, changes = 0, high = 0, all = 0, failed = 0;
	int highest = -1000, t = 0;
	unsigned which = 0;
	uint64_t span;

	const ml_topology_info_t *topology = ml_get_topology_info();
	uint64_t idle_before[MAX_CPUS] = { 0 }, then = mach_absolute_time();
	unsigned big_full = 0, big_easy = 0, small_full = 0, small_easy = 0, small_fast = 0;
	bool fast = true, cool = false;

	nanoseconds_to_absolutetime(300 * NSEC_PER_MSEC, &span);
	thread_set_thread_name(current_thread(), "hakios a72");
	a53_find();
	for (;;) {
		const uint64_t hint = os_atomic_load(&gov_hint_at, relaxed), now = mach_absolute_time();
		const bool moving = hint != 0 && now - hint < span;
		uint32_t big = 0, small = 0;
		unsigned want;

		/*
		 * What the busiest core of each kind did since the last look, 8 ms ago. While the interface moves the A72s stand at 1382 MHz,
		 * and go to their most only when one of them has had no rest for two looks; without that they go by their load alone.
		 */
		for (unsigned i = 0; i < topology->num_cpus && i < MAX_CPUS; i++) {
			uint64_t idle = 0, busy;

			if (now == then || !ml_cpu_idle_time((int)i, &idle)) {
				continue;
			}
			busy = now - then > idle - idle_before[i] ? now - then - (idle - idle_before[i]) : 0;
			idle_before[i] = idle;
			busy = MIN(100, 100 * busy / (now - then));
			if (topology->cpus[i].l2_access_penalty == 0) {
				big = MAX(big, (uint32_t)busy);
			} else {
				small = MAX(small, (uint32_t)busy);
			}
		}
		then = now;
		big_full = big >= 92 ? big_full + 1 : 0;
		big_easy = big < 60 ? big_easy + 1 : 0;
		if (moving) {
			want = big_full >= 2 || (at == most && big_easy < 4) ? most : 1;
		} else {
			want = big_full >= 6 || (at >= 1 && big_easy < 12) ? 1 : 0;
		}
		small_full = small >= 90 ? small_full + 1 : 0;
		small_easy = small < 55 ? small_easy + 1 : 0;
		if (a53_mux != 0) {
			const bool now_fast = t < 880 && (small_full >= (moving ? 2 : 6) || (fast && small_easy < 25));

			if (now_fast != fast) {
				if (a53_go(now_fast)) {
					fast = now_fast;
				} else {
					tell("a53: to %s: not taken: left at 800 MHz\n", now_fast ? "1305 MHz" : "800 MHz");
					(void)a53_source(4u << 8 | 1);
					a53_mux = 0;
				}
			}
			small_fast += fast;
		}

		if (ticks++ % 12 == 0) {
			t = soc_tenths(&which);
			highest = MAX(highest, t);
			while (cap > 0 && t >= over[cap]) {
				cap--;
			}
			if (cap < most && t < over[cap + 1] - 40) {
				cap++;
			}
		}
		if (cool ? t < 760 : t >= 820) {
			cool = !cool;
			gpu_cool(cool);
		}
		if (hakios_soc_hot ? t < 800 : t >= 870) {
			hakios_soc_hot = !hakios_soc_hot;
			tell("soc: %d.%d C: the display %s\n", t / 10, t % 10, hakios_soc_hot ? "at 30 a second" : "at its own rate again");
		}
		if (t >= 1000) {
			/* the end of the run while there still is one, with its log; two readings, not a stray one */
			if (ticks % 12 == 1 && ++hot == 3) {
				tell("soc: %d.%d C: TOO HOT: back to the boot loader\n", t / 10, t % 10);
				hakios_t813_to_twrp();
			}
		} else {
			hot = 0;
		}
		want = MIN(want, cap);
		if (want != at) {
			if (!a72_go(at, want)) {
				tell("a72: from level %u to %u: not taken (%u): pll %#x, source %#x %#x\n", at, want, failed, a72_rd(a72_pll + 0x1c),
				    a72_rd(a72_mux), a72_rd(a72_mux + 4));
				if (++failed == 50) {
					return;
				}
				delay_for_interval(50, NSEC_PER_MSEC);
				continue;
			}
			at = want;
			changes++;
		}
		all++;
		high += at == most;
		hakios_soc_tenths = t;
		hakios_a72_mhz = at == 0 ? 800 : a72_levels[at].l * 192 / 10;
		hakios_a53_mhz = fast ? 1305 : 800;
		hakios_gpu_mhz = cool ? 300 : 480;
		if (ticks % 1200 == 0) {
			tell("soc: %d.%d C (sensor %u), highest so far %d.%d; the A72s at %u MHz, at most %u, at the top %u%% of the time, %u changes; "
			    "the A53s fast %u%%, the GPU at %u MHz\n",
			    t / 10, t % 10, which, highest / 10, highest % 10, at == 0 ? 800 : a72_levels[at].l * 192 / 10,
			    cap == 0 ? 800 : a72_levels[cap].l * 192 / 10, high * 100 / all, changes, small_fast * 100 / all, cool ? 300 : 480);
			high = all = small_fast = 0;
		}
		delay_for_interval(8, NSEC_PER_MSEC);
	}
}

static void
a72_raise(void)
{
	unsigned most;
	uint32_t L = 0, uv, target, v, channel;
	vm_offset_t core, in, out, pll, rcg;
	static const uint8_t div[] = { 7, 5, 3, 2, 1 };        /* over 4, 3, 2, 1.5, 1 */

	if (!hakios_board_has(HAKIOS_HAS_SDHCI_MSM8976) || !PE_parse_boot_argn("a72", &L, sizeof(L)) || L == 0) {
		return;
	}
	if (L < 72 || L > 94) {
		tell("a72: %u is no L of their PLL (72 to 94)\n", L);
		return;
	}
	for (most = 1; most + 1 < A72_LEVELS && a72_levels[most + 1].l <= L; most++) {
	}
	L = a72_levels[1].l;            /* (the governor goes on from there) */
	uv = a72_levels[1].mv * 1000;
	target = FTS_STEPS(uv);
	core = ml_io_map(A72_SPMI_CORE, 0x1000);
	pll = ml_io_map(A72_PLL, 0x1000);
	rcg = ml_io_map(A72_RCG, 0x1000) + 0x50;
	for (channel = 0; channel < 512; channel++) {
		if (((a72_rd(core + 0x800 + 4 * channel) >> 8) & 0xfff) == 0x517) {
			break;
		}
	}
	if (channel == 512) {
		tell("a72: no SPMI channel for their supply\n");
		return;
	}
	in = ml_io_map(A72_SPMI_OBSRVR + 0x8000ull * channel, 0x1000);
	out = ml_io_map(A72_SPMI_CHNLS + 0x8000ull * channel, 0x1000);
	a72_wr(in, 1u << 27 | 0x41 << 4);
	if (!a72_poll(in + 0x08, 1, 1, 10000) || (a72_rd(in + 0x08) & 0xe) != 0) {
		tell("a72: their supply cannot be read\n");
		return;
	}
	v = a72_rd(in + 0x18) & 0xff;
	if (v != FTS_STEPS(1000000)) {
		/* (0.90 V is the rail with the cluster off; nothing is known to leave it anywhere else) */
		tell("a72: their supply is at step %#x, not at the 1.0 V the firmware starts them with: left alone\n", v);
		return;
	}
	while (v < target) {
		v = MIN(v + 5, target);
		a72_wr(out + 0x10, v);
		a72_wr(out, 0x41 << 4);
		if (!a72_poll(out + 0x08, 1, 1, 10000) || (a72_rd(out + 0x08) & 0xe) != 0) {
			tell("a72: their supply takes no voltage\n");
			return;
		}
		delay(100);
	}
	delay(200);
	a72_wr(pll, 0);
	a72_wr(pll + 0x10, (a72_rd(pll + 0x10) & ~(3u << 28 | 1u << 12 | 3u << 8)) | 1u << 20 | 1u << 8 | 1u << 3 | 1u);
	a72_wr(pll + 0x14, 0x04e0405d);
	a72_wr(pll + 0x4, L);
	a72_wr(pll + 0x8, 0);
	a72_wr(pll + 0xc, 1);
	a72_wr(pll, 1u << 1);
	delay(10);
	a72_wr(pll, 1u << 2 | 1u << 1);
	delay(100);
	if (!a72_poll(pll + 0x1c, 1u << 16, 1u << 16, 500)) {
		tell("a72: their PLL does not lock\n");
		return;
	}
	a72_wr(pll, 1u << 2 | 1u << 1 | 1u);
	for (unsigned i = 0; i < sizeof(div); i++) {
		a72_wr(rcg + 4, 5u << 8 | div[i]);
		a72_wr(rcg, a72_rd(rcg) | 1);
		if (!a72_poll(rcg, 1, 0, 500)) {
			tell("a72: their clock mux does not take divider %u\n", div[i]);
			return;
		}
		delay(50);
	}
	tell("a72: %u.%u MHz at %u mV\n", L * 192 / 10, L * 192 % 10, uv / 1000);
	{
		thread_t thread;

		a72_mux = rcg;
		a72_out = out;
		a72_pll = pll;
		a72_step = target;
		if (kernel_thread_start(a72_guard, (void *)(uintptr_t)most, &thread) == KERN_SUCCESS) {
			thread_deallocate(thread);
		}
	}
}

void
hakios_cpufreq_init(void)
{
	const ml_topology_info_t *topology = ml_get_topology_info();
	uint32_t enabled = 0, cores[CPUFREQ_GROUPS] = { 0 }, before, here;

	a72_raise();
	hakios_cpuload_start();
	PE_parse_boot_argn("cpufreq", &enabled, sizeof(enabled));
	if (CONFIG_QCOM_DDR_VOTE) {
		hakios_ddr_init(enabled != 0);  /* (the memory first, as before: bsd/dev/board/ddr.c) */
	}
	if (!enabled) {
		park_start();           /* (the small cores parked all the same: no clocks are touched for that) */
		return;
	}
	if (!hakios_board_has(HAKIOS_HAS_CPUFREQ_EPSS)) {
		tell("cpufreq: disabled: this board's board.dts lists no \"cpufreq-epss\"\n");
		park_start();
		return;
	}
	layout = cpufreq_hw_layout(hakios_board());
	for (unsigned int i = 0; i < topology->num_cpus; i++) {
		int domain = domain_of(topology->cpus[i].phys_id);

		if (domain >= 0) {
			cores[domain]++;
		}
	}
	/* (whichever core this thread happens to be on, and stays on or not: it only goes to the log) */
	here = (uint32_t)(__builtin_arm_rsr64("MPIDR_EL1") >> 8) & 0xff;
	before = loop_speed();
	for (uint32_t domain = 0; domain < CPUFREQ_GROUPS; domain++) {
		if (cores[domain] != 0) {
			raise_domain(domain, cores[domain]);
		}
	}
	tell("cpufreq: on core %u a loop ran at %u, now at %u\n", here, before, loop_speed());
	hakios_membench();                      /* (after the cores' clocks: bsd/dev/board/bench.c) */
	l3_raise();
	llcc_setup();
	/* the groups by their load from here on (cpu_gov), and the small cores parked (park_small): one thread looks */
	gov_start();
	park_start();
}
