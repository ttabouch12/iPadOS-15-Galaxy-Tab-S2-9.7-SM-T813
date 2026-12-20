/*
 * The microSD card of the Galaxy Tab S2 (MSM8976, the second SDHCI controller): the whole card as /dev/sd0 (block) and
 * /dev/rsd0 (character). Boot-arg sd=1. The controller and the card: board/sdhci_card.h.
 *
 * The tablet's own storage, on the first controller, is not this driver's and is never touched.
 */

#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/buf.h>
#include <sys/conf.h>
#include <sys/board/input.h>
#include <sys/disk.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>

#include "kernel.h"
#include "board.h"
#include "log.h"
#include "time.h"

HAKIOS_DEFINE_SAY(ml_get_interrupts_enabled())

#define SD_SECTOR       512
#define SD_MAX_XFER     (64 * 1024)

static vm_offset_t hc, core, gcc;

static inline __attribute__((unused)) uint32_t r32(vm_offset_t a) { return *(volatile uint32_t *)a; }
static inline __attribute__((unused)) void w32(vm_offset_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static inline __attribute__((unused)) uint16_t r16(vm_offset_t a) { return *(volatile uint16_t *)a; }
static inline __attribute__((unused)) void w16(vm_offset_t a, uint16_t v) { *(volatile uint16_t *)a = v; }
static inline __attribute__((unused)) uint8_t r8(vm_offset_t a) { return *(volatile uint8_t *)a; }
static inline __attribute__((unused)) void w8(vm_offset_t a, uint8_t v) { *(volatile uint8_t *)a = v; }

#include "sdhci_card.h"

static LCK_GRP_DECLARE(sd_lck_grp, "hakios-sd");
static lck_mtx_t sd_lock;
static uint64_t sd_sectors;
static bool sd_ready;
static int sd_bmajor = -1, sd_cmajor = -1;

/* ---- open / close / strategy / ioctl / size ---- */

static int
sd_open(__unused dev_t dev, __unused int flags, __unused int devtype, __unused proc_t p)
{
	if (!sd_ready) {
		return ENXIO;
	}
	return 0;
}

static int
sd_close(__unused dev_t dev, __unused int flags, __unused int devtype,
    __unused proc_t p)
{
	return 0;
}

static void
sd_strategy(buf_t bp)
{
	uint64_t offset;
	size_t len;
	int error;

	if (!sd_ready) {
		buf_seterror(bp, ENXIO);
		buf_biodone(bp);
		return;
	}
	if (buf_blkno(bp) < 0 || (uint64_t)buf_blkno(bp) > UINT64_MAX / SD_SECTOR) {
		buf_seterror(bp, EINVAL);
		buf_setresid(bp, buf_count(bp));
		buf_biodone(bp);
		return;
	}
	offset = (uint64_t)buf_blkno(bp) * SD_SECTOR;
	len = buf_count(bp);

	if (offset >= sd_sectors * SD_SECTOR) {
		buf_seterror(bp, offset == sd_sectors * SD_SECTOR ? 0 : EINVAL);
		buf_setresid(bp, buf_count(bp));
		buf_biodone(bp);
		return;
	}
	if (offset + len > sd_sectors * SD_SECTOR) {
		len = (size_t)(sd_sectors * SD_SECTOR - offset);
	}

	error = 0;
	{
		uint8_t *dst = (uint8_t *)buf_dataptr(bp);
		size_t done = 0;

		while (done < len && error == 0) {
			size_t chunk = len - done;

			if (chunk > SD_MAX_XFER) {
				chunk = SD_MAX_XFER;
			}
			lck_mtx_lock(&sd_lock);
			if (!card_io((offset + done) / SD_SECTOR, dst + done, (uint32_t)(chunk / SD_SECTOR),
			    !(buf_flags(bp) & B_READ))) {
				error = EIO;
			}
			lck_mtx_unlock(&sd_lock);
			done += chunk;
		}
		buf_setresid(bp, (uint32_t)(buf_count(bp) - (error ? 0 : done)));
	}
	if (error) {
		buf_seterror(bp, error);
	}
	buf_biodone(bp);
}

static int
sd_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int fflag,
    __unused proc_t p)
{
	if (!sd_ready) {
		return ENXIO;
	}
	switch (cmd) {
	case DKIOCGETBLOCKSIZE:
		*(uint32_t *)data = SD_SECTOR;
		return 0;
	case DKIOCSETBLOCKSIZE:
		if (*(uint32_t *)data != SD_SECTOR) {
			return EINVAL;
		}
		return 0;
	case DKIOCGETBLOCKCOUNT:
		*(uint64_t *)data = sd_sectors;
		return 0;
	case DKIOCISWRITABLE:
		*(uint32_t *)data = 1;
		return 0;
	case DKIOCGETMAXBLOCKCOUNTWRITE:
	case DKIOCGETMAXBLOCKCOUNTREAD:
		*(uint64_t *)data = SD_MAX_XFER / SD_SECTOR;
		return 0;
	default:
		return ENOTTY;
	}
}

static int
sd_size(dev_t dev)
{
	(void)dev;
	return sd_ready ? SD_SECTOR : -1;
}

/* ---- character device: through a buffer of the kernel's ---- */

static int
sd_rw(struct uio *uio, bool write)
{
	vm_offset_t bounce = 0;
	int error = 0;

	if (!sd_ready) {
		return ENXIO;
	}
	if (uio_offset(uio) < 0 || uio_offset(uio) % SD_SECTOR != 0 || uio_resid(uio) % SD_SECTOR != 0) {
		return EINVAL;
	}
	if (kmem_alloc(kernel_map, &bounce, SD_MAX_XFER, KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_FILE) != KERN_SUCCESS) {
		return ENOMEM;
	}
	while (uio_resid(uio) > 0 && error == 0) {
		uint64_t offset = (uint64_t)uio_offset(uio), end = sd_sectors * SD_SECTOR;
		size_t chunk = (size_t)MIN((uint64_t)uio_resid(uio), (uint64_t)SD_MAX_XFER);

		if (offset >= end) {
			break;
		}
		chunk = (size_t)MIN((uint64_t)chunk, end - offset);
		if (write) {
			error = uiomove((caddr_t)bounce, (int)chunk, uio);
			if (error) {
				break;
			}
		}
		lck_mtx_lock(&sd_lock);
		error = card_io(offset / SD_SECTOR, (void *)bounce, (uint32_t)(chunk / SD_SECTOR), write) ? 0 : EIO;
		lck_mtx_unlock(&sd_lock);
		if (error == 0 && !write) {
			error = uiomove((caddr_t)bounce, (int)chunk, uio);
		}
	}
	kmem_free(kernel_map, bounce, SD_MAX_XFER);
	return error;
}

static int
sd_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	return sd_rw(uio, false);
}

static int
sd_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	return sd_rw(uio, true);
}

static const struct bdevsw sd_bdevsw = {
	.d_open     = sd_open,
	.d_close    = sd_close,
	.d_strategy = sd_strategy,
	.d_ioctl    = sd_ioctl,
	.d_dump     = eno_dump,
	.d_psize    = sd_size,
	.d_type     = D_DISK,
};

static const struct cdevsw sd_cdevsw = {
	.d_open       = sd_open,
	.d_close      = sd_close,
	.d_read       = sd_read,
	.d_write      = sd_write,
	.d_ioctl      = sd_ioctl,
	.d_stop       = eno_stop,
	.d_reset      = eno_reset,
	.d_ttys       = NULL,
	.d_select     = eno_select,
	.d_mmap       = eno_mmap,
	.d_strategy   = eno_strat,
	.d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc,
	.d_type       = D_DISK,
};

/* ---- bring-up thread ---- */

static void
sd_thread(__unused void *parameter, __unused wait_result_t result)
{
	uint64_t sectors;

	if (!card_start(&sectors)) {
		say("sd: card_start failed\n");
		thread_terminate(current_thread());
		return;
	}
	sd_sectors = sectors;
	sd_bmajor = bdevsw_add(-1, &sd_bdevsw);
	if (sd_bmajor < 0) {
		say("sd: bdevsw_add failed\n");
		thread_terminate(current_thread());
		return;
	}
	sd_cmajor = cdevsw_add_with_bdev(-1, &sd_cdevsw, sd_bmajor);
	if (sd_cmajor < 0) {
		say("sd: cdevsw_add failed\n");
		thread_terminate(current_thread());
		return;
	}
	if (devfs_make_node(makedev(sd_bmajor, 0), DEVFS_BLOCK, UID_ROOT,
	    GID_OPERATOR, 0600, "sd0") == NULL ||
	    devfs_make_node(makedev(sd_cmajor, 0), DEVFS_CHAR, UID_ROOT,
	    GID_OPERATOR, 0600, "rsd0") == NULL) {
		say("sd: devfs_make_node failed\n");
		thread_terminate(current_thread());
		return;
	}
	sd_ready = true;

	{
		/* what it costs, and that it is data: 4 MB from the start */
		vm_offset_t buffer = 0;
		uint64_t began = now_us();
		uint32_t sum = 0;

		if (kmem_alloc(kernel_map, &buffer, SD_MAX_XFER, KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_FILE) == KERN_SUCCESS) {
			for (uint64_t at = 0; at < 8192; at += SD_MAX_XFER / SD_SECTOR) {
				lck_mtx_lock(&sd_lock);
				(void)card_io(at, (void *)buffer, SD_MAX_XFER / SD_SECTOR, false);
				lck_mtx_unlock(&sd_lock);
				for (unsigned i = 0; i < SD_MAX_XFER / 4; i++) {
					sum += ((uint32_t *)buffer)[i];
				}
			}
			say("sd: /dev/sd0: the first 4 MB read in %llu ms, their words' sum 0x%x\n", (now_us() - began) / 1000, sum);
			kmem_free(kernel_map, buffer, SD_MAX_XFER);
		}
	}
	thread_terminate(current_thread());
}

static bool sd_started;

void
hakios_sdhci_init(void)
{
	uint32_t enabled = 0;
	thread_t thread;

	if (sd_started || !PE_parse_boot_argn("sd", &enabled, sizeof(enabled)) || !enabled || !hakios_board_has(HAKIOS_HAS_SDHCI_MSM8976)) {
		return;
	}
	sd_started = true;
	hc = ml_io_map(0x07864900, 0x200);
	core = ml_io_map(0x07864000, 0x800);
	gcc = ml_io_map(0x01800000, 0x80000);
	{
		/* the card's lines as Linux has them: clock 16 mA; command and data 10 mA, pulled up */
		vm_offset_t pads = ml_io_map(hakios_board()->pins.tlmm + SDC2_PADS, 0x1000);

		w32(pads, (r32(pads) & ~0xffffu) | 7u << 6 | 3u << 11 | 4u << 3 | 3u << 9 | 4u);
	}
	lck_mtx_init(&sd_lock, &sd_lck_grp, LCK_ATTR_NULL);
	if (kernel_thread_start(sd_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	} else {
		say("sd: cannot start its thread\n");
	}
}

/* (called before the drivers are started: this one is started now, and has ten seconds) */
int
hakios_sdhci_root(void)
{
	hakios_sdhci_init();
	for (unsigned i = 0; sd_started && !sd_ready && i < 1000; i++) {
		sleep_ms(10);
	}
	return sd_ready ? makedev(sd_bmajor, 0) : -1;
}
