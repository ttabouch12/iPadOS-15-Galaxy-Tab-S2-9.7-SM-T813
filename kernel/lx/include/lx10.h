/*
 * What ath10k (SDIO) uses of Linux and neither LinuxKPI's headers nor lx_more.h have: the bus, which is
 * src/lx_sdio.c's, and some small things. Included before every file of that driver.
 */
#ifndef _LX10_H_
#define _LX10_H_

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/skbuff.h>
#include <linux/spinlock.h>

/* ---- SDIO (the empty linux/mmc headers of LinuxKPI stand for these) */
struct mmc_host { int index; };
struct mmc_card { struct mmc_host *host; };
struct mmc_command { u32 opcode, arg, flags, resp[4]; };
struct sdio_func {
	struct device dev;
	struct mmc_card *card;
	unsigned num;
	u16 vendor, device;
	unsigned max_blksize, cur_blksize, enable_timeout;
	void *data;
};
struct sdio_device_id { u8 class; u16 vendor, device; unsigned long driver_data; };
typedef void (sdio_irq_handler_t)(struct sdio_func *);
struct sdio_driver {
	const char *name;
	const struct sdio_device_id *id_table;
	int (*probe)(struct sdio_func *, const struct sdio_device_id *);
	void (*remove)(struct sdio_func *);
	struct { const void *owner; const void *pm; } drv;
};
#define SDIO_DEVICE(v, d)	.class = 0xff, .vendor = (v), .device = (d)
#define SDIO_VENDOR_ID_ATHEROS			0x0271
#define SDIO_DEVICE_ID_ATHEROS_AR6005		0x050a
#define SDIO_DEVICE_ID_ATHEROS_QCA9377		0x0701
#define SD_IO_RW_DIRECT		52
#define MMC_RSP_R5		0
#define MMC_CMD_AC		0
#define MMC_PM_KEEP_POWER	1
#define MMC_PM_WAKE_SDIO_IRQ	2
#define SDIO_CCCR_IENx		0x04
#define SDIO_CCCR_DRIVE_STRENGTH	0x15
#define SDIO_DRIVE_DTSx_MASK	7
#define SDIO_DRIVE_DTSx_SHIFT	4
#define SDIO_DTSx_SET_TYPE_A	(1 << 4)
#define SDIO_DTSx_SET_TYPE_B	(0 << 4)
#define SDIO_DTSx_SET_TYPE_C	(2 << 4)
#define SDIO_DTSx_SET_TYPE_D	(3 << 4)
int	mmc_wait_for_cmd(struct mmc_host *, struct mmc_command *, int retries);
int	mmc_hw_reset(struct mmc_card *);
void	sdio_claim_host(struct sdio_func *);
void	sdio_release_host(struct sdio_func *);
int	sdio_enable_func(struct sdio_func *);
int	sdio_disable_func(struct sdio_func *);
int	sdio_set_block_size(struct sdio_func *, unsigned);
int	sdio_claim_irq(struct sdio_func *, sdio_irq_handler_t *);
int	sdio_release_irq(struct sdio_func *);
u8	sdio_f0_readb(struct sdio_func *, unsigned, int *);
u32	sdio_readl(struct sdio_func *, unsigned, int *);
void	sdio_writel(struct sdio_func *, u32, unsigned, int *);
int	sdio_readsb(struct sdio_func *, void *, unsigned, int);
int	sdio_writesb(struct sdio_func *, unsigned, void *, int);
int	sdio_memcpy_fromio(struct sdio_func *, void *, unsigned, int);
int	sdio_memcpy_toio(struct sdio_func *, unsigned, void *, int);
static inline void *sdio_get_drvdata(struct sdio_func *f) { return (f->data); }
static inline void sdio_set_drvdata(struct sdio_func *f, void *data) { f->data = data; }
static inline unsigned sdio_get_host_pm_caps(struct sdio_func *f) { return (MMC_PM_KEEP_POWER); }
static inline int sdio_set_host_pm_flags(struct sdio_func *f, unsigned flags) { return (0); }
#define dev_to_sdio_func(d)	container_of(d, struct sdio_func, dev)
int	sdio_register_driver(struct sdio_driver *);
void	sdio_unregister_driver(struct sdio_driver *);
#define module_sdio_driver(d)	int lx_sdio_module(void); int lx_sdio_module(void) { return (sdio_register_driver(&d)); }
#undef module_init
#undef module_exit
#define module_init(f)		int lx_sdio_module(void); int lx_sdio_module(void) { return (f()); }
#define module_exit(f)		void lx_sdio_module_exit(void); void lx_sdio_module_exit(void) { f(); }

/* ---- small things */
#ifndef __ALIGN_MASK
#define __ALIGN_MASK(x, mask)	(((x) + (mask)) & ~(mask))
#endif
void	lx_udelay(unsigned us);
#ifndef udelay
#define udelay(us)		lx_udelay(us)
#endif
#ifndef mdelay
#define mdelay(ms)		lx_udelay((ms) * 1000)
#endif
struct nvmem_cell;
static inline struct nvmem_cell *devm_nvmem_cell_get(struct device *d, const char *n) { return (ERR_PTR(-ENOENT)); }
static inline void *nvmem_cell_read(struct nvmem_cell *c, size_t *n) { return (ERR_PTR(-ENOENT)); }
struct device_node;
static inline int of_property_read_u8_array(const struct device_node *n, const char *p, u8 *v, size_t c) { return (-ENOENT); }
static inline int of_property_read_u8(const struct device_node *n, const char *p, u8 *v) { return (-ENOENT); }
static inline int of_property_read_string_index(const struct device_node *n, const char *p, int i, const char **o) { return (-ENOENT); }
#define device_set_wakeup_capable(d, on)	((void)0)
DEFINE_LOCK_GUARD_1(spinlock_bh, spinlock_t, spin_lock_bh(_T->lock), spin_unlock_bh(_T->lock))
#endif
