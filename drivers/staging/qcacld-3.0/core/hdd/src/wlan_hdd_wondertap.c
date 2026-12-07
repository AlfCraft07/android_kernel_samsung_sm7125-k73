/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Qualcomm qcacld-3.0 (WCN3990 / Adrastea) WonderTap backend for Google Wonder.
 *
 * Implements struct wondertap_ops on top of a dedicated WMI_VDEV_TYPE_NDI
 * interface ("wondertap0") paired with a native WCN3990 monitor vdev
 * ("wt_mon0") so drivers/android/wonder can run Apple AWDL / AirDrop without
 * WMI_VDEV_TYPE_WIFI_PASSTHRU firmware support.
 */

#define pr_fmt(fmt) "[wlan][wondertap] " fmt

#include <linux/android/wondertap.h>
#include <linux/atomic.h>
#include <linux/auxiliary_bus.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/etherdevice.h>
#include <linux/if_arp.h>
#include <linux/ieee80211.h>
#include <linux/ktime.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/netdevice.h>
#include <linux/rtnetlink.h>
#include <linux/skbuff.h>
#include <linux/spinlock.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>
#include <net/cfg80211.h>
#include <net/ieee80211_radiotap.h>

#include <wlan_hdd_main.h>
#include <wlan_hdd_wondertap.h>
#include "wlan_hdd_nan_datapath.h"
#include "wlan_hdd_rx_monitor.h"
#include "osif_vdev_sync.h"

#include <cds_api.h>
#include <cdp_txrx_cmn.h>
#include <cdp_txrx_peer_ops.h>
#include <sme_api.h>
#include <wlan_mgmt_txrx_utils_api.h>
#include <wlan_objmgr_peer_obj.h>
#include <wlan_reg_services_api.h>
#include <wma.h>
#include <wma_api.h>
#include <wma_internal.h>
#include <wmi_unified_api.h>
#include <wmi_unified_param.h>

#define WONDERTAP_IFACE_NAME		"wondertap0"
#define WONDERTAP_MON_IFACE_NAME	"wt_mon0"
#define WONDERTAP_DEFAULT_FREQ		5745
#define WONDERTAP_TX_QUEUE_MAX		512
#define WONDERTAP_TX_QUEUE_HIGH		256
#define WONDERTAP_TX_QUEUE_LOW		128
#define WONDERTAP_MAX_PEERS		8
#define WONDERTAP_TSF_TIMEOUT_MS	100

#define WONDERTAP_TX_SEND_MGMT_TYPE	0
#define WONDERTAP_TX_SEND_DATA_TYPE	1

/* Apple AWDL BSSID (00:25:00:ff:94:73) and LLC/SNAP (aa aa 03 00 17 f2 08 00) */
static const uint8_t apple_awdl_bssid[ETH_ALEN] = {
	0x00, 0x25, 0x00, 0xff, 0x94, 0x73
};

static const uint8_t apple_awdl_llc_snap[8] = {
	0xaa, 0xaa, 0x03, 0x00, 0x17, 0xf2, 0x08, 0x00
};

/* Runtime tunables exposed under /sys/module/wlan/parameters/ */
static int wondertap_data_rate_mode = 3;
module_param(wondertap_data_rate_mode, int, 0644);
MODULE_PARM_DESC(wondertap_data_rate_mode,
		 "Unicast Data TX rate mode (0=6Mbps OFDM, 1=honor mosey tx_rate, 2=VHT/HT multi-rate mask, 3=fixed VHT/HT rate, 4=FW auto)");

static int wondertap_data_mcs = 7;
module_param(wondertap_data_mcs, int, 0644);
MODULE_PARM_DESC(wondertap_data_mcs,
		 "Mode 3 fixed Data MCS index (0-9 for VHT on 5GHz, 0-7 for HT on 2.4GHz)");

static int wondertap_data_nss = 2;
module_param(wondertap_data_nss, int, 0644);
MODULE_PARM_DESC(wondertap_data_nss,
		 "Mode 3 fixed Data NSS (1-2)");

static int wondertap_data_bw = 2;
module_param(wondertap_data_bw, int, 0644);
MODULE_PARM_DESC(wondertap_data_bw,
		 "Mode 3 fixed Data BW on 5GHz (0=20MHz, 1=40MHz, 2=80MHz)");

static int wondertap_tx_max_inflight = 48;
module_param(wondertap_tx_max_inflight, int, 0644);
MODULE_PARM_DESC(wondertap_tx_max_inflight,
		 "Max in-flight WMI_MGMT_TX_SEND_CMDID frames before backpressure (0=unlimited)");

static int wondertap_debug;
module_param(wondertap_debug, int, 0644);
MODULE_PARM_DESC(wondertap_debug, "Enable verbose WonderTap diagnostic logging");

#define wt_dbg(fmt, ...) do { \
	if (wondertap_debug) \
		pr_info(fmt, ##__VA_ARGS__); \
} while (0)

struct wt_peer_entry {
	bool in_use;
	uint8_t mac[ETH_ALEN];
};

struct wt_peer_work_item {
	struct work_struct work;
	uint8_t mac[ETH_ALEN];
};

struct wlan_hdd_wondertap_ctx {
	struct mutex op_lock;
	spinlock_t lock;

	struct hdd_context *hdd_ctx;
	struct hdd_adapter *adapter;
	struct net_device *dev;
	struct net_device_stats net_stats;

	/* Native QDF_MONITOR_MODE vdev for channel hold + raw RX */
	struct hdd_adapter *mon_adapter;
	bool mon_owned;
	bool mon_active;
	bool switched_to_mon_mode;
	uint8_t mon_vdev_id;
	uint8_t mon_mac_addr[ETH_ALEN];

	bool active;
	uint8_t vdev_id;
	uint8_t mac_addr[ETH_ALEN];
	uint8_t bssid[ETH_ALEN];
	uint32_t freq;
	enum wondertap_rate_bw bw;
	struct wondertap_fixed_tx_rate_params tx_rate;

	/* Async TX pipeline */
	struct workqueue_struct *tx_wq;
	struct sk_buff_head tx_queue;
	struct work_struct tx_work;
	atomic_t tx_inflight;
	atomic_t tx_inflight_peak;
	atomic64_t tx_throttled;
	atomic64_t tx_q_stops;
	atomic64_t tx_data_ucast;
	atomic64_t tx_data_mcast;
	uint32_t last_data_pre;
	uint32_t last_data_mcs;
	uint32_t last_data_nss;
	uint32_t last_data_bw;
	uint32_t last_data_chain;
	uint32_t tx_max_len;
	uint32_t rx_mon_max_len;

	/* Peer tracking (protected by op_lock for create/delete, lock for fast lookup) */
	struct wt_peer_entry peers[WONDERTAP_MAX_PEERS];

	/* TSF tracking */
	struct completion tsf_comp;
	bool tsf_valid;
	uint32_t last_tsf32;
	uint64_t last_tsf64;
	uint64_t last_global_tsf64;
	uint64_t last_tsf_ktime_ns;

	/* RX MAC filter status tracking */
	uint32_t last_rx_filter_status;
	atomic_t rx_filter_events;

	/* Diagnostics counters */
	atomic64_t tx_total;
	atomic64_t tx_mgmt;
	atomic64_t tx_data;
	atomic64_t tx_sent;
	atomic64_t tx_err;
	atomic64_t tx_drop;
	atomic64_t tx_comp_ok;
	atomic64_t tx_comp_no_ack;
	atomic64_t tx_comp_discard;
	atomic64_t tx_comp_other;
	atomic64_t rx_mon_total;
	atomic64_t rx_mon_bad_fcs;
	atomic64_t rx_mon_awdl_mgmt;
	atomic64_t rx_mon_awdl_data;
	atomic64_t rx_mon_delivered;
	atomic64_t peers_created;
	atomic64_t peers_deleted;
	atomic64_t tsf_reports;
};

static struct wlan_hdd_wondertap_ctx g_wt;
static struct wondertap_aux_dev *g_wt_aux;

/* Forward declarations */
static void wlan_hdd_wondertap_tx_worker(struct work_struct *work);
static netdev_tx_t wlan_hdd_wondertap_tx(struct sk_buff *skb,
					 struct net_device *net_dev);

static int wondertap_stats_get(char *buf, const struct kernel_param *kp)
{
	struct wlan_hdd_wondertap_ctx *wt = &g_wt;
	unsigned long flags;
	bool active, mon_active;
	uint8_t vdev_id, mon_vdev_id;
	uint32_t freq;
	enum wondertap_rate_bw bw;
	uint8_t mac[ETH_ALEN];
	uint8_t bssid[ETH_ALEN];
	uint32_t tsf32;
	uint64_t tsf64, gtsf64;
	uint32_t rx_filt_status;
	int i, peer_cnt = 0;

	spin_lock_irqsave(&wt->lock, flags);
	active = wt->active;
	vdev_id = wt->vdev_id;
	mon_active = wt->mon_active;
	mon_vdev_id = wt->mon_vdev_id;
	freq = wt->freq;
	bw = wt->bw;
	memcpy(mac, wt->mac_addr, ETH_ALEN);
	memcpy(bssid, wt->bssid, ETH_ALEN);
	tsf32 = wt->last_tsf32;
	tsf64 = wt->last_tsf64;
	gtsf64 = wt->last_global_tsf64;
	rx_filt_status = wt->last_rx_filter_status;
	for (i = 0; i < WONDERTAP_MAX_PEERS; i++) {
		if (wt->peers[i].in_use)
			peer_cnt++;
	}
	spin_unlock_irqrestore(&wt->lock, flags);

	return scnprintf(buf, PAGE_SIZE,
		"active=%d vdev_id=%u mon_active=%d mon_vdev_id=%u con_mode=%d freq=%u bw=%u mac=%pM bssid=%pM\n"
		"rx_filter_events=%d last_rx_filter_status=%u\n"
		"tsf_reports=%lld last_tsf32=0x%08x last_tsf64=0x%016llx global_tsf64=0x%016llx\n"
		"peers_active=%d peers_created=%lld peers_deleted=%lld\n"
		"tx_total=%lld tx_mgmt=%lld tx_data=%lld (ucast=%lld mcast=%lld) tx_sent=%lld tx_err=%lld tx_drop=%lld\n"
		"tx_inflight=%d peak=%d throttled=%lld q_stops=%lld tx_max_len=%u rx_mon_max_len=%u\n"
		"tx_data_params: mode=%d pre=0x%x mcs=0x%x nss=0x%x bw=0x%x chain=0x%x\n"
		"tx_comp_ok=%lld tx_comp_no_ack=%lld tx_comp_discard=%lld tx_comp_other=%lld\n"
		"rx_mon_total=%lld rx_mon_bad_fcs=%lld rx_mon_awdl_mgmt=%lld rx_mon_awdl_data=%lld rx_mon_delivered=%lld\n",
		active ? 1 : 0, vdev_id, mon_active ? 1 : 0, mon_vdev_id,
		(int)cds_get_conparam(), freq, (unsigned int)bw, mac, bssid,
		atomic_read(&wt->rx_filter_events), rx_filt_status,
		(long long)atomic64_read(&wt->tsf_reports), tsf32, tsf64, gtsf64,
		peer_cnt,
		(long long)atomic64_read(&wt->peers_created),
		(long long)atomic64_read(&wt->peers_deleted),
		(long long)atomic64_read(&wt->tx_total),
		(long long)atomic64_read(&wt->tx_mgmt),
		(long long)atomic64_read(&wt->tx_data),
		(long long)atomic64_read(&wt->tx_data_ucast),
		(long long)atomic64_read(&wt->tx_data_mcast),
		(long long)atomic64_read(&wt->tx_sent),
		(long long)atomic64_read(&wt->tx_err),
		(long long)atomic64_read(&wt->tx_drop),
		atomic_read(&wt->tx_inflight),
		atomic_read(&wt->tx_inflight_peak),
		(long long)atomic64_read(&wt->tx_throttled),
		(long long)atomic64_read(&wt->tx_q_stops),
		READ_ONCE(wt->tx_max_len),
		READ_ONCE(wt->rx_mon_max_len),
		wondertap_data_rate_mode,
		READ_ONCE(wt->last_data_pre),
		READ_ONCE(wt->last_data_mcs),
		READ_ONCE(wt->last_data_nss),
		READ_ONCE(wt->last_data_bw),
		READ_ONCE(wt->last_data_chain),
		(long long)atomic64_read(&wt->tx_comp_ok),
		(long long)atomic64_read(&wt->tx_comp_no_ack),
		(long long)atomic64_read(&wt->tx_comp_discard),
		(long long)atomic64_read(&wt->tx_comp_other),
		(long long)atomic64_read(&wt->rx_mon_total),
		(long long)atomic64_read(&wt->rx_mon_bad_fcs),
		(long long)atomic64_read(&wt->rx_mon_awdl_mgmt),
		(long long)atomic64_read(&wt->rx_mon_awdl_data),
		(long long)atomic64_read(&wt->rx_mon_delivered));
}

static const struct kernel_param_ops wondertap_stats_ops = {
	.get = wondertap_stats_get,
};
module_param_cb(wondertap_stats, &wondertap_stats_ops, NULL, 0444);
MODULE_PARM_DESC(wondertap_stats, "Read-only WonderTap live state and counters");

static void wlan_hdd_wondertap_reset_counters(struct wlan_hdd_wondertap_ctx *wt)
{
	atomic_set(&wt->rx_filter_events, 0);
	atomic_set(&wt->tx_inflight, 0);
	atomic_set(&wt->tx_inflight_peak, 0);
	atomic64_set(&wt->tx_throttled, 0);
	atomic64_set(&wt->tx_q_stops, 0);
	atomic64_set(&wt->tx_data_ucast, 0);
	atomic64_set(&wt->tx_data_mcast, 0);
	WRITE_ONCE(wt->last_data_pre, 0);
	WRITE_ONCE(wt->last_data_mcs, 0);
	WRITE_ONCE(wt->last_data_nss, 0);
	WRITE_ONCE(wt->last_data_bw, 0);
	WRITE_ONCE(wt->last_data_chain, 0);
	WRITE_ONCE(wt->tx_max_len, 0);
	WRITE_ONCE(wt->rx_mon_max_len, 0);
	atomic64_set(&wt->tx_total, 0);
	atomic64_set(&wt->tx_mgmt, 0);
	atomic64_set(&wt->tx_data, 0);
	atomic64_set(&wt->tx_sent, 0);
	atomic64_set(&wt->tx_err, 0);
	atomic64_set(&wt->tx_drop, 0);
	atomic64_set(&wt->tx_comp_ok, 0);
	atomic64_set(&wt->tx_comp_no_ack, 0);
	atomic64_set(&wt->tx_comp_discard, 0);
	atomic64_set(&wt->tx_comp_other, 0);
	atomic64_set(&wt->rx_mon_total, 0);
	atomic64_set(&wt->rx_mon_bad_fcs, 0);
	atomic64_set(&wt->rx_mon_awdl_mgmt, 0);
	atomic64_set(&wt->rx_mon_awdl_data, 0);
	atomic64_set(&wt->rx_mon_delivered, 0);
	atomic64_set(&wt->peers_created, 0);
	atomic64_set(&wt->peers_deleted, 0);
	atomic64_set(&wt->tsf_reports, 0);
}

bool wlan_hdd_wondertap_is_active(void)
{
	return READ_ONCE(g_wt.active);
}

static int wlan_hdd_wondertap_set_rx_mac_filter(struct wlan_hdd_wondertap_ctx *wt,
						const uint8_t *mac,
						uint32_t freq, bool set)
{
	tp_wma_handle wma = cds_get_context(QDF_MODULE_ID_WMA);
	struct set_rx_mac_filter param = {0};
	QDF_STATUS status;

	if (!wma || !wma->wmi_handle || !mac || is_zero_ether_addr(mac))
		return -EINVAL;

	param.vdev_id = wt->vdev_id;
	memcpy(param.mac, mac, ETH_ALEN);
	param.freq = freq;
	param.set = set;

	status = wmi_unified_set_mac_addr_rx_filter(wma->wmi_handle, &param);
	wt_dbg("set_rx_mac_filter(vdev=%u mac=%pM freq=%u set=%d) -> status=%d\n",
	       param.vdev_id, param.mac, param.freq, param.set ? 1 : 0, status);
	return QDF_IS_STATUS_SUCCESS(status) ? 0 : -EIO;
}

static enum phy_ch_width
wlan_hdd_wondertap_to_phy_bw(enum wondertap_rate_bw bw, uint32_t freq)
{
	enum phy_ch_width ch_width;

	switch (bw) {
	case WONDERTAP_RATE_BW_80:
	case WONDERTAP_RATE_BW_160:
	case WONDERTAP_RATE_BW_320:
		ch_width = CH_WIDTH_80MHZ;
		break;
	case WONDERTAP_RATE_BW_40:
		ch_width = CH_WIDTH_40MHZ;
		break;
	default:
		ch_width = CH_WIDTH_20MHZ;
		break;
	}

	/* 2.4 GHz AWDL operates in 20 MHz */
	if (freq < 5000 && ch_width > CH_WIDTH_20MHZ)
		ch_width = CH_WIDTH_20MHZ;

	return ch_width;
}

static int wlan_hdd_wondertap_start_bss(struct wlan_hdd_wondertap_ctx *wt,
					uint32_t freq)
{
	struct hdd_adapter *adapter = wt->adapter;
	struct hdd_context *hdd_ctx = wt->hdd_ctx;
	mac_handle_t mac_handle;
	struct mac_context *mac;
	struct bss_dot11_config dot11_cfg = {0};
	struct start_bss_config ndi_bss_cfg = {0};
	struct ch_params ch_params = {0};
	enum phy_ch_width target_bw;
	QDF_STATUS status;

	if (!adapter || !hdd_ctx)
		return -ENODEV;

	mac_handle = hdd_adapter_get_mac_handle(adapter);
	mac = MAC_CONTEXT(mac_handle);
	if (!mac)
		return -EINVAL;

	dot11_cfg.vdev_id = adapter->deflink->vdev_id;
	dot11_cfg.bss_op_ch_freq = freq ? freq : WONDERTAP_DEFAULT_FREQ;
	dot11_cfg.phy_mode = eCSR_DOT11_MODE_AUTO;

	sme_get_network_params(mac, &dot11_cfg);
	ndi_bss_cfg.vdev_id = adapter->deflink->vdev_id;
	ndi_bss_cfg.oper_ch_freq = dot11_cfg.bss_op_ch_freq;
	ndi_bss_cfg.nwType = dot11_cfg.nw_type;
	ndi_bss_cfg.dot11mode = dot11_cfg.dot11_mode;

	target_bw = wlan_hdd_wondertap_to_phy_bw(wt->bw,
						 ndi_bss_cfg.oper_ch_freq);
	ch_params.ch_width = target_bw;
	wlan_reg_set_channel_params_for_pwrmode(hdd_ctx->pdev,
						ndi_bss_cfg.oper_ch_freq, 0,
						&ch_params,
						REG_CURRENT_PWR_MODE);
	if (ch_params.ch_width == CH_WIDTH_INVALID) {
		memset(&ch_params, 0, sizeof(ch_params));
		ch_params.ch_width = CH_WIDTH_20MHZ;
		wlan_reg_set_channel_params_for_pwrmode(hdd_ctx->pdev,
							ndi_bss_cfg.oper_ch_freq,
							0, &ch_params,
							REG_CURRENT_PWR_MODE);
	}
	ndi_bss_cfg.vht_channel_width = ch_params.ch_width;
	ndi_bss_cfg.center_freq_seg0 = ch_params.center_freq_seg0;
	ndi_bss_cfg.center_freq_seg1 = ch_params.center_freq_seg1;
	ndi_bss_cfg.sec_ch_offset = ch_params.sec_ch_offset;

	if (dot11_cfg.opr_rates.numRates) {
		memcpy(ndi_bss_cfg.operationalRateSet.rate,
		       dot11_cfg.opr_rates.rate,
		       dot11_cfg.opr_rates.numRates);
		ndi_bss_cfg.operationalRateSet.numRates =
			dot11_cfg.opr_rates.numRates;
	}

	if (dot11_cfg.ext_rates.numRates) {
		memcpy(ndi_bss_cfg.extendedRateSet.rate,
		       dot11_cfg.ext_rates.rate,
		       dot11_cfg.ext_rates.numRates);
		ndi_bss_cfg.extendedRateSet.numRates =
			dot11_cfg.ext_rates.numRates;
	}

	status = sme_start_bss(mac_handle, adapter->deflink->vdev_id,
			       &ndi_bss_cfg);
	wt_dbg("sme_start_bss(vdev=%u freq=%u bw=%u seg0=%u nwType=%d dot11mode=%d) -> status=%d\n",
	       ndi_bss_cfg.vdev_id, ndi_bss_cfg.oper_ch_freq,
	       ndi_bss_cfg.vht_channel_width, ndi_bss_cfg.center_freq_seg0,
	       ndi_bss_cfg.nwType, ndi_bss_cfg.dot11mode, status);
	return QDF_IS_STATUS_SUCCESS(status) ? 0 : -EIO;
}

static bool wlan_hdd_wondertap_peer_exists_locked(struct wlan_hdd_wondertap_ctx *wt,
						  const uint8_t *mac)
{
	int i;

	for (i = 0; i < WONDERTAP_MAX_PEERS; i++) {
		if (wt->peers[i].in_use &&
		    ether_addr_equal(wt->peers[i].mac, mac))
			return true;
	}
	return false;
}

/* Must be called with wt->op_lock held */
static int wlan_hdd_wondertap_peer_add_locked(struct wlan_hdd_wondertap_ctx *wt,
					      const uint8_t *mac)
{
	tp_wma_handle wma = cds_get_context(QDF_MODULE_ID_WMA);
	void *soc = cds_get_context(QDF_MODULE_ID_SOC);
	uint8_t peer_mac[ETH_ALEN];
	QDF_STATUS status;
	unsigned long flags;
	int i, free_slot = -1;

	if (!wt->active || !wma || !soc || !mac ||
	    is_zero_ether_addr(mac) || is_multicast_ether_addr(mac))
		return -EINVAL;

	if (ether_addr_equal(mac, wt->mac_addr))
		return 0;

	spin_lock_irqsave(&wt->lock, flags);
	if (wlan_hdd_wondertap_peer_exists_locked(wt, mac)) {
		spin_unlock_irqrestore(&wt->lock, flags);
		return 0;
	}
	for (i = 0; i < WONDERTAP_MAX_PEERS; i++) {
		if (!wt->peers[i].in_use) {
			free_slot = i;
			break;
		}
	}
	spin_unlock_irqrestore(&wt->lock, flags);

	if (free_slot < 0) {
		pr_warn_ratelimited("peer table full (%d), cannot add %pM\n",
				    WONDERTAP_MAX_PEERS, mac);
		return -ENOSPC;
	}

	memcpy(peer_mac, mac, ETH_ALEN);
	if (cdp_find_peer_exist(soc, OL_TXRX_PDEV_ID, peer_mac)) {
		wt_dbg("peer %pM already exists in CDP, skipping create\n",
		       peer_mac);
		return 0;
	}

	status = wma_create_peer(wma, peer_mac, NULL, WMI_PEER_TYPE_NAN_DATA,
				 wt->vdev_id, NULL, false);
	if (QDF_IS_STATUS_ERROR(status)) {
		pr_warn("wma_create_peer(%pM, vdev=%u, NAN_DATA) failed: %d\n",
			peer_mac, wt->vdev_id, status);
		return -EIO;
	}

	spin_lock_irqsave(&wt->lock, flags);
	wt->peers[free_slot].in_use = true;
	memcpy(wt->peers[free_slot].mac, peer_mac, ETH_ALEN);
	spin_unlock_irqrestore(&wt->lock, flags);

	atomic64_inc(&wt->peers_created);
	wt_dbg("created NAN_DATA peer %pM on vdev=%u (slot=%d)\n",
	       peer_mac, wt->vdev_id, free_slot);
	return 0;
}

/* Must be called with wt->op_lock held */
static int wlan_hdd_wondertap_peer_del_locked(struct wlan_hdd_wondertap_ctx *wt,
					      const uint8_t *mac)
{
	tp_wma_handle wma = cds_get_context(QDF_MODULE_ID_WMA);
	uint8_t peer_mac[ETH_ALEN];
	unsigned long flags;
	int i, found = -1;

	if (!wma || !mac)
		return -EINVAL;

	spin_lock_irqsave(&wt->lock, flags);
	for (i = 0; i < WONDERTAP_MAX_PEERS; i++) {
		if (wt->peers[i].in_use &&
		    ether_addr_equal(wt->peers[i].mac, mac)) {
			wt->peers[i].in_use = false;
			found = i;
			break;
		}
	}
	spin_unlock_irqrestore(&wt->lock, flags);

	if (found < 0)
		return 0;

	memcpy(peer_mac, mac, ETH_ALEN);
	wma_remove_peer(wma, peer_mac, wt->vdev_id, false);
	atomic64_inc(&wt->peers_deleted);
	wt_dbg("removed NAN_DATA peer %pM on vdev=%u\n", peer_mac, wt->vdev_id);
	return 0;
}

/* Must be called with wt->op_lock held */
static void wlan_hdd_wondertap_peers_flush_locked(struct wlan_hdd_wondertap_ctx *wt)
{
	tp_wma_handle wma = cds_get_context(QDF_MODULE_ID_WMA);
	uint8_t macs[WONDERTAP_MAX_PEERS][ETH_ALEN];
	bool valid[WONDERTAP_MAX_PEERS] = {0};
	unsigned long flags;
	int i;

	spin_lock_irqsave(&wt->lock, flags);
	for (i = 0; i < WONDERTAP_MAX_PEERS; i++) {
		if (wt->peers[i].in_use) {
			memcpy(macs[i], wt->peers[i].mac, ETH_ALEN);
			valid[i] = true;
			wt->peers[i].in_use = false;
		}
	}
	spin_unlock_irqrestore(&wt->lock, flags);

	if (!wma)
		return;

	for (i = 0; i < WONDERTAP_MAX_PEERS; i++) {
		if (valid[i]) {
			wma_remove_peer(wma, macs[i], wt->vdev_id, false);
			atomic64_inc(&wt->peers_deleted);
		}
	}
}

static void wlan_hdd_wondertap_auto_peer_worker(struct work_struct *work)
{
	struct wt_peer_work_item *item =
		container_of(work, struct wt_peer_work_item, work);

	mutex_lock(&g_wt.op_lock);
	if (g_wt.active)
		wlan_hdd_wondertap_peer_add_locked(&g_wt, item->mac);
	mutex_unlock(&g_wt.op_lock);
	kfree(item);
}

static void wlan_hdd_wondertap_maybe_learn_peer(struct wlan_hdd_wondertap_ctx *wt,
						const uint8_t *mac)
{
	struct wt_peer_work_item *item;
	unsigned long flags;
	bool exists;

	if (!wt->tx_wq || !mac ||
	    is_zero_ether_addr(mac) || is_multicast_ether_addr(mac))
		return;

	spin_lock_irqsave(&wt->lock, flags);
	exists = !wt->active || ether_addr_equal(mac, wt->mac_addr) ||
		 wlan_hdd_wondertap_peer_exists_locked(wt, mac);
	spin_unlock_irqrestore(&wt->lock, flags);

	if (exists)
		return;

	item = kzalloc(sizeof(*item), GFP_ATOMIC);
	if (!item)
		return;

	INIT_WORK(&item->work, wlan_hdd_wondertap_auto_peer_worker);
	memcpy(item->mac, mac, ETH_ALEN);
	queue_work(wt->tx_wq, &item->work);
}

/* ---- Hooked from dp_mon_rx_packet_cbk() (native WCN3990 Monitor RX) ---- */
void wlan_hdd_wondertap_rx_mon_skb(struct sk_buff *skb)
{
	struct wlan_hdd_wondertap_ctx *wt = &g_wt;
	struct ieee80211_radiotap_header *rth;
	struct ieee80211_radiotap_iterator iter;
	const struct ieee80211_hdr_3addr *hdr;
	struct net_device *dev;
	struct sk_buff *nskb;
	unsigned long flags;
	uint16_t rt_len;
	uint32_t frame_len;
	uint8_t my_mac[ETH_ALEN];
	uint8_t bssid[ETH_ALEN];
	bool is_mgmt_action = false;
	bool is_data = false;
	bool bad_fcs = false;
	bool match = false;
	uint64_t tsft = 0;

	if (likely(!READ_ONCE(wt->active)))
		return;

	if (!skb || skb->len < sizeof(*rth) + 10)
		return;

	rth = (struct ieee80211_radiotap_header *)skb->data;
	rt_len = le16_to_cpu(rth->it_len);
	if (rt_len < sizeof(*rth) || skb->len < rt_len + 10)
		return;

	atomic64_inc(&wt->rx_mon_total);

	/* Extract hardware TSF and FCS validity from Radiotap header */
	if (ieee80211_radiotap_iterator_init(&iter, rth, rt_len, NULL) == 0) {
		while (ieee80211_radiotap_iterator_next(&iter) == 0) {
			if (iter.this_arg_index == IEEE80211_RADIOTAP_TSFT) {
				tsft = get_unaligned_le64(iter.this_arg);
			} else if (iter.this_arg_index == IEEE80211_RADIOTAP_FLAGS) {
				if (*iter.this_arg & IEEE80211_RADIOTAP_F_BADFCS)
					bad_fcs = true;
				break;
			} else if (iter.this_arg_index > IEEE80211_RADIOTAP_FLAGS) {
				break;
			}
		}
	}

	if (bad_fcs) {
		atomic64_inc(&wt->rx_mon_bad_fcs);
		return;
	}

	if (tsft) {
		spin_lock_irqsave(&wt->lock, flags);
		wt->last_tsf32 = (uint32_t)(tsft & 0xffffffffULL);
		wt->last_tsf64 = tsft;
		wt->last_tsf_ktime_ns = ktime_get_boottime_ns();
		wt->tsf_valid = true;
		spin_unlock_irqrestore(&wt->lock, flags);
	}

	frame_len = skb->len - rt_len;
	if (frame_len < sizeof(*hdr))
		return;

	hdr = (const struct ieee80211_hdr_3addr *)(skb->data + rt_len);
	if (ieee80211_is_ctl(hdr->frame_control))
		return;

	is_mgmt_action = ieee80211_is_action(hdr->frame_control);
	is_data = ieee80211_is_data(hdr->frame_control);
	if (!is_mgmt_action && !is_data)
		return;

	spin_lock_irqsave(&wt->lock, flags);
	if (!wt->active || !wt->dev) {
		spin_unlock_irqrestore(&wt->lock, flags);
		return;
	}
	dev = wt->dev;
	memcpy(my_mac, wt->mac_addr, ETH_ALEN);
	memcpy(bssid, wt->bssid, ETH_ALEN);
	dev_hold(dev);
	spin_unlock_irqrestore(&wt->lock, flags);

	/* Never loop back our own transmitted frames */
	if (ether_addr_equal(hdr->addr2, my_mac)) {
		dev_put(dev);
		return;
	}

	if (is_mgmt_action) {
		if (frame_len >= sizeof(*hdr) + 5) {
			const uint8_t *body = (const uint8_t *)hdr + sizeof(*hdr);

			if (body[0] == 0x7f && body[1] == 0x00 &&
			    body[2] == 0x17 && body[3] == 0xf2 &&
			    body[4] == 0x08)
				match = true;
		}
		if (!match &&
		    (ether_addr_equal(hdr->addr3, bssid) ||
		     ether_addr_equal(hdr->addr3, apple_awdl_bssid) ||
		     ether_addr_equal(hdr->addr1, my_mac)))
			match = true;
	} else if (is_data) {
		if (ether_addr_equal(hdr->addr3, bssid) ||
		    ether_addr_equal(hdr->addr3, apple_awdl_bssid) ||
		    ether_addr_equal(hdr->addr1, my_mac)) {
			match = true;
		} else {
			uint32_t hdr_len = ieee80211_hdrlen(hdr->frame_control);

			if (frame_len >= hdr_len + sizeof(apple_awdl_llc_snap) &&
			    memcmp((const uint8_t *)hdr + hdr_len,
				   apple_awdl_llc_snap,
				   sizeof(apple_awdl_llc_snap)) == 0)
				match = true;
		}
	}

	if (!match) {
		dev_put(dev);
		return;
	}

	if (is_mgmt_action)
		atomic64_inc(&wt->rx_mon_awdl_mgmt);
	else
		atomic64_inc(&wt->rx_mon_awdl_data);

	if (frame_len > READ_ONCE(wt->rx_mon_max_len))
		WRITE_ONCE(wt->rx_mon_max_len, frame_len);

	wlan_hdd_wondertap_maybe_learn_peer(wt, hdr->addr2);

	nskb = skb_copy(skb, GFP_ATOMIC);
	if (!nskb) {
		dev_put(dev);
		return;
	}

	nskb->dev = dev;
	skb_reset_mac_header(nskb);
	nskb->pkt_type = PACKET_OTHERHOST;
	nskb->protocol = htons(ETH_P_802_2);

	netif_rx(nskb);
	atomic64_inc(&wt->rx_mon_delivered);
	dev_put(dev);
}

/* Dedicated net_device_ops for wondertap0 so con_mode=4 never assigns NULL ndo_start_xmit */
static int wlan_hdd_wondertap_ndo_open(struct net_device *dev)
{
	netif_carrier_on(dev);
	netif_tx_start_all_queues(dev);
	return 0;
}

static int wlan_hdd_wondertap_ndo_stop(struct net_device *dev)
{
	netif_tx_stop_all_queues(dev);
	netif_carrier_off(dev);
	return 0;
}

static struct net_device_stats *
wlan_hdd_wondertap_ndo_get_stats(struct net_device *dev)
{
	return &g_wt.net_stats;
}

static const struct net_device_ops wlan_wondertap_drv_ops = {
	.ndo_open = wlan_hdd_wondertap_ndo_open,
	.ndo_stop = wlan_hdd_wondertap_ndo_stop,
	.ndo_start_xmit = wlan_hdd_wondertap_tx,
	.ndo_get_stats = wlan_hdd_wondertap_ndo_get_stats,
};

/* ---- TX path: wondertap0 -> tx_queue -> tx_wq -> WMI_MGMT_TX_SEND_CMDID ---- */
static QDF_STATUS
wlan_hdd_wondertap_tx_ota_comp_cb(void *context, qdf_nbuf_t buf,
				  uint32_t status, void *tx_compl_params)
{
	struct wlan_hdd_wondertap_ctx *wt = &g_wt;

	switch (status) {
	case WMI_MGMT_TX_COMP_TYPE_COMPLETE_OK:
		atomic64_inc(&wt->tx_comp_ok);
		break;
	case WMI_MGMT_TX_COMP_TYPE_COMPLETE_NO_ACK:
		atomic64_inc(&wt->tx_comp_no_ack);
		break;
	case WMI_MGMT_TX_COMP_TYPE_DISCARD:
		atomic64_inc(&wt->tx_comp_discard);
		break;
	default:
		atomic64_inc(&wt->tx_comp_other);
		break;
	}

	if (atomic_dec_return(&wt->tx_inflight) < 0)
		atomic_set(&wt->tx_inflight, 0);

	if (wondertap_debug && status != WMI_MGMT_TX_COMP_TYPE_COMPLETE_OK)
		pr_info_ratelimited("tx ota comp status=%u (len=%u)\n",
				    status, buf ? qdf_nbuf_len(buf) : 0);

	if (buf)
		qdf_nbuf_free(buf);

	if (READ_ONCE(wt->active) && wt->tx_wq && !skb_queue_empty(&wt->tx_queue))
		queue_work(wt->tx_wq, &wt->tx_work);

	return QDF_STATUS_SUCCESS;
}

static void wlan_hdd_wondertap_fill_data_tx_params(
	struct wlan_hdd_wondertap_ctx *wt,
	struct wmi_mgmt_params *mgmt_param,
	uint32_t freq, enum wondertap_rate_bw chan_bw,
	const struct wondertap_fixed_tx_rate_params *tx_rate)
{
	bool is_5g = (freq >= 5000);
	int mode = wondertap_data_rate_mode;
	uint32_t pre = 0, mcs_mask = 0, nss_mask = 0, bw_mask = 0, chain_mask = 0;

	/* Mode 0: baseline 6 Mbps OFDM 20 MHz 1x1 */
	if (mode == 0) {
		mgmt_param->use_6mbps = 1;
		mgmt_param->tx_params_valid = true;
		mgmt_param->tx_param.preamble_type = (1 << WMI_RATE_PREAMBLE_OFDM);
		mgmt_param->tx_param.mcs_mask = (1 << (WMI_MAX_OFDM_TX_RATE_6M + 4));
		mgmt_param->tx_param.nss_mask = (1 << 0);
		mgmt_param->tx_param.bw_mask = (1 << 2); /* 20 MHz */
		mgmt_param->tx_param.frame_type = WONDERTAP_TX_SEND_DATA_TYPE;
		WRITE_ONCE(wt->last_data_pre, mgmt_param->tx_param.preamble_type);
		WRITE_ONCE(wt->last_data_mcs, mgmt_param->tx_param.mcs_mask);
		WRITE_ONCE(wt->last_data_nss, mgmt_param->tx_param.nss_mask);
		WRITE_ONCE(wt->last_data_bw, mgmt_param->tx_param.bw_mask);
		WRITE_ONCE(wt->last_data_chain, mgmt_param->tx_param.chain_mask);
		return;
	}

	mgmt_param->use_6mbps = 0;

	/* Mode 4: let firmware choose data rate automatically */
	if (mode == 4) {
		mgmt_param->tx_params_valid = false;
		WRITE_ONCE(wt->last_data_pre, 0);
		WRITE_ONCE(wt->last_data_mcs, 0);
		WRITE_ONCE(wt->last_data_nss, 0);
		WRITE_ONCE(wt->last_data_bw, 0);
		WRITE_ONCE(wt->last_data_chain, 0);
		return;
	}

	if (mode == 1) {
		/* Honor Mosey's tx_rate (preamble/bw/nss/mcs) */
		uint8_t nss = clamp_t(uint8_t, tx_rate->nss ? tx_rate->nss : 1, 1, 2);
		uint8_t mcs = tx_rate->mcs;
		enum wondertap_rate_bw rbw = tx_rate->bw;

		if (rbw == WONDERTAP_RATE_BW_NONE)
			rbw = chan_bw;
		if (!is_5g && rbw > WONDERTAP_RATE_BW_20)
			rbw = WONDERTAP_RATE_BW_20;

		if (rbw >= WONDERTAP_RATE_BW_80)
			bw_mask = (1 << 4); /* 80 MHz */
		else if (rbw == WONDERTAP_RATE_BW_40)
			bw_mask = (1 << 3); /* 40 MHz */
		else
			bw_mask = (1 << 2); /* 20 MHz */

		if (tx_rate->preamble == WONDERTAP_RATE_PREAMBLE_LEGACY) {
			pre = (1 << WMI_RATE_PREAMBLE_OFDM);
			mcs_mask = (1 << (clamp_t(uint8_t, mcs, 0, 7) + 4));
			nss_mask = (1 << 0);
			bw_mask = (1 << 2);
		} else if (!is_5g || tx_rate->preamble == WONDERTAP_RATE_PREAMBLE_HT) {
			pre = (1 << WMI_RATE_PREAMBLE_HT);
			mcs_mask = (1 << clamp_t(uint8_t, mcs, 0, 7));
			nss_mask = (1 << (nss - 1));
		} else {
			/* VHT (clamps HE/EHT requests on 802.11ac WCN3990) */
			uint8_t max_mcs = (bw_mask == (1 << 2)) ? 8 : 9;

			pre = (1 << WMI_RATE_PREAMBLE_VHT);
			mcs_mask = (1 << clamp_t(uint8_t, mcs, 0, max_mcs));
			nss_mask = (1 << (nss - 1));
		}
		chain_mask = (nss >= 2) ? 0x3 : 0x1;
	} else if (mode == 2) {
		/* VHT/HT multi-rate mask */
		enum phy_ch_width phy_bw = wlan_hdd_wondertap_to_phy_bw(chan_bw, freq);

		if (is_5g) {
			pre = (1 << WMI_RATE_PREAMBLE_VHT);
			if (phy_bw >= CH_WIDTH_80MHZ) {
				bw_mask = (1 << 4) | (1 << 3) | (1 << 2);
				mcs_mask = 0x03ff; /* VHT MCS 0..9 */
			} else if (phy_bw == CH_WIDTH_40MHZ) {
				bw_mask = (1 << 3) | (1 << 2);
				mcs_mask = 0x03ff; /* VHT MCS 0..9 */
			} else {
				bw_mask = (1 << 2);
				mcs_mask = 0x01ff; /* VHT20 MCS 0..8 */
			}
			nss_mask = 0x03; /* NSS 1 & 2 (2x2 MIMO) */
		} else {
			pre = (1 << WMI_RATE_PREAMBLE_HT);
			bw_mask = (1 << 2); /* 20 MHz */
			mcs_mask = 0x00ff;  /* HT MCS 0..7 */
			nss_mask = 0x03;    /* NSS 1 & 2 */
		}
		chain_mask = 0x3;
	} else {
		/*
		 * Mode 3 (default): Fixed VHT80 (5 GHz) / HT20 (2.4 GHz) 2x2 MIMO.
		 * Raw WMI_MGMT_TX_SEND_CMDID frames have no per-peer RC history in
		 * WCN3990 firmware, so a multi-rate mask causes FW to stay at a low
		 * conservative MCS. Fixing VHT80 MCS7 2x2 (650 Mbps PHY) achieves
		 * ~2.7 MB/s single-MPDU TCP throughput with strong SNR margin.
		 */
		int m = wondertap_data_mcs;
		int n = clamp_t(int, wondertap_data_nss, 1, 2);
		int b = clamp_t(int, wondertap_data_bw, 0, 2);

		if (is_5g) {
			int max_mcs = (b == 0) ? 8 : 9;

			pre = (1 << WMI_RATE_PREAMBLE_VHT);
			mcs_mask = (1 << clamp_t(int, m, 0, max_mcs));
			nss_mask = (1 << (n - 1));
			bw_mask = (1 << (2 + b));
		} else {
			pre = (1 << WMI_RATE_PREAMBLE_HT);
			mcs_mask = (1 << clamp_t(int, m, 0, 7));
			nss_mask = (1 << (n - 1));
			bw_mask = (1 << 2); /* 20 MHz */
		}
		chain_mask = (n >= 2) ? 0x3 : 0x1;
	}

	mgmt_param->tx_params_valid = true;
	mgmt_param->tx_param.preamble_type = pre;
	mgmt_param->tx_param.mcs_mask = mcs_mask;
	mgmt_param->tx_param.nss_mask = nss_mask;
	mgmt_param->tx_param.bw_mask = bw_mask;
	mgmt_param->tx_param.chain_mask = chain_mask;
	mgmt_param->tx_param.frame_type = WONDERTAP_TX_SEND_DATA_TYPE;

	WRITE_ONCE(wt->last_data_pre, pre);
	WRITE_ONCE(wt->last_data_mcs, mcs_mask);
	WRITE_ONCE(wt->last_data_nss, nss_mask);
	WRITE_ONCE(wt->last_data_bw, bw_mask);
	WRITE_ONCE(wt->last_data_chain, chain_mask);
}

static void wlan_hdd_wondertap_send_one(struct wlan_hdd_wondertap_ctx *wt,
					struct sk_buff *skb)
{
	tp_wma_handle wma = cds_get_context(QDF_MODULE_ID_WMA);
	struct ieee80211_radiotap_header *rt;
	struct ieee80211_hdr_3addr *hdr;
	struct wmi_mgmt_params mgmt_param = {0};
	struct wondertap_fixed_tx_rate_params tx_rate;
	struct wlan_objmgr_peer *peer = NULL;
	qdf_nbuf_t nbuf;
	uint16_t rt_len;
	uint32_t frame_len;
	uint8_t *frame_ptr;
	uint8_t pdev_id;
	uint8_t vdev_id;
	uint32_t freq;
	enum wondertap_rate_bw chan_bw;
	uint8_t my_mac[ETH_ALEN];
	unsigned long flags;
	bool is_data, is_mcast;
	int inflight;
	QDF_STATUS status;

	if (!wma || !wma->psoc || !wma->pdev) {
		atomic64_inc(&wt->tx_err);
		dev_kfree_skb_any(skb);
		return;
	}

	/* Strip radiotap header prepended by wonder_tx() */
	if (skb->len < sizeof(*rt)) {
		atomic64_inc(&wt->tx_drop);
		dev_kfree_skb_any(skb);
		return;
	}

	rt = (struct ieee80211_radiotap_header *)skb->data;
	rt_len = le16_to_cpu(rt->it_len);
	if (rt_len < sizeof(*rt) || skb->len < rt_len + 24) {
		atomic64_inc(&wt->tx_drop);
		dev_kfree_skb_any(skb);
		return;
	}

	frame_ptr = skb->data + rt_len;
	frame_len = skb->len - rt_len;
	hdr = (struct ieee80211_hdr_3addr *)frame_ptr;
	is_data = ieee80211_is_data(hdr->frame_control);
	is_mcast = is_multicast_ether_addr(hdr->addr1);

	if (frame_len > READ_ONCE(wt->tx_max_len))
		WRITE_ONCE(wt->tx_max_len, frame_len);

	if (is_data) {
		atomic64_inc(&wt->tx_data);
		if (is_mcast)
			atomic64_inc(&wt->tx_data_mcast);
		else
			atomic64_inc(&wt->tx_data_ucast);
	} else {
		atomic64_inc(&wt->tx_mgmt);
	}

	spin_lock_irqsave(&wt->lock, flags);
	if (!wt->active) {
		spin_unlock_irqrestore(&wt->lock, flags);
		atomic64_inc(&wt->tx_drop);
		dev_kfree_skb_any(skb);
		return;
	}
	vdev_id = wt->vdev_id;
	freq = wt->freq;
	chan_bw = wt->bw;
	tx_rate = wt->tx_rate;
	memcpy(my_mac, wt->mac_addr, ETH_ALEN);
	spin_unlock_irqrestore(&wt->lock, flags);

	/* Allocate a clean qdf_nbuf for DMA mapping in send_mgmt_cmd_tlv() */
	nbuf = qdf_nbuf_alloc(NULL, roundup(frame_len, 4), 0, 4, false);
	if (!nbuf) {
		atomic64_inc(&wt->tx_err);
		dev_kfree_skb_any(skb);
		return;
	}
	qdf_nbuf_put_tail(nbuf, frame_len);
	memcpy(qdf_nbuf_data(nbuf), frame_ptr, frame_len);
	dev_kfree_skb_any(skb);

	pdev_id = wlan_objmgr_pdev_get_pdev_id(wma->pdev);
	/* Look up target peer by DA, falling back to self-peer / SA */
	peer = wlan_objmgr_get_peer(wma->psoc, pdev_id,
				    ((struct ieee80211_hdr_3addr *)qdf_nbuf_data(nbuf))->addr1,
				    WLAN_MGMT_NB_ID);
	if (!peer)
		peer = wlan_objmgr_get_peer(wma->psoc, pdev_id,
					    my_mac, WLAN_MGMT_NB_ID);
	if (!peer)
		peer = wlan_objmgr_get_peer(wma->psoc, pdev_id,
					    ((struct ieee80211_hdr_3addr *)qdf_nbuf_data(nbuf))->addr2,
					    WLAN_MGMT_NB_ID);
	if (!peer) {
		atomic64_inc(&wt->tx_err);
		qdf_nbuf_free(nbuf);
		return;
	}

	mgmt_param.tx_frame = nbuf;
	mgmt_param.frm_len = (uint16_t)frame_len;
	mgmt_param.vdev_id = vdev_id;
	mgmt_param.pdata = qdf_nbuf_data(nbuf);
	mgmt_param.chanfreq = (uint16_t)freq;
	mgmt_param.qdf_ctx = cds_get_context(QDF_MODULE_ID_QDF_DEVICE);
	mgmt_param.tx_type = GENERIC_NODOWLOAD_ACK_COMP_INDEX;

	if (is_data && !is_mcast) {
		wlan_hdd_wondertap_fill_data_tx_params(wt, &mgmt_param, freq,
						       chan_bw, &tx_rate);
	} else {
		/*
		 * Keep AWDL Action/Management frames and multicast Data frames
		 * (mDNS / IPv6 NDP) at robust 6 Mbps OFDM 20 MHz 1x1 per spec.
		 */
		mgmt_param.use_6mbps = 1;
		mgmt_param.tx_params_valid = true;
		mgmt_param.tx_param.preamble_type = (1 << WMI_RATE_PREAMBLE_OFDM);
		mgmt_param.tx_param.mcs_mask = (1 << (WMI_MAX_OFDM_TX_RATE_6M + 4));
		mgmt_param.tx_param.nss_mask = (1 << 0);
		mgmt_param.tx_param.bw_mask = (1 << 2);
		mgmt_param.tx_param.frame_type = is_data ?
			WONDERTAP_TX_SEND_DATA_TYPE :
			WONDERTAP_TX_SEND_MGMT_TYPE;
	}

	inflight = atomic_inc_return(&wt->tx_inflight);
	if (inflight > atomic_read(&wt->tx_inflight_peak))
		atomic_set(&wt->tx_inflight_peak, inflight);

	status = wlan_mgmt_txrx_mgmt_frame_tx(peer, wt, nbuf, NULL,
					      wlan_hdd_wondertap_tx_ota_comp_cb,
					      WLAN_UMAC_COMP_MLME,
					      &mgmt_param);
	wlan_objmgr_peer_release_ref(peer, WLAN_MGMT_NB_ID);

	if (QDF_IS_STATUS_ERROR(status)) {
		if (atomic_dec_return(&wt->tx_inflight) < 0)
			atomic_set(&wt->tx_inflight, 0);
		atomic64_inc(&wt->tx_err);
		qdf_nbuf_free(nbuf);
		return;
	}

	atomic64_inc(&wt->tx_sent);
}

static void wlan_hdd_wondertap_tx_worker(struct work_struct *work)
{
	struct wlan_hdd_wondertap_ctx *wt =
		container_of(work, struct wlan_hdd_wondertap_ctx, tx_work);
	struct sk_buff *skb;
	struct net_device *dev;
	unsigned long flags;

	while (READ_ONCE(wt->active)) {
		if (wondertap_tx_max_inflight > 0 &&
		    atomic_read(&wt->tx_inflight) >= wondertap_tx_max_inflight) {
			atomic64_inc(&wt->tx_throttled);
			break;
		}

		skb = skb_dequeue(&wt->tx_queue);
		if (!skb)
			break;

		if (skb_queue_len(&wt->tx_queue) <= WONDERTAP_TX_QUEUE_LOW) {
			spin_lock_irqsave(&wt->lock, flags);
			dev = wt->dev;
			if (dev)
				dev_hold(dev);
			spin_unlock_irqrestore(&wt->lock, flags);
			if (dev) {
				if (netif_queue_stopped(dev))
					netif_wake_queue(dev);
				dev_put(dev);
			}
		}

		wlan_hdd_wondertap_send_one(wt, skb);
	}
}

static netdev_tx_t wlan_hdd_wondertap_tx(struct sk_buff *skb,
					 struct net_device *net_dev)
{
	struct wlan_hdd_wondertap_ctx *wt = &g_wt;
	uint32_t qlen;

	atomic64_inc(&wt->tx_total);

	if (unlikely(!READ_ONCE(wt->active) || !wt->tx_wq)) {
		atomic64_inc(&wt->tx_drop);
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}

	qlen = skb_queue_len(&wt->tx_queue);
	if (unlikely(qlen >= WONDERTAP_TX_QUEUE_MAX)) {
		atomic64_inc(&wt->tx_drop);
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}

	skb_queue_tail(&wt->tx_queue, skb);
	if (qlen + 1 >= WONDERTAP_TX_QUEUE_HIGH) {
		netif_stop_queue(net_dev);
		atomic64_inc(&wt->tx_q_stops);
	}
	queue_work(wt->tx_wq, &wt->tx_work);
	return NETDEV_TX_OK;
}

/* ---- Callbacks from target_if_p2p / wma_features ---- */
void wlan_hdd_wondertap_rx_filter_status_cb(uint32_t vdev_id, uint32_t status)
{
	struct wlan_hdd_wondertap_ctx *wt = &g_wt;
	unsigned long flags;
	bool match;

	spin_lock_irqsave(&wt->lock, flags);
	match = (wt->active || wt->adapter) && (wt->vdev_id == vdev_id);
	if (match)
		wt->last_rx_filter_status = status;
	spin_unlock_irqrestore(&wt->lock, flags);

	if (match) {
		atomic_inc(&wt->rx_filter_events);
		wt_dbg("RX MAC filter event: vdev=%u status=%u\n",
		       vdev_id, status);
	}
}

void wlan_hdd_wondertap_tsf_report_cb(uint32_t vdev_id,
				      uint32_t tsf_low, uint32_t tsf_high,
				      uint32_t global_tsf_low,
				      uint32_t global_tsf_high)
{
	struct wlan_hdd_wondertap_ctx *wt = &g_wt;
	unsigned long flags;
	uint64_t tsf64 = ((uint64_t)tsf_high << 32) | tsf_low;
	uint64_t gtsf64 = ((uint64_t)global_tsf_high << 32) | global_tsf_low;
	bool match;

	spin_lock_irqsave(&wt->lock, flags);
	match = (wt->active || wt->adapter) && (wt->vdev_id == vdev_id);
	if (match) {
		wt->last_tsf32 = tsf_low;
		wt->last_tsf64 = tsf64;
		wt->last_global_tsf64 = gtsf64;
		wt->last_tsf_ktime_ns = ktime_get_boottime_ns();
		wt->tsf_valid = true;
	}
	spin_unlock_irqrestore(&wt->lock, flags);

	if (match) {
		atomic64_inc(&wt->tsf_reports);
		complete(&wt->tsf_comp);
		wt_dbg("TSF report: vdev=%u tsf=0x%016llx global_tsf=0x%016llx\n",
		       vdev_id, tsf64, gtsf64);
	}
}

/* ---- Native Monitor vdev helpers (must be called with wt->op_lock held) ---- */
static int wlan_hdd_wondertap_tune_mon_locked(struct wlan_hdd_wondertap_ctx *wt,
					      uint32_t freq)
{
	struct hdd_monitor_ctx *mon_ctx;
	enum phy_ch_width target_bw;
	int ret;

	if (!wt->mon_adapter || !wt->mon_adapter->deflink)
		return -ENODEV;

	target_bw = wlan_hdd_wondertap_to_phy_bw(wt->bw, freq);
	mon_ctx = WLAN_HDD_GET_MONITOR_CTX_PTR(wt->mon_adapter->deflink);
	mon_ctx->freq = freq;
	mon_ctx->bandwidth = target_bw;

	ret = wlan_hdd_set_mon_chan(wt->mon_adapter);
	if (ret && target_bw > CH_WIDTH_20MHZ) {
		pr_warn("tune_mon(freq=%u bw=%u) failed (%d), falling back to 20MHz\n",
			freq, target_bw, ret);
		mon_ctx->bandwidth = CH_WIDTH_20MHZ;
		ret = wlan_hdd_set_mon_chan(wt->mon_adapter);
	}
	wt_dbg("tune_mon(dev=%s vdev=%u freq=%u bw=%u) -> ret=%d\n",
	       wt->mon_adapter->dev ? wt->mon_adapter->dev->name : "?",
	       wt->mon_adapter->deflink->vdev_id, freq, mon_ctx->bandwidth, ret);
	return ret;
}

static void wlan_hdd_wondertap_teardown_mon_locked(struct wlan_hdd_wondertap_ctx *wt,
						   bool rtnl_held)
{
	struct hdd_adapter *mon_adapter = wt->mon_adapter;
	struct hdd_context *hdd_ctx = wt->hdd_ctx;
	struct osif_vdev_sync *mon_sync;
	unsigned long flags;
	bool owned = wt->mon_owned;

	spin_lock_irqsave(&wt->lock, flags);
	wt->mon_active = false;
	wt->mon_adapter = NULL;
	wt->mon_owned = false;
	spin_unlock_irqrestore(&wt->lock, flags);

	if (!mon_adapter || !owned || !hdd_ctx)
		return;

	mon_sync = osif_vdev_sync_unregister(mon_adapter->dev);
	if (mon_sync)
		osif_vdev_sync_wait_for_ops(mon_sync);
	hdd_stop_adapter(hdd_ctx, mon_adapter);
	hdd_deinit_adapter(hdd_ctx, mon_adapter, rtnl_held);
	hdd_close_adapter(hdd_ctx, mon_adapter, rtnl_held);
	if (mon_sync)
		osif_vdev_sync_destroy(mon_sync);
	wt_dbg("closed auxiliary monitor %s\n", WONDERTAP_MON_IFACE_NAME);
}

static void wlan_hdd_wondertap_setup_mon_locked(struct wlan_hdd_wondertap_ctx *wt,
						uint32_t freq, bool rtnl_held)
{
	struct hdd_context *hdd_ctx = wt->hdd_ctx;
	struct hdd_adapter *mon_adapter = NULL;
	struct osif_vdev_sync *mon_sync = NULL;
	struct hdd_adapter_create_param create_params = {0};
	uint8_t mon_mac[ETH_ALEN];
	unsigned long flags;
	int ret;

	if (!hdd_ctx)
		return;

	if (cds_get_conparam() == QDF_GLOBAL_MONITOR_MODE) {
		mon_adapter = hdd_get_adapter(hdd_ctx, QDF_MONITOR_MODE);
		if (mon_adapter && mon_adapter->dev) {
			if (!(mon_adapter->dev->flags & IFF_UP)) {
				if (!rtnl_held)
					rtnl_lock();
				ret = dev_open(mon_adapter->dev, NULL);
				if (!rtnl_held)
					rtnl_unlock();
				if (ret) {
					pr_warn("dev_open(%s) failed: %d\n",
						mon_adapter->dev->name, ret);
					return;
				}
			}

			wt->mon_adapter = mon_adapter;
			wt->mon_owned = false;
			ret = wlan_hdd_wondertap_tune_mon_locked(wt, freq);
			spin_lock_irqsave(&wt->lock, flags);
			wt->mon_vdev_id = mon_adapter->deflink->vdev_id;
			memcpy(wt->mon_mac_addr, mon_adapter->mac_addr.bytes, ETH_ALEN);
			wt->mon_active = (ret == 0);
			spin_unlock_irqrestore(&wt->lock, flags);
			return;
		}
	}

	ret = osif_vdev_sync_create(hdd_ctx->parent_dev, &mon_sync);
	if (ret) {
		pr_warn("aux monitor osif_vdev_sync_create failed: %d\n", ret);
		return;
	}

	eth_random_addr(mon_mac);
	create_params.is_add_virtual_iface = 1;
	mon_adapter = hdd_open_adapter(hdd_ctx, QDF_MONITOR_MODE,
				       WONDERTAP_MON_IFACE_NAME,
				       mon_mac, NET_NAME_UNKNOWN, rtnl_held,
				       &create_params);
	if (!mon_adapter) {
		pr_warn("hdd_open_adapter(%s, MONITOR) failed\n",
			WONDERTAP_MON_IFACE_NAME);
		osif_vdev_sync_destroy(mon_sync);
		return;
	}

	hdd_set_idle_ps_config(hdd_ctx, false);
	osif_vdev_sync_register(mon_adapter->dev, mon_sync);

	ret = hdd_start_adapter(mon_adapter, rtnl_held);
	if (ret) {
		pr_warn("aux monitor hdd_start_adapter failed: %d\n", ret);
		goto err_mon;
	}

	ret = hdd_set_mon_rx_cb(mon_adapter->dev);
	if (ret) {
		pr_warn("aux monitor hdd_set_mon_rx_cb failed: %d\n", ret);
		goto err_mon;
	}

	ret = hdd_enable_monitor_mode(mon_adapter->dev);
	if (ret)
		pr_warn("aux monitor hdd_enable_monitor_mode returned %d (continuing)\n",
			ret);

	wt->mon_adapter = mon_adapter;
	wt->mon_owned = true;
	ret = wlan_hdd_wondertap_tune_mon_locked(wt, freq);
	if (ret) {
		pr_warn("aux monitor tune_mon(freq=%u) failed: %d\n", freq, ret);
		wlan_hdd_wondertap_teardown_mon_locked(wt, rtnl_held);
		return;
	}

	spin_lock_irqsave(&wt->lock, flags);
	wt->mon_vdev_id = mon_adapter->deflink->vdev_id;
	memcpy(wt->mon_mac_addr, mon_adapter->mac_addr.bytes, ETH_ALEN);
	wt->mon_active = true;
	spin_unlock_irqrestore(&wt->lock, flags);

	wt_dbg("auxiliary monitor %s active (vdev=%u freq=%u)\n",
	       WONDERTAP_MON_IFACE_NAME, wt->mon_vdev_id, freq);
	return;

err_mon:
	mon_sync = osif_vdev_sync_unregister(mon_adapter->dev);
	if (mon_sync)
		osif_vdev_sync_wait_for_ops(mon_sync);
	hdd_stop_adapter(hdd_ctx, mon_adapter);
	hdd_deinit_adapter(hdd_ctx, mon_adapter, rtnl_held);
	hdd_close_adapter(hdd_ctx, mon_adapter, rtnl_held);
	if (mon_sync)
		osif_vdev_sync_destroy(mon_sync);
}

/* ---- struct wondertap_ops implementation ---- */

static int wlan_hdd_wondertap_op_get_capabilities(void *handle,
						  struct wondertap_capability *cap)
{
	if (!cap)
		return -EINVAL;

	memset(cap, 0, sizeof(*cap));
	cap->version = 0;
	cap->bits.rate_adaptation = 0;
	cap->bits.sta_coexist = 0;
	cap->bits.amsdu_aggregation = 0;
	cap->bits.dynamic_freq = 1;
	cap->bits.dynamic_fixed_tx_rate = 1;
	cap->bits.frame_type_filter = 1;
	cap->bits.channel_hopping = 0;
	cap->bits.nss = 1; /* NSS - 1 => 2 spatial streams (WCN3990 2x2 MIMO) */
	cap->maximum_channel_switch_time_us = 10000;
	return 0;
}

static int wlan_hdd_wondertap_op_init(void **handle,
				      const struct wondertap_init_params *params)
{
	struct wlan_hdd_wondertap_ctx *wt = &g_wt;
	struct hdd_context *hdd_ctx;
	struct hdd_adapter *adapter;
	struct osif_vdev_sync *vdev_sync = NULL;
	struct hdd_adapter_create_param create_params = {0};
	tp_wma_handle wma;
	uint8_t mac_copy[ETH_ALEN];
	uint32_t freq;
	bool rtnl_held;
	unsigned long flags;
	int ret;

	if (!handle || !params)
		return -EINVAL;

	mutex_lock(&wt->op_lock);

	if (wt->active || wt->adapter) {
		pr_warn("init called while already active\n");
		mutex_unlock(&wt->op_lock);
		return -EBUSY;
	}

	hdd_ctx = wt->hdd_ctx;
	if (!hdd_ctx || wlan_hdd_validate_context(hdd_ctx)) {
		pr_err("HDD context not ready\n");
		mutex_unlock(&wt->op_lock);
		return -ENODEV;
	}

	ret = hdd_trigger_psoc_idle_restart(hdd_ctx);
	if (ret) {
		pr_err("hdd_trigger_psoc_idle_restart failed: %d\n", ret);
		mutex_unlock(&wt->op_lock);
		return ret;
	}

	wlan_hdd_wondertap_reset_counters(wt);
	reinit_completion(&wt->tsf_comp);
	wt->tsf_valid = false;
	wt->last_tsf32 = 0;
	wt->last_tsf64 = 0;
	wt->last_global_tsf64 = 0;
	wt->last_rx_filter_status = 0;
	memset(wt->peers, 0, sizeof(wt->peers));

	freq = params->channel.freq ? params->channel.freq : WONDERTAP_DEFAULT_FREQ;
	memcpy(mac_copy, params->mac_addr, ETH_ALEN);
	if (is_zero_ether_addr(mac_copy) || is_multicast_ether_addr(mac_copy))
		eth_random_addr(mac_copy);

	rtnl_held = rtnl_is_locked();
	wt_dbg("init: freq=%u bw=%u tx_rate(pre=%u bw=%u gi=%u nss=%u mcs=%u) mac=%pM bssid=%pM rtnl_held=%d\n",
	       freq, params->channel.bandwidth,
	       params->tx_rate.preamble, params->tx_rate.bw, params->tx_rate.gi,
	       params->tx_rate.nss, params->tx_rate.mcs,
	       mac_copy, params->bssid, rtnl_held ? 1 : 0);

	if (cds_get_conparam() == QDF_GLOBAL_MISSION_MODE) {
		ret = hdd_wondertap_switch_fw_mode(hdd_ctx,
						   QDF_GLOBAL_MONITOR_MODE,
						   rtnl_held);
		if (ret) {
			pr_err("seamless switch to MONITOR mode failed: %d\n",
			       ret);
			mutex_unlock(&wt->op_lock);
			return ret;
		}
		wt->switched_to_mon_mode = true;
	}

	ret = osif_vdev_sync_create(hdd_ctx->parent_dev, &vdev_sync);
	if (ret) {
		pr_err("osif_vdev_sync_create failed: %d\n", ret);
		if (wt->switched_to_mon_mode) {
			wt->switched_to_mon_mode = false;
			hdd_wondertap_switch_fw_mode(hdd_ctx,
						     QDF_GLOBAL_MISSION_MODE,
						     rtnl_held);
		}
		mutex_unlock(&wt->op_lock);
		return ret;
	}

	create_params.is_add_virtual_iface = false;
	adapter = hdd_open_adapter(hdd_ctx, QDF_NDI_MODE, WONDERTAP_IFACE_NAME,
				   mac_copy, NET_NAME_UNKNOWN, rtnl_held,
				   &create_params);
	if (!adapter) {
		pr_err("hdd_open_adapter(%s, NDI) failed\n", WONDERTAP_IFACE_NAME);
		osif_vdev_sync_destroy(vdev_sync);
		if (wt->switched_to_mon_mode) {
			wt->switched_to_mon_mode = false;
			hdd_wondertap_switch_fw_mode(hdd_ctx,
						     QDF_GLOBAL_MISSION_MODE,
						     rtnl_held);
		}
		mutex_unlock(&wt->op_lock);
		return -ENOMEM;
	}

	osif_vdev_sync_register(adapter->dev, vdev_sync);

	/*
	 * Install dedicated net_device_ops and ARPHRD_IEEE80211_RADIOTAP so:
	 *  - con_mode=4 never assigns wlan_mon_drv_ops (ndo_start_xmit=NULL)
	 *  - Linux IPv6 addrconf does not attach fe80:: or emit RS/ND frames
	 */
	adapter->dev->netdev_ops = &wlan_wondertap_drv_ops;
	adapter->dev->type = ARPHRD_IEEE80211_RADIOTAP;
	adapter->dev->flags |= IFF_NOARP;

	ret = hdd_init_nan_data_mode(adapter);
	if (ret) {
		pr_err("hdd_init_nan_data_mode failed: %d\n", ret);
		vdev_sync = osif_vdev_sync_unregister(adapter->dev);
		if (vdev_sync)
			osif_vdev_sync_wait_for_ops(vdev_sync);
		hdd_close_adapter(hdd_ctx, adapter, rtnl_held);
		if (vdev_sync)
			osif_vdev_sync_destroy(vdev_sync);
		if (wt->switched_to_mon_mode) {
			wt->switched_to_mon_mode = false;
			hdd_wondertap_switch_fw_mode(hdd_ctx,
						     QDF_GLOBAL_MISSION_MODE,
						     rtnl_held);
		}
		mutex_unlock(&wt->op_lock);
		return ret;
	}

	spin_lock_irqsave(&wt->lock, flags);
	wt->adapter = adapter;
	wt->dev = adapter->dev;
	wt->vdev_id = adapter->deflink->vdev_id;
	memcpy(wt->mac_addr, mac_copy, ETH_ALEN);
	memcpy(wt->bssid, is_zero_ether_addr(params->bssid) ?
	       apple_awdl_bssid : params->bssid, ETH_ALEN);
	wt->freq = freq;
	wt->bw = params->channel.bandwidth;
	wt->tx_rate = params->tx_rate;
	spin_unlock_irqrestore(&wt->lock, flags);

	ret = wlan_hdd_wondertap_start_bss(wt, freq);
	if (ret) {
		pr_err("wlan_hdd_wondertap_start_bss(freq=%u) failed: %d\n",
		       freq, ret);
		goto err_cleanup;
	}

	/* Allow firmware WMI_VDEV_START_RESP_EVENTID to settle before VDEV ops */
	msleep(60);

	ret = wma_cli_set_command(wt->vdev_id, wmi_vdev_param_rx_decap_type,
				  0, VDEV_CMD);
	wt_dbg("wmi_vdev_param_rx_decap_type(RAW) -> ret=%d\n", ret);

	if (!rtnl_held)
		rtnl_lock();
	ret = dev_open(adapter->dev, NULL);
	if (!rtnl_held)
		rtnl_unlock();
	if (ret) {
		pr_err("dev_open(%s) failed: %d\n", WONDERTAP_IFACE_NAME, ret);
		goto err_cleanup;
	}

	/* Attach/open native Monitor vdev to hold channel active + capture raw RX */
	wlan_hdd_wondertap_setup_mon_locked(wt, freq, rtnl_held);

	/* Program HW RX MAC filters for own MAC (SIFS ACKs) and AWDL BSSID */
	wlan_hdd_wondertap_set_rx_mac_filter(wt, wt->mac_addr, freq, true);
	if (!ether_addr_equal(wt->bssid, wt->mac_addr))
		wlan_hdd_wondertap_set_rx_mac_filter(wt, wt->bssid, freq, true);

	/* Enable packet capture + promiscuous mode hints for full AWDL capture */
	ret = wma_cli_set_command(wt->vdev_id,
				  wmi_vdev_param_packet_capture_mode,
				  3, VDEV_CMD);
	wt_dbg("wmi_vdev_param_packet_capture_mode(3) -> ret=%d\n", ret);

	ret = wma_cli_set_command(wt->vdev_id,
				  wmi_pdev_param_set_promisc_mode_cmdid,
				  1, PDEV_CMD);
	wt_dbg("wmi_pdev_param_set_promisc_mode_cmdid(1) -> ret=%d\n", ret);

	/* Trigger initial HW TSF capture */
	wma = cds_get_context(QDF_MODULE_ID_WMA);
	if (wma)
		wma_capture_tsf(wma, wt->vdev_id);

	spin_lock_irqsave(&wt->lock, flags);
	WRITE_ONCE(wt->active, true);
	spin_unlock_irqrestore(&wt->lock, flags);

	*handle = wt;
	pr_info("initialized %s (vdev=%u freq=%u bw=%u mac=%pM bssid=%pM)\n",
		WONDERTAP_IFACE_NAME, wt->vdev_id, wt->freq,
		(unsigned int)wt->bw, wt->mac_addr, wt->bssid);

	mutex_unlock(&wt->op_lock);
	return 0;

err_cleanup:
	spin_lock_irqsave(&wt->lock, flags);
	WRITE_ONCE(wt->active, false);
	wt->dev = NULL;
	wt->adapter = NULL;
	spin_unlock_irqrestore(&wt->lock, flags);

	vdev_sync = osif_vdev_sync_unregister(adapter->dev);
	if (vdev_sync)
		osif_vdev_sync_wait_for_ops(vdev_sync);

	hdd_stop_adapter(hdd_ctx, adapter);
	hdd_deinit_adapter(hdd_ctx, adapter, rtnl_held);
	hdd_close_adapter(hdd_ctx, adapter, rtnl_held);

	if (vdev_sync)
		osif_vdev_sync_destroy(vdev_sync);

	if (wt->switched_to_mon_mode) {
		wt->switched_to_mon_mode = false;
		hdd_wondertap_switch_fw_mode(hdd_ctx, QDF_GLOBAL_MISSION_MODE,
					     rtnl_held);
	}

	mutex_unlock(&wt->op_lock);
	return ret;
}

static void wlan_hdd_wondertap_op_deinit(void *handle,
					 const struct wondertap_deinit_params *params)
{
	struct wlan_hdd_wondertap_ctx *wt = &g_wt;
	struct hdd_context *hdd_ctx;
	struct hdd_adapter *adapter;
	struct osif_vdev_sync *vdev_sync;
	bool rtnl_held;
	unsigned long flags;
	uint8_t vdev_id;
	uint32_t freq;
	uint8_t mac[ETH_ALEN];
	uint8_t bssid[ETH_ALEN];

	mutex_lock(&wt->op_lock);

	adapter = wt->adapter;
	hdd_ctx = wt->hdd_ctx;
	if (!adapter) {
		mutex_unlock(&wt->op_lock);
		return;
	}

	spin_lock_irqsave(&wt->lock, flags);
	WRITE_ONCE(wt->active, false);
	wt->dev = NULL;
	vdev_id = wt->vdev_id;
	freq = wt->freq;
	memcpy(mac, wt->mac_addr, ETH_ALEN);
	memcpy(bssid, wt->bssid, ETH_ALEN);
	spin_unlock_irqrestore(&wt->lock, flags);

	skb_queue_purge(&wt->tx_queue);
	if (wt->tx_wq)
		flush_workqueue(wt->tx_wq);
	atomic_set(&wt->tx_inflight, 0);

	wma_cli_set_command(vdev_id, wmi_vdev_param_packet_capture_mode,
			    0, VDEV_CMD);
	wma_cli_set_command(vdev_id, wmi_pdev_param_set_promisc_mode_cmdid,
			    0, PDEV_CMD);

	wlan_hdd_wondertap_set_rx_mac_filter(wt, mac, freq, false);
	if (!ether_addr_equal(bssid, mac))
		wlan_hdd_wondertap_set_rx_mac_filter(wt, bssid, freq, false);

	wlan_hdd_wondertap_peers_flush_locked(wt);

	rtnl_held = rtnl_is_locked();
	wlan_hdd_wondertap_teardown_mon_locked(wt, rtnl_held);

	spin_lock_irqsave(&wt->lock, flags);
	wt->adapter = NULL;
	spin_unlock_irqrestore(&wt->lock, flags);

	if (hdd_ctx) {
		if (adapter->dev && (adapter->dev->flags & IFF_UP)) {
			if (!rtnl_held)
				rtnl_lock();
			dev_close(adapter->dev);
			if (!rtnl_held)
				rtnl_unlock();
		}
		vdev_sync = osif_vdev_sync_unregister(adapter->dev);
		if (vdev_sync)
			osif_vdev_sync_wait_for_ops(vdev_sync);
		hdd_stop_adapter(hdd_ctx, adapter);
		hdd_deinit_adapter(hdd_ctx, adapter, rtnl_held);
		hdd_close_adapter(hdd_ctx, adapter, rtnl_held);
		if (vdev_sync)
			osif_vdev_sync_destroy(vdev_sync);
	}

	pr_info("deinitialized %s (vdev=%u)\n", WONDERTAP_IFACE_NAME, vdev_id);

	if (wt->switched_to_mon_mode && hdd_ctx) {
		wt->switched_to_mon_mode = false;
		hdd_wondertap_switch_fw_mode(hdd_ctx, QDF_GLOBAL_MISSION_MODE,
					     rtnl_held);
	}

	mutex_unlock(&wt->op_lock);
}

static int wlan_hdd_wondertap_op_set_freq(void *handle,
					  const struct wondertap_set_freq_params *params)
{
	struct wlan_hdd_wondertap_ctx *wt = &g_wt;
	uint32_t old_freq, new_freq;
	enum wondertap_rate_bw old_bw, new_bw;
	unsigned long flags;

	if (!params || !params->freq)
		return -EINVAL;

	mutex_lock(&wt->op_lock);
	spin_lock_irqsave(&wt->lock, flags);
	old_freq = wt->freq;
	old_bw = wt->bw;
	new_freq = params->freq;
	new_bw = params->bandwidth;
	wt->freq = new_freq;
	wt->bw = new_bw;
	spin_unlock_irqrestore(&wt->lock, flags);

	if (wt->active && (new_freq != old_freq || new_bw != old_bw)) {
		wt_dbg("set_freq: %u -> %u MHz (bw=%u -> %u)\n",
		       old_freq, new_freq, old_bw, new_bw);
		if (wt->mon_adapter)
			wlan_hdd_wondertap_tune_mon_locked(wt, new_freq);
		if (new_freq != old_freq) {
			wlan_hdd_wondertap_set_rx_mac_filter(wt, wt->mac_addr,
							     old_freq, false);
			wlan_hdd_wondertap_set_rx_mac_filter(wt, wt->mac_addr,
							     new_freq, true);
			if (!ether_addr_equal(wt->bssid, wt->mac_addr)) {
				wlan_hdd_wondertap_set_rx_mac_filter(wt, wt->bssid,
								     old_freq, false);
				wlan_hdd_wondertap_set_rx_mac_filter(wt, wt->bssid,
								     new_freq, true);
			}
		}
	}
	mutex_unlock(&wt->op_lock);
	return 0;
}

static int wlan_hdd_wondertap_op_set_filter(void *handle,
					    enum wondertap_filter_type filter_type,
					    const void *params)
{
	wt_dbg("set_filter(type=%d)\n", filter_type);
	return 0;
}

static int wlan_hdd_wondertap_op_set_fixed_tx_rate(
	void *handle, const struct wondertap_fixed_tx_rate_params *params)
{
	struct wlan_hdd_wondertap_ctx *wt = &g_wt;
	unsigned long flags;

	if (!params)
		return -EINVAL;

	spin_lock_irqsave(&wt->lock, flags);
	wt->tx_rate = *params;
	spin_unlock_irqrestore(&wt->lock, flags);

	wt_dbg("set_fixed_tx_rate: pre=%u bw=%u gi=%u nss=%u mcs=%u\n",
	       params->preamble, params->bw, params->gi,
	       params->nss, params->mcs);
	return 0;
}

static int wlan_hdd_wondertap_op_set_tx_rate_mask(
	void *handle, const struct wondertap_tx_rate_mask_params *params)
{
	if (!params)
		return -EINVAL;

	wt_dbg("set_tx_rate_mask: max_pre=%u max_bw=%u max_nss=%u max_mcs=%u\n",
	       params->max_preamble, params->max_bw,
	       params->max_nss, params->max_mcs);
	return 0;
}

static int wlan_hdd_wondertap_op_get_mac_tsf(void *handle, uint32_t *mac_tsf)
{
	struct wlan_hdd_wondertap_ctx *wt = &g_wt;
	tp_wma_handle wma = cds_get_context(QDF_MODULE_ID_WMA);
	unsigned long flags;
	uint64_t now_ns, delta_us;
	uint32_t tsf32 = 0;
	bool valid;

	if (!mac_tsf)
		return -EINVAL;

	if (wt->active && wma) {
		reinit_completion(&wt->tsf_comp);
		if (QDF_IS_STATUS_SUCCESS(wma_capture_tsf(wma, wt->vdev_id)))
			wait_for_completion_timeout(&wt->tsf_comp,
						    msecs_to_jiffies(WONDERTAP_TSF_TIMEOUT_MS));
	}

	now_ns = ktime_get_boottime_ns();
	spin_lock_irqsave(&wt->lock, flags);
	valid = wt->tsf_valid;
	if (valid) {
		delta_us = (now_ns > wt->last_tsf_ktime_ns) ?
			   div_u64(now_ns - wt->last_tsf_ktime_ns, 1000) : 0;
		tsf32 = wt->last_tsf32 + (uint32_t)delta_us;
	}
	spin_unlock_irqrestore(&wt->lock, flags);

	if (!valid)
		tsf32 = (uint32_t)div_u64(now_ns, 1000);

	*mac_tsf = tsf32;
	return 0;
}

static int wlan_hdd_wondertap_op_set_station_info(
	void *handle, const enum wondertap_station_action action,
	struct wondertap_station_info *info)
{
	struct wlan_hdd_wondertap_ctx *wt = &g_wt;
	int ret = 0;

	if (!info)
		return -EINVAL;

	mutex_lock(&wt->op_lock);
	switch (action) {
	case WONDERTAP_STATION_STATE_NEW:
	case WONDERTAP_STATION_STATE_UPDATE:
		ret = wlan_hdd_wondertap_peer_add_locked(wt, info->mac);
		break;
	case WONDERTAP_STATION_STATE_DEL:
		ret = wlan_hdd_wondertap_peer_del_locked(wt, info->mac);
		break;
	case WONDERTAP_STATION_STATE_QUERY:
		ret = 0;
		break;
	default:
		ret = -EINVAL;
		break;
	}
	mutex_unlock(&wt->op_lock);
	return ret;
}

static const struct wondertap_ops wlan_hdd_wondertap_ops = {
	.init = wlan_hdd_wondertap_op_init,
	.deinit = wlan_hdd_wondertap_op_deinit,
	.set_freq = wlan_hdd_wondertap_op_set_freq,
	.set_filter = wlan_hdd_wondertap_op_set_filter,
	.set_fixed_tx_rate = wlan_hdd_wondertap_op_set_fixed_tx_rate,
	.set_tx_rate_mask = wlan_hdd_wondertap_op_set_tx_rate_mask,
	.get_capabilities = wlan_hdd_wondertap_op_get_capabilities,
	.get_mac_tsf = wlan_hdd_wondertap_op_get_mac_tsf,
	.set_station_info = wlan_hdd_wondertap_op_set_station_info,
};

static void wlan_hdd_wondertap_aux_release(struct device *dev)
{
	struct auxiliary_device *adev = to_auxiliary_dev(dev);
	struct wondertap_aux_dev *wt_aux =
		container_of(adev, struct wondertap_aux_dev, adev);

	kfree(wt_aux);
}

int wlan_hdd_wondertap_register(struct hdd_context *hdd_ctx)
{
	struct wondertap_aux_dev *wt_aux;
	int ret;

	if (!hdd_ctx)
		return -EINVAL;

	if (g_wt_aux)
		return 0;

	mutex_init(&g_wt.op_lock);
	spin_lock_init(&g_wt.lock);
	init_completion(&g_wt.tsf_comp);
	skb_queue_head_init(&g_wt.tx_queue);
	INIT_WORK(&g_wt.tx_work, wlan_hdd_wondertap_tx_worker);

	g_wt.tx_wq = alloc_ordered_workqueue("wondertap_tx",
					     WQ_MEM_RECLAIM | WQ_HIGHPRI);
	if (!g_wt.tx_wq)
		return -ENOMEM;

	g_wt.hdd_ctx = hdd_ctx;

	wt_aux = kzalloc(sizeof(*wt_aux), GFP_KERNEL);
	if (!wt_aux) {
		destroy_workqueue(g_wt.tx_wq);
		g_wt.tx_wq = NULL;
		g_wt.hdd_ctx = NULL;
		return -ENOMEM;
	}

	wt_aux->adev.name = "wondertap";
	wt_aux->adev.id = 0;
	wt_aux->adev.dev.parent = hdd_ctx->parent_dev;
	wt_aux->adev.dev.release = wlan_hdd_wondertap_aux_release;
	wt_aux->ver = WONDER_VERSION_3_6_5;
	wt_aux->wonder_ops = &wlan_hdd_wondertap_ops;

	ret = auxiliary_device_init(&wt_aux->adev);
	if (ret) {
		pr_err("auxiliary_device_init failed: %d\n", ret);
		kfree(wt_aux);
		destroy_workqueue(g_wt.tx_wq);
		g_wt.tx_wq = NULL;
		g_wt.hdd_ctx = NULL;
		return ret;
	}

	ret = auxiliary_device_add(&wt_aux->adev);
	if (ret) {
		pr_err("auxiliary_device_add failed: %d\n", ret);
		auxiliary_device_uninit(&wt_aux->adev);
		destroy_workqueue(g_wt.tx_wq);
		g_wt.tx_wq = NULL;
		g_wt.hdd_ctx = NULL;
		return ret;
	}

	g_wt_aux = wt_aux;
	pr_info("registered auxiliary device wlan.wondertap (ver=%d)\n",
		wt_aux->ver);
	return 0;
}

void wlan_hdd_wondertap_unregister(void)
{
	struct wondertap_aux_dev *wt_aux = g_wt_aux;

	if (!wt_aux)
		return;

	g_wt_aux = NULL;
	auxiliary_device_delete(&wt_aux->adev);
	auxiliary_device_uninit(&wt_aux->adev);

	if (g_wt.active || g_wt.adapter)
		wlan_hdd_wondertap_op_deinit(&g_wt, NULL);

	if (g_wt.tx_wq) {
		skb_queue_purge(&g_wt.tx_queue);
		destroy_workqueue(g_wt.tx_wq);
		g_wt.tx_wq = NULL;
	}
	g_wt.hdd_ctx = NULL;
	pr_info("unregistered auxiliary device wlan.wondertap\n");
}
