/*
 * The Galaxy Tab S2's sound (boot-arg snd=1; snd=2 a test tone as well): the audio DSP loaded and started by TrustZone (PAS id 1,
 * its own signed firmware, as board/venus_boot.c does the video core's), spoken to over the shared memory (SMD, channel
 * "apr_audio_svc": APR packets), its I2S port, a device path and a stream set up; the RT5659 codec behind it by I2C.
 *
 * Every number is from this tablet while Samsung's own kernel played a tone (TWRP with the DSP started, 22.12.2026: the codec's
 * registers while it sounds, the clocks, the pins) or from that kernel's source (q6afe.c, q6adm.c, q6asm.c, msm8952_rt5659.c, smd.c).
 * What Darwin plays comes from board/audio.c (/dev/hakios-audio, components/audio), 48 kHz, two channels of 16 bits.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/processor.h>
#include <kern/thread.h>
#include <kern/cpu_data.h>
#include <libkern/libkern.h>
#include <libkern/OSAtomic.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include <sys/board/audio.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>

#include "kernel.h"
#include "board.h"
#include "cache.h"
#include "log.h"
#include "scm.h"
#include "mdt.h"

HAKIOS_DEFINE_SAY(ml_get_interrupts_enabled())

#include "mmio.h"
#include "time.h"

static vm_offset_t tlmm;
#define HAKIOS_TLMM             tlmm
#include "tlmm.h"
#include "i2c_gpio.h"

extern const uint8_t *hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out);
extern int hakios_t813_spmi(bool write, unsigned addr, uint8_t *v);
void hakios_snd8976_init(void);

/* ---- the DSP, started ---- */

#define ADSP_PLACE              0x8c200000u     /* reloc_region@0, qcom,lpass@c200000's: 31 MB */
#define ADSP_PLACE_SIZE         0x1f00000u
#define PAS_ADSP                1
#define GCC                     0x01800000u

static bool
dsp_start(void)
{
	struct elf_segment segment;
	uint64_t size = 0, answer = 0, lowest = ~0ull, highest = 0;
	const uint8_t *header = hakios_image_file("fw", "adsp.mdt", &size, NULL);
	vm_offset_t meta = 0, region, gcc = ml_io_map(GCC, 0x80000);
	uint32_t count, differ = 0, resumed = 0;
	int r;

	if (header == NULL || size < 0x40) {
		say("snd: no adsp.mdt\n");
		return false;
	}
	count = *(const uint16_t *)(header + 0x2c);
	for (uint32_t i = 0; i < count; i++) {
		mdt_segment(header, i, &segment);
		if (mdt_loaded(&segment)) {
			lowest = MIN(lowest, segment.paddr);
			highest = MAX(highest, segment.paddr + segment.memory_size);
		}
	}
	highest = (highest + 0xfff) & ~0xfffull;
	if (count == 0 || count > 40 || highest <= lowest || highest - lowest > ADSP_PLACE_SIZE) {
		say("snd: the DSP's image: %u segments, %#llx to %#llx: not one to load\n", count, lowest, highest);
		return false;
	}
	if (kmem_alloc_contig(kernel_map, &meta, round_page(size), PAGE_MASK, 0x90000000 >> PAGE_SHIFT, 0,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return false;
	}
	/* TrustZone's hashing clock at 80 MHz (its branches are voted on already: board/venus_boot.c) */
	wr(gcc + 0x45004, rd(gcc + 0x45004) | 7u);
	memcpy((void *)meta, header, size);
	FlushPoC_DcacheRegion(meta, round_page(size));
	__builtin_arm_dsb(0xf);
	r = hakios_scm_call(SCM_SIP | SCM_PAS_INIT_IMAGE, SCM_VALUE_AND_BUFFER, PAS_ADSP, kvtophys(meta), 0, &answer);
	say("snd: TrustZone, the DSP's header: %d, answer %#llx\n", r, answer);
	if (r != 0 || answer != 0) {
		return false;
	}
	r = hakios_scm_call(SCM_SIP | SCM_PAS_MEM_SETUP, SCM_THREE_VALUES, PAS_ADSP, ADSP_PLACE, highest - lowest, &answer);
	say("snd: TrustZone, its place, %#llx bytes: %d, answer %#llx\n", highest - lowest, r, answer);
	if (r != 0 || answer != 0 || (region = ml_io_map(ADSP_PLACE, highest - lowest)) == 0) {
		return false;
	}
	FlushPoC_DcacheRegion(region, highest - lowest);
	__builtin_arm_dsb(0xf);
	for (uint64_t at = 0; at < highest - lowest; at += 4) {
		wr(region + at, 0);
	}
	for (int pass = 0; pass < 2; pass++) {
		for (uint32_t i = 0; i < count; i++) {
			char name[24];
			uint64_t got = 0;
			const uint8_t *data;

			mdt_segment(header, i, &segment);
			if (!mdt_loaded(&segment) || segment.file_size == 0) {
				continue;
			}
			snprintf(name, sizeof(name), "adsp.b%02u", i);
			if ((data = hakios_image_file("fw", name, &got, NULL)) == NULL || got < segment.file_size) {
				say("snd: %s missing or short\n", name);
				return false;
			}
			for (uint32_t at = 0; at < segment.file_size; at += 4) {
				uint32_t word = 0;

				memcpy(&word, data + at, MIN(segment.file_size - at, 4));
				if (pass == 0) {
					wr(region + (segment.paddr - lowest) + at, word);
				} else {
					differ += rd(region + (segment.paddr - lowest) + at) != word;
				}
			}
		}
		__builtin_arm_dsb(0xf);
	}
	/* (one processor and no other thread until it is over: board/venus_boot.c) */
	disable_preemption();
	{
		register uint64_t x0 __asm__("x0"), x1 __asm__("x1"), x2 __asm__("x2"), x3 __asm__("x3"), x4 __asm__("x4"), x5 __asm__("x5"),
		    x6 __asm__("x6"), x7 __asm__("x7");

		x0 = SCM_SIP | SCM_PAS_AUTH_AND_RESET; x6 = 0;
		for (;; resumed++) {
			x1 = SCM_ONE_VALUE; x2 = PAS_ADSP; x3 = x4 = x5 = x7 = 0;
			__asm__ volatile ("smc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3), "+r" (x4), "+r" (x5), "+r" (x6), "+r" (x7) :
			    : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
			if (x0 != SCM_INTERRUPTED || resumed > 1000000) {
				break;
			}
		}
		r = (int32_t)x0;
		answer = x1;
	}
	enable_preemption();
	say("snd: %u words differ; TrustZone, authenticate and start: %d, answer %#llx, interrupted %u times\n", differ, r, answer, resumed);
	return r == 0 && answer == 0;
}

/* ---- the shared memory: its items (the partition of the two processors, else the common part), and one SMD channel ---- */

#define SMEM_PHYS               0x86300000u
#define SMEM_BYTES              0x100000u
#define DSP_HOST                2
#define DOORBELL                0x0b011008u     /* bit 8: SMD to the audio DSP */

static vm_offset_t smem, doorbell;

static vm_offset_t
smem_item(uint32_t item, uint32_t *bytes)
{
	const uint32_t table = SMEM_BYTES - 0x1000;
	uint32_t n = rd(smem + table) == 0x434f5424 ? rd(smem + table + 8) : 0;

	for (uint32_t i = 0; i < n && i < 64; i++) {
		uint32_t e = table + 32 + 48 * i, o = rd(smem + e), s = rd(smem + e + 4), hosts = rd(smem + e + 12), end, at;

		if ((hosts != DSP_HOST << 16 && hosts != DSP_HOST) || o == 0 || o > SMEM_BYTES - 32 || s > SMEM_BYTES - o ||
		    rd(smem + o) != 0x54525024) {
			continue;
		}
		end = o + MIN(rd(smem + o + 12), s);
		for (at = o + 32; at + 16 <= end;) {
			uint32_t w0 = rd(smem + at), size = rd(smem + at + 4), pad = rd(smem + at + 8);

			if ((w0 & 0xffff) != 0xa5a5 || size > s) {
				break;
			}
			if (w0 >> 16 == item) {
				*bytes = size - (pad & 0xffff);
				return smem + at + 16 + (pad >> 16);
			}
			at += 16 + (pad >> 16) + size;
		}
	}
	if (item < 512 && rd(smem + 0xd0 + 16 * item) != 0 && (rd(smem + 0xdc + 16 * item) & ~3u) == 0) {
		uint32_t o = rd(smem + 0xd4 + 16 * item);

		*bytes = rd(smem + 0xd8 + 16 * item);
		if (o != 0 && o < SMEM_BYTES && *bytes <= SMEM_BYTES - o) {
			return smem + o;
		}
	}
	return 0;
}

enum { F_DSR, F_CTS, F_CD, F_RI, F_HEAD, F_TAIL, F_STATE, F_BLOCK };
enum { ST_CLOSED, ST_OPENING, ST_OPENED };
static struct {
	vm_offset_t mine, theirs, out, in;
	uint32_t fifo;
	bool words;                     /* the flags are words, not bytes */
} ch;

static void
flag_set(vm_offset_t side, unsigned flag, uint32_t v)
{
	if (ch.words) {
		wr(side + 4 + 4 * flag, v);
	} else {
		*(volatile uint8_t *)(side + 4 + flag) = (uint8_t)v;
	}
}
#define AT_TAIL                 (ch.words ? 36u : 12u)
#define AT_HEAD                 (ch.words ? 40u : 16u)

static void
ring(void)
{
	__builtin_arm_dsb(0xf);
	wr(doorbell, 1u << 8);
}

static void
channel_state(uint32_t state)
{
	flag_set(ch.mine, F_DSR, state != ST_CLOSED);
	flag_set(ch.mine, F_CTS, state != ST_CLOSED);
	flag_set(ch.mine, F_CD, state != ST_CLOSED);
	wr(ch.mine, state);
	flag_set(ch.mine, F_STATE, 1);
	ring();
}

/* the channel NAME, once the DSP has made it: found and opened */
static bool
channel_open(const char *name, unsigned ms)
{
	uint32_t bytes = 0, seen = 0;

	for (unsigned waited = 0; waited < ms; waited += 10, sleep_ms(10)) {
		static const struct { uint32_t table, info, fifo; } where[] = { { 13, 14, 338 }, { 266, 138, 202 } };

		for (unsigned w = 0; w < 2; w++) {
			vm_offset_t table = smem_item(where[w].table, &bytes);

			for (uint32_t i = 0; table != 0 && i < 64 && 32 * i + 32 <= bytes; i++) {
				char got[21];
				uint32_t cid = rd(table + 32 * i + 20), kind = rd(table + 32 * i + 24), info_bytes = 0, fifo_bytes = 0;
				vm_offset_t info, fifo;

				if (rd(table + 32 * i + 28) == 0) {
					continue;
				}
				for (unsigned c = 0; c < 20; c++) {
					got[c] = *(volatile char *)(table + 32 * i + c);
				}
				got[20] = 0;
				if (waited % 2000 == 1990 || (i >= seen && w == 0)) {
					say("snd: SMD channel %u of table %u: \"%s\", id %u, kind %#x\n", i, where[w].table, got, cid, kind);
					seen = MAX(seen, i + 1);
				}
				if (strncmp(got, name, 20) != 0 || (kind & 0xff) != 1) {
					continue;
				}
				info = smem_item(where[w].info + cid, &info_bytes);
				fifo = smem_item(where[w].fifo + cid, &fifo_bytes);
				if (info == 0 || fifo == 0 || (info_bytes != 40 && info_bytes != 88) || fifo_bytes < 1024) {
					say("snd: \"%s\": %u and %u bytes: not looked for\n", got, info_bytes, fifo_bytes);
					continue;
				}
				ch.words = info_bytes == 88;
				ch.mine = info;
				ch.theirs = info + info_bytes / 2;
				ch.fifo = fifo_bytes / 2;
				ch.out = fifo;
				ch.in = fifo + ch.fifo;
				wr(ch.mine + AT_HEAD, 0);
				wr(ch.theirs + AT_TAIL, 0);
				flag_set(ch.mine, F_BLOCK, 0);
				channel_state(ST_OPENING);
				for (unsigned t = 0; t < 2000; t++, sleep_ms(1)) {
					uint32_t s = rd(ch.theirs);

					if (s == ST_OPENING || s == ST_OPENED) {
						channel_state(ST_OPENED);
						for (; t < 2000 && rd(ch.theirs) != ST_OPENED; t++) {
							sleep_ms(1);
						}
						say("snd: SMD channel \"%s\" is open (%u ms), theirs %u, %u bytes each way\n", got, t,
						    rd(ch.theirs), ch.fifo);
						return rd(ch.theirs) == ST_OPENED;
					}
				}
				say("snd: SMD channel \"%s\" does not open: theirs %u\n", got, rd(ch.theirs));
				return false;
			}
		}
	}
	say("snd: the DSP makes no channel \"%s\"\n", name);
	return false;
}

static LCK_GRP_DECLARE(snd_group, "hakios-snd8976");
static LCK_MTX_DECLARE(send_lock, &snd_group);
static LCK_MTX_DECLARE(command_lock, &snd_group);
static LCK_SPIN_DECLARE(ring_lock, &snd_group);

static bool
channel_send(const uint32_t *packet, uint32_t bytes)
{
	uint32_t head[5] = { bytes, 0, 0, 0, 0 }, at, tail, words = (bytes + 3) / 4;
	bool ok = false;

	lck_mtx_lock(&send_lock);
	for (unsigned t = 0; t < 100; t++, sleep_ms(1)) {
		at = rd(ch.mine + AT_HEAD);
		tail = rd(ch.mine + AT_TAIL);
		if (((tail - at - 4) & (ch.fifo - 1)) >= 20 + 4 * words) {
			ok = true;
			break;
		}
	}
	if (ok) {
		for (uint32_t i = 0; i < 5 + words; i++) {
			wr(ch.out + at, i < 5 ? head[i] : packet[i - 5]);
			at = (at + 4) & (ch.fifo - 1);
		}
		__builtin_arm_dsb(0xf);
		wr(ch.mine + AT_HEAD, at);
		flag_set(ch.mine, F_HEAD, 1);
		ring();
	}
	lck_mtx_unlock(&send_lock);
	return ok;
}

/* ---- APR ---- */

#define SVC_CORE                3
#define SVC_AFE                 4
#define SVC_ASM                 7
#define SVC_ADM                 8
#define BASIC_RESULT            0x000110e8u
#define WRITE_DONE              0x00010d99u
#define WRITE_TOKEN             0x80000000u

static struct {
	volatile uint32_t token, opcode, bytes;
	uint32_t words[16];
	volatile bool come;
} answer;
static uint32_t token_last = 0x100;
static volatile uint32_t returned, writes_done, writes_bad, others;

static bool
apr_send(uint8_t service, uint16_t port, uint32_t token, uint32_t opcode, const void *payload, uint32_t bytes)
{
	uint32_t p[5 + 64];

	if (bytes > 256) {
		return false;
	}
	bzero(p, sizeof(p));
	p[0] = 0x250 | (20 + bytes) << 16;              /* a command in sequence, five words of header, version 0 */
	p[1] = service | 5u << 8 | (uint32_t)port << 16;        /* from: this service of ours, the application processors */
	p[2] = service | 4u << 8 | (uint32_t)port << 16;        /* to: the DSP's */
	p[3] = token;
	p[4] = opcode;
	if (bytes != 0) {
		memcpy(&p[5], payload, bytes);
	}
	return channel_send(p, 20 + bytes);
}

/* one packet, if there is one */
static bool
apr_receive(void)
{
	static uint32_t p[128];
	uint32_t at = rd(ch.theirs + AT_TAIL), head = rd(ch.theirs + AT_HEAD), have = (head - at) & (ch.fifo - 1), bytes, words, opcode, *said;

	if (have < 20) {
		return false;
	}
	bytes = rd(ch.in + at);
	words = (bytes + 3) / 4;
	if (have < 20 + 4 * words) {
		if (bytes > ch.fifo) {
			wr(ch.theirs + AT_TAIL, head);  /* (nonsense: all of it dropped) */
		}
		return false;
	}
	at = (at + 20) & (ch.fifo - 1);
	bzero(p, 21 * 4);
	for (uint32_t i = 0; i < words; i++) {
		if (i < 128) {
			p[i] = rd(ch.in + at);
		}
		at = (at + 4) & (ch.fifo - 1);
	}
	__builtin_arm_dsb(0xf);
	wr(ch.theirs + AT_TAIL, at);
	flag_set(ch.mine, F_TAIL, 1);
	ring();
	opcode = p[4];
	said = &p[MAX(p[0] >> 4 & 0xf, 5)];     /* (the DSP's own headers are six words long) */
	if ((p[3] & WRITE_TOKEN) != 0 && (opcode == WRITE_DONE || opcode == BASIC_RESULT)) {
		if (opcode == BASIC_RESULT || said[3] != 0) {
			OSIncrementAtomic((volatile SInt32 *)&writes_bad);
		}
		OSIncrementAtomic((volatile SInt32 *)&writes_done);
		OSBitOrAtomic(1u << (p[3] & 31), &returned);
	} else if (!answer.come && p[3] == answer.token) {
		answer.opcode = opcode;
		answer.bytes = bytes - MIN(bytes, 20);
		memcpy(answer.words, said, sizeof(answer.words));
		__builtin_arm_dmb(0xb);
		answer.come = true;
	} else if (others++ < 20) {
		say("snd: the DSP says %#x to token %#x: %#x %#x\n", opcode, p[3], said[0], said[1]);
	}
	return true;
}

static bool
command(const char *what, uint8_t service, uint16_t port, uint32_t opcode, const void *payload, uint32_t bytes, uint32_t wanted)
{
	bool good = false;

	lck_mtx_lock(&command_lock);
	answer.token = ++token_last;
	answer.come = false;
	if (apr_send(service, port, answer.token, opcode, payload, bytes)) {
		for (unsigned t = 0; t < 1000 && !answer.come; t++) {
			sleep_ms(1);
		}
	}
	if (!answer.come) {
		say("snd: %s (%#x): NO ANSWER\n", what, opcode);
	} else if (answer.opcode == BASIC_RESULT) {
		say("snd: %s: %s (%#x: %#x)\n", what, hakios_apr_status_name(answer.words[1]), answer.words[0], answer.words[1]);
		good = answer.words[1] == 0 && wanted == 0;
	} else {
		say("snd: %s: %#x: %#x %#x\n", what, answer.opcode, answer.words[0], answer.words[1]);
		good = answer.opcode == wanted;
	}
	answer.come = true;
	lck_mtx_unlock(&command_lock);
	return good;
}

/* ---- the port, the path, the stream ---- */

#define PORT                    0x1006          /* AFE_PORT_ID_QUATERNARY_MI2S_RX */
#define RATE                    48000
#define PERIODS                 8
#define PERIOD_FRAMES           480             /* 10 ms */
#define PERIOD_BYTES            (PERIOD_FRAMES * 4)
#define SESSION                 1
#define STREAM_PORT             (SESSION << 8 | 1)

static vm_offset_t buffer;
static uint64_t buffer_dsp;
static uint32_t map_handle;

static bool
port_param(const char *what, uint32_t param, const void *data, uint16_t bytes)
{
	struct {
		uint16_t port, bytes;
		uint32_t low, high, handle, module, param;
		uint16_t size, reserved;
		uint8_t data[32];
	} __attribute__((packed)) p = { PORT, (uint16_t)(12 + bytes), 0, 0, 0, 0x0001020c, param, bytes, 0, { 0 } };

	memcpy(p.data, data, bytes);
	return command(what, SVC_AFE, 0, 0x000100ef, &p, 28 + bytes, 0);
}

static bool
port_on(void)
{
	struct { uint32_t version, bit, osr; uint16_t source, root, mode, reserved; } __attribute__((packed)) clock =
	    { 1, RATE * 32, 12288000, 1, 0, 1, 0 };
	struct { uint32_t version; uint16_t bits, lines, mono, master; uint32_t rate; uint16_t format, reserved; } __attribute__((packed)) i2s =
	    { 1, 16, 2 /* the second data line: qcom,msm-mi2s-rx-lines */, 0, 1, RATE, 0, 0 };
	uint16_t start[2] = { PORT, 0 };

	/* (Samsung's kernel asks the first way; the second is the same clock by its number, QUAD_MI2S_IBIT) */
	struct { uint32_t bytes, low, high, handle, module, param; uint16_t size, reserved; uint32_t version, id, hz; uint16_t how, root; uint32_t on; }
	    __attribute__((packed)) set = { 32, 0, 0, 0, 0x0001028f, 0x00010290, 20, 0, 1, 0x106, RATE * 32, 1, 0, 1 };

	return (port_param("the I2S port's bit clock, 1.536 MHz", 0x00010238, &clock, sizeof(clock)) ||
	           command("the bit clock, the other way", SVC_AFE, 0, 0x000100f3, &set, sizeof(set), 0)) &&
	       port_param("the I2S port: 2 channels of 16 bits, 48 kHz", 0x0001020d, &i2s, sizeof(i2s)) &&
	       command("the I2S port, started", SVC_AFE, 0, 0x000100e5, start, sizeof(start), 0);
}

static bool
stream_on(void)
{
	struct { uint16_t pool, regions; uint32_t property, low, high, size; } __attribute__((packed)) map =
	    { 3, 1, 0, (uint32_t)buffer_dsp, (uint32_t)(buffer_dsp >> 32), PERIODS * 4096 };
	struct { uint16_t flags, mode, end1, end2; uint32_t topology; uint16_t channels, bits; uint32_t rate; uint8_t map[8]; }
	    __attribute__((packed)) open = { 0, 1, PORT, 0xffff, 0x00010312, 2, 16, RATE, { 1, 2 } };
	struct { uint32_t matrix, sessions; uint16_t session, copps, copp[2]; } __attribute__((packed)) route = { 0, 1, SESSION, 1, { 0, 0 } };
	struct { uint32_t flags; uint16_t sink, bits; uint32_t topology, format; } __attribute__((packed)) write = { 0, 0, 16, 0x00010c68, 0x00010da5 };
	struct { uint32_t size; uint16_t channels, bits; uint32_t rate; uint16_t is_signed, reserved; uint8_t map[8]; } __attribute__((packed)) format =
	    { 20, 2, 16, RATE, 1, 0, { 1, 2 } };
	uint32_t run[3] = { 0, 0, 0 };

	if (!command("our memory, mapped", SVC_ASM, 0, 0x00010d92, &map, sizeof(map), 0x00010d93)) {
		return false;
	}
	map_handle = answer.words[0];
	if (!command("the device path", SVC_ADM, PORT, 0x00010326, &open, sizeof(open), 0x00010329) || answer.words[0] != 0) {
		return false;
	}
	route.copp[0] = (uint16_t)answer.words[1];
	return command("the stream, opened", SVC_ASM, STREAM_PORT, 0x00010db3, &write, sizeof(write), 0) &&
	       command("the stream, routed", SVC_ADM, 0, 0x00010325, &route, sizeof(route), 0) &&
	       command("the stream's format", SVC_ASM, STREAM_PORT, 0x00010d98, &format, sizeof(format), 0) &&
	       command("the stream, run", SVC_ASM, STREAM_PORT, 0x00010daa, run, sizeof(run), 0);
}

/* ---- the codec ---- */

static struct i2c_gpio codec_bus = { .sda = 22, .scl = 23 };
#include "rt5659_t813.h"        /* its registers while Samsung's kernel plays through the speakers */

static bool
codec_write(uint16_t reg, uint16_t v)
{
	bool ok;

	if (!i2c_gpio_take(&codec_bus)) {
		return false;
	}
	i2c_gpio_start(&codec_bus);
	ok = i2c_gpio_write(&codec_bus, 0x1b << 1) && i2c_gpio_write(&codec_bus, (uint8_t)(reg >> 8)) && i2c_gpio_write(&codec_bus, (uint8_t)reg) &&
	    i2c_gpio_write(&codec_bus, (uint8_t)(v >> 8)) && i2c_gpio_write(&codec_bus, (uint8_t)v);
	i2c_gpio_stop(&codec_bus);
	i2c_gpio_give_back(&codec_bus);
	return ok;
}

static bool
codec_read(uint16_t reg, uint16_t *v)
{
	bool ok;

	if (!i2c_gpio_take(&codec_bus)) {
		return false;
	}
	i2c_gpio_start(&codec_bus);
	ok = i2c_gpio_write(&codec_bus, 0x1b << 1) && i2c_gpio_write(&codec_bus, (uint8_t)(reg >> 8)) && i2c_gpio_write(&codec_bus, (uint8_t)reg);
	if (ok) {
		i2c_gpio_start(&codec_bus);
		ok = i2c_gpio_write(&codec_bus, 0x1b << 1 | 1);
	}
	if (ok) {
		*v = (uint16_t)(i2c_gpio_read(&codec_bus, true) << 8);
		*v |= i2c_gpio_read(&codec_bus, false);
	}
	i2c_gpio_stop(&codec_bus);
	i2c_gpio_give_back(&codec_bus);
	return ok;
}

static void
codec_power(void)
{
	static const struct { unsigned addr; uint8_t v; } ldo[] = {      /* the PMIC's gpio 7: the codec's LDO on (snd_probe.c) */
		{ 0xc641, 2 }, { 0xc642, 5 }, { 0xc645, 2 }, { 0xc640, 0x11 }, { 0xc646, 0x80 },
	};
	vm_offset_t gcc = ml_io_map(GCC, 0x80000);

	for (unsigned i = 0; i < sizeof(ldo) / sizeof(ldo[0]); i++) {
		uint8_t v = ldo[i].v;

		(void)hakios_t813_spmi(true, ldo[i].addr, &v);
	}
	wr(GPIO_IO(144), 2);
	wr(GPIO_CFG(144), CFG_OUTPUT | PULL_NONE);
	/* its master clock, 24 MHz: camss_gp1, GPLL0 x 3 / 100, on pin 32 */
	wr(gcc + 0x55008, 3);
	wr(gcc + 0x5500c, ~(100u - 3u));
	wr(gcc + 0x55010, ~100u);
	wr(gcc + 0x55004, 2u << 12 | 1u << 8 | 1u);
	wr(gcc + 0x55000, rd(gcc + 0x55000) | 1u);
	delay_for_interval(100, NSEC_PER_USEC);
	wr(gcc + 0x55018, rd(gcc + 0x55018) | 1u);
	wr(GPIO_CFG(32), 2u << 2 | 3u << 6);
	/* the I2S pins */
	wr(GPIO_CFG(102), 1u << 2 | 3u << 6);
	wr(GPIO_CFG(105), 1u << 2 | 3u << 6);
	wr(GPIO_CFG(134), 3u << 2 | 3u << 6);
	wr(GPIO_CFG(135), 3u << 2 | 3u << 6);
	sleep_ms(300);
	say("snd: the codec's clock: %#x %#x\n", rd(gcc + 0x55000), rd(gcc + 0x55018));
}

static bool
codec_on(void)
{
	unsigned bad = 0, differ = 0;
	uint16_t v = 0;

	(void)codec_write(0, 0);                /* a reset */
	sleep_ms(20);
	/* everything but the power, then the power in the driver's order (bias, PLL, converters, mixers, volumes), then the rest of it */
	for (unsigned i = 0; i < sizeof(rt5659_playing) / sizeof(rt5659_playing[0]); i++) {
		if (rt5659_playing[i].reg >= 0x61 && rt5659_playing[i].reg <= 0x66) {
			continue;
		}
		bad += !codec_write(rt5659_playing[i].reg, rt5659_playing[i].v);
	}
	for (unsigned pass = 0; pass < 2; pass++) {
		static const uint8_t order[] = { 0x63, 0x64, 0x65, 0x62, 0x61, 0x66 };

		for (unsigned k = 0; k < sizeof(order); k++) {
			for (unsigned i = 0; i < sizeof(rt5659_playing) / sizeof(rt5659_playing[0]); i++) {
				if (rt5659_playing[i].reg == order[k]) {
					/* (the reference's fast start bits 14 and 3 go up a moment after it) */
					uint16_t w = rt5659_playing[i].v;

					bad += !codec_write(order[k], order[k] == 0x63 && pass == 0 ? w & (uint16_t)~0x4008 : w);
				}
			}
		}
		sleep_ms(20);
	}
	for (unsigned i = 0; i < sizeof(rt5659_playing) / sizeof(rt5659_playing[0]); i++) {
		if (codec_read(rt5659_playing[i].reg, &v) && v != rt5659_playing[i].v && differ++ < 12) {
			say("snd: codec register %#x reads %#x, not %#x\n", rt5659_playing[i].reg, v, rt5659_playing[i].v);
		}
	}
	say("snd: the codec: %u writes refused, %u registers read otherwise\n", bad, differ);
	return bad == 0;
}

/* ---- what is played ---- */

#define RING_FRAMES             8192            /* 170 ms */
static int16_t ring_frames[RING_FRAMES * 2];
static volatile uint32_t ring_in, ring_out;
static uint32_t tone_at, tone_left;

static uint32_t
sink(const int16_t *frames, uint32_t count)
{
	uint32_t in = ring_in, room;

	for (unsigned t = 0; (room = RING_FRAMES - (in - ring_out)) < count && t < 100; t++) {
		sleep_ms(2);
	}
	count = MIN(count, room);
	for (uint32_t i = 0; i < count; i++, in++) {
		ring_frames[in % RING_FRAMES * 2] = frames[2 * i];
		ring_frames[in % RING_FRAMES * 2 + 1] = frames[2 * i + 1];
	}
	__builtin_arm_dmb(0xb);
	ring_in = in;
	return count;
}

static void
period_send(unsigned period)
{
	int16_t *to = (int16_t *)(buffer + 4096 * period);
	uint32_t out = ring_out, have = MIN(ring_in - out, PERIOD_FRAMES);
	uint32_t write[8] = { (uint32_t)(buffer_dsp + 4096 * period), (uint32_t)((buffer_dsp + 4096 * period) >> 32), map_handle, PERIOD_BYTES,
		              period, 0, 0, 0 };
	uint32_t below = 0, generation;
	bool muted = false;

	hakios_audio_volume(&below, &muted, &generation);
	bzero(to, PERIOD_BYTES);
	for (uint32_t i = 0; i < have && !muted; i++) {
		to[2 * i] = ring_frames[(out + i) % RING_FRAMES * 2];
		to[2 * i + 1] = ring_frames[(out + i) % RING_FRAMES * 2 + 1];
	}
	ring_out = out + have;
	for (uint32_t i = 0; i < PERIOD_FRAMES && tone_left != 0; i++, tone_left--) {   /* 1 kHz, 24 dB under the loudest */
		static const int16_t quarter[13] = { 0, 261, 518, 765, 1000, 1217, 1414, 1587, 1732, 1848, 1932, 1983, 2000 };
		uint32_t a = tone_at++ % 48, b = a % 24;
		int16_t s = quarter[b <= 12 ? b : 24 - b];

		to[2 * i] = to[2 * i + 1] = a < 24 ? s : -s;
	}
	hakios_cache_clean((uintptr_t)to, (uintptr_t)to + PERIOD_BYTES);
	__builtin_arm_dsb(0xf);
	(void)apr_send(SVC_ASM, STREAM_PORT, WRITE_TOKEN | period, 0x00010dab, write, sizeof(write));
}

static void
receiver(__unused void *p, __unused wait_result_t w)
{
	thread_set_thread_name(current_thread(), "hakios sound link");
	for (;;) {
		while (apr_receive()) {
		}
		sleep_ms(2);
	}
}

static void
snd_thread(void *argument, __unused wait_result_t w)
{
	const uint32_t mode = (uint32_t)(uintptr_t)argument;
	vm_offset_t csr;
	uint32_t sid = 0, bad_said = 0;
	uint64_t began, last;
	thread_t thread;

	thread_set_thread_name(current_thread(), "hakios sound");
	sleep_ms(45 * 1000);            /* (the video core first: TrustZone starts one at a time, and has its page tables by then) */
	tlmm = ml_io_map(hakios_board()->pins.tlmm, 0x300000);
	smem = ml_io_map(SMEM_PHYS, SMEM_BYTES);
	doorbell = ml_io_map(DOORBELL & ~0xfffu, 0x1000) + (DOORBELL & 0xfff);
	codec_power();
	if (!dsp_start() || !channel_open("apr_audio_svc", 15000)) {
		return;
	}
	if (kernel_thread_start(receiver, NULL, &thread) != KERN_SUCCESS) {
		return;
	}
	thread_deallocate(thread);
	for (unsigned t = 0; t < 20 && !command("is the DSP ready", SVC_CORE, 0, 0x0001290c, NULL, 0, 0x0001290d); t++) {
		sleep_ms(200);
	}
	if ((csr = ml_io_map(0x0c051000, 0x1000)) != 0) {
		wr(csr, rd(csr) | 0x02020002);  /* the pins of the fourth I2S to that port */
		say("snd: LPASS pin mux %#x\n", rd(csr));
	}
	if (kmem_alloc_contig(kernel_map, &buffer, PERIODS * 4096, PAGE_MASK, 0xffffffff >> PAGE_SHIFT, 0, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return;
	}
	hakios_cache_flush(buffer, buffer + PERIODS * 4096);
	PE_parse_boot_argn("snd_sid", &sid, sizeof(sid));
	buffer_dsp = kvtophys(buffer) | (uint64_t)sid << 32;
	say("snd: our memory at %#llx\n", buffer_dsp);
	if (!port_on() || !codec_on() || !stream_on()) {
		return;
	}
	if (mode == 2) {
		tone_left = RATE * 3;
	}
	returned = 0;
	began = last = now_us();
	for (unsigned p = 0; p < PERIODS; p++) {
		period_send(p);
	}
	hakios_audio_set_sink("the tablet's speakers", sink);
	for (;;) {
		uint32_t back = returned;

		if (back != 0) {
			OSBitAndAtomic(~back, &returned);
			for (unsigned p = 0; p < PERIODS; p++) {
				if (back & 1u << p) {
					period_send(p);
				}
			}
		}
		if (now_us() - last > 5000000 && bad_said < 4) {
			bad_said++;
			last = now_us();
			say("snd: %u periods of 10 ms played in %llu ms, %u refused\n", writes_done, (last - began) / 1000, writes_bad);
		}
		sleep_ms(3);
	}
}

void
hakios_snd8976_init(void)
{
	uint32_t on = 0;
	thread_t thread;

	if (hakios_board_has(HAKIOS_HAS_SDHCI_MSM8976) && PE_parse_boot_argn("snd", &on, sizeof(on)) && on != 0 &&
	    kernel_thread_start(snd_thread, (void *)(uintptr_t)on, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}