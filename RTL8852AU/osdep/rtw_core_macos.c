//
//  rtw_core_macos.c
//  RTL8852AU-macOS
//
//  macOS "core" on top of the Realtek PHL: the minimal equivalent of
//  core/rtw_phl.c (rtw_hw_init / rtw_hw_start), core/rtw_scan.c and
//  core/rtw_recv.c from the Linux driver.
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#include "phl_headers.h"
#include "phl_api.h"
#include "phl_scan.h"
#include "rtw_core_macos.h"
#include "rtw_core_priv.h"

/* Values from the Linux driver (os_dep/linux/rtw_cfg.c, include/autoconf.h) */
#define MACOS_MAX_XMITBUF_SZ		20480
#define MACOS_NR_XMITBUFF		4
#define MACOS_MAX_MGNT_XMITBUF_SZ	1536
#define MACOS_NR_MGNT_XMITBUFF		32
#define MACOS_MAX_RECVBUF_SZ		32768
#define MACOS_NR_RECVBUFF		128
#define MACOS_NR_RECV_URB		8

#define SCAN_CH_DWELL_MS		110

static struct rtw_macos_core *g_core;

#define WROLE(c) ((struct rtw_wifi_role_t *)(c)->wrole)

/* --- Networks seen ----------------------------------------------------------------- */

struct bss_ies {
	u16 bcn_interval;
	u8 rates_len;
	u8 rates[12];
	u8 rsn_len;
	u8 rsn[RTW_MACOS_RSN_MAX];
	u8 flags;
	u8 ht_cap[26];
	u8 ht_op[22];
	u8 vht_cap[12];
	u8 vht_op[5];
	u8 he_cap[21];
};

static void bss_update(struct rtw_macos_core *core, const u8 *bssid,
		       const u8 *ssid, u8 ssid_len, u8 channel, s8 rssi_dbm,
		       u16 capability, const struct bss_ies *ies)
{
	struct rtw_macos_bss *b = NULL;
	u32 i;

	rtw_macos_mutex_lock(core->bss_lock);
	for (i = 0; i < core->bss_num; i++) {
		if (memcmp(core->bss[i].bssid, bssid, 6) == 0) {
			b = &core->bss[i];
			break;
		}
	}
	if (b == NULL && core->bss_num < RTW_MACOS_MAX_BSS) {
		b = &core->bss[core->bss_num++];
		memset(b, 0, sizeof(*b));
		memcpy(b->bssid, bssid, 6);
	}
	if (b != NULL) {
		memcpy(b->ssid, ssid, ssid_len);
		b->ssid[ssid_len] = '\0';
		b->ssid_len = ssid_len;
		if (channel != 0)
			b->channel = channel;
		if (rssi_dbm != 0)
			b->rssi_dbm = rssi_dbm;
		b->capability = capability;
		b->bcn_interval = ies->bcn_interval;
		if (ies->rates_len != 0) {
			b->rates_len = ies->rates_len;
			memcpy(b->rates, ies->rates, ies->rates_len);
		}
		b->rsn_len = ies->rsn_len;
		memcpy(b->rsn, ies->rsn, ies->rsn_len);
		b->flags = ies->flags;
		memcpy(b->ht_cap, ies->ht_cap, sizeof(b->ht_cap));
		memcpy(b->ht_op, ies->ht_op, sizeof(b->ht_op));
		memcpy(b->vht_cap, ies->vht_cap, sizeof(b->vht_cap));
		memcpy(b->vht_op, ies->vht_op, sizeof(b->vht_op));
		memcpy(b->he_cap, ies->he_cap, sizeof(b->he_cap));
		b->seen++;
		b->scan_gen = core->scan_count;
	}
	rtw_macos_mutex_unlock(core->bss_lock);
}

/* Beacon (0x80) or probe response (0x50): BSSID = addr3, then timestamp (8),
 * interval (2), capabilities (2) and information elements. */
static void parse_mgmt(struct rtw_macos_core *core, const u8 *frame, u32 len,
		       u8 rx_channel, s8 rssi_dbm)
{
	const u8 *ie;
	u32 left;
	const u8 *ssid = (const u8 *)"";
	u8 ssid_len = 0;
	u8 channel = rx_channel;
	bool ch_from_ie = false;
	u16 cap;
	struct bss_ies ies;

	if (len < 24 + 12)
		return;
	if (frame[0] != 0x80 && frame[0] != 0x50)
		return;

	memset(&ies, 0, sizeof(ies));
	ies.bcn_interval = (u16)(frame[24 + 8] | (frame[24 + 9] << 8));
	cap = (u16)(frame[24 + 10] | (frame[24 + 11] << 8));
	ie = frame + 24 + 12;
	left = len - (24 + 12);
	while (left >= 2 && ie[1] + 2u <= left) {
		if (ie[0] == 0 && ie[1] <= 32) {
			u8 k;
			ssid = ie + 2;
			ssid_len = ie[1];
			/* Hidden network: empty or zero-filled SSID */
			for (k = 0; k < ssid_len && ssid[k] == 0; k++)
				;
			if (k == ssid_len)
				ssid_len = 0;
		} else if (ie[0] == 3 && ie[1] == 1) {
			channel = ie[2];		/* DS Parameter Set (2.4 GHz) */
			ch_from_ie = true;
		} else if (ie[0] == 61 && ie[1] >= 1) {
			if (!ch_from_ie) {
				channel = ie[2];	/* HT Operation: primary channel */
				ch_from_ie = true;
			}
			if (ie[1] >= 22) {
				memcpy(ies.ht_op, ie + 2, 22);
				ies.flags |= RTW_MACOS_BSS_HTOP;
			}
		} else if (ie[0] == 45 && ie[1] >= 26) {
			memcpy(ies.ht_cap, ie + 2, 26);
			ies.flags |= RTW_MACOS_BSS_HT;
		} else if (ie[0] == 191 && ie[1] >= 12) {
			memcpy(ies.vht_cap, ie + 2, 12);
			ies.flags |= RTW_MACOS_BSS_VHT;
		} else if (ie[0] == 192 && ie[1] >= 5) {
			memcpy(ies.vht_op, ie + 2, 5);
			ies.flags |= RTW_MACOS_BSS_VHTOP;
		} else if (ie[0] == 255 && ie[1] >= 22 && ie[2] == 35) {
			/* HE Capabilities (extension 35) */
			memcpy(ies.he_cap, ie + 3, 21);
			ies.flags |= RTW_MACOS_BSS_HE;
		} else if (ie[0] == 221 && ie[1] >= 7 && ie[2] == 0x00 &&
			   ie[3] == 0x50 && ie[4] == 0xf2 && ie[5] == 0x02 &&
			   ie[6] <= 1) {
			ies.flags |= RTW_MACOS_BSS_WMM;	/* WMM info/parameter */
		} else if (ie[0] == 1 || ie[0] == 50) {
			/* supported rates, then extended rates */
			u8 k;
			for (k = 0; k < ie[1] && ies.rates_len < sizeof(ies.rates); k++)
				ies.rates[ies.rates_len++] = ie[2 + k];
		} else if (ie[0] == 48 && ie[1] + 2u <= RTW_MACOS_RSN_MAX) {
			ies.rsn_len = ie[1] + 2;
			memcpy(ies.rsn, ie, ies.rsn_len);
		}
		left -= ie[1] + 2u;
		ie += ie[1] + 2u;
	}

	/* Without a channel in the elements (5 GHz without HT), trust the
	 * listening channel only during a scan. */
	if (!ch_from_ie && core->scan_state != RTW_MACOS_SCAN_RUNNING)
		channel = 0;
	core->beacons++;
	bss_update(core, frame + 16, ssid, ssid_len, channel, rssi_dbm, cap, &ies);
}

/* rtw_core_rx_process(): drains the PHL receive queue. */
static enum rtw_phl_status core_rx_process(void *drv_priv)
{
	struct rtw_macos_core *core = g_core;
	u16 num;

	if (core == NULL || core->phl == NULL)
		return RTW_PHL_STATUS_FAILURE;

	num = rtw_phl_query_new_rx_num(core->phl);
	while (num--) {
		struct rtw_recv_pkt *rx = rtw_phl_query_rx_pkt(core->phl);
		u8 *frame;
		u32 len;
		s8 rssi = 0;

		if (rx == NULL)
			break;

		core->rx_pkts++;
		frame = rx->pkt_list[0].vir_addr;
		len = rx->pkt_list[0].length;
		if (rx->phy_info.is_valid)
			rssi = (s8)((int)rx->phy_info.rssi - PHL_MAX_RSSI);

		if (frame != NULL && !rx->mdata.crc32 && !rx->mdata.icverr) {
			parse_mgmt(core, frame, len, core->cur_scan_ch, rssi);
			rtw_mlme_rx(core, frame, len);
		}

		/* Buffer copied by the PHL (_os_alloc_netbuf): ours to free. */
		if (rx->os_priv != NULL) {
			rtw_macos_free(rx->os_priv, rx->os_netbuf_len);
			rx->os_priv = NULL;
		}
		rtw_phl_return_rxbuf(core->phl, (u8 *)rx);
	}
	return RTW_PHL_STATUS_SUCCESS;
}

static enum rtw_phl_status core_tx_recycle(void *drv_priv,
					   struct rtw_xmit_req *txreq)
{
	return rtw_mlme_tx_recycle(txreq);
}

/* phl_cmd_ser.c only defines it with CONFIG_PHL_CMD_SER (not set on Linux
 * either); only the PCIe interrupt handler calls it. */
enum rtw_phl_status phl_ser_send_msg(void *phl, enum RTW_PHL_SER_NOTIFY_EVENT notify)
{
	rtw_macos_log("phl_ser_send_msg(%d): not supported", notify);
	return RTW_PHL_STATUS_FAILURE;
}

/* --- Initialization: rtw_hw_init() then rtw_hw_start() --------------------------- */

static void core_default_setting(struct rtw_phl_com_t *phl_com)
{
	int i;

	phl_com->dev_sw_cap.fw_cap.dlram_en = true;
	phl_com->dev_sw_cap.fw_cap.dlrom_en = false;
	phl_com->dev_sw_cap.fw_cap.fw_src = RTW_FW_SRC_INTNAL;

	for (i = 0; i < 2; i++) {
		phl_com->phy_sw_cap[i].proto_sup = WLAN_MD_MAX;
		phl_com->phy_sw_cap[i].band_sup = BAND_CAP_2G | BAND_CAP_5G;
		phl_com->phy_sw_cap[i].txss = 0;
		phl_com->phy_sw_cap[i].rxss = 0;
		phl_com->phy_sw_cap[i].hw_rts_time_th = 88;
		phl_com->phy_sw_cap[i].hw_rts_len_th = 4080;
		phl_com->proto_sw_cap[i].max_amsdu_len = 1;
	}
	phl_com->phy_sw_cap[0].bw_sup = BW_CAP_80M | BW_CAP_40M | BW_CAP_20M;
	phl_com->phy_sw_cap[1].bw_sup = BW_CAP_40M | BW_CAP_20M;

	phl_com->dev_sw_cap.rfe_type = 0xFF;
	phl_com->dev_sw_cap.hw_hdr_conv = false;
	phl_com->dev_sw_cap.btc_mode = BTC_MODE_WL;

	phl_com->bus_sw_cap.tx_buf_size = MACOS_MAX_XMITBUF_SZ;
	phl_com->bus_sw_cap.tx_buf_num = MACOS_NR_XMITBUFF;
	phl_com->bus_sw_cap.tx_mgnt_buf_size = MACOS_MAX_MGNT_XMITBUF_SZ;
	phl_com->bus_sw_cap.tx_mgnt_buf_num = MACOS_NR_MGNT_XMITBUFF;
	phl_com->bus_sw_cap.rx_buf_size = MACOS_MAX_RECVBUF_SZ;
	phl_com->bus_sw_cap.rx_buf_num = MACOS_NR_RECVBUFF;
	phl_com->bus_sw_cap.in_token_num = MACOS_NR_RECV_URB;

	phl_com->dev_sw_cap.pwrlmt_type = PWLMT_DISABLE;
	phl_com->dev_sw_cap.pwrbyrate_off = PW_BY_RATE_ON;
	phl_com->dev_sw_cap.rf_board_opt = 0xFF;
}

u32 rtw_macos_core_start(struct rtw_macos_core *core, void *drv_priv,
			 u8 usb_speed, u16 bulkout_size, u8 in_num, u8 out_num)
{
	struct rtw_ic_info ic_info;
	struct rtw_phl_com_t *phl_com;
	struct rtw_chan_def chdef;
	struct rtw_phl_stainfo_t *self;
	enum rtw_phl_status st;
	u8 ridx;

	g_core = core;
	core->bss_lock = rtw_macos_mutex_alloc();
	core->tx_lock = rtw_macos_mutex_alloc();

	memset(&ic_info, 0, sizeof(ic_info));
	ic_info.ic_id = RTL8852A;
	ic_info.hci_type = RTW_HCI_USB;
	ic_info.usb_info.usb_speed = usb_speed;
	ic_info.usb_info.usb_bulkout_size = bulkout_size;
	ic_info.usb_info.inep_num = in_num;
	ic_info.usb_info.outep_num = out_num;

	core->step = RTW_MACOS_CORE_PHL_INIT;
	if (rtw_macos_usb_attach(drv_priv) != 0) {
		core->status = RTW_PHL_STATUS_RESOURCE;
		return RTW_PHL_STATUS_RESOURCE;
	}
	st = rtw_phl_init(drv_priv, &core->phl, &ic_info);
	if (st == RTW_PHL_STATUS_SUCCESS && core->phl != NULL)
		rtw_macos_usb_set_phl(core->phl);
	if (st != RTW_PHL_STATUS_SUCCESS || core->phl == NULL) {
		core->status = st;
		core->phl = NULL;
		return st != RTW_PHL_STATUS_SUCCESS ? st : RTW_PHL_STATUS_FAILURE;
	}
	phl_com = rtw_phl_get_com(core->phl);

	core_default_setting(phl_com);
	rtw_phl_cap_pre_config(core->phl);

	/* Like Linux (CONFIG_RX_PSTS_PER_PKT): PHY status (RSSI) per packet */
	rtw_phl_init_ppdu_sts_para(phl_com, true, false,
				   RTW_PHL_PSTS_FLTR_MGNT | RTW_PHL_PSTS_FLTR_DATA);

	core->step = RTW_MACOS_CORE_TRX_ALLOC;
	st = rtw_phl_trx_alloc(core->phl);
	if (st != RTW_PHL_STATUS_SUCCESS)
		goto fail;
	phl_com->evt_ops.rx_process = core_rx_process;
	phl_com->evt_ops.tx_recycle = core_tx_recycle;

	core->step = RTW_MACOS_CORE_PRELOAD;
	st = rtw_phl_preload(core->phl);
	if (st != RTW_PHL_STATUS_SUCCESS)
		goto fail;
	rtw_phl_final_cap_decision(core->phl);

	rtw_phl_get_mac_addr_efuse(core->phl, core->mac_addr);

	core->step = RTW_MACOS_CORE_START;
	st = rtw_phl_start(core->phl);
	if (st != RTW_PHL_STATUS_SUCCESS)
		goto fail;
	core->started = 1;
	rtw_phl_get_fw_ver(core->phl, core->fw_ver, sizeof(core->fw_ver));

	/* rtw_hw_iface_init(): station role on channel 1 */
	core->step = RTW_MACOS_CORE_ROLE;
	ridx = rtw_phl_wifi_role_alloc(core->phl, core->mac_addr,
				       PHL_RTYPE_STATION, 0, (struct rtw_wifi_role_t **)&core->wrole);
	if (ridx == INVALID_WIFI_ROLE_IDX || core->wrole == NULL) {
		st = RTW_PHL_STATUS_FAILURE;
		goto fail;
	}

	memset(&chdef, 0, sizeof(chdef));
	chdef.band = BAND_ON_24G;
	chdef.chan = 1;
	chdef.bw = CHANNEL_WIDTH_20;
	chdef.offset = CHAN_OFFSET_NO_EXT;
	chdef.center_ch = rtw_phl_get_center_ch(chdef.chan, chdef.bw, chdef.offset);
	WROLE(core)->chandef = chdef;
	self = rtw_phl_get_stainfo_self(core->phl, WROLE(core));
	if (self != NULL)
		self->chandef = chdef;

	if (rtw_phl_mr_get_chanctx_num(core->phl, WROLE(core)) == 0)
		rtw_phl_cmd_set_ch_bw(WROLE(core), &WROLE(core)->chandef, false,
				      PHL_CMD_WAIT, 0);

	/* Regulatory domain written in the adapter (like the Linux core);
	 * the app then sets the Mac's country. DFS channels: listen only. */
	{
		struct phl_info_t *pi = core->phl;
		struct rtw_hal_com_t *hc = rtw_hal_get_halcom(pi->hal);

		core->regd_efuse = hc != NULL ? hc->dev_hw_cap.domain : 0xff;
		rtw_phl_regulation_set_capability(core->phl, CAPABILITY_2GHZ |
						  CAPABILITY_5GHZ | CAPABILITY_DFS);
		if (rtw_phl_valid_regulation_domain(core->regd_efuse))
			rtw_phl_regulation_set_domain(core->phl, core->regd_efuse,
						      REGU_RSN_EFUSE);
	}

	core->step = RTW_MACOS_CORE_READY;
	core->status = RTW_PHL_STATUS_SUCCESS;
	return RTW_PHL_STATUS_SUCCESS;

fail:
	core->status = st;
	return st;
}

void rtw_macos_core_stop(struct rtw_macos_core *core)
{
	if (core->phl != NULL) {
		/* scan callbacks may re-arm it until the PHL stops: freed below */
		if (core->scan_ps_timer != NULL)
			rtw_macos_timer_cancel(core->scan_ps_timer, 1);
		if (core->wrole != NULL) {
			rtw_mlme_deinit(core);
			rtw_phl_wifi_role_free(core->phl, WROLE(core)->id);
			core->wrole = NULL;
		}
		if (core->started) {
			rtw_phl_stop(core->phl);
			core->started = 0;
		}
		if (core->scan_ps_timer != NULL) {
			rtw_macos_timer_cancel(core->scan_ps_timer, 1);
			rtw_macos_timer_free(core->scan_ps_timer);
			core->scan_ps_timer = NULL;
		}
		rtw_macos_usb_quiesce();
		rtw_phl_trx_free(core->phl);
		rtw_phl_deinit(core->phl);
		core->phl = NULL;
	}
	rtw_macos_usb_detach();
	if (core->bss_lock != NULL) {
		rtw_macos_mutex_free(core->bss_lock);
		core->bss_lock = NULL;
	}
	if (core->tx_lock != NULL) {
		rtw_macos_mutex_free(core->tx_lock);
		core->tx_lock = NULL;
	}
	g_core = NULL;
}

/* --- Scan --------------------------------------------------------------------------- */

static const u8 scan_channels_2g[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };
static const u8 scan_channels_5g[] = {
	36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 120, 124, 128,
	132, 136, 140, 144, 149, 153, 157, 161, 165
};

static void scan_free(struct rtw_phl_scan_param *param)
{
	if (param == NULL)
		return;
	if (param->ch != NULL)
		rtw_macos_free(param->ch, param->ch_sz);
	rtw_macos_free(param, sizeof(*param));
}

/* Scan while connected: tell the AP to buffer our frames before each
 * departure from its channel (power-save bit set) and to send them again
 * once back (bit clear). The PHL's own null-data hook is not reached on
 * this platform, so the timing is driven from the scan callbacks. */
#define BKOP_DWELL_MS	200
#define PS_LEAD_MS	30

static void scan_announce(struct rtw_macos_core *core, bool ps)
{
	if (rtw_macos_core_send_null(core, ps) == 0)
		core->scan_null_tx++;
}

static void scan_ps_timer_fn(void *ctx)
{
	struct rtw_macos_core *core = ctx;
	u8 next = core->scan_ps_next;

	core->scan_ps_next = 0;
	if (next == 1 && core->scan_state == RTW_MACOS_SCAN_RUNNING) {
		scan_announce(core, true);
	} else if (next >= 2) {
		/* end of scan: the PHL restores the AP's channel after our
		 * completion callback; say "back" a few times so that one of
		 * them goes out on the right channel (harmless otherwise). */
		static const u32 later[] = { 0, 0, 250, 600, 0 };

		scan_announce(core, false);
		if (next < 4 && core->scan_ps_timer != NULL) {
			core->scan_ps_next = next + 1;
			rtw_macos_timer_set(core->scan_ps_timer, later[next]);
		}
	}
}

static void scan_ps_arm(struct rtw_macos_core *core, u8 next, u32 ms)
{
	if (core->scan_ps_timer == NULL)
		return;
	core->scan_ps_next = next;
	rtw_macos_timer_set(core->scan_ps_timer, ms);
}

static int scan_start_cb(void *priv, struct rtw_phl_scan_param *param)
{
	struct rtw_macos_core *core = priv;

	core->scan_state = RTW_MACOS_SCAN_RUNNING;
	if (core->scan_keep_list && !core->scan_ps_off) {
		/* still on the AP's channel: leave time for the frame to go */
		scan_announce(core, true);
		rtw_macos_sleep_ms(5);
	}
	return 0;
}

static int scan_ch_ready_cb(void *priv, struct rtw_phl_scan_param *param)
{
	struct rtw_macos_core *core = priv;

	if (param->scan_ch != NULL)
		core->cur_scan_ch = (u8)param->scan_ch->channel;
	core->scan_ch_done++;
	if (core->scan_keep_list && !core->scan_ps_off && param->scan_ch != NULL &&
	    param->scan_ch->scan_mode == BACKOP_MODE) {
		scan_announce(core, false);
		scan_ps_arm(core, 1, BKOP_DWELL_MS - PS_LEAD_MS);
	}
	return 0;
}

static int scan_issue_pbreq_cb(void *priv, struct rtw_phl_scan_param *param)
{
	return 0;	/* passive scan: no transmission */
}

/* Scan while connected: the PHL calls this before leaving the operating
 * channel (ps = true) and once back on it (ps = false). */
static u8 scan_issue_null_data_cb(void *priv, u8 ridx, bool ps)
{
	struct rtw_macos_core *core = priv;

	core->scan_null_calls++;
	if (rtw_macos_core_send_null(core, ps) != 0)
		return _SUCCESS;	/* not connected: nothing to announce */
	core->scan_null_tx++;
	return _SUCCESS;
}

/* After a scan while connected: drop the networks not heard this time. */
static void scan_prune(struct rtw_macos_core *core)
{
	u32 i, n = 0;

	rtw_macos_mutex_lock(core->bss_lock);
	for (i = 0; i < core->bss_num; i++) {
		if (core->bss[i].scan_gen != core->scan_count &&
		    memcmp(core->bss[i].bssid, core->link_bss.bssid, 6) != 0)
			continue;
		if (n != i)
			core->bss[n] = core->bss[i];
		n++;
	}
	core->bss_num = n;
	rtw_macos_mutex_unlock(core->bss_lock);
}

static int scan_complete_cb(void *priv, struct rtw_phl_scan_param *param)
{
	struct rtw_macos_core *core = priv;

	core->scan_time_ms = param->total_scan_time;
	core->scan_result = param->result;
	core->scan_param = NULL;
	if (core->scan_keep_list) {
		/* back on the AP's channel once the PHL restored it */
		if (!core->scan_ps_off)
			scan_ps_arm(core, 2, 100);
		if (param->result == SCAN_REQ_COMPLETE)
			scan_prune(core);
	}
	core->scan_keep_list = 0;
	core->scan_count++;
	core->scan_state = RTW_MACOS_SCAN_DONE;
	scan_free(param);
	return 0;
}

static struct rtw_phl_scan_ops scan_ops = {
	.scan_start = scan_start_cb,
	.scan_ch_ready = scan_ch_ready_cb,
	.scan_complete = scan_complete_cb,
	.scan_issue_pbreq = scan_issue_pbreq_cb,
	.scan_issue_null_data = scan_issue_null_data_cb,
};

bool rtw_macos_core_set_country(struct rtw_macos_core *core, const char cc[2])
{
	char c[2] = { cc[0], cc[1] };

	if (core->phl == NULL || core->step != RTW_MACOS_CORE_READY)
		return false;
	if (!rtw_phl_regulation_set_country(core->phl, c, REGU_RSN_MANUAL))
		return false;
	core->country[0] = c[0];
	core->country[1] = c[1];
	core->country[2] = '\0';
	return true;
}

void rtw_macos_core_regulation(struct rtw_macos_core *core, uint8_t *domain,
			       char country[3])
{
	struct rtw_regulation_info info;

	*domain = 0xff;
	memcpy(country, core->country, 3);
	if (core->phl == NULL)
		return;
	memset(&info, 0, sizeof(info));
	if (rtw_phl_query_regulation_info(core->phl, &info))
		*domain = info.domain_code;
}

/* Channel allowed in the current regulatory domain (all if none set). */
static bool scan_ch_allowed(struct rtw_macos_core *core, enum band_type band,
			    u8 ch)
{
	struct rtw_regulation_info info;

	memset(&info, 0, sizeof(info));
	if (!rtw_phl_query_regulation_info(core->phl, &info) ||
	    !rtw_phl_valid_regulation_domain(info.domain_code))
		return true;
	return rtw_phl_regulation_valid_channel(core->phl, band, ch, 0);
}

u32 rtw_macos_core_scan(struct rtw_macos_core *core)
{
	struct rtw_phl_scan_param *param;
	u32 n2 = sizeof(scan_channels_2g), n5 = sizeof(scan_channels_5g);
	u32 i, n = 0;

	if (core->phl == NULL || core->wrole == NULL ||
	    core->step != RTW_MACOS_CORE_READY)
		return RTW_PHL_STATUS_FAILURE;
	if (core->scan_state == RTW_MACOS_SCAN_RUNNING ||
	    core->scan_state == RTW_MACOS_SCAN_QUEUED)
		return RTW_PHL_STATUS_SUCCESS;

	param = rtw_macos_malloc(sizeof(*param));
	if (param == NULL)
		return RTW_PHL_STATUS_RESOURCE;
	param->ch_sz = sizeof(struct phl_scan_channel) * (n2 + n5 + 1);
	param->ch = rtw_macos_malloc(param->ch_sz);
	if (param->ch == NULL) {
		scan_free(param);
		return RTW_PHL_STATUS_RESOURCE;
	}

	for (i = 0; i < n2; i++) {
		if (!scan_ch_allowed(core, BAND_ON_24G, scan_channels_2g[i]))
			continue;
		param->ch[n].channel = scan_channels_2g[i];
		param->ch[n].bw = CHANNEL_WIDTH_20;
		param->ch[n].duration = SCAN_CH_DWELL_MS;
		param->ch[n].type = RTW_PHL_SCAN_PASSIVE;
		param->ch[n].scan_mode = NORMAL_SCAN_MODE;
		n++;
	}
	for (i = 0; i < n5; i++) {
		if (!scan_ch_allowed(core, BAND_ON_5G, scan_channels_5g[i]))
			continue;
		param->ch[n].channel = scan_channels_5g[i];
		param->ch[n].bw = CHANNEL_WIDTH_20;
		param->ch[n].duration = SCAN_CH_DWELL_MS;
		param->ch[n].type = RTW_PHL_SCAN_PASSIVE;
		param->ch[n].scan_mode = NORMAL_SCAN_MODE;
		n++;
	}
	if (n == 0) {
		scan_free(param);
		return RTW_PHL_STATUS_FAILURE;
	}
	param->ch_num = (u8)n;
	param->ops = &scan_ops;
	param->priv = core;
	param->wifi_role = WROLE(core);
	param->name = "macos";

	if (core->link_state == RTW_MACOS_LINK_CONNECTED) {
		/* Connected: come back to the AP's channel every 3 channels,
		 * keep the list and prune it at the end. */
		param->back_op_mode = SCAN_BKOP_CNT;
		param->back_op_ch_cnt = 3;
		param->back_op_ch_dur_ms = BKOP_DWELL_MS;
		core->scan_keep_list = 1;
		if (core->scan_ps_timer == NULL)
			core->scan_ps_timer = rtw_macos_timer_alloc(scan_ps_timer_fn,
								    core);
	} else {
		param->back_op_mode = SCAN_BKOP_NONE;
		core->scan_keep_list = 0;
		/* New list: a network that went away must not stay listed. */
		rtw_macos_mutex_lock(core->bss_lock);
		core->bss_num = 0;
		rtw_macos_mutex_unlock(core->bss_lock);
	}

	core->scan_ch_done = 0;
	core->scan_state = RTW_MACOS_SCAN_QUEUED;
	core->scan_param = param;

	if (rtw_phl_cmd_scan_request(core->phl, param, TO_HEAD) !=
	    RTW_PHL_STATUS_SUCCESS) {
		core->scan_param = NULL;
		core->scan_state = RTW_MACOS_SCAN_FAILED;
		scan_free(param);
		return RTW_PHL_STATUS_FAILURE;
	}
	return RTW_PHL_STATUS_SUCCESS;
}

u32 rtw_macos_core_copy_bss(struct rtw_macos_core *core,
			    struct rtw_macos_bss *out, u32 max)
{
	u32 n;

	if (core->bss_lock == NULL)
		return 0;
	rtw_macos_mutex_lock(core->bss_lock);
	n = core->bss_num < max ? core->bss_num : max;
	memcpy(out, core->bss, n * sizeof(*out));
	rtw_macos_mutex_unlock(core->bss_lock);
	return n;
}

uint8_t rtw_macos_core_role_state(struct rtw_macos_core *core)
{
	struct rtw_wifi_role_t *role = core->wrole;

	return role != NULL ? (uint8_t)role->mstate : 255;
}

int rtw_macos_core_usb3_switch(struct rtw_macos_core *core)
{
	struct phl_info_t *pi = core->phl;
	u32 mode, ability;

	if (pi == NULL || core->step != RTW_MACOS_CORE_READY)
		return 0;
	mode = rtwl_hal_get_cur_usb_mode(pi->hal);
	ability = rtwl_hal_get_usb_support_ability(pi->hal);
	rtw_macos_log("USB mode %u, switch ability %u", mode, ability);
	if (mode != USB_2_0 || ability != 0x2 /* SWITCHMODE */)
		return 0;
	if (rtw_hal_force_usb_switch(pi->hal, USB_3_0) != RTW_HAL_STATUS_SUCCESS)
		return 0;
	rtw_macos_log("USB 3 switch requested: the adapter reconnects");
	return 1;
}
