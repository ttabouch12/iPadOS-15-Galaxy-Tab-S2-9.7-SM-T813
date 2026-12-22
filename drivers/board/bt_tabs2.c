/*
 * The Galaxy Tab S2's Bluetooth: the same QCA6174 as its Wi-Fi, on the UART of BLSP1 (UARTDM 1.4 at 0x78af000, pins 0 to 3),
 * enabled by pin 20. So far only asked who it is (boot-arg bt=N: N seconds after the kernel): Qualcomm's vendor command for its
 * version, whose answer says which patch and configuration it wants (board/bt_qca.h).
 *
 * The registers are Linux's (drivers/tty/serial/msm_serial.c, drivers/clk/qcom/gcc-msm8976.c), the wiring Samsung's device tree's.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>

#include "kernel.h"
#include "board.h"
#include "log.h"
HAKIOS_DEFINE_SAY(ml_get_interrupts_enabled())
#include "mmio.h"
#include "time.h"

void hakios_bt_tabs2_init(void);

static vm_offset_t gcc, tlmm, uart;

/* a UARTDM of version 1.4; CR and IMR are only written */
#define MR1             (uart + 0x00)
#define MR2             (uart + 0x04)
#define IPR             (uart + 0x18)
#define TFWR            (uart + 0x1c)
#define RFWR            (uart + 0x20)
#define DMRX            (uart + 0x34)
#define DMEN            (uart + 0x3c)
#define NCF_TX          (uart + 0x40)
#define RXFS            (uart + 0x50)
#define CSR             (uart + 0xa0)
#define SR              (uart + 0xa4)   /* bit 0 a word received, 2 room to send, 3 all sent, 4 overrun */
#define CR              (uart + 0xa8)
#define IMR             (uart + 0xb0)
#define TF              (uart + 0x100)
#define RF              (uart + 0x140)

static bool
wait_for(vm_offset_t address, uint32_t mask, uint32_t value)
{
	for (unsigned i = 0; i < 2000; i++) {
		if ((r32(address) & mask) == value) {
			return true;
		}
		sleep_us(10);
	}
	return false;
}

static bool
uart_on(void)
{
	static const uint8_t resets[] = { 1, 2, 3, 4, 7, 14 };

	w32(gcc + 0x45004, r32(gcc + 0x45004) | 1u << 10);      /* the block's bus clock, by vote */
	if (!wait_for(gcc + 0x1008, 1u << 31, 0)) {
		return false;
	}
	/* 7372800 Hz: 800 MHz * 144 / 15625 */
	w32(gcc + 0x204c, 144);
	w32(gcc + 0x2050, ~(15625u - 144) & 0xffff);
	w32(gcc + 0x2054, ~15625u & 0xffff);
	w32(gcc + 0x2048, 2u << 12 | 1u << 8 | 1);
	w32(gcc + 0x2044, r32(gcc + 0x2044) | 1);
	if (!wait_for(gcc + 0x2044, 1, 0)) {
		return false;
	}
	w32(gcc + 0x203c, r32(gcc + 0x203c) | 1);
	if (!wait_for(gcc + 0x203c, 1u << 31, 0)) {
		return false;
	}
	for (unsigned i = 0; i < 4; i++) {      /* function 2; what comes in is pulled up */
		w32(tlmm + i * 0x1000, 2u << 2 | 3u << 6 | (i == 1 || i == 2 ? 3 : 0));
	}
	for (unsigned i = 0; i < sizeof(resets); i++) {
		w32(CR, (uint32_t)resets[i] << 4);
	}
	w32(IMR, 0);
	w32(DMEN, 0);
	w32(CSR, 0xcc);                         /* 7372800 / 4 / 16 = 115200 */
	w32(MR1, 1u << 7 | 1u << 6 | 48);       /* both hold the other when they are full */
	w32(MR2, 3u << 4 | 1u << 2);            /* 8 bits, no parity, one stop */
	w32(TFWR, 10);
	w32(RFWR, 48);
	w32(IPR, 31);
	w32(CR, 5);                             /* on, both ways */
	w32(CR, 8u << 4);
	w32(DMRX, 0xffffff);
	w32(CR, 5u << 8);
	return true;
}

static bool
uart_send(const uint8_t *data, unsigned length)
{
	if (!wait_for(SR, 1u << 3, 1u << 3)) {
		return false;
	}
	w32(CR, 3u << 8);
	w32(NCF_TX, length);
	(void)r32(NCF_TX);
	for (unsigned i = 0; i < length; i += 4) {
		uint32_t word = 0;

		for (unsigned k = 0; k < 4 && i + k < length; k++) {
			word |= (uint32_t)data[i + k] << 8 * k;
		}
		if (!wait_for(SR, 1u << 2, 1u << 2)) {
			return false;
		}
		w32(TF, word);
	}
	return wait_for(SR, 1u << 3, 1u << 3);
}

/* what comes within so many milliseconds */
static unsigned
uart_take(uint8_t *data, unsigned room, unsigned ms)
{
	unsigned got = 0;

	for (unsigned i = 0; i < ms * 10; i++) {
		unsigned count = r32(SR) & 1 ? 4 : r32(RXFS) >> 7 & 7;

		if (count == 0) {
			sleep_us(100);
			continue;
		}
		if (!(r32(SR) & 1)) {           /* (less than a word: pushed out) */
			w32(CR, 4u << 8);
		}
		uint32_t word = r32(RF);

		for (unsigned k = 0; k < count && k < 4 && got < room; k++) {
			data[got++] = (uint8_t)(word >> 8 * k);
		}
		if (count < 4) {
			w32(CR, 8u << 4);
			w32(DMRX, 0xffffff);
			w32(CR, 5u << 8);
		}
	}
	return got;
}

static void
bt_thread(void *after, __unused wait_result_t w)
{
	static const uint8_t version[] = { 0x01, 0x00, 0xfc, 0x01, 0x19 };

	delay_for_interval((uint32_t)(uintptr_t)after, NSEC_PER_SEC);
	gcc = ml_io_map(0x01800000, 0x80000);
	tlmm = ml_io_map(0x01000000, 0x300000);
	uart = ml_io_map(0x078af000, 0x200);
	say("bt: pins %#x %#x %#x %#x, enable %#x\n", r32(tlmm), r32(tlmm + 0x1000), r32(tlmm + 0x2000), r32(tlmm + 0x3000),
	    r32(tlmm + 20 * 0x1000));
	if (!uart_on()) {
		say("bt: the UART's clocks do not come: %#x %#x\n", r32(gcc + 0x2044), r32(gcc + 0x203c));
		return;
	}
	w32(tlmm + 20 * 0x1000 + 4, 0);         /* off, then on */
	w32(tlmm + 20 * 0x1000, 1u << 9);
	sleep_ms(20);
	w32(tlmm + 20 * 0x1000 + 4, 2);
	sleep_ms(150);
	say("bt: enabled; it %s\n", r32(tlmm + 2 * 0x1000 + 4) & 1 ? "holds us back (CTS)" : "is ready to hear (CTS)");
	for (unsigned i = 0; i < 3; i++) {
		uint8_t answer[48];
		bool sent = uart_send(version, sizeof(version));
		unsigned got = uart_take(answer, sizeof(answer), 300);
		char text[160] = "";

		for (unsigned k = 0; k < got; k++) {
			snprintf(text + 3 * k, 4, "%02x ", answer[k]);
		}
		say("bt: asked its version: %s, %u bytes back: %s(SR %#x)\n", sent ? "sent" : "NOT SENT", got, text, r32(SR));
		if (got != 0) {
			break;
		}
	}
}

void
hakios_bt_tabs2_init(void)
{
	uint32_t after = 0;
	thread_t thread;

	if (hakios_board_has(HAKIOS_HAS_SDHCI_MSM8976) && PE_parse_boot_argn("bt", &after, sizeof(after)) && after != 0 &&
	    kernel_thread_start(bt_thread, (void *)(uintptr_t)after, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
