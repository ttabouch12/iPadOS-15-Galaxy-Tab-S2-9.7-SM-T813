/*
 * Sound on the Galaxy Tab S2, step 0 (boot-arg snd_probe=1), reads only: is the RT5659 codec there (I2C on gpio 22/23,
 * address 0x1b: vendor 0x10ec), and does the application processor reach the LPASS's registers (the CSR mux registers
 * Samsung's kernel writes itself, 0x0c051000/04: msm8976.dtsi)? The answer chooses the way for the sound: the processor
 * driving the I2S port directly, or through the audio DSP.
 */
#include <kern/clock.h>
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

void hakios_snd_probe(void);

static struct i2c_gpio codec_bus = { .sda = 22, .scl = 23 };

static int
codec_reg(uint8_t reg)
{
	uint8_t v[2] = { 0, 0 };
	bool ok;

	if (!i2c_gpio_take(&codec_bus)) {
		return -2;
	}
	i2c_gpio_start(&codec_bus);
	ok = i2c_gpio_write(&codec_bus, 0x1b << 1) && i2c_gpio_write(&codec_bus, 0) && i2c_gpio_write(&codec_bus, reg);
	if (ok) {
		i2c_gpio_start(&codec_bus);
		ok = i2c_gpio_write(&codec_bus, 0x1b << 1 | 1);
	}
	if (ok) {
		v[0] = i2c_gpio_read(&codec_bus, true);
		v[1] = i2c_gpio_read(&codec_bus, false);
	}
	i2c_gpio_stop(&codec_bus);
	i2c_gpio_give_back(&codec_bus);
	return ok ? (v[0] << 8 | v[1]) : -1;
}

void
hakios_snd_probe(void)
{
	uint32_t on = 0;
	vm_offset_t csr;

	if (!hakios_board_has(HAKIOS_HAS_SDHCI_MSM8976) || !PE_parse_boot_argn("snd_probe", &on, sizeof(on)) || on == 0) {
		return;
	}
	tlmm = ml_io_map(TLMM_PHYS, 0x300000);
	if (tlmm != 0) {
		say("snd: RT5659 vendor %#x %#x, device %#x (want 0x10ec, 0x6311; -1: no answer)\n", codec_reg(0xfd), codec_reg(0xfe),
		    codec_reg(0xff));
	}
	if (on >= 2 && (csr = ml_io_map(0x0c051000, 0x1000)) != 0) {
		say("snd: LPASS CSR mic mux %#x, speaker mux %#x (read by the application processor)\n", rd(csr), rd(csr + 4));
	}
}