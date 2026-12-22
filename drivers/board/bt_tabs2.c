/*
 * The Galaxy Tab S2's Bluetooth: the same QCA6174 as its Wi-Fi, on the UART of BLSP1 (UARTDM 1.4 at 0x78af000, pins 0 to 3),
 * enabled by pin 20. Boot-arg bt=N: N seconds after the kernel it is asked its version (product 8, ROM 0x302, SoC 0x44 here), given
 * the patch and the configuration for that (linux-firmware's qca/rampatch_00440302.bin and nvm_00440302.bin, board/bt_qca.h)
 * and handed to Darwin (board/bt_host.c). bt_fast=0: the line stays at 115200 baud, instead of the 3 million the configuration asks for.
 *
 * The registers are Linux's (drivers/tty/serial/msm_serial.c, drivers/clk/qcom/gcc-msm8976.c), the wiring Samsung's device tree's.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/board/bt.h>

#include "kernel.h"
#include "board.h"
#include "log.h"
HAKIOS_DEFINE_SAY(ml_get_interrupts_enabled())
#include "mmio.h"
#include "time.h"
#include "bt_hci.h"
#include "bt_qca.h"

extern const uint8_t *hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out);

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
		if ((rd(address) & mask) == value) {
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

	wr(gcc + 0x45004, rd(gcc + 0x45004) | 1u << 10);      /* the block's bus clock, by vote */
	if (!wait_for(gcc + 0x1008, 1u << 31, 0)) {
		return false;
	}
	/* 7372800 Hz: 800 MHz * 144 / 15625 */
	wr(gcc + 0x204c, 144);
	wr(gcc + 0x2050, ~(15625u - 144) & 0xffff);
	wr(gcc + 0x2054, ~15625u & 0xffff);
	wr(gcc + 0x2048, 2u << 12 | 1u << 8 | 1);
	wr(gcc + 0x2044, rd(gcc + 0x2044) | 1);
	if (!wait_for(gcc + 0x2044, 1, 0)) {
		return false;
	}
	wr(gcc + 0x203c, rd(gcc + 0x203c) | 1);
	if (!wait_for(gcc + 0x203c, 1u << 31, 0)) {
		return false;
	}
	for (unsigned i = 0; i < 4; i++) {      /* function 2; what comes in is pulled up */
		wr(tlmm + i * 0x1000, 2u << 2 | 3u << 6 | (i == 1 || i == 2 ? 3 : 0));
	}
	for (unsigned i = 0; i < sizeof(resets); i++) {
		wr(CR, (uint32_t)resets[i] << 4);
	}
	wr(IMR, 0);
	wr(DMEN, 0);
	wr(CSR, 0xcc);                         /* 7372800 / 4 / 16 = 115200 */
	wr(MR1, 1u << 7 | 1u << 6 | 48);       /* both hold the other when they are full */
	wr(MR2, 3u << 4 | 1u << 2);            /* 8 bits, no parity, one stop */
	wr(TFWR, 10);
	wr(RFWR, 48);
	wr(IPR, 0x7fffff9f);                    /* (the UART itself pushes a part of a word out after so many characters of quiet, and
	                                         * nothing says how much of it is one: never, here) */
	wr(CR, 5);                             /* on, both ways */
	wr(CR, 8u << 4);
	wr(DMRX, 0xffffff);
	wr(CR, 5u << 8);
	return true;
}

static bool
uart_send(const uint8_t *data, unsigned length)
{
	if (!wait_for(SR, 1u << 3, 1u << 3)) {
		return false;
	}
	wr(CR, 3u << 8);
	wr(NCF_TX, length);
	(void)rd(NCF_TX);
	for (unsigned i = 0; i < length; i += 4) {
		uint32_t word = 0;

		for (unsigned k = 0; k < 4 && i + k < length; k++) {
			word |= (uint32_t)data[i + k] << 8 * k;
		}
		if (!wait_for(SR, 1u << 2, 1u << 2)) {
			return false;
		}
		wr(TF, word);
	}
	return wait_for(SR, 1u << 3, 1u << 3);
}

static uint32_t rx_word;
static unsigned rx_quiet = 270;         /* us */
static unsigned rx_left;                /* of the FIFO's word: bytes not handed on yet */

static bool
receive_byte(uint8_t *byte, uint64_t deadline)
{
	while (rx_left == 0) {
		unsigned count = rd(SR) & 1 ? 4 : rd(RXFS) >> 7 & 7;

		if (count == 0) {
			if (now_us() >= deadline) {
				return false;
			}
			sleep_us(100);
			continue;
		}
		if (count < 4) {
			/* less than a word is pushed out only once nothing more comes (three bytes' time): one that came
			 * between the look and the push was lost */
			spin_us(rx_quiet);
			if (!(rd(SR) & 1) && (rd(RXFS) >> 7 & 7) != count) {
				continue;
			}
		}
		if (count < 4 && !(rd(SR) & 1)) {
			wr(CR, 4u << 8);
			rx_word = rd(RF);
			wr(CR, 8u << 4);
			wr(DMRX, 0xffffff);
			wr(CR, 5u << 8);
		} else {
			count = 4;
			rx_word = rd(RF);
		}
		rx_left = count > 4 ? 4 : count;
	}
	*byte = (uint8_t)rx_word;
	rx_word >>= 8;
	rx_left--;
	return true;
}

static int
tabs2_send(const uint8_t *h4, unsigned length)
{
	return uart_send(h4, length) ? 0 : EIO;
}

/* A whole H4 packet from the controller: its first byte within WAIT_MS, the rest within 200 ms of it */
static int
tabs2_receive(uint8_t *h4, unsigned room, unsigned wait_ms)
{
	unsigned have = 1, length, header;
	uint64_t deadline;

	if (room < 5 || !receive_byte(&h4[0], now_us() + wait_ms * 1000ull)) {
		return 0;
	}
	header = h4[0] == BT_H4_EVENT ? 3 : h4[0] == BT_H4_SCO ? 4 : h4[0] == BT_H4_ACL ? 5 : 0;
	if (header == 0) {                      /* (a zero is the line coming up) */
		return h4[0] == 0 ? 0 : -1;
	}
	deadline = now_us() + 200000;
	while (have < header || have < (length = bt_h4_length(h4, have))) {
		if ((have >= header && length > room) || !receive_byte(&h4[have], deadline)) {
			say("bt: a packet of kind %u cut short after %u bytes: %02x %02x %02x %02x %02x %02x\n", h4[0], have, h4[0], h4[1],
			    h4[2], h4[3], h4[4], h4[5]);
			return -1;
		}
		have++;
	}
	return (int)have;
}

static const struct board_bt_controller tabs2 = {
	.name = "the QCA6174", .send = tabs2_send, .receive = tabs2_receive,
};

/* The event that answers what was sent: its first bytes as WANT says (after "an event") */
static bool
answered(uint8_t code, const uint8_t *want, unsigned count, unsigned ms)
{
	uint64_t deadline = now_us() + ms * 1000ull;
	uint8_t event[260];

	while (now_us() < deadline) {
		int n = tabs2_receive(event, sizeof(event), 50);

		if (n >= (int)(3 + count) && event[1] == code && memcmp(event + 3, want, count) == 0) {
			return true;
		}
	}
	return false;
}

static bool
download(const char *name, const uint8_t address[6], bool fast)
{
	static uint8_t command[BT_QCA_COMMAND_MOST], changed[4096];
	uint64_t size = 0;
	const uint8_t *data = hakios_image_file("fw", name, &size, NULL);
	struct bt_qca_file f;

	if (data == NULL || (f = bt_qca_identify(data, (uint32_t)size)).kind == BT_QCA_NOT_ONE) {
		say("bt: no %s in the image\n", name);
		return false;
	}
	if (f.kind == BT_QCA_NVM && size <= sizeof(changed)) {
		/* its address, and of its UART (tag 17) no sleep signs (bit 7) and the speed */
		memcpy(changed, data, size);
		for (uint32_t at = 4; at + 12 < size; at += 12 + (changed[at + 2] | (uint32_t)changed[at + 3] << 8)) {
			uint8_t *value = &changed[at + 12];

			if (changed[at] == 2 && changed[at + 1] == 0) {
				for (unsigned i = 0; i < 6; i++) {
					value[i] = address[5 - i];
				}
			} else if (changed[at] == 17 && changed[at + 1] == 0) {
				value[0] &= 0x7f;
				value[2] = fast ? 0x0e : 0;
			}
		}
		data = changed;
	}
	for (uint32_t i = 0; i < bt_qca_segments((uint32_t)size); i++) {
		unsigned n = bt_qca_segment(command, sizeof(command), data, (uint32_t)size, i);

		if (n == 0 || !uart_send(command, n)) {
			say("bt: %s: piece %u not sent\n", name, i);
			return false;
		}
		if (bt_qca_answered(f.mode, (uint32_t)size, i)) {
			uint64_t deadline = now_us() + 2000000;
			int answer = 0;

			while (answer == 0 && now_us() < deadline) {
				uint8_t event[260];
				int got = tabs2_receive(event, sizeof(event), 50);

				answer = got > 0 ? bt_qca_segment_answer(event, (unsigned)got) : 0;
				if (got != 0 && answer <= 0) {
					say("bt: piece %u: %d: %02x %02x %02x %02x %02x %02x %02x %02x\n", i, got, event[0], event[1], event[2], event[3],
					    event[4], event[5], event[6], event[7]);
				}
			}
			if (answer <= 0) {
				say("bt: %s: piece %u %s (SR %#x, RXFS %#x, CTS %u)\n", name, i, answer < 0 ? "refused" : "not answered", rd(SR), rd(RXFS),
				    rd(tlmm + 2 * 0x1000 + 4) & 1);
				return false;
			}
		}
	}
	say("bt: %s taken (%u pieces, mode %u)\n", name, bt_qca_segments((uint32_t)size), f.mode);
	return true;
}

static void
bt_thread(void *after, __unused wait_result_t w)
{
	static const uint8_t version[] = { 0x01, 0x00, 0xfc, 0x01, 0x19 }, reset[] = { 1, 3, 0x0c, 0 };
	static const uint8_t is_version[] = { 0, 2 }, is_reset[] = { 1, 3, 0x0c, 0 };
	uint8_t address[6] = { 0 };
	char text[24] = "";
	uint32_t fast = 1;
	int error;

	delay_for_interval((uint32_t)(uintptr_t)after, NSEC_PER_SEC);
	gcc = ml_io_map(0x01800000, 0x80000);
	tlmm = ml_io_map(0x01000000, 0x300000);
	uart = ml_io_map(0x078af000, 0x200);
	PE_parse_boot_argn("bt_fast", &fast, sizeof(fast));
	/* the address before Wi-Fi's, as Samsung gives them (and arch/arm64/boot/src/run.c tells Darwin) */
	if (PE_parse_boot_argn("wifi_mac", text, sizeof(text))) {
		for (unsigned i = 0, n = 0; text[i] != 0 && n < 12; i++) {
			int v = text[i] >= '0' && text[i] <= '9' ? text[i] - '0' : text[i] >= 'a' && text[i] <= 'f' ? text[i] - 'a' + 10 : -1;

			if (v >= 0) {
				address[n / 2] = (uint8_t)(address[n / 2] << 4 | v);
				n++;
			}
		}
		address[5]--;
	}
	if (!uart_on()) {
		say("bt: the UART's clocks do not come: %#x %#x\n", rd(gcc + 0x2044), rd(gcc + 0x203c));
		return;
	}
	wr(tlmm + 20 * 0x1000 + 4, 0);          /* off, then on */
	wr(tlmm + 20 * 0x1000, 1u << 9);
	sleep_ms(20);
	wr(tlmm + 20 * 0x1000 + 4, 2);
	sleep_ms(150);
	if (!uart_send(version, sizeof(version)) || !answered(0xff, is_version, 2, 500)) {
		say("bt: no answer (SR %#x)\n", rd(SR));
		return;
	}
	if (!download("rampatch_00440302.bin", address, false) || !download("nvm_00440302.bin", address, fast != 0)) {
		return;
	}
	sleep_ms(10);
	if (fast != 0) {
		/* the controller's speed is its configuration's from the reset on: 48 MHz (800 * 3 / 50) / 16 */
		(void)uart_send(reset, sizeof(reset));
		sleep_ms(5);
		wr(gcc + 0x204c, 3);
		wr(gcc + 0x2050, ~(50u - 3) & 0xffff);
		wr(gcc + 0x2054, ~50u & 0xffff);
		wr(gcc + 0x2044, rd(gcc + 0x2044) | 1);
		(void)wait_for(gcc + 0x2044, 1, 0);
		wr(CSR, 0xff);
		rx_quiet = 12;
		sleep_ms(300);
		rx_left = 0;
	}
	for (unsigned i = 0;; i++) {
		uint8_t byte;

		while (receive_byte(&byte, now_us() + 5000)) {
		}
		if (uart_send(reset, sizeof(reset)) && answered(0x0e, is_reset, sizeof(is_reset), 1000)) {
			break;
		}
		if (i == 3) {
			say("bt: no answer to a reset after the firmware (SR %#x, CTS %u)\n", rd(SR), rd(tlmm + 2 * 0x1000 + 4) & 1);
			return;
		}
	}
	error = board_bt_start(&tabs2);
	say("bt: the controller runs its firmware at %s baud; Darwin's from here on: %d\n", fast ? "3000000" : "115200", error);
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
