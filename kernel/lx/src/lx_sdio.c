/*
 * Linux's SDIO for one chip with one function, over the kernel's three calls (board/sdio.c, board/lx.h). The chip's interrupt is
 * looked at by a thread, not raised: shortcut: up to a millisecond late when idle; the controller's line (GIC, SPI 295) when
 * that is too slow.
 */
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/kthread.h>
#include "lx_os.h"
#include "lx10.h"
#include "lx.h"

void
lx_udelay(unsigned us)
{
	unsigned long long until = lx_os_nanoseconds() + us * 1000ull;

	while (lx_os_nanoseconds() < until) {
	}
}

static struct mmc_host host;
static struct mmc_card card = { .host = &host };
static struct sdio_func function = {
	.card = &card, .num = 1, .vendor = SDIO_VENDOR_ID_ATHEROS, .device = SDIO_DEVICE_ID_ATHEROS_AR6005, .max_blksize = 2048, .cur_blksize = 512,
};
struct sdio_func *lx_sdio_function(void);
struct sdio_func *
lx_sdio_function(void)
{
	return (&function);
}

static struct sdio_driver *driver;
static sdio_irq_handler_t *volatile handler;
static volatile bool watching;

/* the bus is one thread's at a time, and that one may claim it again */
static struct { const void *volatile owner; unsigned depth; } claim;

void
sdio_claim_host(struct sdio_func *f)
{
	const void *self = lx_os_thread_self();

	lx_os_lock();
	while (claim.owner != NULL && claim.owner != self) {
		lx_os_sleep(&claim, 100 * 1000000ull);
	}
	claim.owner = self;
	claim.depth++;
	lx_os_unlock();
}

void
sdio_release_host(struct sdio_func *f)
{
	lx_os_lock();
	if (--claim.depth == 0) {
		claim.owner = NULL;
		lx_os_wakeup(&claim);
	}
	lx_os_unlock();
}

int
mmc_wait_for_cmd(struct mmc_host *h, struct mmc_command *c, int retries)
{
	unsigned char out = 0;
	int error = lx_os_sdio_byte(c->arg >> 31, c->arg >> 28 & 7, c->arg >> 9 & 0x1ffff, c->arg & 0xff, &out);

	c->resp[0] = out;
	return (error != 0 ? -EIO : 0);
}

int mmc_hw_reset(struct mmc_card *c) { return (0); }

static int
f0(int write, unsigned address, u8 *v)
{
	unsigned char out = 0;
	int error = lx_os_sdio_byte(write, 0, address, *v, &out);

	if (!write) {
		*v = out;
	}
	return (error != 0 ? -EIO : 0);
}

u8
sdio_f0_readb(struct sdio_func *f, unsigned address, int *error)
{
	u8 v = 0;
	int e = f0(0, address, &v);

	if (error != NULL) {
		*error = e;
	}
	return (e != 0 ? 0xff : v);
}

int
sdio_enable_func(struct sdio_func *f)
{
	u8 v = 0;

	if (f0(0, 2, &v) != 0) {
		return (-EIO);
	}
	v |= 1u << f->num;
	if (f0(1, 2, &v) != 0) {
		return (-EIO);
	}
	for (unsigned ms = 0; ms < 1000; ms++) {
		if (f0(0, 3, &v) == 0 && (v & 1u << f->num) != 0) {
			return (0);
		}
		lx_pause_ms(1);
	}
	return (-ETIME);
}

int
sdio_disable_func(struct sdio_func *f)
{
	u8 v = 0;

	if (f0(0, 2, &v) != 0) {
		return (-EIO);
	}
	v &= ~(1u << f->num);
	return (f0(1, 2, &v));
}

int
sdio_set_block_size(struct sdio_func *f, unsigned size)
{
	u8 low = size & 0xff, high = size >> 8;

	if (size == 0) {
		size = 512, low = 0, high = 2;
	}
	if (f0(1, f->num * 0x100 + 0x10, &low) != 0 || f0(1, f->num * 0x100 + 0x11, &high) != 0) {
		return (-EIO);
	}
	f->cur_blksize = size;
	return (0);
}

/* (Linux's sdio_io_rw_ext_helper(): whole blocks while there is more than one block, then the rest as bytes) */
static int
move(struct sdio_func *f, int write, unsigned address, int increment, u8 *data, unsigned length)
{
	while (length > 0) {
		unsigned block = length > min(f->cur_blksize, 512u) ? f->cur_blksize : 0;
		unsigned now = block != 0 ? min(length / block, min(511u, 65536u / block)) * block : length;

		if (lx_os_sdio_data(write, f->num, address, increment, data, now, block) != 0) {
			return (-EIO);
		}
		data += now;
		length -= now;
		if (increment) {
			address += now;
		}
	}
	return (0);
}

int sdio_readsb(struct sdio_func *f, void *d, unsigned a, int n) { return (move(f, 0, a, 0, d, n)); }
int sdio_writesb(struct sdio_func *f, unsigned a, void *d, int n) { return (move(f, 1, a, 0, d, n)); }
int sdio_memcpy_fromio(struct sdio_func *f, void *d, unsigned a, int n) { return (move(f, 0, a, 1, d, n)); }
int sdio_memcpy_toio(struct sdio_func *f, unsigned a, void *d, int n) { return (move(f, 1, a, 1, d, n)); }

u32
sdio_readl(struct sdio_func *f, unsigned address, int *error)
{
	u32 v = 0;
	int e = move(f, 0, address, 1, (u8 *)&v, 4);

	if (error != NULL) {
		*error = e;
	}
	return (e != 0 ? 0xffffffff : v);
}

void
sdio_writel(struct sdio_func *f, u32 v, unsigned address, int *error)
{
	int e = move(f, 1, address, 1, (u8 *)&v, 4);

	if (error != NULL) {
		*error = e;
	}
}

static void
watch(void *unused)
{
	unsigned idle = 0;

	while (watching) {
		if (handler != NULL && lx_os_sdio_asks()) {
			idle = 0;
			sdio_claim_host(&function);
			if (handler != NULL) {
				handler(&function);
			}
			sdio_release_host(&function);
		} else if (++idle > 20) {
			lx_pause_ms(1);
		} else {
			lx_udelay(50);
		}
	}
}

int
sdio_claim_irq(struct sdio_func *f, sdio_irq_handler_t *function_of_it)
{
	u8 v = 0;

	if (f0(0, SDIO_CCCR_IENx, &v) != 0) {
		return (-EIO);
	}
	v |= 1 | 1u << f->num;
	if (f0(1, SDIO_CCCR_IENx, &v) != 0) {
		return (-EIO);
	}
	handler = function_of_it;
	if (!watching) {
		watching = true;
		lx_os_thread("lx-sdio", watch, NULL);
	}
	return (0);
}

/* (the thread stays, with nobody to call) */
int
sdio_release_irq(struct sdio_func *f)
{
	u8 v = 0;

	handler = NULL;
	if (f0(0, SDIO_CCCR_IENx, &v) == 0) {
		v &= ~(1u << f->num);
		if ((v & 0xfe) == 0) {
			v = 0;
		}
		(void)f0(1, SDIO_CCCR_IENx, &v);
	}
	return (0);
}

int
sdio_register_driver(struct sdio_driver *d)
{
	static const struct sdio_device_id id = { SDIO_DEVICE(SDIO_VENDOR_ID_ATHEROS, SDIO_DEVICE_ID_ATHEROS_AR6005) };

	driver = d;
	function.dev.kobj.name = "wifi";
	return (d->probe(&function, &id));
}

void
sdio_unregister_driver(struct sdio_driver *d)
{
	if (driver != NULL) {
		driver->remove(&function);
		driver = NULL;
	}
}
