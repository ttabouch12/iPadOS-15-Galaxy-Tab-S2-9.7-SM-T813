/*
 * A live look at the running tablet from the computer on the USB cable (included by ci_usb.c; shim/probe.py is the other end).
 * Datagrams to port 7777, answered to where they came from, the first character saying what an answer is:
 *   HAKIOS-LOG       for the next 10 s: 'L' the log as it is written, 'S' a line of numbers a second
 *   HAKIOS-TAP X:Y:S,...   touches, as boot-arg taps= has them (input.c)
 *   HAKIOS-SHOT      'P' the panel's picture, half its size each way, 16 bits a pixel
 */
#include <kern/processor.h>
#include <kern/task.h>
#include <sys/proc_internal.h>
#include <arm/cpu_data_internal.h>

extern uint32_t hakios_ramlog_copy(uint32_t *at, char *to, uint32_t room);      /* loader_return.c */
extern void hakios_taps(const char *taps);                                      /* input.c */
extern uint32_t hakios_t813_scanout(void);                                      /* MiniIOMobileFramebuffer.cpp */
extern bool hakios_gpu_busy(void);                                              /* adreno5.h */
extern volatile int hakios_soc_tenths;                                          /* cpufreq.c */
extern volatile unsigned hakios_a72_mhz, hakios_a53_mhz, hakios_gpu_mhz;
extern volatile uint32_t hakios_frames_shown;
void hakios_probe_frame(void);

#define PROBE_ROOM      1400
#define SHOT_W          768
#define SHOT_H          1024

static struct {
	uint8_t mac[6], ip[4], port[2];
	volatile uint64_t until;
	volatile bool shot, tap;
	char taps[768];
	volatile uint64_t frame_at;
	volatile uint32_t frames, late, longest;        /* since the last line: over 20 ms, and the longest under 250 ms */
} pr;

/* from the display driver, a frame on its way to the panel */
void
hakios_probe_frame(void)
{
	const uint64_t now = mach_absolute_time();
	uint64_t ns;

	absolutetime_to_nanoseconds(now - pr.frame_at, &ns);
	pr.frame_at = now;
	pr.frames++;
	if (ns < 250 * NSEC_PER_MSEC) {
		pr.late += ns > 20 * NSEC_PER_MSEC;
		pr.longest = MAX(pr.longest, (uint32_t)(ns / NSEC_PER_MSEC));
	}
}

static bool
probe_send(uint8_t *f, uint32_t length)         /* LENGTH bytes at F + 42 */
{
	uint8_t *h = f + 14;
	uint32_t sum = 0;

	memcpy(f, pr.mac, 6);
	memcpy(f + 6, our_mac, 6);
	f[12] = 8; f[13] = 0;
	bzero(h, 28);
	h[0] = 0x45; h[2] = (uint8_t)((28 + length) >> 8); h[3] = (uint8_t)(28 + length); h[8] = 64; h[9] = 17;
	h[12] = 192; h[13] = 168; h[14] = 7; h[15] = 2;
	memcpy(h + 16, pr.ip, 4);
	for (unsigned i = 0; i < 20; i += 2) {
		sum += (uint32_t)h[i] << 8 | h[i + 1];
	}
	sum = (sum & 0xffff) + (sum >> 16);
	sum = ~((sum & 0xffff) + (sum >> 16));
	h[10] = (uint8_t)(sum >> 8); h[11] = (uint8_t)sum;
	h[20] = 7777 >> 8; h[21] = 7777 & 0xff;
	memcpy(h + 22, pr.port, 2);
	h[24] = (uint8_t)((8 + length) >> 8); h[25] = (uint8_t)(8 + length);
	return send_frame(NULL, f, 42 + length, true);
}

/* true: B was for us. On the USB thread: nothing here waits */
static bool
probe_command(const uint8_t *b, uint32_t length)
{
	const char *c = (const char *)b + 42 + 7;
	uint32_t n = length - 42 - 7;
	uint64_t span;

	if (length < 42 + 10 || b[12] != 8 || b[13] != 0 || b[14] != 0x45 || b[23] != 17 || b[36] != 7777 >> 8 ||
	    b[37] != (7777 & 0xff) || memcmp(b + 42, "HAKIOS-", 7) != 0) {
		return false;
	}
	memcpy(pr.mac, b + 6, 6);
	memcpy(pr.ip, b + 26, 4);
	memcpy(pr.port, b + 34, 2);
	nanoseconds_to_absolutetime(10 * NSEC_PER_SEC, &span);
	if (memcmp(c, "LOG", 3) == 0) {
		pr.until = mach_absolute_time() + span;
	} else if (n >= 4 && memcmp(c, "SHOT", 4) == 0) {
		pr.shot = true;
	} else if (memcmp(c, "TAP", 3) == 0 && n > 4 && !pr.tap) {
		n = MIN(n - 4, sizeof(pr.taps) - 1);
		memcpy(pr.taps, c + 4, n);
		pr.taps[n] = 0;
		pr.tap = true;
	}
	return true;
}

static void
probe_touches(__unused void *p, __unused wait_result_t w)
{
	for (;;) {
		if (pr.tap) {
			hakios_taps(pr.taps);
			pr.tap = false;
		}
		delay_for_interval(20, NSEC_PER_MSEC);
	}
}

static void
probe_shot(uint8_t *f)
{
	static struct { uint32_t pa; vm_offset_t va; } seen[16];        /* (the window server's few buffers, mapped once each) */
	static uint16_t *to;
	const uint32_t pa = hakios_t813_scanout();
	unsigned i = 0;

	while (i < 16 && seen[i].pa != 0 && seen[i].pa != pa) {
		i++;
	}
	if (pa == 0 || i == 16 || (to == NULL && (to = kalloc_data(SHOT_W * SHOT_H * 2, Z_WAITOK)) == NULL)) {
		say("probe: no picture: scanout %#x, buffer %u\n", pa, i);
		return;
	}
	if (seen[i].pa == 0) {
		seen[i].va = ml_io_map(pa, 1536 * 2048 * 4);
		seen[i].pa = pa;
	}
	for (uint32_t y = 0; y < SHOT_H; y++) {
		const volatile uint32_t *row = (const volatile uint32_t *)seen[i].va + y * 2 * 1536;

		for (uint32_t x = 0; x < SHOT_W; x++) {
			const uint32_t c = row[x * 2];

			to[y * SHOT_W + x] = (uint16_t)((c >> 19 & 31) << 11 | (c >> 10 & 63) << 5 | (c >> 3 & 31));
		}
	}
	for (uint32_t at = 0; at < SHOT_W * SHOT_H * 2; at += 1024) {
		f[42] = 'P';
		memcpy(f + 43, &at, 4);
		memcpy(f + 47, (const uint8_t *)to + at, 1024);
		(void)probe_send(f, 5 + 1024);
	}
}

#define PROBE_NAMES     48

static void
probe_thread(__unused void *p, __unused wait_result_t w)
{
	static uint8_t f[42 + PROBE_ROOM + 8];
	static struct { char name[17]; uint32_t count; } seen[PROBE_NAMES];
	const ml_topology_info_t *topology = ml_get_topology_info();
	uint32_t log_at = ~0u, looks = 0, gpu = 0;
	uint32_t idle[MAX_CPUS] = { 0 };
	uint64_t next = 0, second;

	nanoseconds_to_absolutetime(NSEC_PER_SEC, &second);
	thread_set_thread_name(current_thread(), "hakios probe");
	for (;;) {
		const uint64_t now = mach_absolute_time();

		if (pr.shot) {
			pr.shot = false;
			probe_shot(f);
		}
		if (now >= pr.until) {
			next = 0;
			delay_for_interval(50, NSEC_PER_MSEC);
			continue;
		}
		if (next == 0) {
			next = now + second;
			looks = gpu = pr.frames = pr.late = pr.longest = 0;
			bzero(seen, sizeof(seen));
			bzero(idle, sizeof(idle));
		}
		for (unsigned k = 0; k < 8; k++) {
			uint32_t n = hakios_ramlog_copy(&log_at, (char *)f + 43, PROBE_ROOM - 1);

			if (n == 0) {
				break;
			}
			f[42] = 'L';
			(void)probe_send(f, 1 + n);
		}
		looks++;
		gpu += hakios_frames_shown > 60 && hakios_gpu_busy();
		for (unsigned c = 0; c < topology->num_cpus && c < MAX_CPUS; c++) {
			cpu_data_t *cd = cpu_datap((int)c);
			thread_t t = cd != NULL ? cd->cpu_active_thread : THREAD_NULL;
			char name[17] = "kernel";

			if (t == THREAD_NULL || t == current_thread()) {
				idle[c]++;
				continue;
			}
			if (t == cpu_to_processor((int)c)->idle_thread) {
				idle[c]++;
				continue;
			}
			if (get_threadtask(t) != kernel_task) {
				void *q = get_threadtask(t) != TASK_NULL ? get_bsdtask_info(get_threadtask(t)) : NULL;

				strlcpy(name, q != NULL ? proc_name_address(q) : "?", sizeof(name));
			}
			for (unsigned i = 0; i < PROBE_NAMES; i++) {
				if (seen[i].count == 0) {
					strlcpy(seen[i].name, name, sizeof(name));
				}
				if (strncmp(seen[i].name, name, 16) == 0) {
					seen[i].count++;
					break;
				}
			}
		}
		if (now >= next) {
			char *line = (char *)f + 43;
			int at;

			f[42] = 'S';
			at = scnprintf(line, PROBE_ROOM - 1, "fps %u late %u longest %u temp %d.%d a72 %u a53 %u gpu %u gpubusy %u idle", pr.frames,
			    pr.late, pr.longest, hakios_soc_tenths / 10, hakios_soc_tenths % 10, hakios_a72_mhz, hakios_a53_mhz, hakios_gpu_mhz,
			    gpu * 100 / looks);
			for (unsigned c = 0; c < topology->num_cpus && c < MAX_CPUS; c++) {
				at += scnprintf(line + at, (size_t)(PROBE_ROOM - 1 - at), " %s%u", topology->cpus[c].l2_access_penalty == 0 ? "B" : "",
				    idle[c] * 100 / looks);
			}
			at += scnprintf(line + at, (size_t)(PROBE_ROOM - 1 - at), " top");
			for (unsigned k = 0; k < 10; k++) {
				unsigned best = 0;

				for (unsigned i = 1; i < PROBE_NAMES; i++) {
					best = seen[i].count > seen[best].count ? i : best;
				}
				if (seen[best].count == 0) {
					break;
				}
				at += scnprintf(line + at, (size_t)(PROBE_ROOM - 1 - at), " %s=%u", seen[best].name, seen[best].count * 100 / looks);
				seen[best].count = 0;
			}
			(void)probe_send(f, 1 + (uint32_t)at);
			next = 0;
		}
		delay_for_interval(4, NSEC_PER_MSEC);
	}
}

static void
probe_start(void)
{
	thread_t t;

	if (kernel_thread_start_priority(probe_thread, NULL, BASEPRI_KERNEL, &t) == KERN_SUCCESS) {
		thread_deallocate(t);
	}
	if (kernel_thread_start(probe_touches, NULL, &t) == KERN_SUCCESS) {
		thread_deallocate(t);
	}
}