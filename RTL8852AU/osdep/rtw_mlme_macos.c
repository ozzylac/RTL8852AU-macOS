//
//  rtw_mlme_macos.c
//  RTL8852AU-macOS
//
//  Step 5: connecting to a WPA2-PSK (CCMP) network.
//
//  On the PHL side, this follows the Linux driver's "no dispatcher" path
//  (CONFIG_STA_CMD_DISPR not set): rtw_hw_prepare_connect(),
//  rtw_hw_connected(), rtw_hw_add_key(), rtw_hw_disconnect().
//  On the 802.11 side, it does what the Linux core MLME and
//  wpa_supplicant do: open authentication, association, 4-way
//  handshake (IEEE 802.11-2016, 12.7.6), key installation.
//
//  Current limits: WPA2-PSK with CCMP only (no TKIP, no WPA3/SAE,
//  no mandatory PMF), 20 MHz, legacy rates (no HT/VHT element in
//  the association request).
//
//  Step 6: data traffic. Ethernet -> 802.11 (to-DS header, CCMP header
//  written here, the chip encrypts and appends the MIC) and
//  802.11 -> Ethernet (the chip decrypts, leaves CCMP header and MIC).
//  Group key renewal (2-way handshake).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#include "phl_headers.h"
#include "phl_api.h"
#include "phl_connect.h"
#include "rtw_core_macos.h"
#include "rtw_core_priv.h"
#include "rtw_wpa_crypto.h"

int random_buf(void *buf, size_t buflen);

#define WROLE(c)  ((struct rtw_wifi_role_t *)(c)->wrole)
#define APSTA(c)  ((struct rtw_phl_stainfo_t *)(c)->ap_sta)

#define CMD_TIMEOUT_MS      3000
#define AUTH_TIMEOUT_MS     300
#define ASSOC_TIMEOUT_MS    500
#define MGMT_TRIES          4
#define EAPOL_MSG1_MS       4000
#define EAPOL_MSG3_MS       3000

/* Steps done, to undo in link_teardown() */
#define LF_PREPARED     0x01
#define LF_STA_SWAPPED  0x02
#define LF_CHANCTX      0x04
#define LF_ASSOCIATED   0x08
#define LF_MEDIA        0x10
#define LF_KEYS         0x20

static u32 g_link_flags;

struct rtw_macos_core;
static void rx_block_ack(struct rtw_macos_core *core, const u8 *f, u32 len);

enum frame_kind { FRAME_MGMT, FRAME_EAPOL };

static const u8 rsn_oui[3] = { 0x00, 0x0f, 0xac };
static const u8 llc_eapol[8] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x88, 0x8e };
static const u8 llc_rfc1042[6] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00 };
static const u8 llc_bridge[6] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0xf8 };

/* How to send a frame */
enum tx_kind {
	TX_MGMT,	/* management, plaintext, low rate */
	TX_PLAIN,	/* plaintext data (EAPOL before keys), low rate */
	TX_SEC_LOW,	/* encrypted data, low rate (EAPOL, ARP, DHCP) */
	TX_SEC,		/* encrypted data */
	TX_DATA,	/* plaintext data on an open network */
};

/* --- Helpers --------------------------------------------------------------------- */

static u16 get_le16(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }
static u16 get_be16(const u8 *p) { return (u16)((p[0] << 8) | p[1]); }
static void put_le16(u8 *p, u16 v) { p[0] = v & 0xff; p[1] = v >> 8; }
static void put_be16(u8 *p, u16 v) { p[0] = v >> 8; p[1] = v & 0xff; }

static bool is_5g(struct rtw_macos_core *core)
{
	return core->link_bss.channel > 14;
}

/* 802.11n/ac: what both sides support. HT needs WMM (QoS data). 40 and
 * 80 MHz only on 5 GHz; 2.4 GHz stays at 20 MHz like most clients. */
static void link_pick_mode(struct rtw_macos_core *core, enum chan_offset *off)
{
	struct rtw_macos_bss *b = &core->link_bss;
	u16 ht_info = (u16)(b->ht_cap[0] | (b->ht_cap[1] << 8));

	core->link_qos = (b->flags & RTW_MACOS_BSS_WMM) ? 1 : 0;
	core->link_ht = (core->link_qos && (b->flags & RTW_MACOS_BSS_HT)) ? 1 : 0;
	core->link_vht = (core->link_ht && is_5g(core) &&
			  (b->flags & RTW_MACOS_BSS_VHT)) ? 1 : 0;
	core->link_he = (core->link_ht && !core->he_off && !core->he_disabled &&
			 (b->flags & RTW_MACOS_BSS_HE)) ? 1 : 0;
	core->link_bw = CHANNEL_WIDTH_20;
	core->link_nss = 1;
	core->link_sgi = 0;
	*off = CHAN_OFFSET_NO_EXT;
	if (!core->link_ht)
		return;

	core->link_nss = b->ht_cap[4] ? 2 : 1;	/* AP RX MCS 8-15 */
	if (is_5g(core) && (b->flags & RTW_MACOS_BSS_HTOP) &&
	    (ht_info & 0x0002) && (b->ht_op[1] & 0x04)) {
		u8 sec = b->ht_op[1] & 0x03;

		if (sec == 1 || sec == 3) {
			core->link_bw = CHANNEL_WIDTH_40;
			*off = sec == 1 ? CHAN_OFFSET_UPPER : CHAN_OFFSET_LOWER;
		}
	}
	if (core->link_bw == CHANNEL_WIDTH_40 && core->link_vht &&
	    (b->flags & RTW_MACOS_BSS_VHTOP) && b->vht_op[0] >= 1)
		core->link_bw = CHANNEL_WIDTH_80;
	if (core->link_bw == CHANNEL_WIDTH_80)
		core->link_sgi = (b->vht_cap[0] & 0x20) ? 1 : 0;
	else if (core->link_bw == CHANNEL_WIDTH_40)
		core->link_sgi = (ht_info & 0x0040) ? 1 : 0;
	else
		core->link_sgi = (ht_info & 0x0020) ? 1 : 0;
}

/* Live link quality: signal (dBm, 0 = unknown) and the rate the firmware
 * rate adaptation is using right now (100 kb/s units, 0 = no report yet). */
void rtw_macos_core_link_live(struct rtw_macos_core *core, int32_t *rssi_dbm,
			      uint32_t *tx_rate, uint32_t *retry_pct)
{
	/* data bits per subcarrier x coding rate, x6 (integer), MCS 0..11 */
	static const u16 k3[12] = { 3, 6, 9, 12, 18, 24, 27, 30, 36, 40, 45, 50 };
	static const u16 legacy[12] = { 10, 20, 55, 110, 60, 90, 120, 180, 240,
					360, 480, 540 };
	static const u16 nsd_vht[4] = { 52, 108, 234, 468 };
	static const u16 nsd_he[4] = { 234, 468, 980, 1960 };
	struct rtw_phl_stainfo_t *sta = APSTA(core);
	struct rtw_rate_info *rt;
	u32 mcs, nss, bw, sym, rate = 0;
	u8 r;
	u32 i;

	*rssi_dbm = 0;
	*tx_rate = 0;
	*retry_pct = 0;
	if (core->link_state != RTW_MACOS_LINK_CONNECTED || sta == NULL ||
	    sta->hal_sta == NULL)
		return;

	r = rtw_phl_get_sta_rssi(sta);
	if (r != 0 && r <= 110)
		*rssi_dbm = (int32_t)r - 110;
	if (*rssi_dbm == 0) {
		/* no data yet: last beacon from the AP */
		rtw_macos_mutex_lock(core->bss_lock);
		for (i = 0; i < core->bss_num; i++)
			if (memcmp(core->bss[i].bssid, core->link_bss.bssid, 6) == 0)
				*rssi_dbm = core->bss[i].rssi_dbm;
		rtw_macos_mutex_unlock(core->bss_lock);
	}

	rt = &sta->hal_sta->ra_info.rpt_rt_i;
	*retry_pct = sta->hal_sta->ra_info.curr_retry_ratio;
	bw = (u32)rt->bw & 3;
	switch (rt->mode) {
	case 0:		/* legacy: CCK 1..11, OFDM 6..54 */
		if (rt->mcs_ss_idx < 12)
			rate = legacy[rt->mcs_ss_idx];
		break;
	case 1:		/* HT: MCS 0..31, 8 per stream */
		mcs = rt->mcs_ss_idx & 7;
		nss = ((rt->mcs_ss_idx >> 3) & 3) + 1;
		sym = rt->gi_ltf == RTW_GILTF_SGI_4XHE08 ? 36 : 40;	/* 0.1 us */
		rate = nsd_vht[bw] * k3[mcs] * nss * 100 / (6 * sym);
		break;
	case 2:		/* VHT: stream - 1 in bits 4..6, MCS in bits 0..3 */
		mcs = rt->mcs_ss_idx & 0xf;
		nss = ((rt->mcs_ss_idx >> 4) & 7) + 1;
		sym = rt->gi_ltf == RTW_GILTF_SGI_4XHE08 ? 36 : 40;	/* 0.1 us */
		if (mcs < 10)
			rate = nsd_vht[bw] * k3[mcs] * nss * 100 / (6 * sym);
		break;
	case 3:		/* HE: symbol 12.8 us + GI 0.8 / 1.6 / 3.2 */
		mcs = rt->mcs_ss_idx & 0xf;
		nss = ((rt->mcs_ss_idx >> 4) & 7) + 1;
		sym = rt->gi_ltf == RTW_GILTF_LGI_4XHE32 ? 160 :
		      (rt->gi_ltf == RTW_GILTF_2XHE16 ||
		       rt->gi_ltf == RTW_GILTF_1XHE16) ? 144 : 136;
		if (mcs < 12)
			rate = nsd_he[bw] * k3[mcs] * nss * 100 / (6 * sym);
		break;
	}
	*tx_rate = rate;
}

uint32_t rtw_macos_core_link_rate(struct rtw_macos_core *core)
{
	/* 1 stream, long GI / short GI */
	static const u16 ht20[2] = { 65, 72 }, ht40[2] = { 135, 150 };
	static const u16 vht20[2] = { 78, 87 }, vht40[2] = { 180, 200 };
	static const u16 vht80[2] = { 390, 433 };
	u32 sgi = core->link_sgi ? 1 : 0, nss = core->link_nss ? core->link_nss : 1;

	/* HE: 2 streams max here, MCS 11, 0.8 us GI */
	static const u16 he20 = 143, he40 = 287, he80 = 600;

	if (core->link_state != RTW_MACOS_LINK_CONNECTED)
		return 0;
	if (core->link_he) {
		if (core->link_bw == CHANNEL_WIDTH_80)
			return he80 * nss;
		if (core->link_bw == CHANNEL_WIDTH_40)
			return he40 * nss;
		return he20 * nss;
	}
	if (core->link_vht) {
		if (core->link_bw == CHANNEL_WIDTH_80)
			return vht80[sgi] * nss;
		if (core->link_bw == CHANNEL_WIDTH_40)
			return vht40[sgi] * nss;
		return vht20[sgi] * nss;
	}
	if (core->link_ht)
		return (core->link_bw == CHANNEL_WIDTH_40 ? ht40[sgi] : ht20[sgi]) * nss;
	return 54;
}

const char *rtw_macos_core_link_mode(struct rtw_macos_core *core)
{
	if (core->link_he)
		return "802.11ax";
	if (core->link_vht)
		return "802.11ac";
	if (core->link_ht)
		return "802.11n";
	return "802.11a/g";
}

static void link_set_state(struct rtw_macos_core *core, u32 state)
{
	core->link_state = state;
	rtw_macos_log("connect: state %u", state);
}

/* --- Mailboxes: RX (tasklet) -> connect thread ---------------------------------- */

static void mbox_put(struct rtw_macos_core *core, enum frame_kind kind,
		     const u8 *data, u32 len)
{
	if (core->bss_lock == NULL || core->link_evt == NULL)
		return;
	if (len > RTW_MACOS_FRAME_MAX)
		len = RTW_MACOS_FRAME_MAX;

	rtw_macos_mutex_lock(core->bss_lock);
	if (kind == FRAME_MGMT) {
		memcpy(core->mgmt_rx, data, len);
		core->mgmt_rx_len = len;
	} else {
		memcpy(core->eapol_rx, data, len);
		core->eapol_rx_len = len;
	}
	rtw_macos_mutex_unlock(core->bss_lock);
	rtw_macos_event_set(core->link_evt);
}

static u32 mbox_take(struct rtw_macos_core *core, enum frame_kind kind, u8 *out)
{
	u32 n;

	rtw_macos_mutex_lock(core->bss_lock);
	if (kind == FRAME_MGMT) {
		n = core->mgmt_rx_len;
		memcpy(out, core->mgmt_rx, n);
		core->mgmt_rx_len = 0;
	} else {
		n = core->eapol_rx_len;
		memcpy(out, core->eapol_rx, n);
		core->eapol_rx_len = 0;
	}
	rtw_macos_mutex_unlock(core->bss_lock);
	return n;
}

static void mbox_clear(struct rtw_macos_core *core)
{
	rtw_macos_mutex_lock(core->bss_lock);
	core->mgmt_rx_len = 0;
	core->eapol_rx_len = 0;
	rtw_macos_mutex_unlock(core->bss_lock);
}

/* Waits for a frame; 0 on timeout or aborted connection. */
static u32 wait_frame(struct rtw_macos_core *core, enum frame_kind kind,
		      u8 *out, u32 timeout_ms)
{
	u64 end = rtw_macos_time_us() + (u64)timeout_ms * 1000;

	for (;;) {
		u32 n = mbox_take(core, kind, out);
		u64 now;

		if (n != 0)
			return n;
		if (core->link_abort)
			return 0;
		now = rtw_macos_time_us();
		if (now >= end)
			return 0;
		rtw_macos_event_wait(core->link_evt,
				     (u32)((end - now) / 1000) + 1 > 100 ?
				     100 : (u32)((end - now) / 1000) + 1);
	}
}

/* EAPOL message received once connected: for rtw_macos_core_service(). */
static void gkey_put(struct rtw_macos_core *core, const u8 *data, u32 len)
{
	if (core->bss_lock == NULL || len > RTW_MACOS_FRAME_MAX)
		return;
	rtw_macos_mutex_lock(core->bss_lock);
	memcpy(core->gkey_rx, data, len);
	core->gkey_rx_len = len;
	rtw_macos_mutex_unlock(core->bss_lock);
	if (core->key_fn != NULL)
		core->key_fn(core->cb_ctx);
}

/* --- Receive (called by core_rx_process) ------------------------------------------ */

/* A-MSDU subframe: DA (6) SA (6) length (2, big endian) then LLC/SNAP +
 * type + payload, padded to 4 bytes except the last one. */
static void rx_amsdu(struct rtw_macos_core *core, const u8 *p, u32 len)
{
	core->rx_amsdu++;
	while (len >= 14 + 8) {
		u32 sub = get_be16(p + 12);
		const u8 *llc = p + 14;
		u32 step;

		if (sub < 8 || 14 + sub > len)
			break;
		if ((memcmp(llc, llc_rfc1042, 6) == 0 ||
		     memcmp(llc, llc_bridge, 6) == 0) &&
		    memcmp(p + 6, core->mac_addr, 6) != 0) {
			if (llc[6] == 0x88 && llc[7] == 0x8e) {
				core->link_eapol_rx++;
				gkey_put(core, llc + 8, sub - 8);
			} else if (core->rx_eth_fn != NULL) {
				core->data_rx++;
				core->rx_eth_fn(core->cb_ctx, p, p + 6, llc + 6, sub - 6);
			} else {
				core->data_rx_drop++;
			}
		}
		step = (14 + sub + 3) & ~3u;
		if (step >= len)
			break;
		p += step;
		len -= step;
	}
}

void rtw_mlme_rx(struct rtw_macos_core *core, const u8 *frame, u32 len)
{
	u8 type, subtype;
	u32 st = core->link_state;

	if (len < 24 || st < RTW_MACOS_LINK_AUTH || st > RTW_MACOS_LINK_CONNECTED)
		return;
	/* Only what comes from the AP and is addressed to us (or broadcast). */
	if (memcmp(frame + 10, core->link_bss.bssid, 6) != 0)
		return;

	type = (frame[0] >> 2) & 3;
	subtype = frame[0] >> 4;

	if (type == 0) {
		if (memcmp(frame + 4, core->mac_addr, 6) != 0)
			return;
		switch (subtype) {
		case 11:	/* authentication */
		case 1:		/* association response */
		case 3:		/* reassociation response */
			mbox_put(core, FRAME_MGMT, frame, len);
			break;
		case 13:	/* action */
			if (len >= 26 && frame[24] == 3 &&
			    st == RTW_MACOS_LINK_CONNECTED && core->link_ht)
				rx_block_ack(core, frame, len);
			break;
		case 12:	/* deauthentication */
		case 10:	/* disassociation */
			if (len >= 26) {
				core->link_status = get_le16(frame + 24);
				core->link_error = RTW_MACOS_LERR_DEAUTH;
				core->link_abort = 1;
				rtw_macos_log("connect: %s received, reason %u",
					      subtype == 12 ? "deauthentication"
					      : "disassociation", core->link_status);
				if (core->link_evt != NULL)
					rtw_macos_event_set(core->link_evt);
			}
			break;
		default:
			break;
		}
		return;
	}

	if (type == 2) {
		u32 hdr = 24;
		bool fromds = (frame[1] & 0x02) != 0;
		bool protected = (frame[1] & 0x40) != 0;

		if (!fromds)
			return;
		if (subtype & 0x08) {		/* QoS */
			hdr += 2;
			if (frame[1] & 0x80)	/* HT Control */
				hdr += 4;
		}
		if (subtype & 0x04)		/* frame without data */
			return;
		core->link_rx_data++;

		if (protected) {
			/* The chip decrypts but leaves the CCMP header (8 bytes)
			 * in front and the MIC (8 bytes) at the end. */
			const u8 *llc = frame + hdr + 8;
			u32 n;

			if (len < hdr + 8 + 8 + 8)
				return;
			if ((subtype & 0x08) && (frame[24] & 0x80)) {
				/* A-MSDU: several Ethernet-like subframes */
				core->link_rx_decrypted++;
				if (st == RTW_MACOS_LINK_CONNECTED)
					rx_amsdu(core, frame + hdr + 8, len - hdr - 8 - 8);
				return;
			}
			if (memcmp(llc, llc_rfc1042, 6) != 0 &&
			    memcmp(llc, llc_bridge, 6) != 0)
				return;
			core->link_rx_decrypted++;
			if (st != RTW_MACOS_LINK_CONNECTED)
				return;
			n = len - hdr - 8 - 8 - 6;	/* type + payload */

			if (llc[6] == 0x88 && llc[7] == 0x8e) {
				/* encrypted EAPOL: new group key */
				core->link_eapol_rx++;
				gkey_put(core, llc + 8, n - 2);
				return;
			}
			/* fromDS: A1 = destination, A3 = source. Ignore our own
			 * broadcasts echoed back by the AP. */
			if (memcmp(frame + 16, core->mac_addr, 6) == 0)
				return;
			if (core->rx_eth_fn != NULL) {
				core->data_rx++;
				core->rx_eth_fn(core->cb_ctx, frame + 4, frame + 16,
						llc + 6, n);
			} else {
				core->data_rx_drop++;
			}
			return;
		}
		if (core->link_open) {
			/* open network: plaintext data */
			const u8 *llc = frame + hdr;

			if (st != RTW_MACOS_LINK_CONNECTED || len < hdr + 8)
				return;
			if ((subtype & 0x08) && (frame[24] & 0x80)) {
				rx_amsdu(core, frame + hdr, len - hdr);
				return;
			}
			if (memcmp(llc, llc_rfc1042, 6) != 0 &&
			    memcmp(llc, llc_bridge, 6) != 0)
				return;
			if (memcmp(frame + 16, core->mac_addr, 6) == 0)
				return;
			if (core->rx_eth_fn != NULL) {
				core->data_rx++;
				core->rx_eth_fn(core->cb_ctx, frame + 4, frame + 16,
						llc + 6, len - hdr - 6);
			} else {
				core->data_rx_drop++;
			}
			return;
		}
		if (len >= hdr + 8 + 4 && memcmp(frame + hdr, llc_eapol, 8) == 0) {
			core->link_eapol_rx++;
			if (st == RTW_MACOS_LINK_CONNECTED)
				gkey_put(core, frame + hdr + 8, len - hdr - 8);
			else
				mbox_put(core, FRAME_EAPOL, frame + hdr + 8, len - hdr - 8);
		}
	}
}

/* --- Transmit ------------------------------------------------------------------- */

struct link_txblk {
	struct rtw_xmit_req req;
	struct rtw_pkt_buf_list pkt;
	u8 data[];
};

enum rtw_phl_status rtw_mlme_tx_recycle(struct rtw_xmit_req *txreq)
{
	if (txreq != NULL && txreq->os_priv != NULL)
		rtw_macos_free(txreq->os_priv, 0);
	return RTW_PHL_STATUS_SUCCESS;
}

/* frame: 24-byte 802.11 header + body; the sequence number (and, for an
 * encrypted frame, the PN of the CCMP header following the header) is
 * written here, under tx_lock so the AP receives them in order. */
static int link_tx(struct rtw_macos_core *core, u8 *frame, u32 len,
		   enum tx_kind kind)
{
	struct rtw_phl_stainfo_t *sta = APSTA(core);
	struct link_txblk *blk;
	struct rtw_t_meta_data *md;
	bool sec = kind == TX_SEC || kind == TX_SEC_LOW;
	bool low = kind != TX_SEC && kind != TX_DATA;
	bool qos = (frame[0] & 0x8c) == 0x88;	/* QoS data: 2 more bytes */
	u32 hdr = qos ? 26 : 24;
	u16 seq;

	if (sta == NULL || core->phl == NULL || core->tx_lock == NULL)
		return -1;
	if (len < hdr || (sec && len < hdr + 8))
		return -1;

	blk = rtw_macos_malloc(sizeof(*blk) + len);
	if (blk == NULL)
		return -1;

	blk->req.os_priv = blk;
	blk->req.treq_type = RTW_PHL_TREQ_TYPE_NORMAL;
	blk->req.pkt_cnt = 1;
	blk->req.pkt_list = (u8 *)&blk->pkt;
	blk->req.total_len = len;
	blk->pkt.vir_addr = blk->data;
	blk->pkt.length = (u16)len;

	/* fill_txreq_mdata() from the Linux core */
	md = &blk->req.mdata;
	md->type = kind == TX_MGMT ? RTW_PHL_PKT_TYPE_MGNT : RTW_PHL_PKT_TYPE_DATA;
	md->macid = sta->macid;
	md->wdinfo_en = 1;
	md->hdr_len = (u8)hdr;
	md->hw_seq_mode = 0;
	md->hw_aes_iv = 0;
	md->ampdu_en = 0;
	md->bk = 1;
	md->data_rty_lowest_rate = is_5g(core) ? RTW_DATA_RATE_OFDM6
					       : RTW_DATA_RATE_CCK1;
	md->f_bw = CHANNEL_WIDTH_20;
	md->tid = kind == TX_MGMT ? RTW_PHL_RING_CAT_MGNT : 0;
	if (low) {
		/* management, EAPOL, ARP, DHCP: lowest rate, 20 MHz */
		md->userate_sel = 1;
		md->f_rate = is_5g(core) ? RTW_DATA_RATE_OFDM6 : RTW_DATA_RATE_CCK1;
	} else {
		/* data: the firmware rate adaptation picks the rate */
		md->userate_sel = 0;
		md->f_rate = RTW_DATA_RATE_OFDM54;
		md->f_bw = core->link_bw;
		if (qos && core->tx_agg) {
			md->ampdu_en = 1;
			md->bk = 0;
			md->ampdu_density = core->tx_agg_density;
			md->max_agg_num = 0x3f;
		}
	}
	md->dis_data_rate_fb = 0;
	/* mc/bc refer to A1 (the AP): always unicast here. */
	md->mc = 0;
	md->bc = 0;
	md->band = 0;
	md->dma_ch = 0;
	if (sec) {
		md->sec_hw_enc = 1;
		md->sec_type = RTW_ENC_CCMP;
		md->sec_cam_idx = rtw_phl_get_sec_cam_idx(core->phl, sta, 0,
							  RTW_SEC_KEY_UNICAST);
	} else {
		md->sec_hw_enc = 0;
		md->sec_type = RTW_ENC_NONE;
	}

	rtw_macos_mutex_lock(core->tx_lock);
	/* TID 0 has its own sequence space: with block ack, gaps would
	 * stall the AP's reorder buffer. */
	if (qos) {
		seq = core->tx_seq_qos;
		core->tx_seq_qos = (seq + 1) & 0xfff;
	} else {
		seq = core->tx_seq;
		core->tx_seq = (seq + 1) & 0xfff;
	}
	put_le16(frame + 22, (u16)(seq << 4));
	md->sw_seq = seq;
	if (sec) {
		/* CCMP header: PN0 PN1 0 (ExtIV | keyid 0) PN2..PN5 */
		u64 pn = ++core->tx_pn;
		u8 *iv = frame + hdr;

		frame[1] |= 0x40;		/* Protected */
		iv[0] = (u8)pn;
		iv[1] = (u8)(pn >> 8);
		iv[2] = 0;
		iv[3] = 0x20;
		iv[4] = (u8)(pn >> 16);
		iv[5] = (u8)(pn >> 24);
		iv[6] = (u8)(pn >> 32);
		iv[7] = (u8)(pn >> 40);
	}
	memcpy(blk->data, frame, len);
	if (rtw_phl_add_tx_req(core->phl, &blk->req) != RTW_PHL_STATUS_SUCCESS) {
		rtw_macos_mutex_unlock(core->tx_lock);
		rtw_macos_free(blk, 0);
		return -1;
	}
	rtw_macos_mutex_unlock(core->tx_lock);
	rtw_phl_tx_req_notify(core->phl);
	core->link_tx_frames++;
	return 0;
}

/* Null data frame: tells the AP we leave the channel (ps = 1, it buffers
 * our frames) or that we are back (ps = 0). */
int rtw_macos_core_send_null(struct rtw_macos_core *core, bool ps)
{
	u8 f[24];

	if (core->link_state != RTW_MACOS_LINK_CONNECTED)
		return -1;
	memset(f, 0, sizeof(f));
	f[0] = 0x48;				/* data, null */
	f[1] = 0x01 | (ps ? 0x10 : 0);		/* to DS, power management */
	memcpy(f + 4, core->link_bss.bssid, 6);
	memcpy(f + 10, core->mac_addr, 6);
	memcpy(f + 16, core->link_bss.bssid, 6);
	return link_tx(core, f, sizeof(f), TX_PLAIN);
}

static u32 mgmt_header(struct rtw_macos_core *core, u8 *f, u8 fc0)
{
	memset(f, 0, 24);
	f[0] = fc0;
	memcpy(f + 4, core->link_bss.bssid, 6);
	memcpy(f + 10, core->mac_addr, 6);
	memcpy(f + 16, core->link_bss.bssid, 6);
	return 24;
}

static int send_auth(struct rtw_macos_core *core)
{
	u8 f[30];
	u32 n = mgmt_header(core, f, 0xb0);

	put_le16(f + n, 0);	/* open system */
	put_le16(f + n + 2, 1);	/* sequence 1 */
	put_le16(f + n + 4, 0);
	return link_tx(core, f, n + 6, TX_MGMT);
}

static int send_deauth(struct rtw_macos_core *core, u16 reason)
{
	u8 f[26];
	u32 n = mgmt_header(core, f, 0xc0);

	put_le16(f + n, reason);
	return link_tx(core, f, n + 2, TX_MGMT);
}

static int send_assoc(struct rtw_macos_core *core)
{
	struct rtw_macos_bss *b = &core->link_bss;
	u8 f[24 + 4 + 34 + 10 + 6 + 24 + 28 + 14 + 9 + 24];
	u32 n = mgmt_header(core, f, 0x00);
	u16 cap = (core->link_open ? 0x0001 : 0x0011) |	/* ESS, Privacy */
		  (b->capability & 0x0420);		/* short preamble/slot */
	u32 nrates = b->rates_len, n1;

	put_le16(f + n, cap);
	put_le16(f + n + 2, 10);			/* listen interval */
	n += 4;

	f[n++] = 0;
	f[n++] = b->ssid_len;
	memcpy(f + n, b->ssid, b->ssid_len);
	n += b->ssid_len;

	n1 = nrates > 8 ? 8 : nrates;
	f[n++] = 1;
	f[n++] = (u8)n1;
	memcpy(f + n, b->rates, n1);
	n += n1;
	if (nrates > 8) {
		f[n++] = 50;
		f[n++] = (u8)(nrates - 8);
		memcpy(f + n, b->rates + 8, nrates - 8);
		n += nrates - 8;
	}

	memcpy(f + n, core->rsn_ie, core->rsn_ie_len);
	n += core->rsn_ie_len;

	if (core->link_ht) {
		/* HT Capabilities: SM power save off, short GI 20 (and 40 MHz
		 * + short GI 40 on 5 GHz), A-MPDU up to 64 KB with no spacing,
		 * MCS 0-15 (2 streams). No LDPC, STBC or beamforming. */
		u16 ht = 0x000c | 0x0020;

		if (is_5g(core))
			ht |= 0x0002 | 0x0040;
		f[n++] = 45;
		f[n++] = 26;
		memset(f + n, 0, 26);
		put_le16(f + n, ht);
		f[n + 2] = 0x03;
		f[n + 3] = 0xff;
		f[n + 4] = 0xff;
		f[n + 3 + 12] = 0x01;		/* TX MCS set defined */
		n += 26;
	}
	if (core->link_vht) {
		/* VHT Capabilities: 80 MHz, short GI 80, A-MPDU exponent 7,
		 * MCS 0-9 on 2 streams. */
		u32 vht = 0x00000020 | (7u << 23);

		f[n++] = 191;
		f[n++] = 12;
		f[n] = (u8)vht;
		f[n + 1] = (u8)(vht >> 8);
		f[n + 2] = (u8)(vht >> 16);
		f[n + 3] = (u8)(vht >> 24);
		put_le16(f + n + 4, 0xfffa);	/* RX MCS map */
		put_le16(f + n + 6, 0);
		put_le16(f + n + 8, 0xfffa);	/* TX MCS map */
		put_le16(f + n + 10, 0);
		n += 12;
	}
	if (core->link_he) {
		/* HE Capabilities: no optional MAC feature; PHY: 40/80 MHz on
		 * 5 GHz, LDPC, nominal packet padding 16 us (no PPE
		 * thresholds); MCS 0-11 on 2 streams. */
		f[n++] = 255;
		f[n++] = 22;
		f[n++] = 35;
		memset(f + n, 0, 21);
		f[n + 6] = is_5g(core) ? 0x04 : 0x00;	/* B1-B7 width set */
		f[n + 7] = 0x20;			/* B13 LDPC */
		f[n + 15] = 0x80;			/* B78-79 padding 16 us */
		put_le16(f + n + 17, 0xfffa);		/* RX MCS <= 80 MHz */
		put_le16(f + n + 19, 0xfffa);		/* TX MCS <= 80 MHz */
		n += 21;
	}
	if (core->link_qos) {
		static const u8 wmm[9] = { 221, 7, 0x00, 0x50, 0xf2, 0x02, 0x00,
					   0x01, 0x00 };
		memcpy(f + n, wmm, sizeof(wmm));
		n += sizeof(wmm);
	}

	return link_tx(core, f, n, TX_MGMT);
}

/* --- Block ack (IEEE 802.11-2016, 10.24) -------------------------------------- */

#define BA_WINDOW	64

static int send_addba_req(struct rtw_macos_core *core)
{
	u8 f[24 + 9];
	u32 n = mgmt_header(core, f, 0xd0);

	f[n++] = 3;			/* category: block ack */
	f[n++] = 0;			/* ADDBA request */
	f[n++] = 1;			/* dialog token */
	put_le16(f + n, (u16)((1 << 1) | (0 << 2) | (BA_WINDOW << 6)));
	put_le16(f + n + 2, 0);		/* no timeout */
	put_le16(f + n + 4, (u16)(core->tx_seq_qos << 4));
	n += 6;
	return link_tx(core, f, n, TX_MGMT);
}

static int send_addba_resp(struct rtw_macos_core *core, u8 token, u16 status,
			   u8 tid, u16 win, u16 timeout)
{
	u8 f[24 + 9];
	u32 n = mgmt_header(core, f, 0xd0);

	f[n++] = 3;
	f[n++] = 1;			/* ADDBA response */
	f[n++] = token;
	put_le16(f + n, status);
	put_le16(f + n + 2, (u16)((1 << 1) | ((tid & 0xf) << 2) | (win << 6)));
	put_le16(f + n + 4, timeout);
	n += 6;
	return link_tx(core, f, n, TX_MGMT);
}

/* Block ack action frames from the AP. ADDBA requests need PHL calls that
 * may block: they go to rtw_macos_core_service(). */
static void rx_block_ack(struct rtw_macos_core *core, const u8 *f, u32 len)
{
	u8 action = f[25];

	if (action == 0 && len >= 33) {
		if (core->bss_lock == NULL)
			return;
		rtw_macos_mutex_lock(core->bss_lock);
		memcpy(core->addba_rx, f + 26, 7);
		core->addba_rx_len = 7;
		rtw_macos_mutex_unlock(core->bss_lock);
		if (core->key_fn != NULL)
			core->key_fn(core->cb_ctx);
	} else if (action == 1 && len >= 33) {
		u16 status = get_le16(f + 27);
		u16 param = get_le16(f + 29);

		if (((param >> 2) & 0xf) == 0) {
			core->tx_agg = status == 0 ? 1 : 0;
			rtw_macos_log("block ack: TX aggregation %s (status %u, window %u)",
				      status == 0 ? "on" : "refused", status,
				      (param >> 6) & 0x3ff);
		}
	} else if (action == 2 && len >= 30) {
		u16 param = get_le16(f + 26);
		u8 tid = (param >> 12) & 0xf;

		if (param & 0x0800) {
			/* the AP stops sending aggregates to us */
			if (tid < 16 && (core->rx_ba_tids & (1u << tid))) {
				core->rx_delba_tids |= (u16)(1u << tid);
				if (core->key_fn != NULL)
					core->key_fn(core->cb_ctx);
			}
		} else if (tid == 0) {
			core->tx_agg = 0;
		}
		rtw_macos_log("block ack: DELBA tid %u", tid);
	}
}

static int send_eapol(struct rtw_macos_core *core, const u8 *eapol, u32 len)
{
	u8 f[24 + 8 + 8 + 160];
	bool sec = (g_link_flags & LF_KEYS) != 0;
	u32 n;

	if (len > 160)
		return -1;
	memset(f, 0, 24 + 8);
	f[0] = 0x08;			/* data */
	f[1] = 0x01;			/* to DS */
	memcpy(f + 4, core->link_bss.bssid, 6);
	memcpy(f + 10, core->mac_addr, 6);
	memcpy(f + 16, core->link_bss.bssid, 6);
	n = sec ? 24 + 8 : 24;		/* room for the CCMP header */
	memcpy(f + n, llc_eapol, 8);
	n += 8;
	memcpy(f + n, eapol, len);
	n += len;
	return link_tx(core, f, n, sec ? TX_SEC_LOW : TX_PLAIN);
}

/* --- Step 6: Ethernet -> 802.11 ----------------------------------------------- */

int rtw_macos_core_tx_eth(struct rtw_macos_core *core, const u8 *eth, u32 len)
{
	u8 *f;
	u32 n, plen, hdr, iv;
	u16 type;
	enum tx_kind kind;
	int rc;

	if (core->link_state != RTW_MACOS_LINK_CONNECTED ||
	    !(core->link_open || (g_link_flags & LF_KEYS)) ||
	    len < 14 || len > 14 + 2304) {
		core->data_tx_drop++;
		return -1;
	}
	type = get_be16(eth + 12);
	if (type < 0x0600) {		/* 802.3 frame with length field: not handled */
		core->data_tx_drop++;
		return -1;
	}
	plen = len - 14;
	kind = core->link_open ? TX_DATA : TX_SEC;

	/* Header 24 (+ 2 for QoS) + CCMP 8 (not on open networks) +
	 * LLC/SNAP 8 + payload */
	hdr = core->link_qos ? 26 : 24;
	iv = core->link_open ? 0 : 8;
	f = rtw_macos_malloc(hdr + iv + 8 + plen);
	if (f == NULL) {
		core->data_tx_drop++;
		return -1;
	}
	memset(f, 0, hdr + iv);
	f[0] = core->link_qos ? 0x88 : 0x08;	/* (QoS) data */
	f[1] = 0x01;			/* to DS */
	memcpy(f + 4, core->link_bss.bssid, 6);	/* A1: the AP */
	memcpy(f + 10, core->mac_addr, 6);	/* A2: us */
	memcpy(f + 16, eth, 6);			/* A3: destination */
	/* QoS control: TID 0 (best effort), normal ack */
	n = hdr + iv;
	memcpy(f + n, llc_rfc1042, 6);
	memcpy(f + n + 6, eth + 12, 2);
	n += 8;
	memcpy(f + n, eth + 14, plen);
	n += plen;

	/* Like Linux: EAPOL, ARP and DHCP at the most robust rate */
	if (type == 0x888e || type == 0x0806)
		kind = core->link_open ? TX_PLAIN : TX_SEC_LOW;
	else if (type == 0x0800 && plen >= 20 + 8 && eth[14 + 9] == 17) {
		u32 ihl = (eth[14] & 0x0f) * 4;
		if (plen >= ihl + 4) {
			u16 sport = get_be16(eth + 14 + ihl);
			u16 dport = get_be16(eth + 14 + ihl + 2);
			if ((sport == 68 && dport == 67) || (sport == 67 && dport == 68))
				kind = core->link_open ? TX_PLAIN : TX_SEC_LOW;
		}
	}

	rc = link_tx(core, f, n, kind);
	rtw_macos_free(f, 0);
	if (rc != 0) {
		core->data_tx_drop++;
		return -1;
	}
	core->data_tx++;
	return 0;
}

/* --- Network selection ---------------------------------------------------------- */

static bool find_bss(struct rtw_macos_core *core, const char *ssid, u8 ssid_len,
		     bool open)
{
	bool found = false;
	int best = -1000;
	u32 i;

	rtw_macos_mutex_lock(core->bss_lock);
	for (i = 0; i < core->bss_num; i++) {
		struct rtw_macos_bss *b = &core->bss[i];
		int rssi = b->rssi_dbm != 0 ? b->rssi_dbm : -100;

		if (b->ssid_len != ssid_len || memcmp(b->ssid, ssid, ssid_len) != 0)
			continue;
		if (b->rates_len == 0 || b->channel == 0)
			continue;
		if (open ? rtw_macos_bss_security(b) != RTW_MACOS_SEC_OPEN
			 : b->rsn_len == 0)
			continue;
		if (core->want_bssid_set &&
		    memcmp(b->bssid, core->want_bssid, 6) != 0)
			continue;
		/* 5 GHz is faster and less crowded: prefer it as long as its
		 * signal stays decent. */
		if (b->channel > 14 && rssi > -72)
			rssi += 10;
		if (rssi > best) {
			best = rssi;
			core->link_bss = *b;
			found = true;
		}
	}
	rtw_macos_mutex_unlock(core->bss_lock);
	return found;
}

/* The AP must offer: CCMP group, CCMP pairwise, PSK AKM, PMF not required. */
static bool check_rsn(const u8 *ie, u32 ie_len)
{
	const u8 *p = ie + 2, *end = ie + ie_len;
	u16 cnt, i;
	bool ccmp = false, psk = false;

	if (ie_len < 2 + 2 + 4 || ie[0] != 48 || get_le16(p) != 1)
		return false;
	p += 2;
	if (memcmp(p, rsn_oui, 3) != 0 || p[3] != 4)	/* groupe */
		return false;
	p += 4;

	if (p + 2 > end)
		return false;
	cnt = get_le16(p);
	p += 2;
	for (i = 0; i < cnt; i++, p += 4) {
		if (p + 4 > end)
			return false;
		if (memcmp(p, rsn_oui, 3) == 0 && p[3] == 4)
			ccmp = true;
	}

	if (p + 2 > end)
		return false;
	cnt = get_le16(p);
	p += 2;
	for (i = 0; i < cnt; i++, p += 4) {
		if (p + 4 > end)
			return false;
		if (memcmp(p, rsn_oui, 3) == 0 && p[3] == 2)
			psk = true;
	}

	if (p + 2 <= end && (get_le16(p) & 0x0040))	/* MFPR */
		return false;
	return ccmp && psk;
}

/* Hidden network: beacons carry an empty (or zeroed) SSID. Pick the
 * strongest one with the right security that was not tried yet, and give
 * it the SSID the user typed: the AP accepts the association only if the
 * name matches. */
#define HIDDEN_TRIES 4

static bool bss_is_hidden(const struct rtw_macos_bss *b)
{
	u8 i;

	for (i = 0; i < b->ssid_len; i++)
		if (b->ssid[i] != 0)
			return false;
	return true;
}

static bool find_hidden(struct rtw_macos_core *core, const char *ssid,
			u8 ssid_len, bool open, u8 tried[][6], u32 ntried)
{
	int best = -1000;
	bool found = false;
	u32 i, j;

	rtw_macos_mutex_lock(core->bss_lock);
	for (i = 0; i < core->bss_num; i++) {
		struct rtw_macos_bss *b = &core->bss[i];
		int rssi = b->rssi_dbm != 0 ? b->rssi_dbm : -100;

		if (!bss_is_hidden(b) || b->rates_len == 0 || b->channel == 0)
			continue;
		if (open ? rtw_macos_bss_security(b) != RTW_MACOS_SEC_OPEN
			 : rtw_macos_bss_security(b) != RTW_MACOS_SEC_WPA2_PSK)
			continue;
		for (j = 0; j < ntried; j++)
			if (memcmp(tried[j], b->bssid, 6) == 0)
				break;
		if (j < ntried)
			continue;
		if (rssi > best) {
			best = rssi;
			core->link_bss = *b;
			found = true;
		}
	}
	rtw_macos_mutex_unlock(core->bss_lock);
	if (found) {
		memset(core->link_bss.ssid, 0, sizeof(core->link_bss.ssid));
		memcpy(core->link_bss.ssid, ssid, ssid_len);
		core->link_bss.ssid_len = ssid_len;
	}
	return found;
}

int rtw_macos_bss_security(const struct rtw_macos_bss *b)
{
	if (b->rsn_len != 0)
		return check_rsn(b->rsn, b->rsn_len) ? RTW_MACOS_SEC_WPA2_PSK
						     : RTW_MACOS_SEC_OTHER;
	return (b->capability & 0x0010) ? RTW_MACOS_SEC_OTHER : RTW_MACOS_SEC_OPEN;
}

static void build_rsn_ie(struct rtw_macos_core *core)
{
	static const u8 ie[22] = {
		48, 20, 1, 0,
		0x00, 0x0f, 0xac, 4,		/* group CCMP */
		1, 0, 0x00, 0x0f, 0xac, 4,	/* pairwise CCMP */
		1, 0, 0x00, 0x0f, 0xac, 2,	/* AKM PSK */
		0, 0				/* capabilities */
	};

	memcpy(core->rsn_ie, ie, sizeof(ie));
	core->rsn_ie_len = sizeof(ie);
}

/* --- PHL: prepare, connect, keys, disconnect ---------------------------------- */

static enum rtw_phl_status link_prepare(struct rtw_macos_core *core)
{
	struct rtw_wifi_role_t *role = WROLE(core);
	struct rtw_phl_stainfo_t *self, *sta = NULL;
	enum rtw_phl_status st;
	u8 ch = core->link_bss.channel;
	enum channel_width bw;
	enum chan_offset off;

	link_pick_mode(core, &off);
	bw = (enum channel_width)core->link_bw;

	/* rtw_hw_prepare_connect() */
	st = rtw_phl_connect_prepare(core->phl, role, core->link_bss.bssid);
	if (st != RTW_PHL_STATUS_SUCCESS)
		return st;
	g_link_flags |= LF_PREPARED;

	/* The "self" station is replaced by the AP's (macid 0). */
	self = rtw_phl_get_stainfo_self(core->phl, role);
	if (self != NULL) {
		st = rtw_phl_cmd_alloc_stainfo(core->phl, &self, role->mac_addr,
					       role, false, false,
					       PHL_CMD_WAIT, CMD_TIMEOUT_MS);
		if (st != RTW_PHL_STATUS_SUCCESS)
			return st;
	}
	g_link_flags |= LF_STA_SWAPPED;
	st = rtw_phl_cmd_alloc_stainfo(core->phl, &sta, core->link_bss.bssid,
				       role, true, false,
				       PHL_CMD_WAIT, CMD_TIMEOUT_MS);
	if (st != RTW_PHL_STATUS_SUCCESS || sta == NULL)
		return st != RTW_PHL_STATUS_SUCCESS ? st : RTW_PHL_STATUS_FAILURE;
	core->ap_sta = sta;

	if (!rtw_phl_chanctx_add(core->phl, role, &ch, &bw, &off))
		return RTW_PHL_STATUS_FAILURE;
	g_link_flags |= LF_CHANCTX;
	core->link_bw = (u8)bw;
	rtw_macos_log("connect: %s, channel %u, %u MHz, %u stream(s)",
		      rtw_macos_core_link_mode(core), ch, 20u << bw, core->link_nss);

	role->chandef.band = ch > 14 ? BAND_ON_5G : BAND_ON_24G;
	role->chandef.chan = ch;
	role->chandef.bw = bw;
	role->chandef.offset = off;
	role->chandef.center_ch = rtw_phl_get_center_ch(ch, bw, off);
	sta->chandef = role->chandef;

	return rtw_phl_cmd_set_ch_bw(role, &role->chandef, false,
				     PHL_CMD_WAIT, CMD_TIMEOUT_MS);
}

/* rtw_joinbss_update_stainfo() + rtw_hw_connected() */
static enum rtw_phl_status link_connected(struct rtw_macos_core *core)
{
	struct rtw_phl_stainfo_t *sta = APSTA(core);
	struct rtw_macos_bss *b = &core->link_bss;
	enum rtw_phl_status st;
	bool cck = false;
	u32 i;

	for (i = 0; i < b->rates_len; i++) {
		u8 r = b->rates[i] & 0x7f;
		if (r == 2 || r == 4 || r == 11 || r == 22)
			cck = true;
	}

	sta->aid = core->link_aid;
	if (is_5g(core))
		sta->wmode = WLAN_MD_11A;
	else
		sta->wmode = cck ? WLAN_MD_11BG : WLAN_MD_11G;
	sta->chandef = WROLE(core)->chandef;
	sta->asoc_cap.bcn_interval = b->bcn_interval ? b->bcn_interval : 100;
	sta->asoc_cap.short_slot = (b->capability & 0x0400) ? 1 : 0;
	sta->asoc_cap.preamble = (b->capability & 0x0020) ? 1 : 0;
	memset(sta->asoc_cap.supported_rates, 0, 12);
	memcpy(sta->asoc_cap.supported_rates, b->rates, b->rates_len);

	/* asoc_cap holds the AP's RX capabilities: what we may send it
	 * (update_phl_sta_cap_ht/vht() in the Linux core). */
	if (core->link_ht) {
		u16 ht = (u16)(b->ht_cap[0] | (b->ht_cap[1] << 8));

		sta->wmode |= WLAN_MD_11N;
		sta->asoc_cap.num_ampdu = 0xff;
		sta->asoc_cap.ampdu_density = (b->ht_cap[2] >> 2) & 0x07;
		sta->asoc_cap.ampdu_len_exp = b->ht_cap[2] & 0x03;
		sta->asoc_cap.amsdu_in_ampdu = 0;
		sta->asoc_cap.max_amsdu_len = (ht >> 11) & 1;
		sta->asoc_cap.sm_ps = 3;
		sta->asoc_cap.sgi_20 = (ht & 0x0020) ? 1 : 0;
		sta->asoc_cap.sgi_40 = (ht & 0x0040) ? 1 : 0;
		sta->asoc_cap.ht_ldpc = 0;
		sta->asoc_cap.stbc_ht_rx = 0;
		memset(sta->asoc_cap.ht_rx_mcs, 0, 4);
		sta->asoc_cap.ht_rx_mcs[0] = b->ht_cap[3];
		sta->asoc_cap.ht_rx_mcs[1] = b->ht_cap[4];
		sta->asoc_cap.nss_rx = core->link_nss;
		sta->asoc_cap.nss_tx = core->link_nss;
		core->tx_agg_density = sta->asoc_cap.ampdu_density;
	}
	if (core->link_vht) {
		u32 vht = (u32)b->vht_cap[0] | ((u32)b->vht_cap[1] << 8) |
			  ((u32)b->vht_cap[2] << 16) | ((u32)b->vht_cap[3] << 24);
		u16 map = get_le16(b->vht_cap + 4) | 0xfff0;	/* 2 streams max */
		u8 exp = (vht >> 23) & 0x07;

		sta->wmode |= WLAN_MD_11AC;
		sta->asoc_cap.sgi_80 = (vht & 0x20) ? 1 : 0;
		sta->asoc_cap.vht_ldpc = 0;
		sta->asoc_cap.stbc_vht_rx = 0;
		if (sta->asoc_cap.ampdu_len_exp < exp)
			sta->asoc_cap.ampdu_len_exp = exp;
		put_le16(sta->asoc_cap.vht_rx_mcs, map);
		if ((map & 0x000c) == 0x000c)
			core->link_nss = 1;
		sta->asoc_cap.nss_rx = core->link_nss;
		sta->asoc_cap.nss_tx = core->link_nss;
	}

	if (core->link_he) {
		const u8 *phy = b->he_cap + 6;
		u16 rx = get_le16(b->he_cap + 17) | 0xfff0;	/* 2 streams max */
		u16 tx = get_le16(b->he_cap + 19) | 0xfff0;

		sta->wmode |= WLAN_MD_11AX;
		sta->asoc_cap.he_ldpc = (phy[1] & 0x20) ? 1 : 0;
		sta->asoc_cap.stbc_he_rx = 0;
		sta->asoc_cap.er_su = 0;
		sta->asoc_cap.dcm_max_const_rx = 0;
		sta->asoc_cap.dcm_max_const_tx = 0;
		/* 4x HE-LTF + 3.2 us and 2x HE-LTF + 1.6 us are mandatory;
		 * 1x HE-LTF + 0.8 us (B14) and 4x HE-LTF + 0.8 us (B58). */
		sta->asoc_cap.ltf_gi = BIT(0) | BIT(2) |
				       ((phy[1] & 0x40) ? BIT(5) : 0) |
				       ((phy[7] & 0x04) ? BIT(1) : 0);
		memset(sta->asoc_cap.he_rx_mcs, 0xff, sizeof(sta->asoc_cap.he_rx_mcs));
		memset(sta->asoc_cap.he_tx_mcs, 0xff, sizeof(sta->asoc_cap.he_tx_mcs));
		put_le16(sta->asoc_cap.he_rx_mcs, rx);
		put_le16(sta->asoc_cap.he_tx_mcs, tx);
		if ((rx & 0x000c) == 0x000c)
			core->link_nss = 1;
		sta->asoc_cap.nss_rx = core->link_nss;
		sta->asoc_cap.nss_tx = core->link_nss;
	}

	st = rtw_phl_cmd_update_media_status(core->phl, sta, sta->mac_addr, true,
					     PHL_CMD_WAIT, CMD_TIMEOUT_MS);
	if (st != RTW_PHL_STATUS_SUCCESS)
		return st;
	g_link_flags |= LF_MEDIA;

	return rtw_phl_connected(core->phl, WROLE(core), sta);
}

/* rtw_hw_add_key(): PTK (unicast, index 0) then GTK (group). */
static enum rtw_phl_status link_install_keys(struct rtw_macos_core *core)
{
	struct rtw_phl_stainfo_t *sta = APSTA(core);
	struct phl_sec_param_h crypt;
	enum rtw_phl_status st;
	u8 sec_mode = rtw_phl_trans_sec_mode(RTW_ENC_CCMP, RTW_ENC_CCMP);

	if (sec_mode != sta->sec_mode) {
		st = rtw_phl_cmd_change_stainfo(core->phl, sta, STA_CHG_SEC_MODE,
						&sec_mode, sizeof(sec_mode),
						PHL_CMD_WAIT, CMD_TIMEOUT_MS);
		if (st != RTW_PHL_STATUS_SUCCESS)
			return st;
	}

	memset(&crypt, 0, sizeof(crypt));
	crypt.keyid = 0;
	crypt.key_type = 0;
	crypt.enc_type = RTW_ENC_CCMP;
	crypt.key_len = 16;
	rtw_phl_cmd_del_key(core->phl, sta, &crypt, PHL_CMD_WAIT, CMD_TIMEOUT_MS);
	st = rtw_phl_cmd_add_key(core->phl, sta, &crypt, core->ptk + 32,
				 PHL_CMD_WAIT, CMD_TIMEOUT_MS);
	if (st != RTW_PHL_STATUS_SUCCESS)
		return st;
	g_link_flags |= LF_KEYS;

	crypt.keyid = core->gtk_idx;
	crypt.key_type = 1;
	rtw_phl_cmd_del_key(core->phl, sta, &crypt, PHL_CMD_WAIT, CMD_TIMEOUT_MS);
	return rtw_phl_cmd_add_key(core->phl, sta, &crypt, core->gtk,
				   PHL_CMD_WAIT, CMD_TIMEOUT_MS);
}

/* rtw_hw_disconnect() / rtw_hw_connect_abort(), in reverse order. */
static void link_teardown(struct rtw_macos_core *core, bool say_goodbye)
{
	struct rtw_wifi_role_t *role = WROLE(core);
	struct rtw_phl_stainfo_t *sta = APSTA(core);
	struct phl_sec_param_h crypt;

	if (core->phl == NULL || role == NULL)
		return;

	if (say_goodbye && (g_link_flags & LF_ASSOCIATED) && sta != NULL) {
		send_deauth(core, 3);	/* station is leaving */
		rtw_macos_sleep_ms(20);
	}

	if ((g_link_flags & LF_KEYS) && sta != NULL) {
		memset(&crypt, 0, sizeof(crypt));
		crypt.keyid = 0;
		crypt.key_type = 0;
		rtw_phl_cmd_del_key(core->phl, sta, &crypt, PHL_CMD_WAIT, CMD_TIMEOUT_MS);
		crypt.keyid = core->gtk_idx;
		crypt.key_type = 1;
		rtw_phl_cmd_del_key(core->phl, sta, &crypt, PHL_CMD_WAIT, CMD_TIMEOUT_MS);
	}

	if (sta != NULL && core->rx_ba_tids != 0) {
		u16 tid;

		for (tid = 0; tid < 16; tid++)
			if (core->rx_ba_tids & (1u << tid))
				rtw_phl_stop_rx_ba_session(core->phl, sta, tid);
	}
	core->rx_ba_tids = 0;
	core->rx_delba_tids = 0;
	core->addba_rx_len = 0;
	core->tx_agg = 0;

	if (sta != NULL)
		rtw_phl_cmd_update_media_status(core->phl, sta, NULL, false,
						PHL_CMD_WAIT, CMD_TIMEOUT_MS);

	if (g_link_flags & LF_PREPARED)
		rtw_phl_disconnect(core->phl, role);

	if (g_link_flags & LF_CHANCTX)
		rtw_phl_chanctx_del(core->phl, role, NULL);

	if (g_link_flags & LF_STA_SWAPPED) {
		struct rtw_phl_stainfo_t *self = NULL;

		if (sta != NULL)
			rtw_phl_cmd_alloc_stainfo(core->phl, &sta, sta->mac_addr,
						  role, false, false,
						  PHL_CMD_WAIT, CMD_TIMEOUT_MS);
		/* rtw_init_self_stainfo() */
		rtw_phl_cmd_alloc_stainfo(core->phl, &self, role->mac_addr, role,
					  true, false, PHL_CMD_WAIT, CMD_TIMEOUT_MS);
	}

	core->ap_sta = NULL;
	g_link_flags = 0;
	memset(core->pmk, 0, sizeof(core->pmk));
	memset(core->ptk, 0, sizeof(core->ptk));
	memset(core->gtk, 0, sizeof(core->gtk));
}

/* --- 4-way handshake ----------------------------------------------------------- */

/* Offsets in an EAPOL-Key frame (from the EAPOL version byte) */
#define EK_INFO     5
#define EK_KEYLEN   7
#define EK_REPLAY   9
#define EK_NONCE    17
#define EK_MIC      81
#define EK_DATALEN  97
#define EK_DATA     99

#define KI_VERSION  0x0007
#define KI_PAIRWISE 0x0008
#define KI_INSTALL  0x0040
#define KI_ACK      0x0080
#define KI_MIC      0x0100
#define KI_SECURE   0x0200
#define KI_ENCDATA  0x1000

static bool eapol_key_ok(const u8 *e, u32 len)
{
	if (len < EK_DATA || e[1] != 3 || e[4] != 2)
		return false;
	if ((u32)get_be16(e + 2) + 4 > len)
		return false;
	return (u32)get_be16(e + EK_DATALEN) + EK_DATA <= len;
}

static void eapol_mic(const u8 *kck, u8 *e, u32 len, u8 mic[16])
{
	u8 full[20];

	memset(e + EK_MIC, 0, 16);
	rtw_wpa_hmac_sha1(kck, 16, e, len, full);
	memcpy(mic, full, 16);
}

static void derive_ptk(struct rtw_macos_core *core, const u8 *anonce,
		       const u8 *snonce)
{
	u8 data[6 + 6 + 32 + 32];
	const u8 *aa = core->link_bss.bssid, *spa = core->mac_addr;

	if (memcmp(aa, spa, 6) < 0) {
		memcpy(data, aa, 6);
		memcpy(data + 6, spa, 6);
	} else {
		memcpy(data, spa, 6);
		memcpy(data + 6, aa, 6);
	}
	if (memcmp(anonce, snonce, 32) < 0) {
		memcpy(data + 12, anonce, 32);
		memcpy(data + 44, snonce, 32);
	} else {
		memcpy(data + 12, snonce, 32);
		memcpy(data + 44, anonce, 32);
	}
	rtw_wpa_prf_sha1(core->pmk, 32, "Pairwise key expansion",
			 data, sizeof(data), core->ptk, sizeof(core->ptk));
	memset(data, 0, sizeof(data));
}

/* Message 2 (and 4 if nonce == NULL) */
static int send_msg24(struct rtw_macos_core *core, u8 version,
		      const u8 *replay, const u8 *snonce, bool msg4)
{
	u8 e[EK_DATA + 24];
	u32 dlen = msg4 ? 0 : core->rsn_ie_len;
	u32 len = EK_DATA + dlen;
	u16 info = (version & KI_VERSION) | KI_PAIRWISE | KI_MIC;
	u8 mic[16];

	if (msg4)
		info |= KI_SECURE;

	memset(e, 0, sizeof(e));
	e[0] = core->eapol_version ? core->eapol_version : 1;
	e[1] = 3;
	put_be16(e + 2, (u16)(len - 4));
	e[4] = 2;
	put_be16(e + EK_INFO, info);
	put_be16(e + EK_KEYLEN, 0);
	memcpy(e + EK_REPLAY, replay, 8);
	if (!msg4)
		memcpy(e + EK_NONCE, snonce, 32);
	put_be16(e + EK_DATALEN, (u16)dlen);
	if (dlen)
		memcpy(e + EK_DATA, core->rsn_ie, dlen);

	eapol_mic(core->ptk, e, len, mic);
	memcpy(e + EK_MIC, mic, 16);
	return send_eapol(core, e, len);
}

/* Looks for the group key (KDE 00-0F-AC:1) in the decrypted data. */
static bool parse_gtk(struct rtw_macos_core *core, const u8 *d, u32 len)
{
	u32 pos = 0;

	while (pos + 2 <= len) {
		u8 id = d[pos], l = d[pos + 1];

		if (id == 0xdd && l == 0)	/* bourrage */
			break;
		if (pos + 2 + l > len)
			break;
		if (id == 0xdd && l >= 6 + 16 && memcmp(d + pos + 2, rsn_oui, 3) == 0 &&
		    d[pos + 5] == 1) {
			u32 glen = l - 6;

			if (glen > sizeof(core->gtk))
				return false;
			core->gtk_idx = d[pos + 6] & 0x03;
			core->gtk_len = (u8)glen;
			memcpy(core->gtk, d + pos + 8, glen);
			return true;
		}
		pos += 2 + l;
	}
	return false;
}

static u32 do_handshake(struct rtw_macos_core *core)
{
	u8 e[RTW_MACOS_FRAME_MAX];
	u8 anonce[32], snonce[32], replay[8], mic[16], plain[RTW_MACOS_FRAME_MAX];
	u32 len;
	u16 info, version;
	bool have_msg1 = false;
	u64 end;

	random_buf(snonce, sizeof(snonce));

	/* Message 1 : ANonce */
	end = rtw_macos_time_us() + (u64)EAPOL_MSG1_MS * 1000;
	for (;;) {
		u64 now = rtw_macos_time_us();

		if (now >= end)
			return RTW_MACOS_LERR_EAPOL_TIMEOUT;
		len = wait_frame(core, FRAME_EAPOL, e, (u32)((end - now) / 1000) + 1);
		if (core->link_abort)
			return core->link_error ? core->link_error : RTW_MACOS_LERR_ABORTED;
		if (len == 0 || !eapol_key_ok(e, len))
			continue;
		info = get_be16(e + EK_INFO);

		if ((info & (KI_ACK | KI_PAIRWISE)) == (KI_ACK | KI_PAIRWISE) &&
		    !(info & KI_MIC)) {
			/* Message 1 (possibly repeated) */
			version = info & KI_VERSION;
			if (version != 2)
				return RTW_MACOS_LERR_UNSUPPORTED;
			core->eapol_version = e[0];
			memcpy(anonce, e + EK_NONCE, 32);
			memcpy(replay, e + EK_REPLAY, 8);
			derive_ptk(core, anonce, snonce);
			have_msg1 = true;
			if (send_msg24(core, (u8)version, replay, snonce, false) != 0)
				return RTW_MACOS_LERR_TX;
			end = rtw_macos_time_us() + (u64)EAPOL_MSG3_MS * 1000;
			continue;
		}

		if (have_msg1 &&
		    (info & (KI_ACK | KI_PAIRWISE | KI_MIC | KI_INSTALL)) ==
		    (KI_ACK | KI_PAIRWISE | KI_MIC | KI_INSTALL)) {
			u8 rx_mic[16];
			u32 dlen = get_be16(e + EK_DATALEN);

			/* Message 3 */
			if (memcmp(e + EK_NONCE, anonce, 32) != 0)
				continue;
			if (memcmp(e + EK_REPLAY, replay, 8) < 0)
				continue;
			memcpy(rx_mic, e + EK_MIC, 16);
			eapol_mic(core->ptk, e, len, mic);
			if (memcmp(rx_mic, mic, 16) != 0)
				return RTW_MACOS_LERR_BAD_MIC;
			memcpy(replay, e + EK_REPLAY, 8);

			if (!(info & KI_ENCDATA) || dlen < 24 || (dlen % 8) != 0 ||
			    dlen - 8 > sizeof(plain))
				return RTW_MACOS_LERR_BAD_KEYDATA;
			if (rtw_wpa_aes_unwrap(core->ptk + 16, dlen / 8 - 1,
					       e + EK_DATA, plain) != 0)
				return RTW_MACOS_LERR_BAD_KEYDATA;
			if (!parse_gtk(core, plain, dlen - 8))
				return RTW_MACOS_LERR_BAD_KEYDATA;
			memset(plain, 0, sizeof(plain));

			memcpy(core->key_replay, replay, 8);

			/* Message 4, then key installation */
			if (send_msg24(core, (u8)(info & KI_VERSION), replay, NULL, true) != 0)
				return RTW_MACOS_LERR_TX;
			rtw_macos_sleep_ms(30);
			if (link_install_keys(core) != RTW_PHL_STATUS_SUCCESS)
				return RTW_MACOS_LERR_KEY_INSTALL;
			return RTW_MACOS_LERR_NONE;
		}
	}
}

/* --- Authentication and association -------------------------------------------- */

static u32 do_auth(struct rtw_macos_core *core)
{
	u8 f[RTW_MACOS_FRAME_MAX];
	int i;

	for (i = 0; i < MGMT_TRIES; i++) {
		u32 len;

		if (send_auth(core) != 0)
			return RTW_MACOS_LERR_TX;
		len = wait_frame(core, FRAME_MGMT, f, AUTH_TIMEOUT_MS);
		if (core->link_abort)
			return core->link_error ? core->link_error : RTW_MACOS_LERR_ABORTED;
		if (len < 30 || (f[0] >> 4) != 11)
			continue;
		if (get_le16(f + 24) != 0 || get_le16(f + 26) != 2)
			continue;
		core->link_status = get_le16(f + 28);
		return core->link_status == 0 ? RTW_MACOS_LERR_NONE
					       : RTW_MACOS_LERR_AUTH_REFUSED;
	}
	return RTW_MACOS_LERR_AUTH_TIMEOUT;
}

static u32 do_assoc(struct rtw_macos_core *core)
{
	u8 f[RTW_MACOS_FRAME_MAX];
	int i;

	for (i = 0; i < MGMT_TRIES; i++) {
		u32 len;

		if (send_assoc(core) != 0)
			return RTW_MACOS_LERR_TX;
		len = wait_frame(core, FRAME_MGMT, f, ASSOC_TIMEOUT_MS);
		if (core->link_abort)
			return core->link_error ? core->link_error : RTW_MACOS_LERR_ABORTED;
		if (len < 30 || ((f[0] >> 4) != 1 && (f[0] >> 4) != 3))
			continue;
		core->link_status = get_le16(f + 26);
		if (core->link_status != 0)
			return RTW_MACOS_LERR_ASSOC_REFUSED;
		core->link_aid = get_le16(f + 28) & 0x3fff;
		return RTW_MACOS_LERR_NONE;
	}
	return RTW_MACOS_LERR_ASSOC_TIMEOUT;
}

/* --- API ------------------------------------------------------------------------ */

static u32 link_fail(struct rtw_macos_core *core, u32 err)
{
	if (core->link_error == RTW_MACOS_LERR_NONE || err != RTW_MACOS_LERR_ABORTED)
		core->link_error = err;
	rtw_macos_log("connect: failed in state %u, error %u, code %u",
		      core->link_state, core->link_error, core->link_status);
	link_teardown(core, true);
	link_set_state(core, RTW_MACOS_LINK_FAILED);
	return RTW_PHL_STATUS_FAILURE;
}

u32 rtw_macos_core_connect(struct rtw_macos_core *core, const char *ssid,
			   u8 ssid_len, const u8 pmk[32])
{
	enum rtw_phl_status st;
	u32 err;
	int i;
	bool open, hidden = false;
	u8 tried[HIDDEN_TRIES][6];
	u8 pmk_keep[32];
	u32 ntried = 0;

	if (core->phl == NULL || core->wrole == NULL ||
	    core->step != RTW_MACOS_CORE_READY || ssid_len == 0 || ssid_len > 32)
		return RTW_PHL_STATUS_FAILURE;

	if (core->link_evt == NULL)
		core->link_evt = rtw_macos_event_alloc();
	if (core->link_evt == NULL)
		return RTW_PHL_STATUS_RESOURCE;

	if (g_link_flags != 0)
		rtw_macos_core_disconnect(core);

	core->link_abort = 0;
	core->link_error = RTW_MACOS_LERR_NONE;
	core->link_status = 0;
	core->link_aid = 0;
	core->link_tx_frames = 0;
	core->link_eapol_rx = 0;
	core->link_rx_data = 0;
	core->link_rx_decrypted = 0;
	core->tx_pn = 0;
	memset(core->key_replay, 0, sizeof(core->key_replay));
	rtw_macos_mutex_lock(core->bss_lock);
	core->gkey_rx_len = 0;
	rtw_macos_mutex_unlock(core->bss_lock);
	memset(&core->link_bss, 0, sizeof(core->link_bss));
	core->he_off = 0;
	core->roam_scan_count = 0;
	open = pmk == NULL;
	core->link_open = open ? 1 : 0;
	if (open)
		memset(core->pmk, 0, 32);
	else
		memcpy(core->pmk, pmk, 32);
	mbox_clear(core);

	/* 1. Find the network (scan if not seen yet). A running scan keeps
	 * switching channels: wait for it to finish. */
	link_set_state(core, RTW_MACOS_LINK_SEARCH);
	for (i = 0; i < 900 && !core->link_abort; i++) {
		if (core->scan_state != RTW_MACOS_SCAN_RUNNING &&
		    core->scan_state != RTW_MACOS_SCAN_QUEUED)
			break;
		rtw_macos_sleep_ms(100);
	}
	/* Roaming to a given AP: if it is no longer listed, any AP will do. */
	if (core->want_bssid_set && !find_bss(core, ssid, ssid_len, open))
		core->want_bssid_set = 0;
	if (!find_bss(core, ssid, ssid_len, open)) {
		rtw_macos_core_scan(core);
		for (i = 0; i < 900 && !core->link_abort; i++) {
			if (core->scan_state == RTW_MACOS_SCAN_DONE ||
			    core->scan_state == RTW_MACOS_SCAN_FAILED)
				break;
			rtw_macos_sleep_ms(100);
		}
		if (!find_bss(core, ssid, ssid_len, open)) {
			if (!core->link_abort &&
			    find_hidden(core, ssid, ssid_len, open, tried, 0)) {
				hidden = true;
			} else {
				core->link_error = core->link_abort
					? RTW_MACOS_LERR_ABORTED
					: RTW_MACOS_LERR_NOT_FOUND;
				link_set_state(core, RTW_MACOS_LINK_FAILED);
				memset(core->pmk, 0, sizeof(core->pmk));
				return RTW_PHL_STATUS_FAILURE;
			}
		}
	}
	if (open) {
		core->rsn_ie_len = 0;
	} else if (!check_rsn(core->link_bss.rsn, core->link_bss.rsn_len)) {
		core->link_error = RTW_MACOS_LERR_UNSUPPORTED;
		link_set_state(core, RTW_MACOS_LINK_FAILED);
		memset(core->pmk, 0, sizeof(core->pmk));
		return RTW_PHL_STATUS_FAILURE;
	} else {
		build_rsn_ie(core);
	}

	for (;;) {
		/* 2. AP station and channel */
		link_set_state(core, RTW_MACOS_LINK_PREPARE);
		st = link_prepare(core);
		if (st != RTW_PHL_STATUS_SUCCESS) {
			core->link_status = (u16)st;
			return link_fail(core, RTW_MACOS_LERR_PHL);
		}

		/* 3. Open authentication */
		link_set_state(core, RTW_MACOS_LINK_AUTH);
		err = do_auth(core);

		/* 4. Association */
		if (err == RTW_MACOS_LERR_NONE) {
			link_set_state(core, RTW_MACOS_LINK_ASSOC);
			err = do_assoc(core);
		}
		if (err == RTW_MACOS_LERR_NONE)
			break;

		/* 802.11ax refused by the AP: same AP again in 802.11ac. */
		if (core->link_he && !core->he_off && !core->link_abort &&
		    (err == RTW_MACOS_LERR_ASSOC_REFUSED ||
		     err == RTW_MACOS_LERR_ASSOC_TIMEOUT)) {
			rtw_macos_log("connect: 802.11ax refused (error %u), "
				      "again without it", err);
			core->he_off = 1;
			memcpy(pmk_keep, core->pmk, sizeof(pmk_keep));
			link_teardown(core, true);
			memcpy(core->pmk, pmk_keep, sizeof(pmk_keep));
			memset(pmk_keep, 0, sizeof(pmk_keep));
			core->link_status = 0;
			continue;
		}

		/* Hidden network: wrong AP (other name)? Try the next one. */
		if (!hidden || core->link_abort || ntried + 1 >= HIDDEN_TRIES)
			return link_fail(core, err);
		rtw_macos_log("connect: hidden %02x:%02x:%02x:%02x:%02x:%02x "
			      "refused (error %u), next",
			      core->link_bss.bssid[0], core->link_bss.bssid[1],
			      core->link_bss.bssid[2], core->link_bss.bssid[3],
			      core->link_bss.bssid[4], core->link_bss.bssid[5], err);
		memcpy(tried[ntried++], core->link_bss.bssid, 6);
		/* teardown wipes the PMK: keep it for the next AP */
		memcpy(pmk_keep, core->pmk, sizeof(pmk_keep));
		link_teardown(core, true);
		memcpy(core->pmk, pmk_keep, sizeof(pmk_keep));
		memset(pmk_keep, 0, sizeof(pmk_keep));
		core->link_status = 0;
		if (!find_hidden(core, ssid, ssid_len, open, tried, ntried))
			return link_fail(core, err);
	}
	g_link_flags |= LF_ASSOCIATED;

	st = link_connected(core);
	if (st != RTW_PHL_STATUS_SUCCESS) {
		core->link_status = (u16)st;
		return link_fail(core, RTW_MACOS_LERR_PHL);
	}

	/* 5. Keys */
	if (!open) {
		link_set_state(core, RTW_MACOS_LINK_HANDSHAKE);
		err = do_handshake(core);
		if (err != RTW_MACOS_LERR_NONE)
			return link_fail(core, err);
	}

	memset(core->pmk, 0, sizeof(core->pmk));
	core->want_bssid_set = 0;
	core->link_up_us = rtw_macos_time_us();
	core->roam_last_us = 0;
	memset(core->roam_bssid, 0, 6);
	link_set_state(core, RTW_MACOS_LINK_CONNECTED);
	/* Ask the AP for block ack on TID 0 so our data goes out in A-MPDUs. */
	if (core->link_ht)
		send_addba_req(core);
	return RTW_PHL_STATUS_SUCCESS;
}

/* --- Group key renewal (IEEE 802.11-2016, 12.7.7) ------------------------------ */

static enum rtw_phl_status install_gtk(struct rtw_macos_core *core)
{
	struct phl_sec_param_h crypt;

	memset(&crypt, 0, sizeof(crypt));
	crypt.keyid = core->gtk_idx;
	crypt.key_type = 1;
	crypt.enc_type = RTW_ENC_CCMP;
	crypt.key_len = 16;
	rtw_phl_cmd_del_key(core->phl, APSTA(core), &crypt, PHL_CMD_WAIT,
			    CMD_TIMEOUT_MS);
	return rtw_phl_cmd_add_key(core->phl, APSTA(core), &crypt, core->gtk,
				   PHL_CMD_WAIT, CMD_TIMEOUT_MS);
}

/* ADDBA requests and DELBA from the AP (RX aggregation), thread context. */
static void service_block_ack(struct rtw_macos_core *core)
{
	struct rtw_phl_stainfo_t *sta = APSTA(core);
	u8 req[7];
	u32 len;
	u16 stop, tid;

	rtw_macos_mutex_lock(core->bss_lock);
	len = core->addba_rx_len;
	memcpy(req, core->addba_rx, sizeof(req));
	core->addba_rx_len = 0;
	stop = core->rx_delba_tids;
	core->rx_delba_tids = 0;
	rtw_macos_mutex_unlock(core->bss_lock);

	if (core->link_state != RTW_MACOS_LINK_CONNECTED || sta == NULL ||
	    !core->link_ht)
		return;

	for (tid = 0; tid < 16; tid++) {
		if ((stop & (1u << tid)) && (core->rx_ba_tids & (1u << tid))) {
			rtw_phl_stop_rx_ba_session(core->phl, sta, tid);
			core->rx_ba_tids &= (u16)~(1u << tid);
		}
	}

	if (len == 7) {
		u8 token = req[0];
		u16 param = get_le16(req + 1);
		u16 timeout = get_le16(req + 3);
		u16 ssn = get_le16(req + 5) >> 4;
		u16 win = (param >> 6) & 0x3ff;
		u16 status = 37;		/* request declined */

		tid = (param >> 2) & 0xf;
		if (win == 0 || win > BA_WINDOW)
			win = BA_WINDOW;
		/* immediate block ack only (bit 1) */
		if (tid < 8 && (param & 0x0002) &&
		    rtw_phl_start_rx_ba_session(core->phl, sta, token, timeout, ssn,
						0, tid, win) == RTW_PHL_STATUS_SUCCESS) {
			status = 0;
			core->rx_ba_tids |= (u16)(1u << tid);
		}
		send_addba_resp(core, token, status, (u8)tid, win, timeout);
		rtw_macos_log("block ack: RX tid %u, window %u, status %u", tid, win,
			      status);
	}
}

void rtw_macos_core_service(struct rtw_macos_core *core)
{
	u8 e[RTW_MACOS_FRAME_MAX], plain[RTW_MACOS_FRAME_MAX];
	u8 rx_mic[16], mic[16], r[EK_DATA];
	u32 len, dlen;
	u16 info;

	if (core->bss_lock == NULL)
		return;
	service_block_ack(core);
	rtw_macos_mutex_lock(core->bss_lock);
	len = core->gkey_rx_len;
	memcpy(e, core->gkey_rx, len);
	core->gkey_rx_len = 0;
	rtw_macos_mutex_unlock(core->bss_lock);

	if (len == 0 || core->link_state != RTW_MACOS_LINK_CONNECTED ||
	    !(g_link_flags & LF_KEYS) || !eapol_key_ok(e, len))
		return;
	info = get_be16(e + EK_INFO);
	/* Group handshake message 1: ACK + MIC + Secure, not Pairwise */
	if ((info & (KI_PAIRWISE | KI_ACK | KI_MIC)) != (KI_ACK | KI_MIC)) {
		rtw_macos_log("eapol: message ignored (info 0x%04x)", info);
		return;
	}
	if (memcmp(e + EK_REPLAY, core->key_replay, 8) <= 0) {
		rtw_macos_log("eapol: replayed counter, ignored");
		return;
	}
	memcpy(rx_mic, e + EK_MIC, 16);
	eapol_mic(core->ptk, e, len, mic);
	if (memcmp(rx_mic, mic, 16) != 0) {
		rtw_macos_log("eapol: bad MIC, ignored");
		return;
	}
	dlen = get_be16(e + EK_DATALEN);
	if (!(info & KI_ENCDATA) || dlen < 24 || (dlen % 8) != 0 ||
	    dlen - 8 > sizeof(plain) ||
	    rtw_wpa_aes_unwrap(core->ptk + 16, dlen / 8 - 1, e + EK_DATA, plain) != 0 ||
	    !parse_gtk(core, plain, dlen - 8)) {
		memset(plain, 0, sizeof(plain));
		rtw_macos_log("eapol: unreadable group key");
		return;
	}
	memset(plain, 0, sizeof(plain));
	memcpy(core->key_replay, e + EK_REPLAY, 8);

	/* Message 2: same counter, MIC, no data */
	memset(r, 0, sizeof(r));
	r[0] = core->eapol_version ? core->eapol_version : 1;
	r[1] = 3;
	put_be16(r + 2, EK_DATA - 4);
	r[4] = 2;
	put_be16(r + EK_INFO, (u16)((info & KI_VERSION) | KI_MIC | KI_SECURE));
	memcpy(r + EK_REPLAY, core->key_replay, 8);
	eapol_mic(core->ptk, r, EK_DATA, mic);
	memcpy(r + EK_MIC, mic, 16);
	if (send_eapol(core, r, EK_DATA) != 0)
		rtw_macos_log("eapol: could not send message 2");

	if (install_gtk(core) == RTW_PHL_STATUS_SUCCESS) {
		core->gtk_rekeys++;
		rtw_macos_log("group key renewed (index %u)", core->gtk_idx);
	} else {
		rtw_macos_log("group key: could not install");
	}
}

void rtw_macos_core_abort_connect(struct rtw_macos_core *core)
{
	core->link_abort = 1;
	if (core->link_error == RTW_MACOS_LERR_NONE)
		core->link_error = RTW_MACOS_LERR_ABORTED;
	if (core->link_evt != NULL)
		rtw_macos_event_set(core->link_evt);
}

/* A scan while connected keeps coming back to the AP's channel: let it end
 * before removing the channel context (at most ~7 s). */
static void wait_scan_end(struct rtw_macos_core *core)
{
	int i;

	for (i = 0; i < 120; i++) {
		if (core->scan_state != RTW_MACOS_SCAN_RUNNING &&
		    core->scan_state != RTW_MACOS_SCAN_QUEUED)
			return;
		rtw_macos_sleep_ms(100);
	}
}

void rtw_macos_core_disconnect(struct rtw_macos_core *core)
{
	bool lost = core->link_error == RTW_MACOS_LERR_DEAUTH;

	if (core->scan_keep_list)
		wait_scan_end(core);

	if (g_link_flags != 0)
		link_teardown(core, !lost);
	if (core->link_state == RTW_MACOS_LINK_CONNECTED)
		link_set_state(core, lost ? RTW_MACOS_LINK_DISCONNECTED
					  : RTW_MACOS_LINK_IDLE);
}

void rtw_macos_core_poll(struct rtw_macos_core *core)
{
	if (core->link_state == RTW_MACOS_LINK_CONNECTED && core->link_abort)
		rtw_macos_core_disconnect(core);
}

void rtw_mlme_deinit(struct rtw_macos_core *core)
{
	if (core->scan_keep_list)
		wait_scan_end(core);
	if (g_link_flags != 0)
		link_teardown(core, true);
	if (core->link_evt != NULL) {
		rtw_macos_event_free(core->link_evt);
		core->link_evt = NULL;
	}
}

/* --- Roaming -------------------------------------------------------------------- */

#define ROAM_FIRST_S	30	/* first check after connecting (bad first pick) */
#define ROAM_WEAK_DBM	(-65)	/* below: check every ROAM_PERIOD_S */
#define ROAM_PERIOD_S	60
#define ROAM_MARGIN_DB	10	/* the other AP must be this much stronger */
#define ROAM_MIN_DBM	(-75)

/* Same preference as find_bss(): 5 GHz counts 10 dB more while decent. */
static int roam_score(int rssi, u8 channel)
{
	return (channel > 14 && rssi > -72) ? rssi + 10 : rssi;
}

void rtw_macos_core_roam_check(struct rtw_macos_core *core)
{
	struct rtw_macos_bss *b;
	u64 now = rtw_macos_time_us();
	int cur = 0, best = -1000, best_score = -1000, cur_score;
	int32_t live;
	u32 rate, retry, i;
	u8 bssid[6];
	bool due;

	if (core->link_state != RTW_MACOS_LINK_CONNECTED || core->bss_lock == NULL)
		return;

	/* Our scan finished: look for a stronger AP of the same network. */
	if (core->roam_scan_count != 0 &&
	    core->scan_state == RTW_MACOS_SCAN_FAILED)
		core->roam_scan_count = 0;
	if (core->roam_scan_count != 0 &&
	    core->scan_count >= core->roam_scan_count &&
	    core->scan_state == RTW_MACOS_SCAN_DONE) {
		core->roam_scan_count = 0;
		rtw_macos_mutex_lock(core->bss_lock);
		for (i = 0; i < core->bss_num; i++) {
			b = &core->bss[i];
			if (memcmp(b->bssid, core->link_bss.bssid, 6) == 0)
				cur = b->rssi_dbm;
		}
		for (i = 0; i < core->bss_num; i++) {
			b = &core->bss[i];
			if (memcmp(b->bssid, core->link_bss.bssid, 6) == 0 ||
			    b->ssid_len != core->link_bss.ssid_len ||
			    memcmp(b->ssid, core->link_bss.ssid, b->ssid_len) != 0 ||
			    b->rssi_dbm == 0 || b->channel == 0)
				continue;
			if (core->link_open ? rtw_macos_bss_security(b) != RTW_MACOS_SEC_OPEN
					    : rtw_macos_bss_security(b) != RTW_MACOS_SEC_WPA2_PSK)
				continue;
			if (roam_score(b->rssi_dbm, b->channel) > best_score) {
				best_score = roam_score(b->rssi_dbm, b->channel);
				best = b->rssi_dbm;
				memcpy(bssid, b->bssid, 6);
			}
		}
		rtw_macos_mutex_unlock(core->bss_lock);
		if (cur == 0) {
			rtw_macos_core_link_live(core, &live, &rate, &retry);
			cur = live;
		}
		cur_score = roam_score(cur, core->link_bss.channel);
		if (best > ROAM_MIN_DBM && cur != 0 &&
		    best_score >= cur_score + ROAM_MARGIN_DB) {
			memcpy(core->roam_bssid, bssid, 6);
			core->roam_rssi = (int8_t)best;
			core->roam_seq++;
			rtw_macos_log("roam: %02x:%02x:%02x:%02x:%02x:%02x at %d dBm "
				      "(current %d dBm)", bssid[0], bssid[1], bssid[2],
				      bssid[3], bssid[4], bssid[5], best, cur);
		}
		return;
	}

	if (core->scan_state == RTW_MACOS_SCAN_RUNNING ||
	    core->scan_state == RTW_MACOS_SCAN_QUEUED)
		return;
	if (core->roam_last_us == 0) {
		due = now - core->link_up_us >= (u64)ROAM_FIRST_S * 1000000;
	} else {
		rtw_macos_core_link_live(core, &live, &rate, &retry);
		due = live != 0 && live < ROAM_WEAK_DBM &&
		      now - core->roam_last_us >= (u64)ROAM_PERIOD_S * 1000000;
	}
	if (!due)
		return;
	core->roam_last_us = now;
	if (rtw_macos_core_scan(core) == RTW_PHL_STATUS_SUCCESS) {
		core->roam_scans++;
		core->roam_scan_count = core->scan_count + 1;
	}
}
