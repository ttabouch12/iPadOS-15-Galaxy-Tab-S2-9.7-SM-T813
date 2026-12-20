/* only to compile sdhci_card.h by itself */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <sys/systm.h>
#include "kernel.h"
#include "board.h"
#include "log.h"
#include "time.h"
HAKIOS_DEFINE_SAY(ml_get_interrupts_enabled())
static vm_offset_t hc, core, gcc;
#define RW(n, t) static inline __attribute__((unused)) t r##n(vm_offset_t a) { return *(volatile t *)a; } \
	static inline __attribute__((unused)) void w##n(vm_offset_t a, t v) { *(volatile t *)a = v; }
RW(32, uint32_t)
RW(16, uint16_t)
RW(8, uint8_t)
#include "sdhci_card.h"
void sdhci_stub(void);
void sdhci_stub(void) { uint64_t n; static uint8_t b[512]; if (card_start(&n)) { (void)card_read(0, b, 1); } }