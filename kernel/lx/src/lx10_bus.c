/*
 * ath10k on this layer (the Galaxy Tab S2: SDIO, QCA6174): the kernel's four entries (board/lx.h), and the few of Linux's
 * and FreeBSD's functions that ath10k wants and ath11k did not. What lx_bus.c is for ath11k.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/time.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/workqueue.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/of.h>
#include <net/mac80211.h>
#include "lx_os.h"
#include "lx10.h"
#include "lx.h"
#include "ath10k/core.h"
#include "ath10k/debug.h"
#include "ath10k/hif.h"
#include "ath10k/sdio.h"

int lx_sdio_module(void);
extern struct sdio_func *lx_sdio_function(void);

/* (FreeBSD's per-processor set: nothing is in it) */
char _start_set_pcpu[1], _stop_set_pcpu[1];
const uint8_t rfc1042_header[6] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00 };
const uint32_t crc32_tab[256];          /* (of a crash dump's check sum alone) */

/* ---- time ---- */

void
DELAY(int us)
{
	lx_udelay((unsigned)us);
}

int
pause_sbt(const char *what, sbintime_t time, sbintime_t precision, int flags)
{
	unsigned long long ms = ((unsigned long long)time * 1000) >> 32;

	lx_pause_ms(ms != 0 ? (unsigned)ms : 1);
	return (0);
}

void
nanouptime(struct timespec *t)
{
	unsigned long long now = lx_os_nanoseconds();

	t->tv_sec = now / 1000000000ull;
	t->tv_nsec = now % 1000000000ull;
}

int
eventratecheck(struct timeval *last, int *count, int most)
{
	struct timespec now;

	nanouptime(&now);
	if (now.tv_sec != last->tv_sec) {
		last->tv_sec = now.tv_sec;
		*count = 0;
	}
	return (++*count <= most);
}

int
device_printf(device_t device, const char *format, ...)
{
	char line[240];
	va_list list;

	va_start(list, format);
	if (strncmp(format, "%pV", 3) == 0) {            /* (Linux's: a format and its arguments inside this one) */
		struct va_format *inside = va_arg(list, struct va_format *);

		vsnprintf(line, sizeof(line), inside->fmt, *inside->va);
	} else {
		vsnprintf(line, sizeof(line), format, list);
	}
	va_end(list);
	lx_tell("ath10k: %s%s", line, line[0] != 0 && line[strlen(line) - 1] == '\n' ? "" : "\n");
	return (0);
}

/* ---- memory that goes with a device: which here never goes ---- */

struct devres {
	void	(*release)(struct device *, void *);
	uint8_t	data[0] __aligned(64);
};

void *
lkpi_devres_alloc(void (*release)(struct device *, void *), size_t size, gfp_t gfp)
{
	struct devres *r = kzalloc(sizeof(*r) + size, gfp);

	return (r != NULL ? r->data : NULL);
}

void lkpi_devres_add(struct device *d, void *p) { }
void lkpi_devm_kmalloc_release(struct device *d, void *p) { }

/* ---- the board: no device tree speaks of this chip ---- */

const void *of_get_property(const struct device_node *n, const char *name, int *length) { return (NULL); }
int of_property_read_string(const struct device_node *n, const char *name, const char **out) { return (-ENOENT); }

int
linuxkpi_device_get_mac_address(struct device *d, char *address)
{
	return (lx_os_radio_address((unsigned char *)address) ? 0 : -ENOENT);
}

struct linuxkpi_ieee80211_regdomain *
lkpi_get_linuxkpi_ieee80211_regdomain(size_t rules)
{
	struct linuxkpi_ieee80211_regdomain *r = kzalloc(sizeof(*r) + rules * sizeof(r->reg_rules[0]), GFP_KERNEL);

	return (r);
}

/* ---- network devices and NAPI: one device that is none, one poll on a work queue ---- */

struct net_device *
linuxkpi_alloc_netdev(size_t size, const char *name, uint32_t flags, void (*setup)(struct net_device *))
{
	return (kzalloc(sizeof(struct net_device) + size, GFP_KERNEL));
}

void linuxkpi_free_netdev(struct net_device *n) { kfree(n); }

static struct {
	struct napi_struct *napi;
	struct workqueue_struct *queue;
	struct work_struct work;
	volatile bool enabled, asked, running;
} poll;

static void
poll_work(struct work_struct *work)
{
	poll.running = true;
	mb();
	while (poll.enabled && __sync_lock_test_and_set(&poll.asked, false)) {
		while (poll.enabled && poll.napi->poll(poll.napi, 64) >= 64) {
		}
	}
	mb();
	poll.running = false;
}

void
linuxkpi_netif_napi_add(struct net_device *n, struct napi_struct *napi, int (*function)(struct napi_struct *, int))
{
	napi->dev = n;
	napi->poll = function;
	INIT_LIST_HEAD(&napi->rx_list);
	poll.napi = napi;
	INIT_WORK(&poll.work, poll_work);
	poll.queue = create_singlethread_workqueue("lx-napi");
}

void linuxkpi_netif_napi_del(struct napi_struct *napi) { poll.enabled = false; }
void linuxkpi_napi_enable(struct napi_struct *napi) { poll.enabled = true; }
bool linuxkpi_napi_complete_done(struct napi_struct *napi, int done) { return (true); }

void
linuxkpi_napi_synchronize(struct napi_struct *napi)
{
	for (unsigned ms = 0; poll.running && ms < 1000; ms++) {
		lx_pause_ms(1);
	}
}

void
linuxkpi_napi_disable(struct napi_struct *napi)
{
	poll.enabled = false;
	mb();
	linuxkpi_napi_synchronize(napi);
}

bool
linuxkpi_napi_schedule(struct napi_struct *napi)
{
	poll.asked = true;
	mb();
	if (poll.enabled) {
		queue_work(poll.queue, &poll.work);
	}
	return (true);
}

struct sk_buff *
linuxkpi_skb_copy(const struct sk_buff *skb, gfp_t gfp)
{
	struct sk_buff *copy = dev_alloc_skb(skb->end - skb->head);

	if (copy != NULL) {
		skb_reserve(copy, skb_headroom(skb));
		skb_put(copy, skb->len);
		memcpy(copy->data, skb->data, skb->len);
		memcpy(copy->cb, skb->cb, sizeof(skb->cb));
	}
	return (copy);
}

/* ---- 802.11: frames go to the driver one by one, through its tx(), not through queues it takes them from ---- */

struct ieee80211_txq *linuxkpi_ieee80211_next_txq(struct ieee80211_hw *hw, uint8_t ac) { return (NULL); }
void linuxkpi_ieee80211_schedule_txq(struct ieee80211_hw *hw, struct ieee80211_txq *q, bool x) { }
void linuxkpi_ieee80211_txq_schedule_start(struct ieee80211_hw *hw, uint8_t ac) { }
struct sk_buff *linuxkpi_ieee80211_tx_dequeue(struct ieee80211_hw *hw, struct ieee80211_txq *q) { return (NULL); }
void linuxkpi_ieee80211_stop_queue(struct ieee80211_hw *hw, int q) { }
void linuxkpi_ieee80211_wake_queue(struct ieee80211_hw *hw, int q) { }
uint32_t linuxkpi_cfg80211_calculate_bitrate(struct rate_info *r) { return (0); }

void
linuxkpi_ieee80211_txq_get_depth(struct ieee80211_txq *q, unsigned long *frames, unsigned long *bytes)
{
	if (frames != NULL) {
		*frames = 0;
	}
	if (bytes != NULL) {
		*bytes = 0;
	}
}

uint8_t
linuxkpi_ieee80211_get_tid(struct ieee80211_hdr *h, bool non_qos_ok)
{
	return (ieee80211_is_data_qos(h->frame_control) ? *ieee80211_get_qos_ctl(h) & IEEE80211_QOS_CTL_TID_MASK : 0);
}

/* ---- the entries ---- */

static struct ath10k *volatile driver;
static volatile int sending;

int
lx_prepare(void)
{
	return (lx_base_init() != 0 ? ENOMEM : 0);      /* (SDIO: the chip reads none of our memory) */
}

int
lx_start(void)
{
	unsigned long long began = lx_os_nanoseconds();
	struct ath10k *ar = NULL;
	int ret;

	if (driver != NULL) {
		return (EBUSY);
	}
	if (lx_prepare() != 0) {
		lx_tell("lx: no thread, or no memory the radio can be given\n");
		return (ENOMEM);
	}
	if ((ret = lx_os_sdio_start()) != 0) {
		lx_tell("lx: the Wi-Fi chip does not start: %d\n", ret);
		return (ret);
	}
	ath10k_debug_mask = lx_os_option("wifi_debug");
	if ((ret = lx_sdio_module()) != 0) {
		lx_tell("lx: ath10k does not take the chip: %d\n", ret);
		return (-ret);
	}
	ar = ((struct ath10k_sdio *)sdio_get_drvdata(lx_sdio_function()))->ar;
	while (!test_bit(ATH10K_FLAG_CORE_REGISTERED, &ar->dev_flags) && lx_os_nanoseconds() - began < 60000000000ull &&
	    !lx_os_option("wifi_ending")) {
		lx_pause_ms(20);
	}
	lx_tell("lx: %llu ms after its start ath10k %s (firmware %s, address %02x:%02x:%02x:..)\n", (lx_os_nanoseconds() - began) / 1000000ull,
	    test_bit(ATH10K_FLAG_CORE_REGISTERED, &ar->dev_flags) ? "IS UP" : "IS NOT UP", ar->hw->wiphy->fw_version, ar->mac_addr[0],
	    ar->mac_addr[1], ar->mac_addr[2]);
	if (!test_bit(ATH10K_FLAG_CORE_REGISTERED, &ar->dev_flags)) {
		return (ETIMEDOUT);
	}
	driver = ar;
	return (lx_os_option("wifi_scan") ? lx_station_scan() : lx_station_offer());
}

/* shortcut: the driver stays until the tablet restarts; taken down when the radio is to be switched off for good */
void
lx_stop(void)
{
	if (driver != NULL) {
		lx_station_withdraw();
		lx_station_leave();
	}
}

int
lx_transmit(const unsigned char *frame, unsigned long length)
{
	return (driver != NULL ? lx_station_send(frame, length) : ENETDOWN);
}
