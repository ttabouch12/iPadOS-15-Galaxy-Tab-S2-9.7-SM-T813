/*
 * The storage of the Galaxy Tab S2 (MSM8976), each as a block and a character device:
 *   /dev/emmc0  boot-args emmc_first=SECTOR emmc_sectors=COUNT: that part of the tablet's own eMMC, the partition given to
 *               Darwin. Nothing outside it can be read or written through here.
 *   /dev/emmcvar  boot-arg var_apfs=1: the stretch of that part from 8 GB on, behind the system's container (7.1 GB): the data
 *               volume, written by the kernel (var_ram.c, fs/apfs/apfs_rw.c). /dev/emmc0 ends where it begins.
 *   /dev/sd0    boot-arg sd=1: the whole microSD card.
 * The controllers and the cards: board/sdhci_card.h.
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

static vm_offset_t gcc;

static inline __attribute__((unused)) uint32_t r32(vm_offset_t a) { return *(volatile uint32_t *)a; }
static inline __attribute__((unused)) void w32(vm_offset_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static inline __attribute__((unused)) uint16_t r16(vm_offset_t a) { return *(volatile uint16_t *)a; }
static inline __attribute__((unused)) void w16(vm_offset_t a, uint16_t v) { *(volatile uint16_t *)a = v; }
static inline __attribute__((unused)) uint8_t r8(vm_offset_t a) { return *(volatile uint8_t *)a; }
static inline __attribute__((unused)) void w8(vm_offset_t a, uint8_t v) { *(volatile uint8_t *)a = v; }

extern int _get_preemption_level(void);
#include "sdhci_card.h"

static LCK_GRP_DECLARE(sd_lck_grp, "hakios-sd");
static lck_mtx_t sd_lock;
static struct slot slots[] = {
	{ .name = "sd0", .clock = 0x43004 },
	{ .name = "emmc0", .clock = 0x42004, .emmc = true },
	{ .name = "emmcvar", .clock = 0x42004, .emmc = true },          /* (the same card, another stretch of it) */
};
#define VAR_FIRST               (8ull << 30 >> 9)
#define SLOT_OF(dev)            (&slots[MIN(minor(dev), 2)])
/* shortcut: one lock for both cards, one transfer at a time; a lock and a `slot' each when both are busy at once */
static int sd_bmajor = -1, sd_cmajor = -1;

/* ---- open / close / strategy / ioctl / size ---- */

static int
sd_open(dev_t dev, __unused int flags, __unused int devtype, __unused proc_t p)
{
	if (!SLOT_OF(dev)->ready) {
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
	dev_t dev = buf_device(bp);
	uint64_t offset;
	size_t len;
	int error;

	if (!SLOT_OF(dev)->ready) {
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

	if (offset >= SLOT_OF(dev)->sectors * SD_SECTOR) {
		buf_seterror(bp, offset == SLOT_OF(dev)->sectors * SD_SECTOR ? 0 : EINVAL);
		buf_setresid(bp, buf_count(bp));
		buf_biodone(bp);
		return;
	}
	if (offset + len > SLOT_OF(dev)->sectors * SD_SECTOR) {
		len = (size_t)(SLOT_OF(dev)->sectors * SD_SECTOR - offset);
	}

	error = 0;
	{
		caddr_t mapped = NULL;                  /* (a buffer made of pages has no address of its own: the data volume's) */
		uint8_t *dst;
		size_t done = 0;

		error = buf_map(bp, &mapped);
		dst = (uint8_t *)mapped;
		if (error == 0 && dst == NULL) {
			error = EFAULT;
		}

		while (done < len && error == 0) {
			size_t chunk = len - done;

			if (chunk > SD_MAX_XFER) {
				chunk = SD_MAX_XFER;
			}
			lck_mtx_lock(&sd_lock);
			slot = SLOT_OF(dev);
			if (!card_io((offset + done) / SD_SECTOR, dst + done, (uint32_t)(chunk / SD_SECTOR),
			    !(buf_flags(bp) & B_READ))) {
				error = EIO;
			}
			lck_mtx_unlock(&sd_lock);
			done += chunk;
		}
		if (mapped != NULL) {
			(void)buf_unmap(bp);
		}
		buf_setresid(bp, (uint32_t)(buf_count(bp) - (error ? 0 : done)));
	}
	if (error) {
		buf_seterror(bp, error);
	}
	buf_biodone(bp);
}

static int
sd_ioctl(dev_t dev, u_long cmd, caddr_t data, __unused int fflag,
    __unused proc_t p)
{
	if (!SLOT_OF(dev)->ready) {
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
		*(uint64_t *)data = SLOT_OF(dev)->sectors;
		return 0;
	case DKIOCISWRITABLE:
		*(uint32_t *)data = 1;
		return 0;
	case DKIOCSYNCHRONIZE:
	case DKIOCSYNCHRONIZECACHE:
		return 0;               /* (nothing to wait for: the card's own write cache is never turned on) */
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
	return SLOT_OF(dev)->ready ? SD_SECTOR : -1;
}

/* ---- character device: through a buffer of the kernel's ---- */

static int
sd_rw(dev_t dev, struct uio *uio, bool write)
{
	vm_offset_t bounce = 0;
	int error = 0;

	if (!SLOT_OF(dev)->ready) {
		return ENXIO;
	}
	if (uio_offset(uio) < 0 || uio_offset(uio) % SD_SECTOR != 0 || uio_resid(uio) % SD_SECTOR != 0) {
		return EINVAL;
	}
	if (kmem_alloc(kernel_map, &bounce, SD_MAX_XFER, KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_FILE) != KERN_SUCCESS) {
		return ENOMEM;
	}
	while (uio_resid(uio) > 0 && error == 0) {
		uint64_t offset = (uint64_t)uio_offset(uio), end = SLOT_OF(dev)->sectors * SD_SECTOR;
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
		slot = SLOT_OF(dev);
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
sd_read(dev_t dev, struct uio *uio, __unused int ioflag)
{
	return sd_rw(dev, uio, false);
}

static int
sd_write(dev_t dev, struct uio *uio, __unused int ioflag)
{
	return sd_rw(dev, uio, true);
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

/* ---- bringing it up ---- */

static void
sd_thread(void *parameter, __unused wait_result_t result)
{
	struct slot *mine = parameter;
	dev_t unit = (dev_t)(mine - slots);
	uint64_t sectors = 0;
	char raw[8];
	bool there;

	lck_mtx_lock(&sd_lock);
	slot = mine;
	there = card_start(&sectors);
	if (there && !mine->emmc) {
		mine->sectors = sectors;
	} else if (there && (mine->first >= sectors || mine->sectors > sectors - mine->first)) {
		say("sd: the eMMC has no sectors %llu to %llu\n", mine->first, mine->first + mine->sectors);
		there = false;
	}
	if (there && sd_bmajor < 0) {
		sd_bmajor = bdevsw_add(-1, &sd_bdevsw);
		sd_cmajor = sd_bmajor < 0 ? -1 : cdevsw_add_with_bdev(-1, &sd_cdevsw, sd_bmajor);
	}
	there = there && sd_cmajor >= 0;
	if (there) {
		vm_offset_t buffer = 0;
		uint64_t began = now_us();

		/* what it costs: 4 MB from the start */
		if (kmem_alloc(kernel_map, &buffer, SD_MAX_XFER, KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_FILE) == KERN_SUCCESS) {
			for (uint64_t at = 0; at < 8192 && there; at += SD_MAX_XFER / SD_SECTOR) {
				there = card_io(at, (void *)buffer, SD_MAX_XFER / SD_SECTOR, false);
			}
			kmem_free(kernel_map, buffer, SD_MAX_XFER);
		}
		say("sd: /dev/%s: %llu MB from sector %llu on; the first 4 MB read in %llu ms\n", mine->name, mine->sectors >> 11,
		    mine->first, (now_us() - began) / 1000);
	}
	lck_mtx_unlock(&sd_lock);
	if (there) {
		snprintf(raw, sizeof(raw), "r%s", mine->name);
		there = devfs_make_node(makedev(sd_bmajor, unit), DEVFS_BLOCK, UID_ROOT, GID_OPERATOR, 0600, "%s", mine->name) != NULL &&
		    devfs_make_node(makedev(sd_cmajor, unit), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, 0600, "%s", raw) != NULL;
	}
	if (there && mine == &slots[1] && slots[2].sectors != 0) {
		struct slot window = *mine;

		window.name = slots[2].name;
		window.first = slots[2].first;
		window.sectors = slots[2].sectors;
		slots[2] = window;
		slots[2].ready = devfs_make_node(makedev(sd_bmajor, 2), DEVFS_BLOCK, UID_ROOT, GID_OPERATOR, 0600, "emmcvar") != NULL &&
		    devfs_make_node(makedev(sd_cmajor, 2), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, 0600, "remmcvar") != NULL;
		say("sd: /dev/emmcvar: %llu MB from sector %llu on\n", slots[2].sectors >> 11, slots[2].first);
	}
	mine->ready = there;
	if (!there) {
		say("sd: no /dev/%s\n", mine->name);
	}
	thread_terminate(current_thread());
}

static void
slot_start(struct slot *s, uint64_t controller, uint64_t wrapper)
{
	thread_t thread;

	if (s->started) {
		return;
	}
	s->started = true;
#undef hc
#undef core
	s->hc = ml_io_map(controller, 0x200);
	s->core = ml_io_map(wrapper, 0x800);
	if (kernel_thread_start(sd_thread, s, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	} else {
		say("sd: cannot start the thread of %s\n", s->name);
	}
}

/* SIZE bytes of the kernel's memory onto the microSD card (never the eMMC) from its first sector on; false if it does not take them */
bool hakios_card_write(const void *data, uint64_t size);

bool
hakios_card_write(const void *data, uint64_t size)
{
	struct slot *card = NULL;
	bool good = true;

	for (unsigned i = 0; i < sizeof(slots) / sizeof(slots[0]); i++) {
		if (slots[i].ready && !slots[i].emmc) {
			card = &slots[i];
		}
	}
	if (card == NULL || size / SD_SECTOR + 1 > card->sectors) {
		return false;
	}
	for (uint64_t done = 0; done < size && good; done += SD_MAX_XFER) {
		lck_mtx_lock(&sd_lock);
		slot = card;
		good = card_io(done / SD_SECTOR, (uint8_t *)__DECONST(void *, data) + done, SD_MAX_XFER / SD_SECTOR, true);
		lck_mtx_unlock(&sd_lock);
	}
	return good;
}

void
hakios_sdhci_init(void)
{
	uint32_t enabled = 0;

	if (!hakios_board_has(HAKIOS_HAS_SDHCI_MSM8976)) {
		return;
	}
	if (gcc == 0) {
		/* the microSD card's lines as Linux has them: clock 16 mA; command and data 10 mA, pulled up */
		vm_offset_t pads = ml_io_map(hakios_board()->pins.tlmm + SDC2_PADS, 0x1000);

		w32(pads, (r32(pads) & ~0xffffu) | 7u << 6 | 3u << 11 | 4u << 3 | 3u << 9 | 4u);
		gcc = ml_io_map(0x01800000, 0x80000);
		lck_mtx_init(&sd_lock, &sd_lck_grp, LCK_ATTR_NULL);
	}
	if (PE_parse_boot_argn("emmc_first", &slots[1].first, sizeof(slots[1].first)) &&
	    PE_parse_boot_argn("emmc_sectors", &slots[1].sectors, sizeof(slots[1].sectors)) && slots[1].first != 0) {
		uint32_t var = 0;

		if (PE_parse_boot_argn("var_apfs", &var, sizeof(var)) && var != 0 && slots[1].sectors > 2 * VAR_FIRST && !slots[1].started) {
			slots[2].first = slots[1].first + VAR_FIRST;
			slots[2].sectors = slots[1].sectors - VAR_FIRST;
			slots[1].sectors = VAR_FIRST;
		}
		slot_start(&slots[1], 0x07824900, 0x07824000);
	}
	if (PE_parse_boot_argn("sd", &enabled, sizeof(enabled)) && enabled) {
		slot_start(&slots[0], 0x07864900, 0x07864000);
	}
}

/* the root's disk (boot-arg rd=emmc0 or rd=sd0), started now, before the other drivers: it has ten seconds; -1: none */
int
hakios_sdhci_root(const char *name)
{
	struct slot *s = &slots[strcmp(name, slots[1].name) == 0];

	hakios_sdhci_init();
	for (unsigned i = 0; s->started && !s->ready && i < 1000; i++) {
		sleep_ms(10);
	}
	return s->ready ? makedev(sd_bmajor, (dev_t)(s - slots)) : -1;
}
