/*
 * The Galaxy Tab S2's battery, guarded: iPadOS here does not run its charger (SM5703) and draws more than a computer's USB
 * port gives, so a long run emptied the battery (21 December) and the tablet started iPadOS again and again on an empty
 * battery. Its fuel gauge (SM5703 FG, I2C address 0x71 on gpio 118/117, bit-banged as Samsung's kernel does) is read every
 * 20 s; below BATTERY_LOW_MV three times running the tablet restarts into TWRP, whose kernel charges it. A line a minute
 * says the voltage and the current. Boot-arg batt_guard=0: not looked at; batt_low=MV: another limit.
 * Registers (read on the tablet against TWRP's numbers): 0x06 OCV, 0x07 voltage, 0x08 current; 8.8 fixed point, volts and
 * amperes, bit 15 of the current its sign.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>

#include "kernel.h"
#include "board.h"
#include "log.h"

HAKIOS_DEFINE_SAY(ml_get_interrupts_enabled())

#include "mmio.h"
#include "time.h"

static vm_offset_t tlmm;
#define TLMM_PHYS               (hakios_board()->pins.tlmm)
#define HAKIOS_TLMM             tlmm
#include "tlmm.h"
#include "i2c_gpio.h"

void hakios_battery_guard_init(void);

#define BATTERY_LOW_MV          3500
#define FG_ADDRESS              0x71
static struct i2c_gpio bus = { .sda = 118, .scl = 117 };

/* the 16-bit register REG, or -1 */
static int
fg_word(uint8_t reg)
{
	uint8_t low, high;
	bool ok;

	if (!i2c_gpio_take(&bus)) {
		return -1;
	}
	i2c_gpio_start(&bus);
	ok = i2c_gpio_write(&bus, FG_ADDRESS << 1) && i2c_gpio_write(&bus, reg);
	if (ok) {
		i2c_gpio_start(&bus);
		ok = i2c_gpio_write(&bus, FG_ADDRESS << 1 | 1);
	}
	low = ok ? i2c_gpio_read(&bus, true) : 0;
	high = ok ? i2c_gpio_read(&bus, false) : 0;
	i2c_gpio_stop(&bus);
	i2c_gpio_give_back(&bus);
	return ok ? (int)(low | high << 8) : -1;
}

static int
fixed_milli(int w)
{
	return ((w >> 8) & 7) * 1000 + (w & 0xff) * 1000 / 256;
}

/* ---- into TWRP: what the boot shim does (arch/arm64/boot/t813-shim/shim.c: reboot_to_twrp()) ---- */

#define SPMI_CORE               0x0200f000UL
#define SPMI_CHNLS              0x02400000UL
#define SPMI_OBSRVR             0x02c00000UL

static vm_offset_t core, chnls, obsrvr;

static int
spmi_chnl(unsigned sid, unsigned periph)
{
	unsigned ppid = (sid & 0xf) << 8 | (periph & 0xff);

	for (int c = 0; c < 512; c++) {
		if (((r32(core + 0x800 + 4 * (uint64_t)c) >> 8) & 0xfff) == ppid) {
			return c;
		}
	}
	return -1;
}

static int
spmi_wait(vm_offset_t chan)
{
	for (int i = 0; i < 100000; i++) {
		uint32_t s = r32(chan + 0x08);

		if (s & 1) {
			return (s & 0xe) ? -1 : 0;
		}
		spin_us(1);
	}
	return -2;
}

static int
spmi_rw(bool write, unsigned addr, uint8_t *v)
{
	int c = spmi_chnl(0, addr >> 8);
	vm_offset_t chan;

	if (c < 0) {
		return -3;
	}
	if (write) {
		chan = chnls + 0x8000UL * (uint64_t)c;
		w32(chan + 0x10, *v);
		w32(chan + 0x00, (addr & 0xff) << 4);
	} else {
		chan = obsrvr + 0x8000UL * (uint64_t)c;
		w32(chan + 0x00, 1u << 27 | (addr & 0xff) << 4);
	}
	int rc = spmi_wait(chan);
	if (rc == 0 && !write) {
		*v = (uint8_t)r32(chan + 0x18);
	}
	return rc;
}

static void
restart_into_twrp(void)
{
	vm_offset_t imem = ml_io_map(0x08600000, 0x1000), ps_hold = ml_io_map(0x004ab000, 0x1000);
	uint8_t rev2 = 0, v = 0;
	unsigned en;

	core = ml_io_map(SPMI_CORE, 0x1000);
	chnls = ml_io_map(SPMI_CHNLS, 0x1000000);
	obsrvr = ml_io_map(SPMI_OBSRVR, 0x1000000);
	if (imem == 0 || ps_hold == 0 || core == 0 || chnls == 0 || obsrvr == 0) {
		say("battery: cannot restart into TWRP: nothing mapped\n");
		return;
	}
	w32(imem + 0x65c, 0x77665502);                  /* (LK: "boot recovery") */
	/* the PMIC's PS_HOLD reset made a warm one, which keeps IMEM (qpnp_pon_reset_config) */
	if (spmi_rw(false, 0x801, &rev2) == 0) {
		en = rev2 == 0 ? 0x85a : 0x85b;
		if (spmi_rw(false, en, &v) == 0) {
			v &= ~0x80;
			spmi_rw(true, en, &v);
			spin_us(500);
			if (spmi_rw(false, 0x85a, &v) == 0) {
				v = (v & ~0x0f) | 0x01;
				spmi_rw(true, 0x85a, &v);
			}
			if (spmi_rw(false, en, &v) == 0) {
				v |= 0x80;
				spmi_rw(true, en, &v);
			}
		}
	}
	spin_us(200000);
	__asm__ volatile ("dsb sy");
	w32(ps_hold, 0);
	for (;;) {
		__asm__ volatile ("wfi");
	}
}

static void
guard(void *limit_mv, __unused wait_result_t w)
{
	int limit = (int)(uintptr_t)limit_mv, low = 0, failures = 0;

	for (unsigned round = 0;; round++) {
		int mv = fg_word(0x07), ma = fg_word(0x08);

		if (mv < 0) {
			if (failures++ < 3) {
				say("battery: the fuel gauge does not answer\n");
			}
		} else {
			mv = fixed_milli(mv);
			ma = ma < 0 ? 0 : (ma & 0x8000 ? -1 : 1) * fixed_milli(ma & 0x7fff);
			if (round % 3 == 0) {
				say("battery: %d mV, %d mA (%s)\n", mv, ma, ma >= 0 ? "charging" : "discharging");
			}
			low = mv < limit ? low + 1 : 0;
			if (low >= 3) {
				say("battery: %d mV, under %d mV for a minute: RESTARTING INTO TWRP, which charges it\n", mv, limit);
				sleep_ms(500);
				restart_into_twrp();
			}
		}
		sleep_ms(20000);
	}
}

void
hakios_battery_guard_init(void)
{
	uint32_t on = 1, limit = BATTERY_LOW_MV;
	thread_t thread;

	if (!hakios_board_has(HAKIOS_HAS_SDHCI_MSM8976) || (PE_parse_boot_argn("batt_guard", &on, sizeof(on)) && on == 0)) {
		return;
	}
	(void)PE_parse_boot_argn("batt_low", &limit, sizeof(limit));
	tlmm = ml_io_map(TLMM_PHYS, 0x300000);
	if (tlmm != 0 && kernel_thread_start(guard, (void *)(uintptr_t)limit, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
		say("battery: guarded: under %u mV the tablet restarts into TWRP\n", limit);
	}
}
