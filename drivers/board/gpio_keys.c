/*
 * The Galaxy Tab S2's four keys, as hardware buttons for /dev/hakios-touch (sys/board/input.h): home and volume up on two
 * of the SoC's pins (low: pressed), power and volume down on the PMIC, whose power-on block says in its real-time status
 * whether they are pressed (read over SPMI, through the arbiter's observer channels; nothing is ever written to the PMIC).
 * Boot-arg gpio_keys=1. Looked at 50 times a second; a change counts once two looks in a row agree.
 *
 * shortcut: the pins and the PMIC's addresses are this tablet's, here and not in the board file; move them there for a
 * second board with such keys.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/board/input.h>
#include <sys/systm.h>

#include "kernel.h"
#include "board.h"
#include "log.h"

static vm_offset_t tlmm;

/* (as in board/rmi4.c: the thread holds `busy' around what it does and begins nothing once `leaving' is set) */
static bool leaving, busy, started;

HAKIOS_DEFINE_SAY(!__atomic_load_n(&leaving, __ATOMIC_SEQ_CST) && ml_get_interrupts_enabled())

#include "mmio.h"
#include "time.h"

#define HAKIOS_TLMM             tlmm
#include "tlmm.h"

#define POLL_MS                 20
#define PIN_VOLUME_UP           113
#define PIN_HOME                114
#define SPMI_CORE               0x0200f000UL    /* the arbiter: which channel is which slave's peripheral, from + 0x800 */
#define SPMI_OBSERVER           0x02c00000UL    /* ... its channels for reading, 0x8000 apart */
#define PON_PERIPHERAL          0x008           /* slave 0, peripheral 8: the PMIC's power-on block */
#define PON_STATUS              0x10            /* its real-time status: bit 0 the power key, bit 1 volume down */
#define PMIC_FAILURES           10

static const struct { uint32_t button; const char *name; } keys[] = {
	{ HAKIOS_BUTTON_VOLUME_UP, "volume up" }, { HAKIOS_BUTTON_HOME, "home" },
	{ HAKIOS_BUTTON_LOCK, "power" }, { HAKIOS_BUTTON_VOLUME_DOWN, "volume down" },
};

static vm_offset_t pmic;                /* the power-on block's observer channel; 0: not there, or given up */

static void
pmic_find(void)
{
	vm_offset_t core = ml_io_map(SPMI_CORE, 0x1000);

	for (unsigned channel = 0; core != 0 && channel < 512; channel++) {
		if ((rd(core + 0x800 + 4 * channel) >> 8 & 0xfff) == PON_PERIPHERAL) {
			pmic = ml_io_map(SPMI_OBSERVER + 0x8000UL * channel, 0x1000);
			return;
		}
	}
	say("keys: no SPMI channel of the PMIC's power-on block: no power and volume down keys\n");
}

/* bits 0 and 1 as PON_STATUS; -1: not read */
static int
pmic_keys(void)
{
	wr(pmic, 1u << 27 | PON_STATUS << 4);           /* a read of one byte */
	for (unsigned i = 0; i < 1000; i++) {
		uint32_t status = rd(pmic + 0x08);

		if (status & 1) {
			return status & 0xe ? -1 : (int)(rd(pmic + 0x18) & 3);
		}
		spin_us(1);
	}
	return -1;
}

static bool
begin(void)
{
	__atomic_store_n(&busy, true, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&leaving, __ATOMIC_SEQ_CST)) {
		__atomic_store_n(&busy, false, __ATOMIC_SEQ_CST);
		return false;
	}
	return true;
}

static void
gpio_keys_thread(__unused void *parameter, __unused wait_result_t result)
{
	uint32_t said = 0, before = 0;          /* a bit for each of keys[] that is pressed */
	unsigned failures = 0;

	tlmm = ml_io_map(hakios_board()->pins.tlmm, TLMM_SIZE);
	if (tlmm == 0) {
		say("keys: the pins could not be mapped\n");
		thread_terminate(current_thread());
		return;
	}
	gpio_configure(PIN_VOLUME_UP, 0, PULL_UP, 2, false);
	gpio_configure(PIN_HOME, 0, PULL_UP, 2, false);
	pmic_find();
	sleep_ms(POLL_MS);
	say("keys: ready: home, volume up%s\n", pmic != 0 ? ", power, volume down" : "");
	while (begin()) {
		uint32_t now = (uint32_t)!gpio_get(PIN_VOLUME_UP) | (uint32_t)!gpio_get(PIN_HOME) << 1;
		int more = pmic != 0 ? pmic_keys() : 0;

		if (more >= 0) {
			now |= (uint32_t)more << 2;
			failures = 0;
		} else {
			now |= before & 0xc;
			if (++failures == PMIC_FAILURES) {
				say("keys: the PMIC does not answer: no power and volume down keys\n");
				pmic = 0;
			}
		}
		for (unsigned i = 0; now == before && i < sizeof(keys) / sizeof(keys[0]); i++) {
			bool down = now >> i & 1;

			if (down != (said >> i & 1)) {
				said ^= 1u << i;
				say("keys: %s %s\n", keys[i].name, down ? "down" : "up");
				hakios_touch_post(down ? HAKIOS_BUTTON_DOWN : HAKIOS_BUTTON_UP, keys[i].button, 0, 0);
			}
		}
		before = now;
		__atomic_store_n(&busy, false, __ATOMIC_SEQ_CST);
		sleep_ms(POLL_MS);
	}
	thread_terminate(current_thread());
}

void
hakios_gpio_keys_init(void)
{
	int32_t enabled = 0;
	thread_t thread;

	/* (the addresses above are this SoC's alone: not on another board, whatever the boot-arg says) */
	if (!PE_parse_boot_argn("gpio_keys", &enabled, sizeof(enabled)) || enabled != 1 || !hakios_board_has(HAKIOS_HAS_GPIO_KEYS)) {
		return;
	}
	__atomic_store_n(&started, true, __ATOMIC_SEQ_CST);
	if (kernel_thread_start(gpio_keys_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	} else {
		__atomic_store_n(&started, false, __ATOMIC_SEQ_CST);
		say("keys: cannot start the thread\n");
	}
}

/* At the run's end: no more polling. Nothing to power off. */
void
hakios_gpio_keys_quiesce(void)
{
	if (!__atomic_load_n(&started, __ATOMIC_SEQ_CST)) {
		return;
	}
	__atomic_store_n(&leaving, true, __ATOMIC_SEQ_CST);
	for (unsigned i = 0; i < 100 && __atomic_load_n(&busy, __ATOMIC_SEQ_CST); i++) {
		spin_us(1000);
	}
}
