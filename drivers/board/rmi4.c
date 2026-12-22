/*
 * A touch screen on I2C: a Synaptics RMI4 controller with 2D sensor function F12 (the Galaxy Tab S2's S5807), as a
 * source of touches for /dev/hakios-touch (sys/board/input.h). Where the chip is, its address, its interrupt and the
 * two pins that power it, how many fingers are read and the largest coordinates are the board's touch-i2c { }
 * (board/board.h), on a board that lists "touch-rmi4".
 *
 * The registers and the order of the power-on were verified on an SM-T813 outside this kernel (the touch probe in
 * arch/arm64/boot/t813-shim/shim.c).
 *
 *   I2C        done by hand (board/i2c_gpio.h) on the board's two pins: nobody else is on this bus, so the pins stay
 *              this driver's while the chip is powered, both lines let go between transactions. (Given back after each
 *              one, as board/ft5x06.c does, they would be pulled down: LK leaves them so, the chip being off.)
 *   interrupt  low while the chip has a report: looked at 125 times a second; the interrupt status read clears it
 *   power      analog_enable high, 500 us, io_enable high, 200 ms. Without the second the chip's pins hold the bus and
 *              the interrupt line low. There is no reset pin.
 *
 * Nothing is written into the chip but the page select (0xff).
 *
 *   touchscreen=1   the chip powered and identified, its reports read and its touches posted
 *   touchscreen=-1  powered and identified, then powered off
 *   touch_flip=N    bit 0 mirrors the touches left to right, bit 1 top to bottom
 *   rmi4_trace=1    the first 40 touches' positions as the controller gives them, in the log
 *
 * shortcut: a report costs some 0.1 ms of a spinning core per byte (8 a finger); write a BLSP I2C driver if touches
 * take too much of the processor.
 */
#include <kern/startup.h>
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

/*
 * The thread and the run's end (hakios_rmi4_quiesce()): the thread holds `busy' around everything it does with the
 * chip and begins nothing once `leaving' is set.
 */
static bool leaving, busy, started;

HAKIOS_DEFINE_SAY(!__atomic_load_n(&leaving, __ATOMIC_SEQ_CST) && ml_get_interrupts_enabled())

#include "mmio.h"
#include "time.h"

#define wait_ms(ms)             hakios_wait_ms((ms), __atomic_load_n(&leaving, __ATOMIC_SEQ_CST))

#define POLL_MS                 8       /* the interrupt line is looked at 125 times a second */
#define IDLE_LOOKS              8       /* ... and the chip asked on every eighth look whatever the line says */
#define MAX_FINGERS             10
#define FINGER_BYTES            8       /* type, x low, x high, y low, y high, z, width x, width y */
#define TRIES                   3       /* of a transfer that is not acknowledged */
#define TROUBLE_LOOKS           50      /* so many failed looks in a row: the chip is given up */

#define HAKIOS_TLMM             tlmm
#include "tlmm.h"
#include "i2c_gpio.h"

#define WIRED                   (&hakios_board()->touch_i2c)
#define PIN_INT                 ((unsigned)WIRED->interrupt)

/* ---- the bus ------------------------------------------------------------------------------------------- */

static struct i2c_gpio bus;             /* with the two pins as they were before the chip was powered */

static bool
regs_read(uint8_t reg, uint8_t *values, unsigned count)
{
	for (unsigned i = 0; i < TRIES; i++) {
		if (i2c_gpio_read_regs(&bus, WIRED->address, reg, values, count)) {
			return true;
		}
	}
	return false;
}

static uint8_t page_selected;

static bool
select_page(uint8_t page)
{
	if (page == page_selected) {
		return true;
	}
	for (unsigned i = 0; i < TRIES; i++) {
		if (i2c_gpio_write_regs(&bus, WIRED->address, 0xff, &page, 1)) {
			page_selected = page;
			return true;
		}
	}
	return false;
}

/* ---- power --------------------------------------------------------------------------------------------- */

static bool powered;

static void
power_on(void)
{
	say("rmi4: power on: analog gpio%d, I/O gpio%d\n", WIRED->analog_enable, WIRED->io_enable);
	bus.found_cfg[0] = rd(GPIO_CFG(bus.sda));
	bus.found_cfg[1] = rd(GPIO_CFG(bus.scl));
	bus.found_io[0] = rd(GPIO_IO(bus.sda));
	bus.found_io[1] = rd(GPIO_IO(bus.scl));
	__atomic_store_n(&powered, true, __ATOMIC_SEQ_CST);
	if (WIRED->analog_enable >= 0) {
		gpio_output((unsigned)WIRED->analog_enable, true, PULL_NONE, 6);
		spin_us(500);
	}
	if (WIRED->io_enable >= 0) {
		gpio_output((unsigned)WIRED->io_enable, true, PULL_NONE, 6);
	}
	gpio_configure(PIN_INT, 0, PULL_UP, 6, false);
	i2c_gpio_line(bus.sda, true);
	i2c_gpio_line(bus.scl, true);
	wait_ms(200);
}

static void
power_off(void)
{
	if (!__atomic_exchange_n(&powered, false, __ATOMIC_SEQ_CST)) {
		return;
	}
	if (WIRED->io_enable >= 0) {
		gpio_output((unsigned)WIRED->io_enable, false, PULL_NONE, 2);
	}
	if (WIRED->analog_enable >= 0) {
		gpio_output((unsigned)WIRED->analog_enable, false, PULL_NONE, 2);
	}
	i2c_gpio_give_back(&bus);
}

/* ---- the chip's functions (the page description table) --------------------------------------------------- */

static struct { bool there; uint8_t page, query, data; } f01, f12;

static bool
identify(void)
{
	uint8_t entry[6], id[11] = { 0 };

	if (!i2c_gpio_level(bus.sda) || !i2c_gpio_level(bus.scl)) {
		say("rmi4: the I2C bus is not at rest: data %u, clock %u\n", i2c_gpio_level(bus.sda), i2c_gpio_level(bus.scl));
		return false;
	}
	page_selected = 0xff;           /* (not known: none of 0 to 3) */
	for (uint8_t page = 0; page < 4; page++) {
		if (!select_page(page)) {
			say("rmi4: nobody acknowledges at 0x%02x\n", WIRED->address);
			return false;
		}
		for (unsigned at = 0xe9; at >= 0x0a; at -= sizeof(entry)) {
			if (!regs_read((uint8_t)at, entry, sizeof(entry)) || entry[5] == 0 || entry[5] == 0xff) {
				break;
			}
			say("rmi4: F%02x on page %u: query 0x%02x, control 0x%02x, data 0x%02x\n", entry[5], page, entry[0], entry[2],
			    entry[3]);
			if (entry[5] == 0x01) {
				f01.there = true;
				f01.page = page;
				f01.query = entry[0];
				f01.data = entry[3];
			} else if (entry[5] == 0x12) {
				f12.there = true;
				f12.page = page;
				f12.data = entry[3];
			}
		}
	}
	if (!f01.there || !f12.there) {
		say("rmi4: no F01 and F12: not a chip this driver reads\n");
		return false;
	}
	if (select_page(f01.page) && regs_read((uint8_t)(f01.query + 11), id, sizeof(id) - 1)) {
		for (unsigned i = 0; i < sizeof(id) - 1; i++) {
			if (id[i] < 0x20 || id[i] > 0x7e) {
				id[i] = 0;
			}
		}
		say("rmi4: product \"%s\"\n", (const char *)id);
	}
	return true;
}

/* ---- touches ------------------------------------------------------------------------------------------- */

static struct { bool down; uint32_t x, y; } contact[MAX_FINGERS];
static uint32_t fingers, flip, trace;
static struct { uint32_t looks, reports, failed, downs; } seen;

/* (the sensor counts upright, x across the tablet and y down from its SAMSUNG end, as the turned picture lies: fb_turn=1) */
static uint32_t
scaled(uint32_t raw, uint32_t most, bool mirrored)
{
	uint32_t at = (raw < most ? raw : most) * 65535 / most;

	return mirrored ? 65535 - at : at;
}

static void
report(const uint8_t *objects)
{
	for (uint32_t id = 0; id < fingers; id++) {
		const uint8_t *o = objects + id * FINGER_BYTES;
		uint32_t raw_x = o[1] | (uint32_t)o[2] << 8, raw_y = o[3] | (uint32_t)o[4] << 8, x, y;

		if (o[0] == 0) {
			if (contact[id].down) {
				contact[id].down = false;
				hakios_touch_post(HAKIOS_TOUCH_UP, id, contact[id].x, contact[id].y);
			}
			continue;
		}
		x = scaled(raw_x, WIRED->max_x, flip & 1);
		y = scaled(raw_y, WIRED->max_y, flip & 2);
		if (!contact[id].down) {
			if (trace && seen.downs < 40) {
				say("rmi4: finger %u down at %u, %u (type %u)\n", id, raw_x, raw_y, o[0]);
			}
			seen.downs++;
			hakios_touch_post(HAKIOS_TOUCH_DOWN, id, x, y);
		} else if (contact[id].x != x || contact[id].y != y) {
			hakios_touch_post(HAKIOS_TOUCH_MOVE, id, x, y);
		}
		contact[id].down = true;
		contact[id].x = x;
		contact[id].y = y;
	}
}

static void
release(void)
{
	static const uint8_t nobody[MAX_FINGERS * FINGER_BYTES];

	report(nobody);
}

/* One look at the chip; false: it is given up. */
static bool
poll_once(unsigned tick)
{
	static unsigned failures;
	static bool owed;               /* a status was read, and cleared, whose fingers could not be */
	uint8_t status = 0, objects[MAX_FINGERS * FINGER_BYTES];

	if (gpio_get(PIN_INT) && !owed && tick % IDLE_LOOKS != 0) {
		return true;
	}
	seen.looks++;
	if (select_page(f01.page) && regs_read((uint8_t)(f01.data + 1), &status, 1)) {
		owed |= status != 0;
		if (!owed) {
			failures = 0;
			return true;
		}
		if (select_page(f12.page) && regs_read(f12.data, objects, fingers * FINGER_BYTES)) {
			owed = false;
			failures = 0;
			seen.reports++;
			report(objects);
			return true;
		}
	}
	seen.failed++;
	if (++failures == TROUBLE_LOOKS / 2) {
		release();
	}
	if (failures < TROUBLE_LOOKS) {
		return true;
	}
	say("rmi4: the chip does not answer: %u looks in a row failed\n", failures);
	return false;
}

/* ---- the thread ------------------------------------------------------------------------------------------ */

static bool looking_only;

/* The chip is the thread's from here until it calls done(); false once the run's end has it. */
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
done(void)
{
	__atomic_store_n(&busy, false, __ATOMIC_SEQ_CST);
}

static void
rmi4_thread(__unused void *parameter, __unused wait_result_t result)
{
	bool on = false;
	vm_offset_t pins = ml_io_map(hakios_board()->pins.tlmm, TLMM_SIZE);

	if (pins == 0) {
		say("rmi4: the pins could not be mapped\n");
	} else if (begin()) {
		tlmm = pins;
		power_on();
		on = identify() && !looking_only;
		if (!on) {
			power_off();
		}
		done();
	}
	if (on) {
		say("rmi4: touch screen ready: %u x %u, %u fingers\n", WIRED->max_x, WIRED->max_y, fingers);
	}
	for (unsigned tick = 1; on && begin(); tick++) {
		on = poll_once(tick);
		if (!on) {
			release();
			power_off();
		}
		done();
		{
			/* (often while a finger is there: when a report came is what its place in the next frame is worked out from) */
			bool touched = false;

			for (uint32_t id = 0; id < fingers; id++) {
				touched |= contact[id].down;
			}
			wait_ms(touched ? 2 : POLL_MS);
		}
	}
	thread_terminate(current_thread());
}

void
hakios_rmi4_init(void)
{
	const struct hakios_board *b = hakios_board();
	int32_t enabled = 0;
	thread_t thread;

	if (!PE_parse_boot_argn("touchscreen", &enabled, sizeof(enabled)) || !enabled) {
		return;
	}
	looking_only = enabled == -1;
	/* (called only on a board that lists "touch-rmi4": bsd/dev/board/drivers.c) */
	fingers = WIRED->contacts;
	if (b->pins.tlmm == 0 || WIRED->sda == WIRED->scl || WIRED->address == 0 || fingers == 0 || fingers > MAX_FINGERS ||
	    WIRED->max_x == 0 || WIRED->max_y == 0) {
		say("rmi4: disabled: the board file does not say how the controller is wired (touch-i2c { })\n");
		return;
	}
	bus.sda = WIRED->sda;
	bus.scl = WIRED->scl;
	PE_parse_boot_argn("touch_flip", &flip, sizeof(flip));
	PE_parse_boot_argn("rmi4_trace", &trace, sizeof(trace));
	__atomic_store_n(&started, true, __ATOMIC_SEQ_CST);
	if (kernel_thread_start(rmi4_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	} else {
		__atomic_store_n(&started, false, __ATOMIC_SEQ_CST);
		say("rmi4: cannot start the touch screen's thread\n");
	}
}

/* At the run's end and on a panic's way out (osfmk/arm64/loader_return.c). Spins, interrupts off, a bounded time. */
void
hakios_rmi4_quiesce(void)
{
	if (!__atomic_load_n(&started, __ATOMIC_SEQ_CST)) {
		return;
	}
	__atomic_store_n(&leaving, true, __ATOMIC_SEQ_CST);
	for (unsigned i = 0; i < 100 && __atomic_load_n(&busy, __ATOMIC_SEQ_CST); i++) {
		spin_us(1000);
	}
	if (tlmm == 0) {
		return;
	}
	say("rmi4: at the run's end: %u reports in %u looks, %u failed\n", seen.reports, seen.looks, seen.failed);
	power_off();                    /* (a transfer cut off does not matter: the chip loses its power) */
}