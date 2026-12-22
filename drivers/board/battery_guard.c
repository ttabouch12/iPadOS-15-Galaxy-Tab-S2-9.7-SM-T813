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
#include <sys/board/input.h>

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
extern void hakios_als_report(uint32_t millilux, const char *source);      /* backlight.c */

#define BATTERY_LOW_MV          3500
#define FG_ADDRESS              0x71
static struct i2c_gpio bus = { .sda = 118, .scl = 117 };            /* the fuel gauge's */
static struct i2c_gpio chg_bus = { .sda = 18, .scl = 19 };         /* the SM5703's charger and MUIC (msm8976-sm5703.dtsi: i2c@13) */
#define CHG_ADDRESS             0x49
#define CHG_ENABLE_PIN          132     /* nCHG_EN (battery,chg_gpio_en): low charges */

/* COUNT bytes from register REG of the device at ADDRESS on B; false if it does not answer */
static bool
dev_read(struct i2c_gpio *b, uint8_t address, uint8_t reg, uint8_t *out, unsigned count)
{
	bool ok;

	if (!i2c_gpio_take(b)) {
		return false;
	}
	i2c_gpio_start(b);
	ok = i2c_gpio_write(b, (uint8_t)(address << 1)) && i2c_gpio_write(b, reg);
	if (ok) {
		i2c_gpio_start(b);
		ok = i2c_gpio_write(b, (uint8_t)(address << 1 | 1));
	}
	for (unsigned i = 0; ok && i < count; i++) {
		out[i] = i2c_gpio_read(b, i + 1 < count);
	}
	i2c_gpio_stop(b);
	i2c_gpio_give_back(b);
	return ok;
}

static bool
dev_write(struct i2c_gpio *b, uint8_t address, uint8_t reg, uint8_t value)
{
	bool ok;

	if (!i2c_gpio_take(b)) {
		return false;
	}
	i2c_gpio_start(b);
	ok = i2c_gpio_write(b, (uint8_t)(address << 1)) && i2c_gpio_write(b, reg) && i2c_gpio_write(b, value);
	i2c_gpio_stop(b);
	i2c_gpio_give_back(b);
	return ok;
}

/* the 16-bit register REG of the fuel gauge, or -1 */
static int
fg_word(uint8_t reg)
{
	uint8_t v[2];

	return dev_read(&bus, FG_ADDRESS, reg, v, 2) ? (int)(v[0] | v[1] << 8) : -1;
}

/*
 * The charger as Samsung's driver sets it for a wall charger (sm5703_charger.c sm5703_chg_init(), the board's battery dtsi:
 * float 4350 mV, input 1750 mA, fast charge 2100 mA), in its order: the float voltage first. AICL (on, 4.3 V) has the
 * charger take less when the source cannot give it -- a computer's port -- rather than pull it down. Boot-arg chg_ma=N:
 * the input limit (0: the charger left as the boot loader left it).
 */
static void
charger_setup(void)
{
	uint8_t was[8] = { 0 }, now[8] = { 0 };
	uint32_t input = 1500;
	unsigned fast;

	(void)PE_parse_boot_argn("chg_ma", &input, sizeof(input));
	if (!dev_read(&chg_bus, CHG_ADDRESS, 0x0c, was, 8)) {
		say("battery: the charger does not answer\n");
		return;
	}
	if (input != 0) {
		input = input < 100 ? 100 : input > 1750 ? 1750 : input;
		fast = input + 350 > 2100 ? 2100 : input + 350;
		dev_write(&chg_bus, CHG_ADDRESS, 0x10, (uint8_t)((was[4] & ~0x1f) | (4350 - 4120) / 10));      /* CHGCNTL3: float voltage */
		dev_write(&chg_bus, CHG_ADDRESS, 0x12, (uint8_t)((was[6] & ~0x87) | 0x80));                   /* CHGCNTL5: AICL on, 4.3 V */
		dev_write(&chg_bus, CHG_ADDRESS, 0x0f, (uint8_t)((was[3] & ~0x3f) | (fast - 100) / 50));      /* CHGCNTL2: fast charge */
		dev_write(&chg_bus, CHG_ADDRESS, 0x0d, (uint8_t)((was[1] & ~0x3f) | (input - 100) / 50));     /* VBUSCNTL: input limit */
		dev_write(&chg_bus, CHG_ADDRESS, 0x0c, (uint8_t)((was[0] & ~0x07) | 0x05));                   /* CNTL: charging on */
		gpio_output(CHG_ENABLE_PIN, false, 0, 2);
	}
	if (!dev_read(&chg_bus, CHG_ADDRESS, 0x0c, now, 8) || (input != 0 && (now[4] & 0x1f) != (4350 - 4120) / 10)) {
		/* the float voltage is what keeps the cell from overcharge: unconfirmed, charging stays off (nCHG_EN high) */
		gpio_output(CHG_ENABLE_PIN, true, 0, 2);
		say("battery: the charger's float voltage did not read back as 4350 mV: CHARGING OFF\n");
	}
	say("battery: the charger's registers 0x0c-0x13 were %02x %02x %02x %02x %02x %02x %02x %02x, now %02x %02x %02x %02x %02x %02x %02x %02x "
	    "(input %u mA)\n", was[0], was[1], was[2], was[3], was[4], was[5], was[6], was[7], now[0], now[1], now[2], now[3], now[4], now[5],
	    now[6], now[7], input);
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

#define SPMI_CNFG               0x0200a000UL    /* (+ 0x700, a word a channel: the processor that may write through it, 0 being this one) */

static vm_offset_t core, chnls, obsrvr;
static bool spmi_ours;                  /* the channel found last may be written through */

static int
spmi_chnl(unsigned sid, unsigned periph)
{
	unsigned ppid = (sid & 0xf) << 8 | (periph & 0xff);
	static vm_offset_t cnfg;
	int found = -1;

	if (cnfg == 0) {
		cnfg = ml_io_map(SPMI_CNFG, 0x1000);
	}
	/* (a peripheral can have several channels, each its own processor's: a write through another's ends the system) */
	for (int c = 0; c < 512; c++) {
		if (((rd(core + 0x800 + 4 * (uint64_t)c) >> 8) & 0xfff) == ppid) {
			if ((rd(cnfg + 0x700 + 4 * (uint64_t)c) & 7) == 0) {
				spmi_ours = true;
				return c;
			}
			found = c;
		}
	}
	spmi_ours = false;
	return found;
}

static int
spmi_wait(vm_offset_t chan)
{
	for (int i = 0; i < 100000; i++) {
		uint32_t s = rd(chan + 0x08);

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
	int c = spmi_chnl(addr >> 16, (addr >> 8) & 0xff);       /* (bits 16 up: which of the PMICs' slaves) */
	vm_offset_t chan;

	if (c < 0) {
		return -3;
	}
	if (write && !spmi_ours) {
		return -5;
	}
	if (write) {
		chan = chnls + 0x8000UL * (uint64_t)c;
		wr(chan + 0x10, *v);
		wr(chan + 0x00, (addr & 0xff) << 4);
	} else {
		chan = obsrvr + 0x8000UL * (uint64_t)c;
		wr(chan + 0x00, 1u << 27 | (addr & 0xff) << 4);
	}
	int rc = spmi_wait(chan);
	if (rc == 0 && !write) {
		*v = (uint8_t)rd(chan + 0x18);
	}
	return rc;
}

/* a register of the PMICs' (slave << 16 | address) for the other drivers of this tablet: 0, or what went wrong */
int hakios_t813_spmi(bool write, unsigned addr, uint8_t *v);

int
hakios_t813_spmi(bool write, unsigned addr, uint8_t *v)
{
	if (core == 0) {
		core = ml_io_map(SPMI_CORE, 0x1000);
		chnls = ml_io_map(SPMI_CHNLS, 0x1000000);
		obsrvr = ml_io_map(SPMI_OBSRVR, 0x1000000);
	}
	return core != 0 && chnls != 0 && obsrvr != 0 ? spmi_rw(write, addr, v) : -4;
}

/* The next reset, whoever makes it, is a warm one (memory and its log stay) and starts TWRP. */
static bool
next_start_is_twrp(void)
{
	vm_offset_t imem = ml_io_map(0x08600000, 0x1000);
	uint8_t rev2 = 0, v = 0;
	unsigned en;

	core = ml_io_map(SPMI_CORE, 0x1000);
	chnls = ml_io_map(SPMI_CHNLS, 0x1000000);
	obsrvr = ml_io_map(SPMI_OBSRVR, 0x1000000);
	if (imem == 0 || core == 0 || chnls == 0 || obsrvr == 0) {
		say("battery: cannot restart into TWRP: nothing mapped\n");
		return false;
	}
	wr(imem + 0x65c, 0x77665502);                  /* (LK: "boot recovery") */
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
	return true;
}

static void
restart_into_twrp(void)
{
	vm_offset_t ps_hold = ml_io_map(0x004ab000, 0x1000);

	if (ps_hold == 0 || !next_start_is_twrp()) {
		return;
	}
	spin_us(200000);
	__asm__ volatile ("dsb sy");
	wr(ps_hold, 0);
	for (;;) {
		__asm__ volatile ("wfi");
	}
}

/* (asked for over the USB cable: ci_usb.c) */
void hakios_t813_to_twrp(void);

void
hakios_t813_to_twrp(void)
{
	say("battery: asked over USB: RESTARTING INTO TWRP\n");
	sleep_ms(300);
	restart_into_twrp();
}

static void
guard(void *limit_mv, __unused wait_result_t w)
{
	int limit = (int)(uintptr_t)limit_mv, low = 0, failures = 0;

	charger_setup();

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
				uint8_t c[8] = { 0 };   /* the charger's 0x0c-0x13 every 30 s: says whether it is set to charge (the ring loses the start) */

				(void)dev_read(&chg_bus, CHG_ADDRESS, 0x0c, c, 8);
				say("battery: %d mV, %d mA (%s), SOC %d%%, charger %02x %02x %02x %02x %02x %02x %02x %02x\n", mv, ma,
				    ma >= 0 ? "charging" : "discharging", (fg_word(0x05) >> 8) & 0x7f, c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7]);
			}
			{       /* for iPadOS's battery (BoardBattery.cpp, through battery.c): SOC is register 0x05, percent in 8.8 */
				struct hakios_battery_state s = { .size = sizeof(s) };
				int soc = fg_word(0x05);

				s.percent_hundredths = soc < 0 ? 0 : ((soc >> 8) & 0x7f) * 100 + (soc & 0xff) * 100 / 256;
				s.percent_hundredths = s.percent_hundredths > 10000 ? 10000 : s.percent_hundredths;
				s.voltage_uv = mv * 1000;
				s.current_ua = ma * 1000;
				s.temperature_hundredths = 2500;        /* shortcut: not read yet (the gauge's register, R02) */
				s.present = 1;
				s.external = ma > 20;
				s.status = ma > 20 ? 1 : 2;
				s.design_uah = 5870000;
				s.usb_type = s.external ? 2 : 0;
				hakios_battery_report(&s);
			}
			low = mv < limit ? low + 1 : 0;
			if (low >= 6) {
				say("battery: %d mV, under %d mV for a minute: RESTARTING INTO TWRP, which charges it\n", mv, limit);
				sleep_ms(500);
				restart_into_twrp();
			}
		}
		sleep_ms(10000);
	}
}

/*
 * The light sensor, a CS5032 (red, green, blue and all light; Samsung's drivers/iio/light/cs5032.c: its registers, its order and its
 * sum for lux), for the backlight's automatic brightness (backlight.c). Boot-arg als=0: not used.
 */
#define ALS_ADDRESS             0x1c
static struct i2c_gpio als_bus = { .sda = 141, .scl = 139 };        /* the board's dtsi: i2c_14 */

static void
als_thread(__unused void *argument, __unused wait_result_t result)
{
	static const uint8_t start[][2] = {
		{ 0x0a, 0x30 }, { 0x54, 0 }, { 0x55, 0 }, { 0x56, 0 }, { 0x02, 0xcc }, { 0x08, 0 }, { 0x01, 0 }, { 0x00, 0x01 },
	};
	unsigned said = 0, failed = 0;

	for (unsigned i = 0; i < sizeof(start) / sizeof(start[0]); i++) {
		if (!dev_write(&als_bus, ALS_ADDRESS, start[i][0], start[i][1])) {
			say("light sensor: no answer at register %#x: not used\n", start[i][0]);
			return;
		}
	}
	for (;;) {
		uint8_t v[8], gain, flags;
		int64_t c[4], most, lux;

		sleep_ms(500);
		if (!dev_read(&als_bus, ALS_ADDRESS, 0x28, v, 8) || !dev_read(&als_bus, ALS_ADDRESS, 0x07, &gain, 1) ||
		    !dev_read(&als_bus, ALS_ADDRESS, 0x01, &flags, 1)) {
			if (++failed == 20) {
				say("light sensor: stopped answering\n");
				return;
			}
			continue;
		}
		failed = 0;
		for (unsigned i = 0; i < 4; i++) {
			c[i] = v[2 * i] | v[2 * i + 1] << 8;
		}
		most = MAX(c[0], MAX(c[1], c[2]));
		/* (thousandths; the gain is 1, 4, 16 or 64) */
		lux = (c[0] * 405 + c[1] * 4617 + c[2] * 78 - c[3] * 7982) / (1 << ((gain & 3) * 2));
		lux = lux < 0 ? 0 : lux;
		hakios_als_report((uint32_t)MIN(lux, 200000000), "cs5032");
		if (said < 6 || (said < 2000 && said % 40 == 0)) {
			say("light sensor: %lld mlx (r %lld g %lld b %lld all %lld, gain %u, flags %#x)\n", lux, c[0], c[1], c[2], c[3], gain & 3, flags);
		}
		said++;
		if (most <= 65535 >> 3 && !(flags & 0x20) && (gain & 3) != 3) {
			(void)dev_write(&als_bus, ALS_ADDRESS, 0x07, (uint8_t)(gain + 1));
		} else if ((most >= 65535 * 3 / 4 || (flags & 0x20)) && (gain & 3) != 0) {
			(void)dev_write(&als_bus, ALS_ADDRESS, 0x07, (uint8_t)(gain - 1));
		}
		(void)dev_write(&als_bus, ALS_ADDRESS, 0x01, 0);
	}
}

/*
 * Boot-arg t813_wdt=SECONDS: when nothing here has run for so long (the whole system stands still), the chip's watchdog
 * (qcom,msm-watchdog at 0xb017000, 32765 ticks a second) resets it, and it starts TWRP with the log of the run still in memory: nobody
 * has to hold buttons down, which loses that log.
 */
static void
watchdog(void *seconds, __unused wait_result_t w)
{
	const uint32_t ticks = (uint32_t)(uintptr_t)seconds * 32765;
	vm_offset_t wdt = ml_io_map(0x0b017000, 0x1000);

	if (wdt == 0 || !next_start_is_twrp()) {
		return;
	}
	wr(wdt + 0x08, 0);
	wr(wdt + 0x10, ticks * 2);              /* (the bark is an interrupt nobody takes: never before the bite) */
	wr(wdt + 0x14, ticks);
	wr(wdt + 0x04, 1);
	wr(wdt + 0x08, 1);
	say("watchdog: %u s without a sign and the tablet starts TWRP (enabled: %#x, bite at %u)\n", ticks / 32765, rd(wdt + 0x08), rd(wdt + 0x14));
	for (;;) {
		wr(wdt + 0x04, 1);
		sleep_ms(2000);
	}
}

void
hakios_battery_guard_init(void)
{
	uint32_t seconds = 0;
	thread_t dog;

	if (hakios_board_has(HAKIOS_HAS_SDHCI_MSM8976) && PE_parse_boot_argn("t813_wdt", &seconds, sizeof(seconds)) && seconds >= 10 &&
	    seconds <= 120 && kernel_thread_start(watchdog, (void *)(uintptr_t)seconds, &dog) == KERN_SUCCESS) {
		thread_deallocate(dog);
	}

	uint32_t on = 1, limit = BATTERY_LOW_MV;
	thread_t thread;

	if (!hakios_board_has(HAKIOS_HAS_SDHCI_MSM8976) || (PE_parse_boot_argn("batt_guard", &on, sizeof(on)) && on == 0)) {
		return;
	}
	(void)PE_parse_boot_argn("batt_low", &limit, sizeof(limit));
	tlmm = ml_io_map(TLMM_PHYS, 0x300000);
	if (tlmm != 0 && kernel_thread_start(guard, (void *)(uintptr_t)limit, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
		uint32_t als = 1;

		if ((!PE_parse_boot_argn("als", &als, sizeof(als)) || als != 0) &&
		    kernel_thread_start(als_thread, NULL, &thread) == KERN_SUCCESS) {
			thread_deallocate(thread);
		}
		say("battery: guarded: under %u mV the tablet restarts into TWRP\n", limit);
	}
}
