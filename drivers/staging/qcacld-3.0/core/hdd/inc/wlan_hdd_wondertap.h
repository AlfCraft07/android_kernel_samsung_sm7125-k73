/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Qualcomm qcacld-3.0 (WCN3990 / Adrastea) WonderTap backend for Google Wonder.
 *
 * Bridges drivers/android/wonder/ (wondertap_aux_dev) to a dedicated
 * WMI_VDEV_TYPE_NDI virtual interface ("wondertap0") paired with an auxiliary
 * QDF_MONITOR_MODE interface ("wt_mon0"), using:
 *  - Seamless FW mode switch (MISSION 0 <-> MONITOR 4) preserving wlan0
 *  - WMI_MGMT_TX_SEND_CMDID (with wmi_tx_send_params) for raw 802.11 TX
 *  - Native WCN3990 Monitor RX (dp_mon_rx_packet_cbk) for raw AWDL RX + HW TSF
 *  - WMI_VDEV_ADD_MAC_ADDR_TO_RX_FILTER_CMDID for HW 802.11 SIFS ACKs
 *  - WMI_VDEV_TSF_TSTAMP_ACTION_CMDID / WMI_VDEV_TSF_REPORT_EVENTID for HW TSF
 */

#ifndef __WLAN_HDD_WONDERTAP_H__
#define __WLAN_HDD_WONDERTAP_H__

#include <linux/types.h>
#include <linux/netdevice.h>

struct hdd_context;
struct sk_buff;

#ifdef WLAN_FEATURE_WONDERTAP

int wlan_hdd_wondertap_register(struct hdd_context *hdd_ctx);
void wlan_hdd_wondertap_unregister(void);
bool wlan_hdd_wondertap_is_active(void);
int hdd_wondertap_switch_fw_mode(struct hdd_context *hdd_ctx,
				 enum QDF_GLOBAL_MODE next_mode,
				 bool rtnl_held);
void wlan_hdd_wondertap_rx_mon_skb(struct sk_buff *skb);
void wlan_hdd_wondertap_rx_filter_status_cb(uint32_t vdev_id, uint32_t status);
void wlan_hdd_wondertap_tsf_report_cb(uint32_t vdev_id,
				      uint32_t tsf_low, uint32_t tsf_high,
				      uint32_t global_tsf_low,
				      uint32_t global_tsf_high);

#else /* !WLAN_FEATURE_WONDERTAP */

static inline int wlan_hdd_wondertap_register(struct hdd_context *hdd_ctx)
{
	return 0;
}

static inline void wlan_hdd_wondertap_unregister(void)
{
}

static inline bool wlan_hdd_wondertap_is_active(void)
{
	return false;
}

static inline void wlan_hdd_wondertap_rx_mon_skb(struct sk_buff *skb)
{
}

static inline void wlan_hdd_wondertap_rx_filter_status_cb(uint32_t vdev_id,
							  uint32_t status)
{
}

static inline void wlan_hdd_wondertap_tsf_report_cb(uint32_t vdev_id,
						    uint32_t tsf_low,
						    uint32_t tsf_high,
						    uint32_t global_tsf_low,
						    uint32_t global_tsf_high)
{
}

#endif /* WLAN_FEATURE_WONDERTAP */

#endif /* __WLAN_HDD_WONDERTAP_H__ */
