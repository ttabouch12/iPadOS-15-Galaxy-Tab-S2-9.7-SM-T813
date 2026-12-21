/*
 * The Wi-Fi chip of the Galaxy Tab S2 (an AR6320, that is a QCA6174, 0271:050a) on the third SDHCI controller of the MSM8976:
 * its supplies, its enable line, and SDIO's two commands for who drives it (kernel/lx/src/lx_sdio.c). Four data lines at
 * 50 MHz ("high speed"), the data by the controller's DMA through one bounce buffer. Boot-arg wifi_sdio=1.
 *
 * Lines and supplies: Samsung's msm8976-sec-gts210vewifi-eur-r02.dtsi. Registers: board/sdhci_card.h, whose functions these are
 * too (a copy of them of its own: that file keeps the controller it talks to in a variable).
 */

#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include <sys/board/lx.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>

#include "kernel.h"
#include "board.h"
#include "log.h"
#include "time.h"

HAKIOS_DEFINE_SAY(ml_get_interrupts_enabled())

extern int hakios_lx_start(void);               /* board/lx.c */
extern void hakios_wifi_join_given(void);        /* board/wifi.c */
void hakios_sdio_init(void);
int hakios_sdio_start(void);

static vm_offset_t gcc;

static inline __attribute__((unused)) uint32_t r32(vm_offset_t a) { return *(volatile uint32_t *)a; }
static inline __attribute__((unused)) void w32(vm_offset_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static inline __attribute__((unused)) uint16_t r16(vm_offset_t a) { return *(volatile uint16_t *)a; }
static inline __attribute__((unused)) void w16(vm_offset_t a, uint16_t v) { *(volatile uint16_t *)a = v; }
static inline __attribute__((unused)) uint8_t r8(vm_offset_t a) { return *(volatile uint8_t *)a; }
static inline __attribute__((unused)) void w8(vm_offset_t a, uint8_t v) { *(volatile uint8_t *)a = v; }

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "sdhci_card.h"
#pragma clang diagnostic pop

/* (the two short names are macros of the header: not while the fields are meant) */
#undef hc
#undef core
static uint32_t
status_of(struct slot *s)
{
	return r32(s->hc + 0x30);
}
static bool
map_slot(struct slot *s, uint64_t controller, uint64_t wrapper)
{
	s->hc = ml_io_map(controller, 0x200);
	s->core = ml_io_map(wrapper, 0x800);
	return s->hc != 0 && s->core != 0;
}
#define hc                      (slot->hc)
#define core                    (slot->core)

#define CARD_INTERRUPT          (1u << 8)
#define SDIO_BUFFER             (64 * 1024)     /* (the most one command moves) */

static LCK_GRP_DECLARE(sdio_lck_grp, "hakios-sdio");
static LCK_MTX_DECLARE(sdio_lock, &sdio_lck_grp);
static struct slot wifi_slot = { .name = "wifi", .clock = 0x39004, .emmc = true /* (its lines are at 1.8 V) */ };
static vm_offset_t bounce;
static bool up;

static void
pin(vm_offset_t tlmm, unsigned n, uint32_t configuration, int level)
{
	if (level >= 0) {
		w32(tlmm + n * 0x1000 + 4, level ? 2 : 0);
	}
	w32(tlmm + n * 0x1000, configuration);
}

static void
wifi_thread(void *after, __unused wait_result_t w)
{
	delay_for_interval((uint32_t)(uintptr_t)after, NSEC_PER_SEC);
	uint32_t scan = 0;
	int ret = hakios_lx_start();

	say("sdio: the Wi-Fi driver's start returns %d\n", ret);
	if (ret == 0 && !(PE_parse_boot_argn("wifi_scan", &scan, sizeof(scan)) && scan != 0)) {
		hakios_wifi_join_given();       /* fw/network of the small image, if there is one; else Settings asks */
	}
}

/* boot-arg wifi_sdio=N: the Wi-Fi driver (Linux's ath10k, kernel/lx/build10.sh) started N seconds after the kernel */
void
hakios_sdio_init(void)
{
	uint32_t after = 0;
	thread_t thread;

	if (PE_parse_boot_argn("wifi_sdio", &after, sizeof(after)) && after != 0 &&
	    kernel_thread_start(wifi_thread, (void *)(uintptr_t)after, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

/* CMD52: one byte of function F's registers. With sdio_lock held. */
static int
direct(bool write, unsigned f, unsigned address, uint8_t in, uint8_t *out)
{
	if (!command(52, (uint32_t)write << 31 | f << 28 | address << 9 | (write ? in : 0), R1, 0)) {
		return EIO;
	}
	uint32_t r = r32(RESPONSE);

	if (r & 0xcb00) {
		say("sdio: function %u, register 0x%x: refused (0x%x)\n", f, address, r);
		return EIO;
	}
	if (out != NULL) {
		*out = (uint8_t)r;
	}
	return 0;
}

int
hakios_sdio_start(void)
{
	vm_offset_t tlmm;
	uint32_t enabled = 0;
	uint8_t v = 0;
	int error = EIO;

	if (!PE_parse_boot_argn("wifi_sdio", &enabled, sizeof(enabled)) || enabled == 0) {
		return ENXIO;
	}
	lck_mtx_lock(&sdio_lock);
	if (up) {
		lck_mtx_unlock(&sdio_lock);
		return 0;
	}
	if (gcc == 0) {
		gcc = ml_io_map(0x01800000, 0x80000);
		if (!map_slot(&wifi_slot, 0x07a24900, 0x07a24000) || kmem_alloc(kernel_map, &bounce, SDIO_BUFFER, KMA_KOBJECT | KMA_DATA | KMA_ZERO, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
			bounce = 0;
		}
	}
	tlmm = ml_io_map(0x01000000, 0x80000);
	if (bounce == 0 || gcc == 0 || tlmm == 0) {
		goto out;
	}
	slot = &wifi_slot;
	pin(tlmm, 34, 1 << 9 | 3 << 6, 0);                      /* WLAN_EN low */
	pin(tlmm, 66, 1 << 9, 1);                               /* rome_vreg, then rome_vreg1p1 */
	sleep_ms(5);
	pin(tlmm, 8, 1 << 9, 1);
	sleep_ms(5);
	for (unsigned n = 39; n <= 43; n++) {
		pin(tlmm, n, 4 << 6 | 2 << 2 | 3, -1);          /* data and command: 10 mA, pulled up */
	}
	pin(tlmm, 44, 7 << 6 | 2 << 2, -1);
	sleep_ms(20);
	pin(tlmm, 34, 1 << 9 | 3 << 6, 1);
	sleep_ms(50);
	if (!controller_start()) {
		goto out;
	}
	errors_said = 0;
	if (!command(5, 0, R3, 0)) {
		say("sdio: nobody answers\n");
		goto out;
	}
	for (unsigned i = 0; i < 100 && command(5, 0x00ffff80 & r32(RESPONSE), R3, 0) && !(r32(RESPONSE) >> 31); i++) {
		sleep_ms(10);
	}
	if (!(r32(RESPONSE) >> 31) || !command(3, 0, R1, 0) || !command(7, r32(RESPONSE) & 0xffff0000, R1B, 0)) {
		say("sdio: the chip does not get ready (0x%x)\n", r32(RESPONSE));
		goto out;
	}
	/* four lines, and high speed: first in the chip, then here */
	if (direct(false, 0, 0x07, 0, &v) || direct(true, 0, 0x07, (uint8_t)((v & ~3) | 2 | 0x80), NULL) ||
	    direct(false, 0, 0x13, 0, &v) || direct(true, 0, 0x13, (uint8_t)((v & ~0xe) | 2), NULL)) {
		goto out;
	}
	w8(HOST_CONTROL, (uint8_t)(r8(HOST_CONTROL) | 2 | 4));
	if (!set_clock(1, 31, 0, 0)) {                          /* 800 MHz / 16 */
		goto out;
	}
	w32(STATUS_ENABLE, 0xffff0033 | CARD_INTERRUPT);
	say("sdio: the Wi-Fi chip is up: four lines, 50 MHz, speed register 0x%x\n", v);
	up = true;
	error = 0;
out:
	lck_mtx_unlock(&sdio_lock);
	return error;
}

int
lx_os_sdio_start(void)
{
	return hakios_sdio_start();
}

int
lx_os_sdio_byte(int write, unsigned function, unsigned address, unsigned char in, unsigned char *out)
{
	int error = ENXIO;

	lck_mtx_lock(&sdio_lock);
	if (up) {
		error = direct(write != 0, function, address, in, out);
	}
	lck_mtx_unlock(&sdio_lock);
	return error;
}

/* CMD53: LENGTH bytes, as blocks of BLOCK bytes, or (BLOCK 0, up to 512) as they are; INCREMENT: to or from a row of addresses, not one */
int
lx_os_sdio_data(int write, unsigned function, unsigned address, int increment, void *data_in, unsigned long length, unsigned block)
{
	uint8_t *data = data_in;
	uint32_t count = block != 0 ? (uint32_t)(length / block) : 1, size = block != 0 ? block : (uint32_t)length;
	uint32_t argument = (uint32_t)(write != 0) << 31 | function << 28 | (uint32_t)(block != 0) << 27 | (uint32_t)(increment != 0) << 26 |
	    address << 9 | (block != 0 ? count : size & 0x1ff);
	int error = EIO;

	if (length == 0 || length > SDIO_BUFFER || (block != 0 && (length % block != 0 || count > 511)) || (block == 0 && length > 512) || address > 0x1ffff) {
		say("sdio: %lu bytes at 0x%x in blocks of %u: not possible\n", length, address, block);
		return EINVAL;
	}
	lck_mtx_lock(&sdio_lock);
	if (!up) {
		error = ENXIO;
		goto out;
	}
	if (write) {
		memcpy((void *)bounce, data, length);
	}
	if (!wait_bits(PRESENT, 3, 0, 1000000, "the lines free")) {
		goto out;
	}
	w32(BLOCK_SIZE, size | count << 16);
	if (block == 0) {
		/*
		 * Bytes (CMD53 byte mode): through the buffer port, not ADMA -- this controller's ADMA moves whole 32-bit
		 * words, and ath10k writes its messages unpadded at the end of a mailbox (11 bytes at 0x12ff5: -5, t9 21.12)
		 */
		if (!command(53, argument, R1 | DATA, write ? 0 : MODE_READ)) {
			goto out;
		}
		if (r32(RESPONSE) & 0xcb00) {
			(void)failed("refused by the chip", 53, argument);
			goto out;
		}
		if (!wait_status(write ? WRITE_READY : READ_READY, 1000000)) {
			(void)failed("the buffer port is not ready", 53, argument);
			goto out;
		}
		w32(STATUS, write ? WRITE_READY : READ_READY);
		for (unsigned long at = 0; at < length; at += 4) {
			uint32_t word = 0;

			if (write) {
				memcpy(&word, data + at, MIN(4ul, length - at));
				w32(BUFFER, word);
			} else {
				word = r32(BUFFER);
				memcpy((uint8_t *)data + at, &word, MIN(4ul, length - at));
			}
		}
		if (!wait_status(DONE_TRANSFER, 1000000)) {
			(void)failed("the transfer does not end", 53, argument);
			goto out;
		}
		w32(STATUS, ~0u);
		error = 0;
		goto out;
	}
	if (!dma_prepare((uint8_t *)bounce, (uint32_t)length) ||
	    !command(53, argument, R1 | DATA, MODE_DMA | (write ? 0 : MODE_READ) | (count > 1 ? MODE_COUNT | MODE_MANY : 0))) {
		goto out;
	}
	if (r32(RESPONSE) & 0xcb00) {
		(void)failed("refused by the chip", 53, argument);
		goto out;
	}
	if (!wait_status(DONE_TRANSFER, 1000000)) {
		(void)failed("the transfer does not end", 53, argument);
		goto out;
	}
	w32(STATUS, ~0u);
	if (!write) {
		FlushPoC_DcacheRegion(bounce, length);
		memcpy(data, (void *)bounce, length);
	}
	error = 0;
out:
	lck_mtx_unlock(&sdio_lock);
	return error;
}

/* does the chip ask to be looked at? (read, not waited for) */
int
lx_os_sdio_asks(void)
{
	return up && (status_of(&wifi_slot) & CARD_INTERRUPT) != 0;
}
