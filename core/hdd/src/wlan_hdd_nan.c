/*
 * Copyright (c) 2012-2021 The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 *
 * Permission to use, copy, modify, and/or distribute this software for
 * any purpose with or without fee is hereby granted, provided that the
 * above copyright notice and this permission notice appear in all
 * copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL
 * WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE
 * AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL
 * DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR
 * PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER
 * TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR
 * PERFORMANCE OF THIS SOFTWARE.
 */

/**
 * DOC: wlan_hdd_nan.c
 *
 * WLAN Host Device Driver NAN API implementation
 */

#include <linux/version.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <net/cfg80211.h>
#include <ani_global.h>
#include "sme_api.h"
#include "wma.h"
#include "wlan_hdd_main.h"
#include "wlan_hdd_nan.h"
#include "osif_sync.h"
#include <qca_vendor.h>
#include "cfg_nan_api.h"
#include "os_if_nan.h"
#include "spatial_reuse_api.h"
#include "wlan_nan_api.h"
#include "wlan_cfg80211.h"
#include "spatial_reuse_ucfg_api.h"
#include <cdp_txrx_ctrl.h>
#include "sme_nan_datapath.h"
#ifdef WLAN_FEATURE_11AX
#include "dot11f.h"
#endif

/**
 * wlan_hdd_nan_is_supported() - HDD NAN support query function
 * @hdd_ctx: Pointer to hdd context
 *
 * This function is called to determine if NAN is supported by the
 * driver and by the firmware.
 *
 * Return: true if NAN is supported by the driver and firmware
 */
#if defined(WLAN_FEATURE_NAN) && defined(FEATURE_WLAN_SUPPORT_NAN_STANDARD_MODE)
void hdd_nan_fill_wiphy_caps(struct hdd_context *hdd_ctx,
			     struct wiphy_nan_capa *nan_capa)
{
	if (!hdd_ctx || !nan_capa)
		return;

	qdf_spin_lock_bh(&hdd_ctx->nan_caps_lock);
	nan_capa->phy.ht = hdd_ctx->nan_caps.ht;
	nan_capa->phy.vht = hdd_ctx->nan_caps.vht;
	nan_capa->phy.he = hdd_ctx->nan_caps.he;
	nan_capa->phy.eht = hdd_ctx->nan_caps.eht;
	qdf_spin_unlock_bh(&hdd_ctx->nan_caps_lock);
}
#endif

bool wlan_hdd_nan_is_supported(struct hdd_context *hdd_ctx)
{
	return cfg_nan_get_enable(hdd_ctx->psoc) &&
		sme_is_feature_supported_by_fw(NAN);
}

/**
 * __wlan_hdd_cfg80211_nan_ext_request() - cfg80211 NAN extended request handler
 * @wiphy: driver's wiphy struct
 * @wdev: wireless device to which the request is targeted
 * @data: actual request data (netlink-encapsulated)
 * @data_len: length of @data
 *
 * Handles NAN Extended vendor commands, sends the command to NAN component
 * which parses and forwards the NAN requests.
 *
 * Return: 0 on success, negative errno on failure
 */
static int __wlan_hdd_cfg80211_nan_ext_request(struct wiphy *wiphy,
					       struct wireless_dev *wdev,
					       const void *data,
					       int data_len)
{
	int ret_val;
	struct hdd_context *hdd_ctx = wiphy_priv(wiphy);
	struct net_device *dev = wdev->netdev;
	struct hdd_adapter *adapter = WLAN_HDD_GET_PRIV_PTR(dev);
	enum scan_reject_states out_reason = SCAN_REJECT_DEFAULT;
	uint8_t conc_vdev_id;

	hdd_enter_dev(wdev->netdev);

	ret_val = wlan_hdd_validate_context(hdd_ctx);
	if (ret_val)
		return ret_val;

	if (QDF_GLOBAL_FTM_MODE == hdd_get_conparam()) {
		hdd_err_rl("Command not allowed in FTM mode");
		return -EPERM;
	}

	if (!wlan_hdd_nan_is_supported(hdd_ctx)) {
		hdd_debug_rl("NAN is not supported");
		return -EPERM;
	}

	if (hdd_is_connection_in_progress(&conc_vdev_id, &out_reason)) {
		if (out_reason != EAPOL_IN_PROGRESS) {
			hdd_err("NAN command refused, reason %d", out_reason);
			return -EAGAIN;
		}
	}

	return os_if_process_nan_req(hdd_ctx->pdev, adapter->deflink->vdev_id,
				     data, data_len);
}

int wlan_hdd_cfg80211_nan_ext_request(struct wiphy *wiphy,
				      struct wireless_dev *wdev,
				      const void *data,
				      int data_len)

{
	struct osif_psoc_sync *psoc_sync;
	int errno;

	errno = osif_psoc_sync_op_start(wiphy_dev(wiphy), &psoc_sync);
	if (errno)
		return errno;

	errno = __wlan_hdd_cfg80211_nan_ext_request(wiphy, wdev,
						    data, data_len);

	osif_psoc_sync_op_stop(psoc_sync);

	return errno;
}

void hdd_nan_concurrency_update(void)
{
	struct hdd_context *hdd_ctx = cds_get_context(QDF_MODULE_ID_HDD);
	int ret;

	hdd_enter();
	ret = wlan_hdd_validate_context(hdd_ctx);
	if (ret)
		return;

	wlan_twt_concurrency_update(hdd_ctx);
	hdd_exit();
}

#if defined(WLAN_FEATURE_NAN) && defined(FEATURE_WLAN_SUPPORT_NAN_STANDARD_MODE)
void hdd_nan_vdev_destroy(struct wlan_objmgr_psoc *psoc)
{
	struct wlan_objmgr_vdev *vdev;
	struct wlan_hdd_link_info *link_info;
	struct hdd_context *hdd_ctx;

	vdev = wlan_objmgr_get_vdev_by_opmode_from_psoc(
			psoc, QDF_NAN_DISC_MODE, WLAN_NAN_ID);
	if (!vdev) {
		hdd_err("NAN vdev not found");
		return;
	}

	hdd_ctx = cds_get_context(QDF_MODULE_ID_HDD);
	if (!hdd_ctx) {
		hdd_err("hdd_ctx is NULL");
		wlan_objmgr_vdev_release_ref(vdev, WLAN_NAN_ID);
		return;
	}

	link_info = hdd_get_link_info_by_vdev(hdd_ctx, wlan_vdev_get_id(vdev));
	if (!link_info) {
		hdd_err("Failed to find link_info");
		wlan_objmgr_vdev_release_ref(vdev, WLAN_NAN_ID);
		return;
	}

	wlan_objmgr_vdev_release_ref(vdev, WLAN_NAN_ID);
	hdd_vdev_destroy(link_info);
}

static const struct nla_policy
hdd_nan_ulw_config_policy[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_MAX + 1] = {
	[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_ULW_CONTROL] = {
		.type = NLA_FLAG},
	[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_CHANNEL_AVAILABILITY] = {
		.type = NLA_U8},
	[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_DURATION] = {
		.type = NLA_U32},
	[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_PERIOD] = {
		.type = NLA_U32},
	[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_COUNTDOWN] = {
		.type = NLA_U8},
	[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_TSF_OFFSET] = {
		.type = NLA_U32},
	[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_NDP_CHANNEL_FREQ] = {
		.type = NLA_U32},
};

int hdd_nan_set_local_ulw_config(struct hdd_context *hdd_ctx,
				 struct nlattr *ulw_attr)
{
	struct nlattr *tb[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_MAX + 1];
	struct nan_test_config_req req = {0};
	struct nan_local_ulw_config *ulw = &req.local_ulw;
	QDF_STATUS status;

	if (wlan_cfg80211_nla_parse_nested(
			tb, QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_MAX,
			ulw_attr, hdd_nan_ulw_config_policy)) {
		hdd_err("Invalid NAN ULW config attributes");
		return -EINVAL;
	}

	if (!tb[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_DURATION] ||
	    !tb[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_PERIOD] ||
	    !tb[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_COUNTDOWN] ||
	    !tb[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_TSF_OFFSET]) {
		hdd_err("Mandatory NAN ULW config attribute missing");
		return -EINVAL;
	}

	if (tb[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_CHANNEL_AVAILABILITY]) {
		ulw->chan_avail = nla_get_u8(
		    tb[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_CHANNEL_AVAILABILITY]);
		if (ulw->chan_avail > 1) {
			hdd_err("Invalid channel availability %u",
				ulw->chan_avail);
			return -EINVAL;
		}
		ulw->chan_avail_valid = true;
	}

	if (tb[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_NDP_CHANNEL_FREQ]) {
		ulw->ndp_chan_freq = nla_get_u32(
		    tb[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_NDP_CHANNEL_FREQ]);
		ulw->ndp_chan_freq_valid = true;
	}

	ulw->duration = nla_get_u32(
			tb[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_DURATION]);
	ulw->period = nla_get_u32(
			tb[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_PERIOD]);
	ulw->countdown = nla_get_u8(
			tb[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_COUNTDOWN]);
	ulw->tsf_offset = nla_get_u32(
			tb[QCA_WLAN_VENDOR_ATTR_NAN_ULW_CONFIG_TSF_OFFSET]);

	if (!ucfg_nan_is_fw_support_standard_mode(hdd_ctx->psoc)) {
		hdd_err("NAN standard mode not supported");
		return -EOPNOTSUPP;
	}

	if (!ucfg_is_nan_disc_active(hdd_ctx->psoc)) {
		hdd_err("NAN discovery not active");
		return -EINVAL;
	}

	hdd_debug("NAN local ULW: chan_avail %d/%u dur %u period %u cnt %u tsf_off %u freq %d/%u",
		  ulw->chan_avail_valid, ulw->chan_avail, ulw->duration,
		  ulw->period, ulw->countdown, ulw->tsf_offset,
		  ulw->ndp_chan_freq_valid, ulw->ndp_chan_freq);

	/* The NAN component sets the NMI vdev id for the request */
	req.psoc = hdd_ctx->psoc;
	req.nan_test_conf_change_bitmap = NAN_TEST_CONF_CHANGE_LOCAL_ULW_CONFIG;

	status = ucfg_nan_discovery_req(&req, NAN_TEST_CONFIG_REQ);
	if (QDF_IS_STATUS_ERROR(status)) {
		hdd_err("Failed to send NAN local ULW config");
		return qdf_status_to_os_return(status);
	}

	return 0;
}
#endif

#ifdef WLAN_FEATURE_NAN
#ifdef WLAN_FEATURE_SR
void hdd_nan_sr_concurrency_update(struct nan_event_params *nan_evt)
{
	struct wlan_objmgr_vdev *sta_vdev = NULL;
	uint32_t conc_vdev_id = WLAN_INVALID_VDEV_ID;
	uint8_t sr_ctrl;
	bool is_sr_enabled = false;
	uint32_t sta_vdev_id = WLAN_INVALID_VDEV_ID;
	uint8_t sta_cnt, i;
	uint32_t conn_count;
	uint8_t non_srg_max_pd_offset = 0;
	uint8_t vdev_id_list[MAX_NUMBER_OF_CONC_CONNECTIONS] = {
							WLAN_INVALID_VDEV_ID};
	struct connection_info info[MAX_NUMBER_OF_CONC_CONNECTIONS] = {0};
	uint8_t mac_id;
	QDF_STATUS status;

	conn_count = policy_mgr_get_connection_info(nan_evt->psoc, info);
	if (!conn_count)
		return;
	sta_cnt = policy_mgr_get_mode_specific_conn_info(nan_evt->psoc, NULL,
							 vdev_id_list,
							 PM_STA_MODE);
	/*
	 * Get all active sta vdevs. STA + STA SR concurrency is not supported
	 * so break whenever a first sta with SR enabled is found.
	 */
	for (i = 0; i < sta_cnt; i++) {
		if (vdev_id_list[i] != WLAN_INVALID_VDEV_ID) {
			sta_vdev = wlan_objmgr_get_vdev_by_id_from_psoc(
						    nan_evt->psoc,
						    vdev_id_list[i],
						    WLAN_OSIF_ID);
			if (!sta_vdev) {
				nan_err("sta vdev invalid for vdev id %d",
					vdev_id_list[i]);
				continue;
			}
			ucfg_spatial_reuse_get_sr_config(
					sta_vdev, &sr_ctrl,
					&non_srg_max_pd_offset, &is_sr_enabled);
			if (is_sr_enabled) {
				sta_vdev_id = vdev_id_list[i];
				break;
			}
			wlan_objmgr_vdev_release_ref(sta_vdev, WLAN_OSIF_ID);
		}
	}
	if (sta_cnt && sta_vdev &&
	    (!(sr_ctrl & NON_SRG_PD_SR_DISALLOWED) ||
	    (sr_ctrl & SRG_INFO_PRESENT)) &&
	     is_sr_enabled) {
		if (nan_evt->evt_type == nan_event_id_enable_rsp) {
			wlan_vdev_mlme_set_sr_disable_due_conc(
					sta_vdev, true);
			wlan_spatial_reuse_osif_event(
						sta_vdev, SR_OPERATION_SUSPEND,
						SR_REASON_CODE_CONCURRENCY);
		}
		if (nan_evt->evt_type == nan_event_id_disable_ind ||
		    nan_evt->evt_type == nan_event_id_disable_rsp) {
			if (conn_count > 2) {
				status =
				policy_mgr_get_mac_id_by_session_id(
					nan_evt->psoc, sta_vdev_id,
					&mac_id);
				if (QDF_IS_STATUS_ERROR(status)) {
					hdd_err("get mac id failed");
					goto exit;
				}
				conc_vdev_id =
				policy_mgr_get_conc_vdev_on_same_mac(
					nan_evt->psoc, sta_vdev_id,
					mac_id);
				/*
				 * Don't enable SR, if concurrent vdev is not
				 * NAN and SR concurrency on same mac is not
				 * allowed.
				 */
				if (conc_vdev_id != WLAN_INVALID_VDEV_ID &&
				    !policy_mgr_sr_same_mac_conc_enabled(
				    nan_evt->psoc)) {
					hdd_debug("don't enable SR in SCC/MCC");
					goto exit;
				}
			}
			wlan_vdev_mlme_set_sr_disable_due_conc(sta_vdev, false);
			wlan_spatial_reuse_osif_event(
						sta_vdev, SR_OPERATION_RESUME,
						SR_REASON_CODE_CONCURRENCY);
		}
	}
exit:
	if (sta_vdev && is_sr_enabled)
		wlan_objmgr_vdev_release_ref(sta_vdev, WLAN_OSIF_ID);
}
#endif

#ifdef NDP_TX_BW_FLOW_CTRL
void hdd_ndp_update_peer_bw(uint8_t vdev_id, struct qdf_mac_addr *peer_mac,
			    enum phy_ch_width peer_bw)
{
	struct hdd_context *hdd_ctx = cds_get_context(QDF_MODULE_ID_HDD);
	void *soc = cds_get_context(QDF_MODULE_ID_SOC);
	struct wlan_hdd_link_info *link_info;
	struct hdd_station_ctx *sta_ctx;
	cdp_config_param_type val;
	enum cdp_peer_bw cdp_bw;
	uint8_t idx;

	if (!hdd_ctx)
		return;

	link_info = hdd_get_link_info_by_vdev(hdd_ctx, vdev_id);
	if (!link_info) {
		hdd_err("Invalid vdev");
		return;
	}

	sta_ctx = WLAN_HDD_GET_STATION_CTX_PTR(link_info);

	for (idx = 0; idx < MAX_PEERS; idx++) {
		if (qdf_is_macaddr_zero(&sta_ctx->conn_info.peer_macaddr[idx]))
			break;

		if (qdf_is_macaddr_equal(&sta_ctx->conn_info.peer_macaddr[idx],
					 peer_mac)) {
			hdd_debug("Update NDP peer " QDF_MAC_ADDR_FMT " bandwidth:%u",
				  QDF_MAC_ADDR_REF(peer_mac->bytes), peer_bw);

			cdp_bw = hdd_convert_ch_width_to_cdp_peer_bw(sta_ctx->conn_info.peer_bw[idx]);
			link_info->adapter->ndp_peer_bitmap[cdp_bw] &=
							~BIT(idx ? idx - 1 : 0);

			sta_ctx->conn_info.peer_bw[idx] = peer_bw;
			cdp_bw = hdd_convert_ch_width_to_cdp_peer_bw(peer_bw);
			link_info->adapter->ndp_peer_bitmap[cdp_bw] |=
							BIT(idx ? idx - 1 : 0);

			val.cdp_peer_param_bw = cdp_bw;
			cdp_txrx_set_peer_param(soc, vdev_id, peer_mac->bytes,
						CDP_CONFIG_PEER_BW, val);
			break;
		}
	}
}
#endif

#if defined(FEATURE_WLAN_SUPPORT_NAN_STANDARD_MODE)
#ifdef WLAN_FEATURE_11AX
/**
 * hdd_nan_he_cap_from_dot11f() - Convert dot11f HE cap to kernel format
 * @hdd_ctx: HDD context
 * @he_cap_cfg: dot11f HE capability
 * @out: output kernel HE cap elem
 *
 * Uses sme_nan_pack_he_cap() to generate the on-wire IE, then extracts
 * MAC/PHY cap bytes into the kernel struct (truncated to kernel size).
 *
 * Return: None
 */
static void hdd_nan_he_cap_from_dot11f(struct hdd_context *hdd_ctx,
				       const tDot11fIEhe_cap *he_cap_cfg,
				       struct ieee80211_he_cap_elem *out)
{
	uint8_t buf[128];
	uint32_t consumed = 0;
	QDF_STATUS status;
	const uint8_t *payload;
	uint32_t copy_mac, copy_phy;

	qdf_mem_zero(out, sizeof(*out));
	if (!he_cap_cfg || !he_cap_cfg->present)
		return;

	status = sme_nan_pack_he_cap(he_cap_cfg,
				     buf, sizeof(buf), &consumed);
	if (QDF_IS_STATUS_ERROR(status) || consumed < 3)
		return;

	/* Element ID 255 = Extension Element, Extension ID 35 = HE Capabilities */
	if (buf[0] != 255 || buf[2] != 35)
		return;

	payload = &buf[3];
	/* Packed payload: 6 bytes MAC + 11 bytes PHY, but kernel may be smaller */
	copy_mac = QDF_MIN((uint32_t)sizeof(out->mac_cap_info), 6U);
	copy_phy = QDF_MIN((uint32_t)sizeof(out->phy_cap_info), 11U);

	qdf_mem_copy(out->mac_cap_info, payload, copy_mac);
	qdf_mem_copy(out->phy_cap_info, payload + 6, copy_phy);
}

static uint16_t hdd_nan_u16_from_u8_pair(const uint8_t u8_pair[1][2])
{
	uint16_t v;

	qdf_mem_copy(&v, u8_pair, sizeof(v));
	return v;
}

/**
 * hdd_nan_he_merge_mcs_map() - Merge HE MCS maps (strict intersection)
 * @a, @b, @c: per-band MCS maps (u16)
 * @a_valid, @b_valid, @c_valid: whether each band is enabled
 *
 * HE MCS map encoding: 2 bits per NSS (0=0-7, 1=0-9, 2=0-11, 3=not supported)
 * Strict intersection: if any enabled band says "not supported" or has lower
 * MCS range, merged uses that.
 *
 * For disabled bands, use MCS 0-11 (0x2) as default so they don't restrict
 * the intersection. This ensures that if NAN is disabled on one band but
 * enabled on others, the enabled bands can still advertise their full
 * capabilities.
 *
 * Return: merged u16 MCS map
 */
static uint16_t hdd_nan_he_merge_mcs_map(uint16_t a, bool a_valid,
					 uint16_t b, bool b_valid,
					 uint16_t c, bool c_valid)
{
	uint16_t out = 0;
	int s;

	for (s = 0; s < 8; s++) {
		/* Use MCS 0-11 (0x2) as default for disabled bands */
		uint8_t ca = a_valid ? ((a >> (2 * s)) & 0x3) : 0x2;
		uint8_t cb = b_valid ? ((b >> (2 * s)) & 0x3) : 0x2;
		uint8_t cc = c_valid ? ((c >> (2 * s)) & 0x3) : 0x2;
		uint8_t merged;

		if (ca == 0x3 || cb == 0x3 || cc == 0x3)
			merged = 0x3;
		else
			merged = QDF_MIN(ca, QDF_MIN(cb, cc));

		out |= ((uint16_t)merged) << (2 * s);
	}

	return out;
}

/**
 * hdd_nan_build_he_per_band() - Build per-band HE cap from effective cfg
 * @hdd_ctx: HDD context
 * @he_cap_cfg: effective (FW ∩ host) HE cap for this band
 * @out: output kernel HE cap
 *
 * Return: None
 */
static void hdd_nan_build_he_per_band(struct hdd_context *hdd_ctx,
				      const tDot11fIEhe_cap *he_cap_cfg,
				      struct ieee80211_sta_he_cap *out)
{
	qdf_mem_zero(out, sizeof(*out));
	if (!he_cap_cfg || !he_cap_cfg->present)
		return;

	out->has_he = 1;
	hdd_nan_he_cap_from_dot11f(hdd_ctx, he_cap_cfg, &out->he_cap_elem);

	out->he_mcs_nss_supp.rx_mcs_80 = he_cap_cfg->rx_he_mcs_map_lt_80;
	out->he_mcs_nss_supp.tx_mcs_80 = he_cap_cfg->tx_he_mcs_map_lt_80;
	out->he_mcs_nss_supp.rx_mcs_160 =
		hdd_nan_u16_from_u8_pair(he_cap_cfg->rx_he_mcs_map_160);
	out->he_mcs_nss_supp.tx_mcs_160 =
		hdd_nan_u16_from_u8_pair(he_cap_cfg->tx_he_mcs_map_160);
	out->he_mcs_nss_supp.rx_mcs_80p80 =
		hdd_nan_u16_from_u8_pair(he_cap_cfg->rx_he_mcs_map_80_80);
	out->he_mcs_nss_supp.tx_mcs_80p80 =
		hdd_nan_u16_from_u8_pair(he_cap_cfg->tx_he_mcs_map_80_80);

	/* PPE disabled for merged NAN PHY (safe default) */
	qdf_mem_zero(out->ppe_thres, sizeof(out->ppe_thres));
}

/**
 * hdd_nan_merge_he_strict() - Merge HE caps across bands (strict intersection)
 * @he2, @he5, @he6: per-band HE caps
 * @en2, @en5, @en6: whether each band is NAN-enabled
 * @out: merged HE cap
 *
 * Strict intersection: capability is advertised only if supported on all
 * enabled bands.
 *
 * Return: None
 */
static void hdd_nan_merge_he_strict(const struct ieee80211_sta_he_cap *he2,
				    bool en2,
				    const struct ieee80211_sta_he_cap *he5,
				    bool en5,
				    const struct ieee80211_sta_he_cap *he6,
				    bool en6,
				    struct ieee80211_sta_he_cap *out)
{
	int i;
	bool v2 = en2 && he2 && he2->has_he;
	bool v5 = en5 && he5 && he5->has_he;
	bool v6 = en6 && he6 && he6->has_he;

	qdf_mem_zero(out, sizeof(*out));
	out->has_he = (v2 || !en2) && (v5 || !en5) && (v6 || !en6);
	if (!out->has_he)
		return;

	/* Start from first enabled band, then AND with others */
	if (en2 && v2) {
		qdf_mem_copy(&out->he_cap_elem, &he2->he_cap_elem,
			     sizeof(out->he_cap_elem));
	} else if (en5 && v5) {
		qdf_mem_copy(&out->he_cap_elem, &he5->he_cap_elem,
			     sizeof(out->he_cap_elem));
	} else if (en6 && v6) {
		qdf_mem_copy(&out->he_cap_elem, &he6->he_cap_elem,
			     sizeof(out->he_cap_elem));
	}

	if (en5 && v5) {
		for (i = 0; i < (int)sizeof(out->he_cap_elem.mac_cap_info); i++)
			out->he_cap_elem.mac_cap_info[i] &=
				he5->he_cap_elem.mac_cap_info[i];
		for (i = 0; i < (int)sizeof(out->he_cap_elem.phy_cap_info); i++)
			out->he_cap_elem.phy_cap_info[i] &=
				he5->he_cap_elem.phy_cap_info[i];
	}
	if (en6 && v6) {
		for (i = 0; i < (int)sizeof(out->he_cap_elem.mac_cap_info); i++)
			out->he_cap_elem.mac_cap_info[i] &=
				he6->he_cap_elem.mac_cap_info[i];
		for (i = 0; i < (int)sizeof(out->he_cap_elem.phy_cap_info); i++)
			out->he_cap_elem.phy_cap_info[i] &=
				he6->he_cap_elem.phy_cap_info[i];
	}

	/*
	 * Channel width bits are band specific, so intersecting them with the
	 * 2.4 GHz band clears them. NAN uses 20 MHz on 2.4 GHz and at most
	 * 80 MHz on 5/6 GHz: advertise 40/80 MHz if every enabled 5/6 GHz
	 * band supports it.
	 */
	out->he_cap_elem.phy_cap_info[0] &=
		~(IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_IN_2G |
		  IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_80MHZ_IN_5G |
		  IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_160MHZ_IN_5G |
		  IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_80PLUS80_MHZ_IN_5G);
	if ((v5 || v6) &&
	    (!v5 || (he5->he_cap_elem.phy_cap_info[0] &
		     IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_80MHZ_IN_5G)) &&
	    (!v6 || (he6->he_cap_elem.phy_cap_info[0] &
		     IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_80MHZ_IN_5G)))
		out->he_cap_elem.phy_cap_info[0] |=
			IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_80MHZ_IN_5G;

	/*
	 * 160 MHz in 5 GHz: advertise when 40/80 MHz is advertised and every
	 * enabled 5/6 GHz band supports 160 MHz. 80+80 MHz is not advertised.
	 */
	if ((v5 || v6) &&
	    (out->he_cap_elem.phy_cap_info[0] &
	     IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_80MHZ_IN_5G) &&
	    (!v5 || (he5->he_cap_elem.phy_cap_info[0] &
		     IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_160MHZ_IN_5G)) &&
	    (!v6 || (he6->he_cap_elem.phy_cap_info[0] &
		     IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_160MHZ_IN_5G)))
		out->he_cap_elem.phy_cap_info[0] |=
			IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_160MHZ_IN_5G;

	/* PPE thresholds are not advertised */
	out->he_cap_elem.phy_cap_info[6] &=
		~IEEE80211_HE_PHY_CAP6_PPE_THRESHOLD_PRESENT;

	/* Merge MCS maps per 2-bit NSS field */
	out->he_mcs_nss_supp.rx_mcs_80 = hdd_nan_he_merge_mcs_map(
		v2 ? he2->he_mcs_nss_supp.rx_mcs_80 : 0, v2,
		v5 ? he5->he_mcs_nss_supp.rx_mcs_80 : 0, v5,
		v6 ? he6->he_mcs_nss_supp.rx_mcs_80 : 0, v6);
	out->he_mcs_nss_supp.tx_mcs_80 = hdd_nan_he_merge_mcs_map(
		v2 ? he2->he_mcs_nss_supp.tx_mcs_80 : 0, v2,
		v5 ? he5->he_mcs_nss_supp.tx_mcs_80 : 0, v5,
		v6 ? he6->he_mcs_nss_supp.tx_mcs_80 : 0, v6);
	/* 2.4 GHz has no 160 MHz MCS map: merge 160 MHz from 5/6 GHz only */
	out->he_mcs_nss_supp.rx_mcs_160 = hdd_nan_he_merge_mcs_map(
		0, false,
		v5 ? he5->he_mcs_nss_supp.rx_mcs_160 : 0, v5,
		v6 ? he6->he_mcs_nss_supp.rx_mcs_160 : 0, v6);
	out->he_mcs_nss_supp.tx_mcs_160 = hdd_nan_he_merge_mcs_map(
		0, false,
		v5 ? he5->he_mcs_nss_supp.tx_mcs_160 : 0, v5,
		v6 ? he6->he_mcs_nss_supp.tx_mcs_160 : 0, v6);
	out->he_mcs_nss_supp.rx_mcs_80p80 = hdd_nan_he_merge_mcs_map(
		v2 ? he2->he_mcs_nss_supp.rx_mcs_80p80 : 0, v2,
		v5 ? he5->he_mcs_nss_supp.rx_mcs_80p80 : 0, v5,
		v6 ? he6->he_mcs_nss_supp.rx_mcs_80p80 : 0, v6);
	out->he_mcs_nss_supp.tx_mcs_80p80 = hdd_nan_he_merge_mcs_map(
		v2 ? he2->he_mcs_nss_supp.tx_mcs_80p80 : 0, v2,
		v5 ? he5->he_mcs_nss_supp.tx_mcs_80p80 : 0, v5,
		v6 ? he6->he_mcs_nss_supp.tx_mcs_80p80 : 0, v6);

	/* PPE disabled for merged NAN PHY */
	qdf_mem_zero(out->ppe_thres, sizeof(out->ppe_thres));
}

static void hdd_nan_populate_he_caps(struct hdd_context *hdd_ctx,
				     struct wma_tgt_cfg *cfg,
				     struct ieee80211_sta_he_cap *he,
				     bool enable_2g, bool enable_5g,
				     bool enable_6g)
{
	struct ieee80211_sta_he_cap he2 = {0}, he5 = {0}, he6 = {0};

	if (enable_2g && cfg->he_cap_2g.present)
		hdd_nan_build_he_per_band(hdd_ctx, &cfg->he_cap_2g,
					  &he2);
	if (enable_5g && cfg->he_cap_5g.present)
		hdd_nan_build_he_per_band(hdd_ctx, &cfg->he_cap_5g,
					  &he5);
	if (enable_6g && cfg->he_cap_5g.present)
		/*
		 * If 6G specific cap isn't present, reuse 5G as
		 * conservative fallback
		 */
		hdd_nan_build_he_per_band(hdd_ctx, &cfg->he_cap_5g,
					  &he6);

	hdd_nan_merge_he_strict(&he2, enable_2g, &he5, enable_5g,
				&he6, enable_6g, he);

	/*
	 * PPE thresholds not available via service-ready here;
	 * advertise none (len=0).
	 */
	qdf_mem_zero(he->ppe_thres, sizeof(he->ppe_thres));
}
#else
static void hdd_nan_populate_he_caps(struct hdd_context *hdd_ctx,
				     struct wma_tgt_cfg *cfg,
				     struct ieee80211_sta_he_cap *he,
				     bool enable_2g, bool enable_5g,
				     bool enable_6g)
{
	qdf_mem_zero(he, sizeof(*he));
}
#endif /* WLAN_FEATURE_11AX */

#ifdef WLAN_FEATURE_11BE
/**
 * hdd_nan_populate_eht_caps() - Populate NAN EHT capabilities
 * @hdd_ctx: HDD context
 * @cfg: effective target config (FW ∩ host)
 * @eht: output EHT cap
 * @enable_2g: whether NAN operates on 2.4 GHz
 * @enable_5g: whether NAN operates on 5 GHz
 * @enable_6g: whether NAN operates on 6 GHz
 *
 * Builds a single merged EHT capability view for NAN/NDI by strict
 * intersection across all enabled bands. Uses the aggregated EHT cap
 * from target config which already represents the intersection.
 *
 * Return: None
 */
static void hdd_nan_populate_eht_caps(struct hdd_context *hdd_ctx,
				      struct wma_tgt_cfg *cfg,
				      struct ieee80211_sta_eht_cap *eht,
				      bool enable_2g, bool enable_5g,
				      bool enable_6g)
{
	uint8_t buf[128];
	uint32_t consumed = 0;
	QDF_STATUS status;
	const uint8_t *payload;
	uint32_t copy_mac, copy_phy;

	qdf_mem_zero(eht, sizeof(*eht));

	/* Check if EHT is supported */
	if (!cfg->eht_cap.present) {
		eht->has_eht = false;
		return;
	}

	/* EHT is advertised only together with the merged HE capabilities */
	if (!hdd_ctx->nan_caps.he.has_he) {
		eht->has_eht = false;
		return;
	}
	eht->has_eht = true;

	/*
	 * Use sme_nan_pack_eht_cap() to convert dot11f EHT cap structure
	 * to wire format, then extract MAC/PHY cap bytes into kernel format.
	 * This follows the same pattern as HE cap handling.
	 */
	status = sme_nan_pack_eht_cap(&cfg->eht_cap,
				      buf, sizeof(buf), &consumed);
	if (QDF_IS_STATUS_ERROR(status) || consumed < 3) {
		hdd_err("Failed to pack EHT cap, status=%d consumed=%d",
			status, consumed);
		eht->has_eht = false;
		return;
	}

	/*
	 * Packed EHT cap IE format:
	 * [0] = Element ID (255 for Extension Element)
	 * [1] = Length
	 * [2] = Extension ID (108 for EHT Capabilities)
	 * [3+] = EHT MAC Capabilities (2 bytes) + EHT PHY Capabilities (9 bytes)
	 */
	if (buf[0] != 255 || buf[2] != 108) {
		hdd_err("Invalid EHT cap IE format: id=%d ext_id=%d",
			buf[0], buf[2]);
		eht->has_eht = false;
		return;
	}

	payload = &buf[3];
	/* Copy MAC capabilities (2 bytes) */
	copy_mac = QDF_MIN((uint32_t)sizeof(eht->eht_cap_elem.mac_cap_info), 2U);
	qdf_mem_copy(eht->eht_cap_elem.mac_cap_info, payload, copy_mac);

	/* Copy PHY capabilities (9 bytes) */
	copy_phy = QDF_MIN((uint32_t)sizeof(eht->eht_cap_elem.phy_cap_info), 9U);
	qdf_mem_copy(eht->eht_cap_elem.phy_cap_info, payload + 2, copy_phy);

	/*
	 * 320 MHz in 6 GHz: advertise only when 6 GHz is enabled for NAN and the
	 * merged HE advertises 160 MHz (the MCS map is laid out in order 80, 160,
	 * 320, so 320 MHz needs the 160 MHz map).
	 */
	if (!enable_6g ||
	    !(hdd_ctx->nan_caps.he.he_cap_elem.phy_cap_info[0] &
	      IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_160MHZ_IN_5G))
		eht->eht_cap_elem.phy_cap_info[0] &=
			~IEEE80211_EHT_PHY_CAP0_320MHZ_IN_6GHZ;
	eht->eht_cap_elem.phy_cap_info[5] &=
		~IEEE80211_EHT_PHY_CAP5_PPE_THRESHOLD_PRESENT;

	/*
	 * MCS/NSS support: Populate from the dot11f EHT cap struct directly.
	 * The map format follows the merged HE channel width set: the
	 * <= 80 MHz map when HE advertises 40/80 MHz, else the 20 MHz-only
	 * non-AP STA map. Zeroing these fields (the old code) caused NSS=0 in
	 * the NDP Response IE, which prevented BRCM from negotiating a valid
	 * EHT data rate.
	 */
	qdf_mem_zero(&eht->eht_mcs_nss_supp, sizeof(eht->eht_mcs_nss_supp));

	/* PPE thresholds: Not advertised for merged NAN PHY */
	qdf_mem_zero(eht->eht_ppe_thres, sizeof(eht->eht_ppe_thres));

	if (hdd_ctx->nan_caps.he.he_cap_elem.phy_cap_info[0] &
	    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_80MHZ_IN_5G) {
		eht->eht_mcs_nss_supp.bw._80.rx_tx_mcs9_max_nss =
			(cfg->eht_cap.bw_le_80_rx_max_nss_for_mcs_0_to_9 & 0x0f) |
			((cfg->eht_cap.bw_le_80_tx_max_nss_for_mcs_0_to_9 << 4) & 0xf0);
		eht->eht_mcs_nss_supp.bw._80.rx_tx_mcs11_max_nss =
			(cfg->eht_cap.bw_le_80_rx_max_nss_for_mcs_10_and_11 & 0x0f) |
			((cfg->eht_cap.bw_le_80_tx_max_nss_for_mcs_10_and_11 << 4) & 0xf0);
		eht->eht_mcs_nss_supp.bw._80.rx_tx_mcs13_max_nss =
			(cfg->eht_cap.bw_le_80_rx_max_nss_for_mcs_12_and_13 & 0x0f) |
			((cfg->eht_cap.bw_le_80_tx_max_nss_for_mcs_12_and_13 << 4) & 0xf0);

		/* BW 160 MHz map: when the merged HE advertises 160 MHz */
		if (hdd_ctx->nan_caps.he.he_cap_elem.phy_cap_info[0] &
		    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_160MHZ_IN_5G) {
			eht->eht_mcs_nss_supp.bw._160.rx_tx_mcs9_max_nss =
				(cfg->eht_cap.bw_160_rx_max_nss_for_mcs_0_to_9 & 0x0f) |
				((cfg->eht_cap.bw_160_tx_max_nss_for_mcs_0_to_9 << 4) & 0xf0);
			eht->eht_mcs_nss_supp.bw._160.rx_tx_mcs11_max_nss =
				(cfg->eht_cap.bw_160_rx_max_nss_for_mcs_10_and_11 & 0x0f) |
				((cfg->eht_cap.bw_160_tx_max_nss_for_mcs_10_and_11 << 4) & 0xf0);
			eht->eht_mcs_nss_supp.bw._160.rx_tx_mcs13_max_nss =
				(cfg->eht_cap.bw_160_rx_max_nss_for_mcs_12_and_13 & 0x0f) |
				((cfg->eht_cap.bw_160_tx_max_nss_for_mcs_12_and_13 << 4) & 0xf0);
		}
		/* BW 320 MHz map: when the EHT PHY caps advertise 320 MHz in 6 GHz */
		if (eht->eht_cap_elem.phy_cap_info[0] &
		    IEEE80211_EHT_PHY_CAP0_320MHZ_IN_6GHZ) {
			eht->eht_mcs_nss_supp.bw._320.rx_tx_mcs9_max_nss =
				(cfg->eht_cap.bw_320_rx_max_nss_for_mcs_0_to_9 & 0x0f) |
				((cfg->eht_cap.bw_320_tx_max_nss_for_mcs_0_to_9 << 4) & 0xf0);
			eht->eht_mcs_nss_supp.bw._320.rx_tx_mcs11_max_nss =
				(cfg->eht_cap.bw_320_rx_max_nss_for_mcs_10_and_11 & 0x0f) |
				((cfg->eht_cap.bw_320_tx_max_nss_for_mcs_10_and_11 << 4) & 0xf0);
			eht->eht_mcs_nss_supp.bw._320.rx_tx_mcs13_max_nss =
				(cfg->eht_cap.bw_320_rx_max_nss_for_mcs_12_and_13 & 0x0f) |
				((cfg->eht_cap.bw_320_tx_max_nss_for_mcs_12_and_13 << 4) & 0xf0);
		}

		hdd_debug("NAN EHT MCS/NSS (<=80MHz): mcs0-9=0x%02x mcs10-11=0x%02x mcs12-13=0x%02x (rx_nss[3:0] tx_nss[7:4])",
			  eht->eht_mcs_nss_supp.bw._80.rx_tx_mcs9_max_nss,
			  eht->eht_mcs_nss_supp.bw._80.rx_tx_mcs11_max_nss,
			  eht->eht_mcs_nss_supp.bw._80.rx_tx_mcs13_max_nss);
		return;
	}

	/* 20 MHz-only Non-AP STA EHT MCS Map */
	eht->eht_mcs_nss_supp.only_20mhz.rx_tx_mcs7_max_nss =
		(cfg->eht_cap.bw_20_rx_max_nss_for_mcs_0_to_7 & 0x0f) |
		((cfg->eht_cap.bw_20_tx_max_nss_for_mcs_0_to_7 << 4) & 0xf0);
	eht->eht_mcs_nss_supp.only_20mhz.rx_tx_mcs9_max_nss =
		(cfg->eht_cap.bw_20_rx_max_nss_for_mcs_8_and_9 & 0x0f) |
		((cfg->eht_cap.bw_20_tx_max_nss_for_mcs_8_and_9 << 4) & 0xf0);
	eht->eht_mcs_nss_supp.only_20mhz.rx_tx_mcs11_max_nss =
		(cfg->eht_cap.bw_20_rx_max_nss_for_mcs_10_and_11 & 0x0f) |
		((cfg->eht_cap.bw_20_tx_max_nss_for_mcs_10_and_11 << 4) & 0xf0);
	eht->eht_mcs_nss_supp.only_20mhz.rx_tx_mcs13_max_nss =
		(cfg->eht_cap.bw_20_rx_max_nss_for_mcs_12_and_13 & 0x0f) |
		((cfg->eht_cap.bw_20_tx_max_nss_for_mcs_12_and_13 << 4) & 0xf0);

	hdd_debug("NAN EHT MCS/NSS (20MHz-only): mcs0-7=0x%02x mcs8-9=0x%02x mcs10-11=0x%02x mcs12-13=0x%02x (rx_nss[3:0] tx_nss[7:4])",
		  eht->eht_mcs_nss_supp.only_20mhz.rx_tx_mcs7_max_nss,
		  eht->eht_mcs_nss_supp.only_20mhz.rx_tx_mcs9_max_nss,
		  eht->eht_mcs_nss_supp.only_20mhz.rx_tx_mcs11_max_nss,
		  eht->eht_mcs_nss_supp.only_20mhz.rx_tx_mcs13_max_nss);
}
#else
static void hdd_nan_populate_eht_caps(struct hdd_context *hdd_ctx,
				      struct wma_tgt_cfg *cfg,
				      struct ieee80211_sta_eht_cap *eht,
				      bool enable_2g, bool enable_5g,
				      bool enable_6g)
{
	qdf_mem_zero(eht, sizeof(*eht));
}
#endif /* WLAN_FEATURE_11BE */

/**
 * hdd_populate_nan_phy_caps() - Populate NAN PHY capabilities (HT/VHT/HE)
 * @hdd_ctx: HDD context
 * @cfg: effective target config (FW ∩ host)
 * @nan_phy: output NAN PHY caps (HT/VHT/HE)
 * @enable_2g: whether NAN operates on 2.4 GHz
 * @enable_5g: whether NAN operates on 5 GHz
 * @enable_6g: whether NAN operates on 6 GHz
 *
 * Builds a single merged PHY capability view for NAN/NDI by strict
 * intersection across all enabled bands. This ensures advertised caps
 * work on all bands NAN may choose.
 *
 * NOTE: This does NOT read from wiphy->bands[]; it uses the effective
 * (FW ∩ host) capability state already computed by the driver.
 *
 * Return: None
 */
/*
 * FW provides caps in service ready event; driver intersects with own caps
 * before advertising to kernel [FR_NDP_R5_HLD | Word], [FR_NDP_R5_HLD (1) | Word]
 *
 * Populate and cache NAN/NDI PHY capabilities (HT/VHT/HE) based on effective
 * target caps (WMA already intersects FW with host policy). Store results in
 * hdd_ctx->nan_caps for use when advertising to cfg80211/mac80211.
 */
#if defined(CONFIG_BAND_6GHZ) && (defined(CFG80211_6GHZ_BAND_SUPPORTED) || (LINUX_VERSION_CODE >= KERNEL_VERSION(5, 4, 0)))
static bool hdd_nan_is_6g_enabled(struct hdd_context *hdd_ctx)
{
	return !!(hdd_ctx->iftype_data_6g);
}
#else
static bool hdd_nan_is_6g_enabled(struct hdd_context *hdd_ctx)
{
	return false;
}
#endif

static u8 hdd_nan_map_mpdu_density_to_code(u32 dens_us)
{
	u32 q;

	/* ieee80211_sta_ht_cap.ampdu_density encoding:
	 * 0: 0us, 1: 0.25us, 2: 0.5us, 3: 1us, 4: 2us, 5: 4us, 6: 8us, 7: 16us
	 */
	if (dens_us == 0)
		return IEEE80211_HT_MPDU_DENSITY_NONE;
	/* work in quarter-microsecond units */
	q = dens_us * 4;
	if (q <= 1)  return IEEE80211_HT_MPDU_DENSITY_0_25;
	if (q <= 2)  return IEEE80211_HT_MPDU_DENSITY_0_5;
	if (q <= 4)  return IEEE80211_HT_MPDU_DENSITY_1;
	if (q <= 8)  return IEEE80211_HT_MPDU_DENSITY_2;
	if (q <= 16) return IEEE80211_HT_MPDU_DENSITY_4;
	if (q <= 32) return IEEE80211_HT_MPDU_DENSITY_8;
	return IEEE80211_HT_MPDU_DENSITY_16;
}

static u16 hdd_nan_intersect_vht_mcs_map(u16 fw_map, u16 drv_map)
{
	u16 out = 0;
	int nss;

	for (nss = 0; nss < 8; nss++) {
		u16 shift = nss * 2;
		u16 a = (fw_map >> shift) & 0x3;
		u16 b = (drv_map >> shift) & 0x3;
		u16 c;
		if (a == 3 || b == 3)
			c = 3;
		else
			c = (a < b) ? a : b;
		out |= (c & 0x3) << shift;
	}
	return out;
}

void hdd_populate_nan_phy_caps(struct hdd_context *hdd_ctx, struct wma_tgt_cfg *cfg)
{
	struct ieee80211_sta_ht_cap *ht;
	struct ieee80211_sta_vht_cap *vht;
	struct ieee80211_sta_he_cap *he;
	bool enable_2g, enable_5g, enable_6g;

	if (!hdd_ctx || !cfg)
		return;

	qdf_spin_lock_bh(&hdd_ctx->nan_caps_lock);

	ht = &hdd_ctx->nan_caps.ht;
	vht = &hdd_ctx->nan_caps.vht;
	he = &hdd_ctx->nan_caps.he;

	qdf_mem_zero(&hdd_ctx->nan_caps, sizeof(hdd_ctx->nan_caps));

	/* Determine enabled NAN bands from hdd_ctx->config and target caps */
	enable_2g = hdd_is_2g_supported(hdd_ctx);
	enable_5g = hdd_is_5g_supported(hdd_ctx);
	enable_6g = hdd_nan_is_6g_enabled(hdd_ctx);

	/* HT intersection and population */
	{
		u16 drv_ht_mask =
			IEEE80211_HT_CAP_LDPC_CODING |
			IEEE80211_HT_CAP_SUP_WIDTH_20_40 |
			IEEE80211_HT_CAP_SGI_20 |
			IEEE80211_HT_CAP_SGI_40 |
			IEEE80211_HT_CAP_DSSSCCK40 |
			IEEE80211_HT_CAP_RX_STBC |
			IEEE80211_HT_CAP_TX_STBC;

		u16 final_ht = 0;
		/* cfg->ht_cap is already effective FW∩host; use union across bands */
		if (enable_2g)
			final_ht |= (u16)(cfg->ht_cap.ht_rx_ldpc ? IEEE80211_HT_CAP_LDPC_CODING : 0) |
				    (u16)(cfg->ht_cap.ht_sgi_20 ? IEEE80211_HT_CAP_SGI_20 : 0) |
				    (u16)(cfg->ht_cap.ht_sgi_40 ? IEEE80211_HT_CAP_SGI_40 : 0) |
				    (u16)(cfg->ht_cap.ht_rx_stbc ? IEEE80211_HT_CAP_RX_STBC : 0) |
				    (u16)(cfg->ht_cap.ht_tx_stbc ? IEEE80211_HT_CAP_TX_STBC : 0);
		if (enable_5g || enable_6g)
			final_ht |= (u16)(cfg->ht_cap.ht_rx_ldpc ? IEEE80211_HT_CAP_LDPC_CODING : 0) |
				    (u16)(cfg->ht_cap.ht_sgi_20 ? IEEE80211_HT_CAP_SGI_20 : 0) |
				    (u16)(cfg->ht_cap.ht_sgi_40 ? IEEE80211_HT_CAP_SGI_40 : 0) |
				    (u16)(cfg->ht_cap.ht_rx_stbc ? IEEE80211_HT_CAP_RX_STBC : 0) |
				    (u16)(cfg->ht_cap.ht_tx_stbc ? IEEE80211_HT_CAP_TX_STBC : 0);

		final_ht &= drv_ht_mask;

		ht->ht_supported = (final_ht != 0);
		if (ht->ht_supported) {
			uint8_t i;

			ht->cap = cpu_to_le16(final_ht);
			/* A-MPDU factor: use a conservative default if host policy doesn't provide */
			ht->ampdu_factor = IEEE80211_HT_MAX_AMPDU_64K;
			/* A-MPDU density: derive from effective mpdu_density (microseconds) */
			ht->ampdu_density = hdd_nan_map_mpdu_density_to_code(cfg->ht_cap.mpdu_density);

			/* HT MCS: conservative single-stream MCS0-7 */
			qdf_mem_zero(&ht->mcs, sizeof(ht->mcs));
			for (i = 0; i < hdd_ctx->num_rf_chains
				    && i < IEEE80211_HT_MCS_MASK_LEN; i++)
				ht->mcs.rx_mask[0] = 0xFF;

			ht->mcs.tx_params = IEEE80211_HT_MCS_TX_DEFINED;
			ht->mcs.rx_highest =
				cpu_to_le16(150 * hdd_ctx->num_rf_chains);
		} else {
			qdf_mem_zero(ht, sizeof(*ht));
		}
	}

	/* VHT intersection and population */
	{
		u32 drv_vht_mask =
			IEEE80211_VHT_CAP_MAX_MPDU_LENGTH_11454 |
			IEEE80211_VHT_CAP_SHORT_GI_80 |
			IEEE80211_VHT_CAP_SHORT_GI_160 |
			IEEE80211_VHT_CAP_RXLDPC |
			IEEE80211_VHT_CAP_TXSTBC |
			IEEE80211_VHT_CAP_RXSTBC_MASK |
			IEEE80211_VHT_CAP_SU_BEAMFORMER_CAPABLE |
			IEEE80211_VHT_CAP_SU_BEAMFORMEE_CAPABLE;
		u16 drv_mcs_map =
			((0x1 << 0) |  /* NSS1: up to 9 */ \
			 (0x3 << 2) | (0x3 << 4) | (0x3 << 6) | (0x3 << 8) | \
			 (0x3 << 10) | (0x3 << 12) | (0x3 << 14)); /* others unsupported */

		u32 final_vht = 0;
		u16 fw_mcs = (u16)(cfg->vht_cap.vht_supp_mcs & 0xFFFF);
		u16 mcs = hdd_nan_intersect_vht_mcs_map(fw_mcs, drv_mcs_map);

		/* cfg->vht_cap is already effective FW∩host */
		final_vht = cfg->vht_cap.vht_short_gi_80 ? IEEE80211_VHT_CAP_SHORT_GI_80 : 0;
		final_vht |= cfg->vht_cap.vht_short_gi_160 ? IEEE80211_VHT_CAP_SHORT_GI_160 : 0;
		final_vht |= cfg->vht_cap.vht_rx_ldpc ? IEEE80211_VHT_CAP_RXLDPC : 0;
		final_vht |= cfg->vht_cap.vht_tx_stbc ? IEEE80211_VHT_CAP_TXSTBC : 0;
		final_vht |= cfg->vht_cap.vht_rx_stbc ? IEEE80211_VHT_CAP_RXSTBC_MASK : 0;
		final_vht |= cfg->vht_cap.vht_su_bformer ? IEEE80211_VHT_CAP_SU_BEAMFORMER_CAPABLE : 0;
		final_vht |= cfg->vht_cap.vht_su_bformee ? IEEE80211_VHT_CAP_SU_BEAMFORMEE_CAPABLE : 0;

		final_vht &= drv_vht_mask;

		vht->vht_supported = (final_vht != 0) || (mcs != 0xFFFF);
		if (vht->vht_supported) {
			vht->cap = cpu_to_le32(final_vht);
			qdf_mem_zero(&vht->vht_mcs, sizeof(vht->vht_mcs));
			vht->vht_mcs.rx_mcs_map = cpu_to_le16(mcs);
			vht->vht_mcs.tx_mcs_map = cpu_to_le16(mcs);
			/* rx_highest/tx_highest left 0; not bounded here */
		} else {
			qdf_mem_zero(vht, sizeof(*vht));
		}
	}

	/* HE intersection and population */
	hdd_nan_populate_he_caps(hdd_ctx, cfg, he,
				 enable_2g, enable_5g, enable_6g);

	/* EHT intersection and population */
	hdd_nan_populate_eht_caps(hdd_ctx, cfg, &hdd_ctx->nan_caps.eht,
				  enable_2g, enable_5g, enable_6g);

	qdf_spin_unlock_bh(&hdd_ctx->nan_caps_lock);
}

int wlan_hdd_cfg80211_nan_set_local_sched(struct wiphy *wiphy,
					   struct wireless_dev *wdev,
					   struct cfg80211_nan_local_sched *sched)
{
	struct hdd_adapter *adapter;
	struct hdd_context *hdd_ctx;
	int ret;
	struct net_device *dev;

	hdd_enter();
	hdd_err("__DEBUG__");

	dev = hdd_wdev_get_netdev(wdev);
	if (!dev) {
		hdd_err("Failed to get netdev from wdev");
		return -EINVAL;
	}
	adapter = WLAN_HDD_GET_PRIV_PTR(dev);
	if (!adapter) {
		hdd_err("adapter is null");
		return -EINVAL;
	}

	hdd_ctx = WLAN_HDD_GET_CTX(adapter);
	if (!hdd_ctx) {
		hdd_err(" hdd ctx is null");
		return -EINVAL;
	}

	/* Validate context */
	ret = wlan_hdd_validate_context(hdd_ctx);
	if (ret)
		return ret;

	/* Validate input parameter */
	if (!sched) {
		hdd_err("Invalid schedule parameter");
		return -EINVAL;
	}

	/* Validate NAN standard mode support */
	if (!ucfg_nan_is_fw_support_standard_mode(hdd_ctx->psoc)) {
		hdd_err("NAN standard mode not supported");
		return -EOPNOTSUPP;
	}

	/* Validate NAN discovery is active */
	if (!ucfg_is_nan_disc_active(hdd_ctx->psoc)) {
		hdd_err("NAN discovery not active");
		return -EINVAL;
	}

	/* Validate vdev type */
	if (adapter->device_mode != QDF_NAN_DISC_MODE) {
		hdd_err("Invalid vdev mode: %d", adapter->device_mode);
		return -EINVAL;
	}

	/* Process local schedule through osif layer */
	ret = os_if_nan_process_local_schedule(adapter->deflink->vdev_id,
					       hdd_ctx->psoc, sched);

	hdd_exit();
	return ret;
}

int wlan_hdd_cfg80211_nan_set_peer_sched(struct wiphy *wiphy,
					 struct wireless_dev *wdev,
					 struct cfg80211_nan_peer_sched *sched)
{
	struct hdd_adapter *adapter;
	struct hdd_context *hdd_ctx;
	int ret;
	struct net_device *dev;

	hdd_enter();

	dev = hdd_wdev_get_netdev(wdev);
	if (!dev) {
		hdd_err("dev is null");
		return -EINVAL;
	}

	adapter = WLAN_HDD_GET_PRIV_PTR(dev);
	if (!adapter) {
		hdd_err("adapter is null");
		return -EINVAL;
	}

	hdd_ctx = WLAN_HDD_GET_CTX(adapter);
	if (!hdd_ctx) {
		hdd_err("hdd ctx is null");
		return -EINVAL;
	}

	/* Validate context */
	ret = wlan_hdd_validate_context(hdd_ctx);
	if (ret)
		return ret;

	/* Validate input parameter */
	if (!sched) {
		hdd_err("Invalid schedule parameter");
		return -EINVAL;
	}

	/* Validate NAN standard mode support */
	if (!ucfg_nan_is_fw_support_standard_mode(hdd_ctx->psoc)) {
		hdd_err("NAN standard mode not supported");
		return -EOPNOTSUPP;
	}

	/* Validate NAN discovery is active */
	if (!ucfg_is_nan_disc_active(hdd_ctx->psoc)) {
		hdd_err("NAN discovery not active");
		return -EINVAL;
	}

	/* Validate vdev type */
	if (adapter->device_mode != QDF_NAN_DISC_MODE) {
		hdd_err("Invalid vdev mode: %d", adapter->device_mode);
		return -EINVAL;
	}

	/* Process peer schedule through osif layer */
	ret = os_if_nan_process_peer_schedule(adapter->deflink->vdev_id,
					      hdd_ctx->psoc, sched);

	ret = 0;
	hdd_exit();
	return ret;
}

int wlan_hdd_cfg80211_nan_peer_params(struct wiphy *wiphy,
				      struct wireless_dev *wdev,
				      struct station_parameters *params,
				      struct qdf_mac_addr *mac_addr)
{
	struct hdd_adapter *adapter;
	struct hdd_context *hdd_ctx;
	int ret;
	struct net_device *dev;

	hdd_enter();
	dev = hdd_wdev_get_netdev(wdev);
	adapter = WLAN_HDD_GET_PRIV_PTR(dev);
	hdd_ctx = WLAN_HDD_GET_CTX(adapter);

	/* Validate context */
	ret = wlan_hdd_validate_context(hdd_ctx);
	if (ret)
		return ret;

	/* Validate input parameter */
	if (!params) {
		hdd_err("Invalid peer params parameter");
		return -EINVAL;
	}

	/* Validate NAN standard mode support */
	if (!ucfg_nan_is_fw_support_standard_mode(hdd_ctx->psoc)) {
		hdd_err("NAN standard mode not supported");
		return -EOPNOTSUPP;
	}

	/* Validate NAN discovery is active */
	if (!ucfg_is_nan_disc_active(hdd_ctx->psoc)) {
		hdd_err("NAN discovery not active");
		return -EINVAL;
	}

	/* Process peer params through osif layer */
	ret = os_if_nan_process_peer_params(adapter->deflink->vdev_id,
					    hdd_ctx->psoc, params, mac_addr);

	ret = 0;
	hdd_exit();
	return ret;
}
#endif /* FEATURE_WLAN_SUPPORT_NAN_STANDARD_MODE */
#endif
