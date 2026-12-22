/*
 * /dev/hakios-touch: a queue of touch samples (see sys/board/input.h).
 *
 * The node is open to every user, as the window server reading it (inject26.c, in backboardd) is
 * not root; but what goes through it is every touch on the screen, a passcode's among them, and
 * what is written to it is taken for touches. So:
 *   - only root writes (rwtouch, from the run's jobs or a shell): any other program's samples
 *     would be taps on whatever the screen shows -- an "Allow", a purchase -- refused with EPERM;
 *   - one program reads, the first to open the node for reading (the window server, at its
 *     start): a second gets EBUSY while the first is alive. Two readers would share the queue,
 *     each taking samples from the other -- touches lost to the screen -- and a second could be
 *     any application, watching the passcode typed. Root is let through (a look with rwtouch
 *     read, knowing that it takes them).
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread_call.h>
#include <libkern/libkern.h>
#include <miscfs/devfs/devfs.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/proc.h>
#include <sys/board/input.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <pexpert/pexpert.h>

#include "kernel.h"
#include "log.h"

HAKIOS_DEFINE_SAY(false)

#define TOUCH_QUEUE     512             /* records; a power of two */

/*
 * Boot-arg touch_lat=1: for measuring how long a touch takes to reach the panel, a line for every
 * sample posted ("tl: p TYPE FINGER X Y at US", the time in microseconds of mach_absolute_time),
 * to be matched with the window server's lines about reading it (userland/src/inject.c), drawing
 * (eagl.c) and the display driver's about the frame (MiniIOMobileFramebuffer.cpp): see
 * tools/latency.py.
 */
static uint32_t touch_lat = 2;          /* 2: not yet looked up */

extern void loader_log_line(const char *line);

/*
 * A "tl:" line, for the kernel's drivers: into the loader's log as it is written -- the kernel's own
 * log keeps only the last of a run, and a live look at the loader's (BENCH_FOLLOW) then misses nothing.
 *
 * Boot-arg tl_console=1: into the kernel's console as well. In QEMU the loader's log is read only when the kernel
 * returns to it, and the shell's runs do not: the profiler's lines (hakios_prof=, "dprof:") are then on the serial port
 * as they come. Not for a phone, whose console is slow.
 */
void hakios_tl(const char *format, ...) __printflike(1, 2);

static uint32_t tl_console = 2;         /* 2: not yet looked up */

void
hakios_tl(const char *format, ...)
{
	char line[192];
	va_list list;

	va_start(list, format);
	vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	loader_log_line(line);
	if (tl_console == 2) {
		uint32_t on = 0;

		tl_console = PE_parse_boot_argn("tl_console", &on, sizeof(on)) && on != 0;
	}
	if (tl_console) {
		printf("%s", line);
	}
}

static bool
latency_lines(void)
{
	if (touch_lat == 2) {
		uint32_t on = 0;

		touch_lat = PE_parse_boot_argn("touch_lat", &on, sizeof(on)) && on != 0;
	}
	return touch_lat != 0;
}

static LCK_GRP_DECLARE(touch_lck_grp, "hakios-touch");
static LCK_MTX_DECLARE(touch_lock, &touch_lck_grp);

/*
 * the application processor's RPMh command slots (DRV2, TCS0): the touch driver's, the Wi-Fi's, the memory vote's -- and the
 * modem's rails (mpss.c), which take the SoC's lock for the same slots: one lock for all of them, soc.c's (two locks let
 * the modem and the others write one slot at once)
 */
extern lck_mtx_t hakios_rsc_lock;
void hakios_rpmh_lock(void) { lck_mtx_lock(&hakios_rsc_lock); }
void hakios_rpmh_unlock(void) { lck_mtx_unlock(&hakios_rsc_lock); }
static struct hakios_touch touch_queue[TOUCH_QUEUE];
static int touch_reader;
static uint32_t touch_head, touch_tail;        /* read from head, add at tail */

/*
 * The way out when nothing else is at hand: five fingers held on the screen for a second and a
 * half end the run -- control goes back to the loader, as when loader_return_after expires.
 * Only a driver's fingers count, not samples a program writes to the device.
 */
#define EXIT_FINGERS    5
#define EXIT_HOLD_MS    1500

static thread_call_t exit_call;
static uint32_t fingers_down;           /* one bit for each finger a driver says is down */

static void
exit_hold_elapsed(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
	printf("\n--- %d fingers held on the screen for %d ms: back to the loader ---\n", EXIT_FINGERS, EXIT_HOLD_MS);
	hakios_adreno_stop();
	loader_return();
}

/*
 * And when there is no loader to go back to -- its USB gone while the kernel runs on, which a modem run on
 * seven cores once did --: sysctl kern.hakios.restart_phone=1 (root) restarts the whole phone through
 * PSCI SYSTEM_RESET, into Android, where `reboot` would hand control to a loader that no longer answers.
 * The modem is shut down first, as at the end of a run.
 */
extern void psci_system_reset(void);
extern void hakios_mpss_stop(void);

static int
sysctl_restart_phone SYSCTL_HANDLER_ARGS
{
	int value = 0, error;

#pragma unused(oidp, arg1, arg2)
	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == USER_ADDR_NULL || value != 1) {
		return error;
	}
	printf("\n--- kern.hakios.restart_phone: the whole phone restarts (PSCI SYSTEM_RESET), into Android ---\n");
	hakios_mpss_stop();
	hakios_adreno_stop();
	psci_system_reset();
	return EIO;
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, restart_phone, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
    sysctl_restart_phone, "I", "1: restart the whole phone (PSCI SYSTEM_RESET), into Android");

/* With touch_lock held. */
static void
count_fingers(uint32_t type, uint32_t finger)
{
	int before = __builtin_popcount(fingers_down), now;
	uint64_t deadline;

	if (finger >= 32 || exit_call == NULL || (type != HAKIOS_TOUCH_DOWN && type != HAKIOS_TOUCH_UP)) {
		return;
	}
	if (type == HAKIOS_TOUCH_DOWN) {
		fingers_down |= 1u << finger;
	} else {
		fingers_down &= ~(1u << finger);
	}
	now = __builtin_popcount(fingers_down);
	if (now >= EXIT_FINGERS && before < EXIT_FINGERS) {
		clock_interval_to_deadline(EXIT_HOLD_MS, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(exit_call, deadline);
	} else if (now < EXIT_FINGERS && before >= EXIT_FINGERS) {
		thread_call_cancel(exit_call);
	}
}

extern void hakios_cpufreq_hint(void);         /* board/cpufreq.c */
extern void hakios_refresh_wake(void);         /* MiniIOMobileFramebuffer.cpp */

static void
touch_post(uint32_t type, uint32_t finger, uint32_t x, uint32_t y, bool from_driver)
{
	struct hakios_touch *t;
	uint32_t unread = 0;
	int reader = 0;

	hakios_refresh_wake();
	hakios_cpufreq_hint();          /* (the interface is about to move: board/cpufreq.c GOV_HINT_MS) */

	lck_mtx_lock(&touch_lock);
	if (touch_tail - touch_head == TOUCH_QUEUE) {
		touch_head++;                   /* nobody reads: drop the oldest */
	}
	t = &touch_queue[touch_tail++ % TOUCH_QUEUE];
	t->time = mach_absolute_time();
	if (latency_lines()) {
		uint64_t ns;

		absolutetime_to_nanoseconds(t->time, &ns);
		hakios_tl("tl: p %u %u %u %u at %llu\n", type, finger, x, y, ns / 1000);
	}
	t->type = type;
	t->finger = finger;
	t->x = x > 65535 ? 65535 : x;
	t->y = y > 65535 ? 65535 : y;
	if (from_driver) {
		count_fingers(type, finger);
	}
	/* (nobody has taken the last 16 in 3 s: who should, and what its threads do; at most every 60 s) */
	{
		static uint64_t said;
		uint64_t waited, since;

		absolutetime_to_nanoseconds(t->time - touch_queue[touch_head % TOUCH_QUEUE].time, &waited);
		absolutetime_to_nanoseconds(t->time - said, &since);
		if (touch_tail - touch_head > 16 && waited > 3 * NSEC_PER_SEC && (said == 0 || since > 60 * NSEC_PER_SEC)) {
			extern void ustacks_now(const char *name);

			said = t->time;
			unread = touch_tail - touch_head;
			reader = touch_reader;
			ustacks_now("backboardd");
		}
	}
	lck_mtx_unlock(&touch_lock);
	wakeup(&touch_queue);
	if (unread != 0) {
		printf("hakios-touch: %u records unread, the reader is pid %d (0: nobody has the device open)\n", unread, reader);
	}
}

/* when a finger last touched the screen, in absolute time */
uint64_t hakios_touch_last;

/*
 * A finger's way, one place a refresh. The panel's reports come at a rate of their own: told as they came, a refresh now and then found
 * none and the next one two, and what followed the finger stood still and then jumped (the user's video of 22.12.2026: 0, -49, 0, -16
 * pixels from frame to frame under the finger, and a clean 60 a second once it had let go). So a move is kept, and at each refresh
 * told (MiniIOMobileFramebuffer.cpp) the finger is said to be where it was RESAMPLE_BACK_US ago: between the last two reports, or a
 * little ahead of the last (as Android's InputTransport.cpp does it). Nothing is held back while no refresh is told. Boot-arg
 * touch_even=0: as they come.
 */
#define RESAMPLE_BACK_US        5000
#define RESAMPLE_AHEAD_US       8000
static struct way {
	bool down, fresh;
	uint32_t x[2], y[2], said_x, said_y;    /* 0: the report before the last, 1: the last */
	uint64_t at[2];
} way[10];
static LCK_MTX_DECLARE(way_lock, &touch_lck_grp);
static uint64_t way_refresh;                    /* when a refresh was told last */
static uint32_t way_even = ~0u;

static uint64_t
way_us(uint64_t later, uint64_t earlier)
{
	uint64_t ns;

	if (later <= earlier) {
		return 0;
	}
	absolutetime_to_nanoseconds(later - earlier, &ns);
	return ns / 1000;
}

void hakios_touch_refresh(void);

void
hakios_touch_refresh(void)
{
	const uint64_t now = mach_absolute_time();

	way_refresh = now;
	if (way_us(now, hakios_touch_last) > 200000) {
		return;
	}
	lck_mtx_lock(&way_lock);
	for (unsigned i = 0; i < 10; i++) {
		struct way *w = &way[i];
		int64_t x, y, span, into;

		if (!w->down || !w->fresh) {
			continue;
		}
		span = (int64_t)way_us(w->at[1], w->at[0]);
		into = span + (int64_t)way_us(now, w->at[1]) - RESAMPLE_BACK_US;
		x = w->x[1];
		y = w->y[1];
		if (span >= 2000 && span <= 40000) {
			/* (ahead of the last report by half the time between two at the most) */
			into = MIN(into, span + MIN(span / 2, RESAMPLE_AHEAD_US));
			into = MAX(into, 0);
			x = (int64_t)w->x[0] + ((int64_t)w->x[1] - (int64_t)w->x[0]) * into / span;
			y = (int64_t)w->y[0] + ((int64_t)w->y[1] - (int64_t)w->y[0]) * into / span;
			x = x < 0 ? 0 : x > 65535 ? 65535 : x;
			y = y < 0 ? 0 : y > 65535 ? 65535 : y;
		}
		if (way_us(now, w->at[1]) > 34000) {
			x = w->x[1];                    /* it stands still: where it is */
			y = w->y[1];
			w->fresh = false;
		}
		if (x != w->said_x || y != w->said_y) {
			w->said_x = (uint32_t)x;
			w->said_y = (uint32_t)y;
			touch_post(HAKIOS_TOUCH_MOVE, i, (uint32_t)x, (uint32_t)y, true);
		}
	}
	lck_mtx_unlock(&way_lock);
}

void
hakios_touch_post(uint32_t type, uint32_t finger, uint32_t x, uint32_t y)
{
	const uint64_t now = mach_absolute_time();

	hakios_touch_last = now;
	if (way_even == ~0u) {
		way_even = 1;
		PE_parse_boot_argn("touch_even", &way_even, sizeof(way_even));
	}
	if (way_even && finger < 10 && (type == HAKIOS_TOUCH_DOWN || type == HAKIOS_TOUCH_MOVE || type == HAKIOS_TOUCH_UP)) {
		struct way *w = &way[finger];

		lck_mtx_lock(&way_lock);
		if (type == HAKIOS_TOUCH_DOWN) {
			w->x[0] = w->x[1] = w->said_x = x;
			w->y[0] = w->y[1] = w->said_y = y;
			w->at[0] = w->at[1] = now;
			w->down = true;
			w->fresh = false;
		} else if (type == HAKIOS_TOUCH_MOVE && w->down) {
			w->x[0] = w->x[1];
			w->y[0] = w->y[1];
			w->at[0] = w->at[1];
			w->x[1] = x;
			w->y[1] = y;
			w->at[1] = now;
			w->fresh = true;
			if (way_us(now, way_refresh) < 25000) {
				lck_mtx_unlock(&way_lock);
				hakios_refresh_wake();
				hakios_cpufreq_hint();
				return;                 /* (the next refresh says it) */
			}
			w->said_x = x;
			w->said_y = y;
		} else {
			w->down = false;
		}
		touch_post(type, finger, x, y, true);
		lck_mtx_unlock(&way_lock);
		return;
	}
	touch_post(type, finger, x, y, true);
}

/* the program reading the queue (its process ID), 0: none yet; with touch_lock held */

static bool
touch_root(void)
{
	return suser(kauth_cred_get(), NULL) == 0;
}

static int
touch_open(__unused dev_t dev, int flags, __unused int devtype, __unused struct proc *p)
{
	int me = proc_selfpid(), held = 0, error = 0;

	if ((flags & FWRITE) != 0 && !touch_root()) {
		return EPERM;
	}
	if ((flags & FREAD) == 0 || touch_root()) {
		return 0;
	}
	lck_mtx_lock(&touch_lock);
	if (touch_reader != 0 && touch_reader != me) {
		proc_t reader = proc_find(touch_reader);

		if (reader != NULL) {
			proc_rele(reader);
			held = touch_reader;
			error = EBUSY;
		}
	}
	if (error == 0) {
		touch_reader = me;      /* (the one before gone: its process ended without the node's last close) */
	}
	lck_mtx_unlock(&touch_lock);
	if (error != 0) {
		printf("hakios-touch: pid %d may not read the touches: pid %d does\n", me, held);
	}
	return error;
}

/* (the node's last close: nobody has it open any more) */
static int
touch_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	lck_mtx_lock(&touch_lock);
	touch_reader = 0;
	lck_mtx_unlock(&touch_lock);
	return 0;
}

static int
touch_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	struct hakios_touch t;
	int error = 0, moved = 0;

	if (uio_resid(uio) < (user_ssize_t)sizeof(t)) {
		/* (room for no record: refused at once, not slept on until a touch and then answered as the end of the file) */
		return EINVAL;
	}
	lck_mtx_lock(&touch_lock);
	while (touch_head == touch_tail) {
		error = msleep(&touch_queue, &touch_lock, PZERO | PCATCH, "hakios-touch", NULL);
		if (error) {
			lck_mtx_unlock(&touch_lock);
			return error;
		}
	}
	while (touch_head != touch_tail && uio_resid(uio) >= (user_ssize_t)sizeof(t)) {
		t = touch_queue[touch_head++ % TOUCH_QUEUE];
		lck_mtx_unlock(&touch_lock);
		error = uiomove((caddr_t)&t, sizeof(t), uio);
		lck_mtx_lock(&touch_lock);
		if (error) {
			break;
		}
		moved++;
	}
	lck_mtx_unlock(&touch_lock);
	return moved ? 0 : error;
}

static int
touch_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	struct hakios_touch t;
	int error = 0;

	if (!touch_root()) {
		return EPERM;           /* (also for a descriptor root opened and handed on) */
	}
	while (uio_resid(uio) >= (user_ssize_t)sizeof(t)) {
		error = uiomove((caddr_t)&t, sizeof(t), uio);
		if (error) {
			break;
		}
		if (t.type < HAKIOS_TOUCH_DOWN || t.type > HAKIOS_BUTTON_UP) {
			return EINVAL;
		}
		touch_post(t.type, t.finger, t.x, t.y, false);
	}
	return error;
}

static const struct cdevsw touch_cdevsw = {
	.d_open = touch_open, .d_close = touch_close, .d_read = touch_read, .d_write = touch_write,
	.d_ioctl = eno_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

/*
 * Boot-arg tour=N: from second N on nobody needs to be at the tablet to see how smooth it is: the home button, then
 * the home screen's pages swiped to and fro, and for each swipe how many frames the display has shown.
 */
volatile uint32_t hakios_frames_shown;
/* the GL library's frame turned by the GPU for the Tab S2's panel: frame id << 32 | turned surface id (MiniIOMobileFramebuffer.cpp) */
volatile uint64_t hakios_fb_turned;
SYSCTL_QUAD(_kern_hakios, OID_AUTO, fb_turned, CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, (uint64_t *)&hakios_fb_turned, "");         /* (MiniIOMobileFramebuffer.cpp) */

static void
tour_swipe(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
	uint32_t before = hakios_frames_shown;

	touch_post(HAKIOS_TOUCH_DOWN, 0, x0, y0, false);
	for (int i = 1; i <= 24; i++) {
		delay_for_interval(8, NSEC_PER_MSEC);
		touch_post(HAKIOS_TOUCH_MOVE, 0, x0 + ((int)x1 - (int)x0) * i / 24, y0 + ((int)y1 - (int)y0) * i / 24, false);
	}
	touch_post(HAKIOS_TOUCH_UP, 0, x1, y1, false);
	delay_for_interval(308, NSEC_PER_MSEC);
	printf("tour: %u frames in half a second\n", hakios_frames_shown - before);
	delay_for_interval(900, NSEC_PER_MSEC);
}

static void
tour_home(void)
{
	touch_post(HAKIOS_BUTTON_DOWN, HAKIOS_BUTTON_HOME, 0, 0, false);
	delay_for_interval(80, NSEC_PER_MSEC);
	touch_post(HAKIOS_BUTTON_UP, HAKIOS_BUTTON_HOME, 0, 0, false);
	delay_for_interval(1500, NSEC_PER_MSEC);
}

/* boot-arg taps='s list, or one from the computer on the USB cable (probe.h) */
void hakios_taps(const char *taps);

void
hakios_taps(const char *taps)
{
	uint32_t n[5] = { 0 }, at = 0;
	bool home = false;
	for (const char *c = taps;; c++) {
		if (*c >= '0' && *c <= '9') {
			n[at] = n[at] * 10 + (uint32_t)(*c - '0');
		} else if (*c == 'h') {
			home = true;
		} else if (*c == ':' && at < 4) {
			at++;
		} else {
			const uint32_t x = n[0] * 65535 / 576, y = n[1] * 65535 / 768, before = hakios_frames_shown;
			say("tour: %s %u %u %u %u\n", home ? "home" : at >= 4 ? "swipe" : "tap", n[0], n[1], n[3], n[4]);
			if (home) {
				tour_home();
			} else if (at >= 4) {
				tour_swipe(x, y, n[3] * 65535 / 576, n[4] * 65535 / 768);
			} else {
				touch_post(HAKIOS_TOUCH_DOWN, 0, x, y, false);
				delay_for_interval(70, NSEC_PER_MSEC);
				touch_post(HAKIOS_TOUCH_UP, 0, x, y, false);
			}
			delay_for_interval(n[2] != 0 ? n[2] * 1000 : 350, NSEC_PER_MSEC);
			say("tour: %u frames since\n", hakios_frames_shown - before);
			n[0] = n[1] = n[2] = n[3] = n[4] = at = 0;
			home = false;
			if (*c != ',') {
				break;
			}
		}
	}
}

static void
tour(void *after, __unused wait_result_t w)
{
	delay_for_interval((uint32_t)(uintptr_t)after, NSEC_PER_SEC);
	tour_home();
	tour_home();
	uint32_t end = 0;

	/* boot-arg tour_end=1: four times to and fro, then Control Center pulled down and left open (for the picture at the run's
	 * end); 2: Settings, from the dock, instead; 3: Control Center at once; 4: the notifications at once; 5: Control Center and its brightness slider */
	PE_parse_boot_argn("tour_end", &end, sizeof(end));
	for (unsigned i = 0; (end == 0 && !PE_parse_boot_argn("taps", &(uint32_t){ 0 }, sizeof(uint32_t))) || ((end != 0 && end < 3 || end == 6) && i < 4); i++) {
		tour_swipe(52000, 30000, 10000, 30000);
		tour_swipe(10000, 30000, 52000, 30000);
	}
	/* boot-arg taps=X:Y:S,...: taps, S seconds after each, or X:Y:S:X1:Y1, a swipe to there; h:0:S the home button. X and Y as
	 * in the log's picture (576 by 768). Each is said, with the frames shown until the next */
	static char taps[768];
	if (PE_parse_boot_argn("taps", taps, sizeof(taps))) {
		hakios_taps(taps);
	}
	say("tour: the last touch\n");
	if (end == 1 || end == 3 || end == 5) {
		tour_swipe(63000, 100, 60000, 30000);
		delay_for_interval(3, NSEC_PER_SEC);    /* (again: the first is sometimes not taken; one that is open stays so) */
		tour_swipe(63000, 100, 60000, 30000);
		if (end == 5) {         /* (its brightness slider: up, then down) */
			delay_for_interval(1500, NSEC_PER_MSEC);
			tour_swipe(53470, 19500, 53470, 14500);
			tour_swipe(53470, 16000, 53470, 21500);
		}
	} else if (end == 2) {
		tour_swipe(38700, 60500, 38700, 60500);
	} else if (end == 6) {          /* (the lock button: its sound; then on again) */
		for (unsigned i = 0; i < 4; i++) {
			touch_post(HAKIOS_BUTTON_DOWN, HAKIOS_BUTTON_LOCK, 0, 0, false);
			delay_for_interval(80, NSEC_PER_MSEC);
			touch_post(HAKIOS_BUTTON_UP, HAKIOS_BUTTON_LOCK, 0, 0, false);
			delay_for_interval(4000, NSEC_PER_MSEC);
		}
	} else if (end == 4) {
		tour_swipe(20000, 100, 20000, 45000);
	}
}

void
hakios_input_init(void)
{
	uint32_t after = 0;
	thread_t thread;
	int major = cdevsw_add(-1, &touch_cdevsw);

	if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-touch") == NULL) {
		printf("hakios-touch: cannot create the device\n");
	}
	exit_call = thread_call_allocate(exit_hold_elapsed, NULL);
	if (PE_parse_boot_argn("tour", &after, sizeof(after)) && after != 0 &&
	    kernel_thread_start(tour, (void *)(uintptr_t)after, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
