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
#include "scm.h"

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

/*
 * boot-arg venus_probe=1: does TrustZone answer us as Linux's qcom_scm (SMCCC, 64-bit, then 32-bit), and does it
 * start the audio DSP (PAS id 1) and the video core (Venus, id 9)? Video decode and DSP sound both need that.
 */
static void
tz_probe(void)
{
	static const uint32_t ids[] = { 1, 9 };
	uint64_t answer = 0, how = SCM_FAST | SCM_64 | SCM_SIP;
	int r = hakios_scm_call(how | SCM_IS_CALL_AVAILABLE, SCM_ONE_VALUE, SCM_SIP | SCM_IS_CALL_AVAILABLE, 0, 0, &answer);

	if (r != 0 || answer != 1) {
		say("tz: 64-bit call: %d, answer %llu; trying 32-bit\n", r, answer);
		how = SCM_FAST | SCM_SIP;
		answer = 0;
		r = hakios_scm_call(how | SCM_IS_CALL_AVAILABLE, SCM_ONE_VALUE, SCM_SIP | SCM_IS_CALL_AVAILABLE, 0, 0, &answer);
	}
	say("tz: is-call-available %s (%d, %llu)\n", r == 0 && answer == 1 ? "ANSWERS" : "does not answer", r, answer);
	if (r != 0 || answer != 1) {
		return;
	}
	for (unsigned i = 0; i < 2; i++) {
		answer = 0;
		r = hakios_scm_call(how | SCM_PAS_IS_SUPPORTED, SCM_ONE_VALUE, ids[i], 0, 0, &answer);
		say("tz: PAS image %u (%s) supported: %d, %llu\n", ids[i], ids[i] == 1 ? "audio DSP" : "Venus video", r, answer);
	}
}

void
hakios_snd_probe(void)
{
	uint32_t tz = 0;

	if (hakios_board_has(HAKIOS_HAS_SDHCI_MSM8976) && PE_parse_boot_argn("venus_probe", &tz, sizeof(tz)) && tz != 0) {
		tz_probe();
	}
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
}
