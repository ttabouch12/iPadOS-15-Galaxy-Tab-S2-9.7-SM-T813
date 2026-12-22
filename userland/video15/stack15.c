/* boot-arg stack15=SEC: that many seconds after it starts (and twice more), where every thread of SpringBoard, lsd, containermanagerd and installd (var_ram.c) waits, by name */
#include <dlfcn.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

extern const void *_dyld_get_shared_cache_range(size_t *length);
static unsigned after;

static void
line(const char *text)
{
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY);

	if (fd >= 0) {
		(void)write(fd, text, strlen(text));
		close(fd);
	}
}

static void *
look(void *unused)
{
	for (int round = 0; round < 3; round++) {
		thread_act_array_t threads;
		mach_msg_type_number_t n = 0;

		sleep(after);
		if (task_threads(mach_task_self(), &threads, &n) != KERN_SUCCESS) {
			return unused;
		}
		for (unsigned i = 0; i < n && i < 40; i++) {
			arm_thread_state64_t s;
			mach_msg_type_number_t size = ARM_THREAD_STATE64_COUNT;
			uintptr_t pcs[24], fp;
			unsigned depth = 0;

			if (threads[i] == mach_thread_self() || thread_suspend(threads[i]) != KERN_SUCCESS) {
				continue;
			}
			if (thread_get_state(threads[i], ARM_THREAD_STATE64, (thread_state_t)&s, &size) == KERN_SUCCESS) {
				pcs[depth++] = arm_thread_state64_get_pc(s);
				pcs[depth++] = arm_thread_state64_get_lr(s);
				fp = arm_thread_state64_get_fp(s);
				while (depth < 24 && fp > 0x1000 && (fp & 7) == 0) {
					uintptr_t pair[2];
					vm_size_t got = 0;

					if (vm_read_overwrite(mach_task_self(), fp, 16, (vm_address_t)pair, &got) != KERN_SUCCESS || pair[1] == 0) {
						break;
					}
					pcs[depth++] = pair[1];
					if (pair[0] <= fp) {
						break;
					}
					fp = pair[0];
				}
			}
			thread_resume(threads[i]);
			char out[2600];
			size_t at = (size_t)snprintf(out, sizeof(out), "stack15: %s round %d thread %u:", getprogname(), round, i);

			for (unsigned d = 0; d < depth && at < sizeof(out) - 120; d++) {
				Dl_info info;

				if (dladdr((void *)pcs[d], &info) && info.dli_sname != NULL && info.dli_sname[0] != '<') {
					at += (size_t)snprintf(out + at, sizeof(out) - at, " %.80s", info.dli_sname);
				} else {
					size_t cache = 0;
					uintptr_t base = (uintptr_t)_dyld_get_shared_cache_range(&cache);

					if (pcs[d] - base < cache) {
						at += (size_t)snprintf(out + at, sizeof(out) - at, " 0x%lx", (unsigned long)(pcs[d] - base + 0x180000000ul));
						continue;
					}
					const char *f = info.dli_fname != NULL ? strrchr(info.dli_fname, '/') : NULL;

					at += (size_t)snprintf(out + at, sizeof(out) - at, " %.40s+%lx", f != NULL ? f + 1 : "?",
					    info.dli_fname != NULL ? (unsigned long)(pcs[d] - (uintptr_t)info.dli_fbase) : 0ul);
				}
			}
			out[at++] = '\n';
			out[at] = 0;
			line(out);
		}
	}
	return unused;
}

__attribute__((constructor)) static void
stack15(void)
{
	char arguments[1024] = "";
	size_t size = sizeof(arguments) - 1;
	const char *found;
	pthread_t thread;

	if (sysctlbyname("kern.bootargs", arguments, &size, NULL, 0) != 0 || (found = strstr(arguments, "stack15=")) == NULL) {
		return;
	}
	after = (unsigned)strtoul(found + 8, NULL, 0);
	if (after != 0 && pthread_create(&thread, NULL, look, NULL) == 0) {
		pthread_detach(thread);
	}
}