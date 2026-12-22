/*
 * Hardware video decode on the Galaxy Tab S2, step 1 (boot-arg venus_boot=1): the video core (Venus, MSM8976) started
 * with its own signed firmware (fw/venus-v1.mdt and .b02-.b04 of the small image, from the tablet's apnhlos partition),
 * as Linux's PIL does it (drivers/soc/qcom/mdt_loader.c, qcom_scm PAS calls, Samsung's msm8976.dtsi qcom,venus@1de0000):
 * its power domain and clocks on, the header to TrustZone (PAS id 9), a place of 5 MB for it, the loaded segments
 * where the header says (relocated: all three are), then "authenticate and reset". Nothing more yet: the video core's
 * messages (HFI) are step 2. Every step is said, prefixed "venus:".
 */
#include <kern/clock.h>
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
#define VENUS_PLACE             0x8f800000u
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

void
hakios_venus_boot(void)
{
	uint32_t on = 0, count;
	uint64_t size = 0, answer = 0, lowest = ~0ull, highest = 0;
	const uint8_t *header;
	struct elf_segment segment;
	vm_offset_t meta = 0, region = 0;
	uint64_t meta_pa, region_pa;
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
	/* the header for TrustZone, in one piece; the image's place: 1 MB aligned (TrustZone refused another, -16) in the hole
	 * XNU is kept out of (memhole_start), plain RAM of Android's under venus_mem's limit, 0x90000000: once the video core
	 * is started TrustZone may forbid it to us, so no memory of XNU's */
	if (kmem_alloc_contig(kernel_map, &meta, round_page(size), PAGE_MASK, 0x90000000 >> PAGE_SHIFT, 0,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS ||
	    (region = ml_io_map(VENUS_PLACE, VENUS_REGION)) == 0) {
		say("venus: no memory for the header, or the place not mapped\n");
		return;
	}
	meta_pa = kvtophys(meta);
	region_pa = VENUS_PLACE;
	say("venus: %u segments, %#llx bytes from %#llx; header at %#llx, place at %#llx\n", count, highest - lowest, lowest, meta_pa,
	    region_pa);
	memcpy((void *)meta, header, size);
	FlushPoC_DcacheRegion(meta, size);
	__builtin_arm_dsb(0xf);
	if (pas("the header (init image)", SCM_PAS_INIT_IMAGE, SCM_VALUE_AND_BUFFER, PAS_VENUS, meta_pa, &answer) != 0) {
		return;
	}
	answer = 0;
	if (hakios_scm_call(SCM_SIP | SCM_PAS_MEM_SETUP, SCM_THREE_VALUES, PAS_VENUS, region_pa, VENUS_REGION, &answer) != 0 || answer != 0) {
		say("venus: TrustZone does not take the place: answer %#llx\n", answer);
		return;
	}
	say("venus: TrustZone takes the place\n");
	FlushPoC_DcacheRegion(region, VENUS_REGION);    /* (lines of it left in a cache by whatever ran before: gone, not later over ours) */
	__builtin_arm_dsb(0xf);
	for (uint32_t at = 0; at < VENUS_REGION; at += 4) {
		wr(region + at, 0);
	}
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
			say("venus: %s missing or short (%llu of %u bytes)\n", name, got, segment.file_size);
			return;
		}
		for (uint32_t at = 0; at < segment.file_size; at += 4) {        /* (mapped as a device's: whole words) */
			uint32_t word = 0;

			memcpy(&word, data + at, segment.file_size - at < 4 ? segment.file_size - at : 4);
			wr(region + (segment.paddr - lowest) + at, word);
		}
	}
	__builtin_arm_dsb(0xf);
	FlushPoC_DcacheRegion(region, VENUS_REGION);
	__builtin_arm_dsb(0xf);
	for (uint32_t i = 0; i < count; i++) {                  /* what TrustZone will read, against the files */
		char name[24];
		uint64_t got = 0;
		const uint8_t *data;
		uint32_t differ = 0;

		mdt_segment(header, i, &segment);
		snprintf(name, sizeof(name), "venus-v1.b%02u", i);
		if (!mdt_loaded(&segment) || (data = hakios_image_file("fw", name, &got, NULL)) == NULL) {
			continue;
		}
		for (uint32_t at = 0; at + 4 <= segment.file_size; at += 4) {
			uint32_t word;

			memcpy(&word, data + at, 4);
			differ += rd(region + (segment.paddr - lowest) + at) != word;
		}
		say("venus: segment %u at +%#llx, %#x of %#x bytes (file %llu): %u words differ\n", i, segment.paddr - lowest, segment.file_size,
		    segment.memory_size, got, differ);
	}
	if (pas("authenticate and start", SCM_PAS_AUTH_AND_RESET, SCM_ONE_VALUE, PAS_VENUS, 0, &answer) == 0) {
		say("venus: THE VIDEO CORE IS STARTED WITH ITS OWN FIRMWARE\n");
	}
	/* shortcut: the header's and the place's memory stay (the place is the video core's while it runs) */
}