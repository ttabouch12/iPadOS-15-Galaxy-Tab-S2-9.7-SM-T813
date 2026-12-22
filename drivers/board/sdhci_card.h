/*
 * A card behind one of the two SDHCI controllers of an MSM8976 that board/sdhci.c drives: the tablet's own storage (an
 * eMMC, 8 bits wide, on the first) or a microSD card (SDHC, SDXC, 4 bits wide, on the second). Polled, the data
 * by the controller's own DMA (ADMA2), at 50 MHz ("high speed"). Included by board/sdhci.c.
 *
 * The microSD card's two supplies and its power cycle are the boot shim's (arch/arm64/boot/t813-shim/shim.c, sd_power()): the
 * card must come here freshly powered, as one that was switched to 1.8 V signals stays so until it loses its power.
 *
 * Registers: the SD Host Controller specification 3.0; the wrapper's and the clock's, Linux's sdhci-msm.c and
 * gcc-msm8976.c. (Through the controller's buffer, word by word, a read came to 1.3 MB/s: a
 * register costs 3 us on this bus.) shortcut: 50 MHz, some 20 MB/s, for the microSD card; SDR104 when that is
 * too slow. The eMMC runs at 178 MHz (emmc_fast()).
 */

struct slot {
	const char *name;
	vm_offset_t hc, core;           /* the controller's registers, and the wrapper's */
	uint32_t clock;                 /* its root clock generator in the GCC */
	bool emmc;
	uint32_t address;               /* where the card's own number goes in an argument */
	uint64_t first, sectors;        /* what is offered of it: all of a microSD card, one partition of the eMMC */
	bool started, ready;
};
static struct slot *slot;               /* the one being talked to: under board/sdhci.c's lock */
#define hc                      (slot->hc)
#define core                    (slot->core)

/* the clock: the slot's root clock generator and its two branches, in the GCC */
#define RCG_COMMAND             (gcc + slot->clock)     /* then configuration, M, N, D */
#define BRANCH_APPS             (gcc + slot->clock + 0x14)
#define BRANCH_AHB              (gcc + slot->clock + 0x18)
#define SDC2_PADS               0x109000                /* in the TLMM: pulls and drive strengths of the card's lines */

#define BLOCK_SIZE              (hc + 0x04)             /* (with the block count above it) */
#define ARGUMENT                (hc + 0x08)
#define TRANSFER_AND_COMMAND    (hc + 0x0c)
#define RESPONSE                (hc + 0x10)
#define BUFFER                  (hc + 0x20)
#define PRESENT                 (hc + 0x24)
#define HOST_CONTROL            (hc + 0x28)
#define POWER_CONTROL           (hc + 0x29)
#define CLOCK_CONTROL           (hc + 0x2c)
#define TIMEOUT_CONTROL         (hc + 0x2e)
#define SOFTWARE_RESET          (hc + 0x2f)
#define STATUS                  (hc + 0x30)
#define STATUS_ENABLE           (hc + 0x34)
#define SIGNAL_ENABLE           (hc + 0x38)

#define DONE_COMMAND            (1u << 0)
#define DONE_TRANSFER           (1u << 1)
#define WRITE_READY             (1u << 4)
#define READ_READY              (1u << 5)
#define ERROR                   (1u << 15)

/* a command's response, as COMMAND wants it said */
#define R_NONE                  0x00
#define R1                      0x1a            /* (R6, R7 likewise) */
#define R1B                     0x1b
#define R2                      0x09
#define R3                      0x02
#define DATA                    0x20

#define MODE_DMA                (1u << 0)
#define MODE_COUNT              (1u << 1)
#define MODE_AUTO_STOP          (1u << 2)
#define MODE_READ               (1u << 4)
#define MODE_MANY               (1u << 5)

static bool
wait_bits(vm_offset_t reg, uint32_t mask, uint32_t wanted, uint32_t us, const char *what)
{
	uint64_t until = now_us() + us;

	while ((r32(reg) & mask) != wanted) {
		if (now_us() > until) {
			say("sd: %s: not within %u us (0x%x)\n", what, us, r32(reg));
			return false;
		}
	}
	return true;
}

/* the reset of the command's and the data's halves (6), or of all (1) */
static bool
reset(uint8_t which)
{
	w8(SOFTWARE_RESET, which);
	return wait_bits(hc + 0x2c, (uint32_t)which << 24, 0, 100000, "the controller's reset");
}

/* The wrapper asks for leave at each change of the power or the signals' voltage, and waits for the answer. */
static void
answer_power(void)
{
	uint32_t asked = 0;

	for (unsigned i = 0; i < 500 && (asked = r32(core + 0xdc) & 0xf) == 0; i++) {
		spin_us(10);
	}
	for (unsigned i = 0; i < 10 && (r32(core + 0xdc) & asked) != 0; i++) {
		w32(core + 0xe4, asked);
		spin_us(10);
	}
	if (asked != 0) {
		w32(core + 0xe8, (asked & 3 ? 1 | 4 : 0) | (asked & 0xc ? 4 : 0));
	}
}

/* the root clock: SOURCE (0: 19.2 MHz, 1: 800 MHz) / ((DIVIDER + 1) / 2) * M / N; with the card's clock stopped meanwhile */
static bool
set_clock(uint32_t source, uint32_t divider, uint32_t m, uint32_t n)
{
	w16(CLOCK_CONTROL, 0);
	w32(RCG_COMMAND + 8, m);
	w32(RCG_COMMAND + 12, n != 0 ? ~(n - m) : 0);
	w32(RCG_COMMAND + 16, n != 0 ? ~n : 0);
	w32(RCG_COMMAND + 4, divider | source << 8 | (n != 0 ? 2u << 12 : 0));
	w32(RCG_COMMAND, r32(RCG_COMMAND) | 1);
	if (!wait_bits(RCG_COMMAND, 1, 0, 10000, "the clock's change")) {
		return false;
	}
	w16(CLOCK_CONTROL, 1);
	if (!wait_bits(CLOCK_CONTROL, 2, 2, 100000, "the controller's clock")) {
		return false;
	}
	w16(CLOCK_CONTROL, 5);
	spin_us(200);
	return true;
}

static unsigned errors_said;
static bool errors_expected;            /* (while the reading point is looked for) */

static bool
failed(const char *what, uint32_t index, uint32_t argument)
{
	if (!errors_expected && errors_said++ < 12) {
		say("sd: %s: command %u (0x%x): %s: status 0x%x, present 0x%x\n", slot->name, index, argument, what, r32(STATUS), r32(PRESENT));
	}
	(void)reset(6);
	w32(STATUS, ~0u);
	return false;
}

/* until one of WANTED or an error */
static bool
wait_status(uint32_t wanted, uint32_t us)
{
	uint64_t until = now_us() + us;
	uint32_t status;

	while (((status = r32(STATUS)) & (wanted | ERROR)) == 0) {
		if (now_us() > until) {
			return false;
		}
	}
	return (status & ERROR) == 0;
}

static bool
command(uint32_t index, uint32_t argument, uint32_t response, uint32_t mode)
{
	uint32_t busy = 1 | (response & DATA || response == R1B ? 2 : 0);

	if (!wait_bits(PRESENT, busy, 0, 1000000, "the lines free")) {
		return failed("not sent", index, argument);
	}
	w32(STATUS, ~0u);
	w32(ARGUMENT, argument);
	w32(TRANSFER_AND_COMMAND, mode | (index << 8 | response) << 16);
	if (!wait_status(DONE_COMMAND, 500000)) {
		return failed("not answered", index, argument);
	}
	if (response == R1B && !wait_status(DONE_TRANSFER, 1000000)) {
		return failed("busy for too long", index, argument);
	}
	return true;
}

/*
 * The DMA's list of where the data lies, a piece for each page of it (ADMA2: attributes and length, address). The
 * controller does not see the caches: what it is to read is written back first, and what it wrote is read from memory.
 */
#define PIECES                  33
struct piece { uint32_t what, address; };
static struct piece pieces[PIECES] __attribute__((aligned(64)));
extern void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);      /* osfmk/arm64/caches_asm.s */

static bool
dma_prepare(uint8_t *data, uint32_t bytes)
{
	unsigned n = 0;

	for (uint32_t done = 0, length; done < bytes; done += length, n++) {
		vm_offset_t at = (vm_offset_t)data + done;
		uint64_t physical = kvtophys(at);

		length = MIN(bytes - done, 4096 - (uint32_t)(at & 4095));
		if (physical == 0 || physical >> 32 != 0 || n == PIECES) {
			return false;
		}
		pieces[n].what = length << 16 | 0x21 | (done + length == bytes ? 2 : 0);        /* valid, a transfer; the last */
		pieces[n].address = (uint32_t)physical;
	}
	FlushPoC_DcacheRegion((vm_offset_t)pieces, sizeof(pieces));
	FlushPoC_DcacheRegion((vm_offset_t)data, bytes);
	w32(hc + 0x58, (uint32_t)kvtophys((vm_offset_t)pieces));
	w32(hc + 0x5c, 0);
	w8(HOST_CONTROL, (uint8_t)((r8(HOST_CONTROL) & ~0x18) | 2 << 3));
	return true;
}

/* COUNT blocks of SIZE bytes, read or written by command INDEX */
static bool
transfer(uint32_t index, uint32_t argument, uint8_t *data, uint32_t size, uint32_t count, bool write)
{
	uint32_t mode = write ? 0 : MODE_READ;

	if (count > 1) {
		mode |= MODE_COUNT | MODE_AUTO_STOP | MODE_MANY;
	}
	if (!wait_bits(PRESENT, 3, 0, 1000000, "the lines free")) {
		return failed("not sent", index, argument);
	}
	w32(BLOCK_SIZE, size | count << 16);
	if (size == 512 && ((vm_offset_t)data & 63) == 0 && dma_prepare(data, size * count)) {
		if (!command(index, argument, R1 | DATA, mode | MODE_DMA)) {
			return false;
		}
		if (!wait_status(DONE_TRANSFER, 2000000)) {
			return failed("the transfer does not end", index, argument);
		}
		w32(STATUS, ~0u);
		if (!write) {
			FlushPoC_DcacheRegion((vm_offset_t)data, size * count);
		}
		return true;
	}
	if (!command(index, argument, R1 | DATA, mode)) {
		return false;
	}
	for (uint32_t block = 0; block < count; block++) {
		uint32_t ready = write ? WRITE_READY : READ_READY;

		if (!wait_status(ready, 1000000)) {
			return failed("no data", index, argument);
		}
		w32(STATUS, ready);
		for (uint32_t i = 0; i < size; i += 4, data += 4) {
			uint32_t word;

			if (write) {
				__builtin_memcpy(&word, data, 4);
				w32(BUFFER, word);
			} else {
				word = r32(BUFFER);
				__builtin_memcpy(data, &word, 4);
			}
		}
	}
	if (!wait_status(DONE_TRANSFER, 2000000)) {
		return failed("the transfer does not end", index, argument);
	}
	w32(STATUS, ~0u);
	return true;
}

static bool
app_command(uint32_t index, uint32_t argument, uint32_t response)
{
	return command(55, slot->address, R1, 0) && command(index, argument, response, 0);
}

/* the controller alone, the card's clock at 400 kHz */
static bool
controller_start(void)
{
	w32(BRANCH_AHB, r32(BRANCH_AHB) | 1);
	w32(BRANCH_APPS, r32(BRANCH_APPS) | 1);
	if (!wait_bits(BRANCH_AHB, 1u << 31, 0, 10000, "the bus clock")) {
		return false;
	}
	w32(core + 0x78, r32(core + 0x78) | 1 | 1u << 13);      /* the standard's registers, not the wrapper's older ones */
	if (!reset(1)) {
		return false;
	}
	answer_power();
	/* the vendor's register as after power-on; the pads at 3 V, or the eMMC's 1.8 V */
	w32(hc + 0x10c, 0xa9c | 1u << 15 | (slot->emmc ? 1u << 16 : 0));
	w32(hc + 0x100, r32(hc + 0x100) | 1u << 30);            /* the delay line (for 100 MHz and more) off */
	w32(hc + 0x100, r32(hc + 0x100) | 1u << 29);
	w8(POWER_CONTROL, slot->emmc ? 0x0b : 0x0d);            /* on, at 1.8 V or 3.0 V */
	answer_power();
	w8(TIMEOUT_CONTROL, 0x0e);
	w32(STATUS, ~0u);
	w32(STATUS_ENABLE, 0xffff0033);
	w32(SIGNAL_ENABLE, 0);
	w8(HOST_CONTROL, 0);
	if (!set_clock(0, 23, 1, 4)) {                          /* 400 kHz */
		return false;
	}
	sleep_ms(5);
	(void)command(0, 0, R_NONE, 0);
	sleep_ms(2);
	return true;
}

/*
 * The eMMC. Besides its resets and reads it is sent two SWITCH commands, for its bus's width and speed (EXT_CSD 183 and
 * 185: lost with its power, nothing is stored), and writes inside the one partition that is this port's (card_io()).
 */
static bool
emmc_switch(uint32_t index, uint32_t value)
{
	return command(6, 3u << 24 | index << 16 | value << 8, R1B, 0) && command(13, slot->address, R1, 0) &&
	       !(r32(RESPONSE) & 1u << 7);
}

/*
 * HS200: 178 MHz, eight bits. What comes back arrives at a moment of its own within a clock, so the controller's delay line
 * is run and a known block (CMD21) read at each of its 16 points; the middle of the longest stretch that reads is taken
 * (Linux's sdhci-msm.c: msm_init_cm_dll, msm_config_cm_dll_phase). Anything that does not work: 50 MHz as before.
 */
#define DLL_CONFIG              (hc + 0x100)
#define DLL_STATUS              (hc + 0x108)
#define DLL_CONFIG_2            (hc + 0x1b4)
#define DLL(bit)                (1u << (bit))

static void
dll(uint32_t clear, uint32_t set)
{
	w32(DLL_CONFIG, (r32(DLL_CONFIG) & ~clear) | set);
}

static bool
dll_start(void)
{
	const bool newer = (r32(core + 0x50) >> 28) == 1 && (r32(core + 0x50) & 0xffff) >= 0x42;

	w32(hc + 0x10c, r32(hc + 0x10c) & ~DLL(1));             /* no saving of the clock meanwhile */
	if (newer) {
		dll(DLL(18), 0);
		w32(DLL_CONFIG_2, r32(DLL_CONFIG_2) | DLL(21));
	}
	dll(0, DLL(30));
	dll(0, DLL(29));
	dll(7u << 24, 6u << 24);                                /* (175 to 187 MHz) */
	if (newer) {
		uint32_t cycles = r32(DLL_CONFIG_2) & DLL(18) ? 74 : 37;       /* 178 MHz * 8, or 4, / 19.2 MHz */

		spin_us(5);
		w32(DLL_CONFIG_2, (r32(DLL_CONFIG_2) & ~(0xffu << 10)) | cycles << 10);
		spin_us(5);
	}
	dll(DLL(30), 0);
	dll(DLL(29), 0);
	if (newer) {
		dll(7u << 24, 6u << 24);
		w32(DLL_CONFIG_2, r32(DLL_CONFIG_2) & ~DLL(21));
	}
	dll(0, DLL(16));
	dll(0, DLL(18));
	for (unsigned i = 0; i < 100; i++) {
		if (r32(DLL_STATUS) & DLL(7)) {
			return true;
		}
		spin_us(1);
	}
	say("sd: the delay line does not lock (0x%x, version 0x%x)\n", r32(DLL_STATUS), r32(core + 0x50));
	return false;
}

static void
dll_point(unsigned point)
{
	static const uint8_t grey[16] = { 0, 1, 3, 2, 6, 7, 5, 4, 12, 13, 15, 14, 10, 11, 9, 8 };

	dll(DLL(17) | DLL(18), 0);
	dll(0, DLL(19) | DLL(16));
	spin_us(5);
	dll(0xfu << 20, (uint32_t)grey[point] << 20);
	dll(0, DLL(18));
	spin_us(5);
	dll(0, DLL(17));
	dll(DLL(19), 0);
}

static bool
emmc_fast(const uint8_t *known)
{
	static uint8_t block[512] __attribute__((aligned(64)));
	uint32_t good = 0;
	unsigned best = 0, best_length = 0;

	if (!(known[196] & 0x10) || !emmc_switch(183, 2) || !emmc_switch(185, 2)) {
		return false;                   /* (EXT_CSD's DEVICE_TYPE: HS200 at 1.8 V) */
	}
	w8(HOST_CONTROL, 0x20 | 4);
	w16(hc + 0x3e, (uint16_t)((r16(hc + 0x3e) & ~7) | 3 | 8));     /* SDR104's timing; 1.8 V */
	answer_power();
	answer_power();
	if (!set_clock(1, 8, 0, 0) || !dll_start()) {
		return false;
	}
	errors_expected = true;
	for (unsigned point = 0; point < 16; point++) {
		unsigned ok = 0;

		dll_point(point);
		while (ok < 3 && transfer(21, 0, block, 128, 1, false) && block[0] == 0xff && block[1] == 0xff) {
			ok++;
		}
		if (ok == 3) {
			good |= 1u << point;
		} else {
			(void)command(13, slot->address, R1, 0);
		}
	}
	for (unsigned from = 0; from < 16; from++) {            /* (a stretch may go on from the last point to the first) */
		unsigned n = 0;

		while (n < 16 && good >> ((from + n) & 15) & 1) {
			n++;
		}
		if (n > best_length) {
			best_length = n;
			best = from;
		}
	}
	if (best_length >= 4) {
		dll_point((best + best_length / 2) & 15);
		for (unsigned i = 0; i < 64 && best_length != 0; i++) {
			if (!transfer(8, 0, block, 512, 1, false) || block[212] != known[212] || block[213] != known[213] ||
			    block[196] != known[196]) {
				best_length = 0;
			}
		}
	}
	if (best_length >= 4) {
		/* writing as well: 32 KB, eight times, at the very end of the one partition that is this port's */
		static uint8_t page[32768] __attribute__((aligned(4096)));
		uint64_t first = 0, count = 0;

		if (!PE_parse_boot_argn("emmc_first", &first, sizeof(first)) || !PE_parse_boot_argn("emmc_sectors", &count, sizeof(count)) ||
		    count < 65536) {
			best_length = 0;
		}
		for (unsigned i = 0; i < 8 && best_length != 0; i++) {
			const uint32_t at = (uint32_t)(first + count - 128), seed = 0x9e3779b9u * (i + 1) + (uint32_t)now_us();
			uint32_t *words = (uint32_t *)page;

			for (unsigned k = 0; k < sizeof(page) / 4; k++) {
				words[k] = k % 8 < 4 ? seed * (k + 1) : (k & 1 ? 0 : ~0u);
			}
			if (!transfer(25, at, page, 512, 64, true)) {
				best_length = 0;
				break;
			}
			bzero(page, sizeof(page));
			if (!transfer(18, at, page, 512, 64, false)) {
				best_length = 0;
				break;
			}
			for (unsigned k = 0; k < sizeof(page) / 4; k++) {
				if (words[k] != (k % 8 < 4 ? seed * (k + 1) : (k & 1 ? 0 : ~0u))) {
					best_length = 0;
					break;
				}
			}
		}
	}
	if (best_length >= 4) {
		/* writing as well: 32 KB, eight times, at the very end of the one partition that is this port's */
		static uint8_t page[32768] __attribute__((aligned(4096)));
		uint64_t first = 0, count = 0;

		if (!PE_parse_boot_argn("emmc_first", &first, sizeof(first)) || !PE_parse_boot_argn("emmc_sectors", &count, sizeof(count)) ||
		    count < 65536) {
			best_length = 0;
		}
		for (unsigned i = 0; i < 8 && best_length != 0; i++) {
			const uint32_t at = (uint32_t)(first + count - 128), seed = 0x9e3779b9u * (i + 1) + (uint32_t)now_us();
			uint32_t *words = (uint32_t *)page;

			for (unsigned k = 0; k < sizeof(page) / 4; k++) {
				words[k] = k % 8 < 4 ? seed * (k + 1) : (k & 1 ? 0 : ~0u);
			}
			if (!transfer(25, at, page, 512, 64, true)) {
				best_length = 0;
				break;
			}
			bzero(page, sizeof(page));
			if (!transfer(18, at, page, 512, 64, false)) {
				best_length = 0;
				break;
			}
			for (unsigned k = 0; k < sizeof(page) / 4; k++) {
				if (words[k] != (k % 8 < 4 ? seed * (k + 1) : (k & 1 ? 0 : ~0u))) {
					best_length = 0;
					break;
				}
			}
		}
	}
	errors_expected = false;
	say("sd: eMMC at 178 MHz: points that read 0x%x, taken %u of %u%s\n", good, (best + best_length / 2) & 15, best_length,
	    best_length >= 4 ? "" : ": NOT USED");
	return best_length >= 4;
}

static bool
emmc_start(uint64_t *sectors)
{
	static uint8_t ext_csd[512] __attribute__((aligned(64)));
	uint64_t until = now_us() + 1500000;

	do {
		if (now_us() > until || !command(1, 0x40ff8080, R3, 0)) {
			say("sd: the eMMC does not come out of its reset\n");
			return false;
		}
		sleep_ms(10);
	} while (!(r32(RESPONSE) >> 31));
	slot->address = 1u << 16;
	if (!command(2, 0, R2, 0) || !command(3, slot->address, R1, 0) || !command(7, slot->address, R1, 0)) {
		return false;
	}
	if (!set_clock(1, 31, 1, 2) || !transfer(8, 0, ext_csd, 512, 1, false)) {       /* 25 MHz */
		return false;
	}
	*sectors = ext_csd[212] | ext_csd[213] << 8 | ext_csd[214] << 16 | (uint64_t)ext_csd[215] << 24;
	uint32_t fast = 1;

	PE_parse_boot_argn("emmc_fast", &fast, sizeof(fast));
	if (fast != 0) {
		if (emmc_fast(ext_csd)) {
			goto ready;
		}
		w16(hc + 0x3e, (uint16_t)((r16(hc + 0x3e) & ~7) | 8));
		dll(DLL(16) | DLL(17) | DLL(18), DLL(30) | DLL(29));
		if (!set_clock(1, 31, 1, 2)) {
			return false;
		}
	}
	if (emmc_switch(185, 1) && emmc_switch(183, 2)) {       /* high speed, 8 bits */
		w8(HOST_CONTROL, 0x20 | 4);
		if (!set_clock(1, 31, 0, 0)) {                  /* 50 MHz */
			return false;
		}
	} else {
		say("sd: the eMMC stays slow\n");
	}
 ready:
 ready:
	say("sd: eMMC, %llu sectors (%llu MB), revision %u\n", *sectors, *sectors >> 11, ext_csd[192]);
	return true;
}

static bool
sd_card_start(uint64_t *sectors)
{
	static uint8_t function[64];
	uint64_t until;
	uint32_t ocr;

	if (!command(8, 0x1aa, R1, 0) || (r32(RESPONSE) & 0xfff) != 0x1aa) {
		say("sd: no card, or one of before 2006 (0x%x)\n", r32(RESPONSE));
		return false;
	}
	slot->address = 0;
	until = now_us() + 1500000;
	do {
		if (now_us() > until || !app_command(41, 0x40ff8000, R3)) {
			say("sd: the card does not come out of its reset\n");
			return false;
		}
		ocr = r32(RESPONSE);
		sleep_ms(10);
	} while (!(ocr >> 31));
	if (!(ocr >> 30 & 1)) {
		say("sd: a card of 2 GB or less: not read by this driver\n");
		return false;
	}
	if (!command(2, 0, R2, 0) || !command(3, 0, R1, 0)) {
		return false;
	}
	slot->address = r32(RESPONSE) & 0xffff0000;
	if (!command(9, slot->address, R2, 0)) {
		return false;
	}
	*sectors = (uint64_t)((r32(RESPONSE + 4) >> 8 & 0x3fffff) + 1) * 1024;
	if (!command(7, slot->address, R1B, 0) || !app_command(6, 2, R1)) {      /* selected; 4 bits wide */
		return false;
	}
	w8(HOST_CONTROL, 2);
	if (!set_clock(1, 31, 1, 2)) {                          /* 25 MHz */
		return false;
	}
	if (transfer(6, 0x80fffff1, function, sizeof(function), 1, false) && (function[16] & 0xf) == 1) {
		w8(HOST_CONTROL, 2 | 4);
		if (!set_clock(1, 31, 0, 0)) {                  /* 50 MHz */
			return false;
		}
	} else {
		say("sd: the card stays at 25 MHz\n");
	}
	say("sd: card 0x%x, %llu sectors (%llu MB)\n", slot->address >> 16, *sectors, *sectors >> 11);
	return true;
}

/* The controller and the card brought up; its size, in sectors of 512 bytes. */
static bool
card_start(uint64_t *sectors)
{
	return controller_start() && (slot->emmc ? emmc_start(sectors) : sd_card_start(sectors));
}

/* 1 to 128 sectors of what the slot offers, and of nothing else; tried three times */
static bool
card_io(uint64_t sector, void *data, uint32_t count, bool write)
{
	uint32_t index = (write ? 24 : 17) + (count > 1);

	if (count == 0 || count > 128 || sector >= slot->sectors || count > slot->sectors - sector) {
		return false;
	}
	sector += slot->first;
	for (unsigned tries = 0; tries < 3; tries++) {
		if (transfer(index, (uint32_t)sector, data, 512, count, write)) {
			return true;
		}
		(void)command(12, 0, R1B, 0);           /* (a transfer broken off leaves the card in it) */
	}
	return false;
}