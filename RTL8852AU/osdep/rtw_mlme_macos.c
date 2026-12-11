//
//  rtw_mlme_macos.c
//  RTL8852AU-macOS
//
//  Étape 5 : connexion à un réseau WPA2-PSK (CCMP).
//
//  Côté PHL, on suit le chemin « sans répartiteur » du pilote Linux
//  (CONFIG_STA_CMD_DISPR absent) : rtw_hw_prepare_connect(),
//  rtw_hw_connected(), rtw_hw_add_key(), rtw_hw_disconnect().
//  Côté 802.11, on fait ce que font la MLME du core Linux et
//  wpa_supplicant : authentification ouverte, association, échange
//  de clés en 4 temps (IEEE 802.11-2016, 12.7.6), installation des clés.
//
//  Limites actuelles : WPA2-PSK avec CCMP uniquement (pas de TKIP, pas de
//  WPA3/SAE, pas de PMF obligatoire), 20 MHz, débits « legacy » (pas
//  d'élément HT/VHT dans la demande d'association).
//
//  Étape 6 : trafic de données. Ethernet -> 802.11 (en-tête vers le DS,
//  en-tête CCMP écrit ici, la puce chiffre et ajoute le MIC) et
//  802.11 -> Ethernet (la puce déchiffre, laisse en-tête CCMP et MIC).
//  Renouvellement de la clé de groupe (échange en 2 temps).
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

/* Étapes faites, à défaire dans link_teardown() */
#define LF_PREPARED     0x01
#define LF_STA_SWAPPED  0x02
#define LF_CHANCTX      0x04
#define LF_ASSOCIATED   0x08
#define LF_MEDIA        0x10
#define LF_KEYS         0x20

static u32 g_link_flags;

enum frame_kind { FRAME_MGMT, FRAME_EAPOL };

static const u8 rsn_oui[3] = { 0x00, 0x0f, 0xac };
static const u8 llc_eapol[8] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x88, 0x8e };
static const u8 llc_rfc1042[6] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00 };
static const u8 llc_bridge[6] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0xf8 };

/* Façon d'envoyer une trame */
enum tx_kind {
	TX_MGMT,	/* gestion, en clair, débit bas */
	TX_PLAIN,	/* données en clair (EAPOL avant les clés), débit bas */
	TX_SEC_LOW,	/* données chiffrées, débit bas (EAPOL, ARP, DHCP) */
	TX_SEC,		/* données chiffrées */
};

/* --- Outils ---------------------------------------------------------------------- */

static u16 get_le16(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }
static u16 get_be16(const u8 *p) { return (u16)((p[0] << 8) | p[1]); }
static void put_le16(u8 *p, u16 v) { p[0] = v & 0xff; p[1] = v >> 8; }
static void put_be16(u8 *p, u16 v) { p[0] = v >> 8; p[1] = v & 0xff; }

static bool is_5g(struct rtw_macos_core *core)
{
	return core->link_bss.channel > 14;
}

static void link_set_state(struct rtw_macos_core *core, u32 state)
{
	core->link_state = state;
	rtw_macos_log("connexion : état %u", state);
}

/* --- Boîtes aux lettres : RX (tasklet) -> thread de connexion -------------------- */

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

/* Attend une trame ; 0 si délai dépassé ou connexion interrompue. */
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

/* Message EAPOL reçu une fois connecté : pour rtw_macos_core_service(). */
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

/* --- Réception (appelé par core_rx_process) --------------------------------------- */

void rtw_mlme_rx(struct rtw_macos_core *core, const u8 *frame, u32 len)
{
	u8 type, subtype;
	u32 st = core->link_state;

	if (len < 24 || st < RTW_MACOS_LINK_AUTH || st > RTW_MACOS_LINK_CONNECTED)
		return;
	/* Seulement ce qui vient de la box et nous est adressé (ou diffusé). */
	if (memcmp(frame + 10, core->link_bss.bssid, 6) != 0)
		return;

	type = (frame[0] >> 2) & 3;
	subtype = frame[0] >> 4;

	if (type == 0) {
		if (memcmp(frame + 4, core->mac_addr, 6) != 0)
			return;
		switch (subtype) {
		case 11:	/* authentification */
		case 1:		/* réponse d'association */
		case 3:		/* réponse de réassociation */
			mbox_put(core, FRAME_MGMT, frame, len);
			break;
		case 12:	/* désauthentification */
		case 10:	/* désassociation */
			if (len >= 26) {
				core->link_status = get_le16(frame + 24);
				core->link_error = RTW_MACOS_LERR_DEAUTH;
				core->link_abort = 1;
				rtw_macos_log("connexion : %s reçue, raison %u",
					      subtype == 12 ? "désauthentification"
					      : "désassociation", core->link_status);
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
		if (subtype & 0x04)		/* trame sans données */
			return;
		core->link_rx_data++;

		if (protected) {
			/* La puce déchiffre mais laisse l'en-tête CCMP (8 octets)
			 * devant et le MIC (8 octets) derrière. */
			const u8 *llc = frame + hdr + 8;
			u32 n;

			if (len < hdr + 8 + 8 + 8)
				return;
			if (memcmp(llc, llc_rfc1042, 6) != 0 &&
			    memcmp(llc, llc_bridge, 6) != 0)
				return;
			core->link_rx_decrypted++;
			if (st != RTW_MACOS_LINK_CONNECTED)
				return;
			n = len - hdr - 8 - 8 - 6;	/* type + charge utile */

			if (llc[6] == 0x88 && llc[7] == 0x8e) {
				/* EAPOL chiffré : nouvelle clé de groupe */
				core->link_eapol_rx++;
				gkey_put(core, llc + 8, n - 2);
				return;
			}
			/* fromDS : A1 = destination, A3 = source. On ignore nos
			 * propres diffusions renvoyées par la box. */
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
		if (len >= hdr + 8 + 4 && memcmp(frame + hdr, llc_eapol, 8) == 0) {
			core->link_eapol_rx++;
			if (st == RTW_MACOS_LINK_CONNECTED)
				gkey_put(core, frame + hdr + 8, len - hdr - 8);
			else
				mbox_put(core, FRAME_EAPOL, frame + hdr + 8, len - hdr - 8);
		}
	}
}

/* --- Émission ------------------------------------------------------------------- */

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

/* frame : en-tête 802.11 de 24 octets + corps ; le numéro de séquence (et,
 * pour une trame chiffrée, le PN de l'en-tête CCMP qui suit l'en-tête) est
 * écrit ici, sous tx_lock pour que la box les reçoive dans l'ordre. */
static int link_tx(struct rtw_macos_core *core, u8 *frame, u32 len,
		   enum tx_kind kind)
{
	struct rtw_phl_stainfo_t *sta = APSTA(core);
	struct link_txblk *blk;
	struct rtw_t_meta_data *md;
	bool sec = kind == TX_SEC || kind == TX_SEC_LOW;
	bool low = kind != TX_SEC;
	u16 seq;

	if (sta == NULL || core->phl == NULL || core->tx_lock == NULL)
		return -1;
	if (sec && len < 24 + 8)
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

	/* fill_txreq_mdata() du core Linux */
	md = &blk->req.mdata;
	md->type = kind == TX_MGMT ? RTW_PHL_PKT_TYPE_MGNT : RTW_PHL_PKT_TYPE_DATA;
	md->macid = sta->macid;
	md->wdinfo_en = 1;
	md->hdr_len = 24;
	md->hw_seq_mode = 0;
	md->hw_aes_iv = 0;
	md->ampdu_en = 0;
	md->bk = 1;
	md->data_rty_lowest_rate = is_5g(core) ? RTW_DATA_RATE_OFDM6
					       : RTW_DATA_RATE_CCK1;
	md->f_bw = CHANNEL_WIDTH_20;
	md->tid = kind == TX_MGMT ? RTW_PHL_RING_CAT_MGNT : 0;
	md->userate_sel = 1;
	if (low)
		md->f_rate = is_5g(core) ? RTW_DATA_RATE_OFDM6 : RTW_DATA_RATE_CCK1;
	else
		md->f_rate = RTW_DATA_RATE_OFDM54;	/* repli auto si besoin */
	md->dis_data_rate_fb = 0;
	/* mc/bc se rapportent à A1 (la box) : toujours individuel ici. */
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
	seq = core->tx_seq;
	core->tx_seq = (core->tx_seq + 1) & 0xfff;
	put_le16(frame + 22, (u16)(seq << 4));
	md->sw_seq = seq;
	if (sec) {
		/* En-tête CCMP : PN0 PN1 0 (ExtIV | keyid 0) PN2..PN5 */
		u64 pn = ++core->tx_pn;
		u8 *iv = frame + 24;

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

	put_le16(f + n, 0);	/* système ouvert */
	put_le16(f + n + 2, 1);	/* séquence 1 */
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
	u8 f[24 + 4 + 34 + 10 + 6 + 24];
	u32 n = mgmt_header(core, f, 0x00);
	u16 cap = 0x0011 | (b->capability & 0x0420);	/* ESS, Privacy, courts */
	u32 nrates = b->rates_len, n1;

	put_le16(f + n, cap);
	put_le16(f + n + 2, 10);			/* intervalle d'écoute */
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

	return link_tx(core, f, n, TX_MGMT);
}

static int send_eapol(struct rtw_macos_core *core, const u8 *eapol, u32 len)
{
	u8 f[24 + 8 + 8 + 160];
	bool sec = (g_link_flags & LF_KEYS) != 0;
	u32 n;

	if (len > 160)
		return -1;
	memset(f, 0, 24 + 8);
	f[0] = 0x08;			/* données */
	f[1] = 0x01;			/* vers le DS */
	memcpy(f + 4, core->link_bss.bssid, 6);
	memcpy(f + 10, core->mac_addr, 6);
	memcpy(f + 16, core->link_bss.bssid, 6);
	n = sec ? 24 + 8 : 24;		/* place de l'en-tête CCMP */
	memcpy(f + n, llc_eapol, 8);
	n += 8;
	memcpy(f + n, eapol, len);
	n += len;
	return link_tx(core, f, n, sec ? TX_SEC_LOW : TX_PLAIN);
}

/* --- Étape 6 : Ethernet -> 802.11 --------------------------------------------- */

int rtw_macos_core_tx_eth(struct rtw_macos_core *core, const u8 *eth, u32 len)
{
	u8 *f;
	u32 n, plen;
	u16 type;
	enum tx_kind kind = TX_SEC;
	int rc;

	if (core->link_state != RTW_MACOS_LINK_CONNECTED ||
	    !(g_link_flags & LF_KEYS) || len < 14 || len > 14 + 2304) {
		core->data_tx_drop++;
		return -1;
	}
	type = get_be16(eth + 12);
	if (type < 0x0600) {		/* trame 802.3 avec longueur : pas géré */
		core->data_tx_drop++;
		return -1;
	}
	plen = len - 14;

	/* En-tête 24 + CCMP 8 + LLC/SNAP 8 + charge utile */
	f = rtw_macos_malloc(24 + 8 + 8 + plen);
	if (f == NULL) {
		core->data_tx_drop++;
		return -1;
	}
	memset(f, 0, 24 + 8);
	f[0] = 0x08;
	f[1] = 0x01;			/* vers le DS */
	memcpy(f + 4, core->link_bss.bssid, 6);	/* A1 : la box */
	memcpy(f + 10, core->mac_addr, 6);	/* A2 : nous */
	memcpy(f + 16, eth, 6);			/* A3 : destination */
	n = 24 + 8;
	memcpy(f + n, llc_rfc1042, 6);
	memcpy(f + n + 6, eth + 12, 2);
	n += 8;
	memcpy(f + n, eth + 14, plen);
	n += plen;

	/* Comme Linux : EAPOL, ARP et DHCP au débit le plus robuste */
	if (type == 0x888e || type == 0x0806)
		kind = TX_SEC_LOW;
	else if (type == 0x0800 && plen >= 20 + 8 && eth[14 + 9] == 17) {
		u32 ihl = (eth[14] & 0x0f) * 4;
		if (plen >= ihl + 4) {
			u16 sport = get_be16(eth + 14 + ihl);
			u16 dport = get_be16(eth + 14 + ihl + 2);
			if ((sport == 68 && dport == 67) || (sport == 67 && dport == 68))
				kind = TX_SEC_LOW;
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

/* --- Choix du réseau ------------------------------------------------------------ */

static bool find_bss(struct rtw_macos_core *core, const char *ssid, u8 ssid_len)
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
		if (b->rsn_len == 0 || b->rates_len == 0 || b->channel == 0)
			continue;
		/* Le 5 GHz est plus rapide et moins encombré : on le préfère tant
		 * que son signal reste correct. */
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

/* La box doit proposer : groupe CCMP, CCMP par paire, AKM PSK, PMF non exigé. */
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
		0x00, 0x0f, 0xac, 4,		/* groupe CCMP */
		1, 0, 0x00, 0x0f, 0xac, 4,	/* paire CCMP */
		1, 0, 0x00, 0x0f, 0xac, 2,	/* AKM PSK */
		0, 0				/* capacités */
	};

	memcpy(core->rsn_ie, ie, sizeof(ie));
	core->rsn_ie_len = sizeof(ie);
}

/* --- PHL : préparation, connexion, clés, déconnexion -------------------------- */

static enum rtw_phl_status link_prepare(struct rtw_macos_core *core)
{
	struct rtw_wifi_role_t *role = WROLE(core);
	struct rtw_phl_stainfo_t *self, *sta = NULL;
	enum rtw_phl_status st;
	u8 ch = core->link_bss.channel;
	enum channel_width bw = CHANNEL_WIDTH_20;
	enum chan_offset off = CHAN_OFFSET_NO_EXT;

	/* rtw_hw_prepare_connect() */
	st = rtw_phl_connect_prepare(core->phl, role, core->link_bss.bssid);
	if (st != RTW_PHL_STATUS_SUCCESS)
		return st;
	g_link_flags |= LF_PREPARED;

	/* La station « self » est remplacée par celle de la box (macid 0). */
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

	st = rtw_phl_cmd_update_media_status(core->phl, sta, sta->mac_addr, true,
					     PHL_CMD_WAIT, CMD_TIMEOUT_MS);
	if (st != RTW_PHL_STATUS_SUCCESS)
		return st;
	g_link_flags |= LF_MEDIA;

	return rtw_phl_connected(core->phl, WROLE(core), sta);
}

/* rtw_hw_add_key() : PTK (unicast, index 0) puis GTK (groupe). */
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

/* rtw_hw_disconnect() / rtw_hw_connect_abort(), dans l'ordre inverse. */
static void link_teardown(struct rtw_macos_core *core, bool say_goodbye)
{
	struct rtw_wifi_role_t *role = WROLE(core);
	struct rtw_phl_stainfo_t *sta = APSTA(core);
	struct phl_sec_param_h crypt;

	if (core->phl == NULL || role == NULL)
		return;

	if (say_goodbye && (g_link_flags & LF_ASSOCIATED) && sta != NULL) {
		send_deauth(core, 3);	/* le poste quitte le réseau */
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

/* --- Échange de clés en 4 temps -------------------------------------------------- */

/* Offsets dans une trame EAPOL-Key (à partir de l'octet de version EAPOL) */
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

/* Message 2 (et 4 si nonce == NULL) */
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

/* Cherche la clé de groupe (KDE 00-0F-AC:1) dans les données déchiffrées. */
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
			/* Message 1 (éventuellement répété) */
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

			/* Message 4, puis installation des clés */
			if (send_msg24(core, (u8)(info & KI_VERSION), replay, NULL, true) != 0)
				return RTW_MACOS_LERR_TX;
			rtw_macos_sleep_ms(30);
			if (link_install_keys(core) != RTW_PHL_STATUS_SUCCESS)
				return RTW_MACOS_LERR_KEY_INSTALL;
			return RTW_MACOS_LERR_NONE;
		}
	}
}

/* --- Authentification et association ------------------------------------------ */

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
	rtw_macos_log("connexion : échec à l'état %u, erreur %u, code %u",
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
	memcpy(core->pmk, pmk, 32);
	mbox_clear(core);

	/* 1. Trouver le réseau (scan si on ne l'a pas encore vu). Un scan en
	 * cours change de canal sans arrêt : on attend qu'il finisse. */
	link_set_state(core, RTW_MACOS_LINK_SEARCH);
	for (i = 0; i < 900 && !core->link_abort; i++) {
		if (core->scan_state != RTW_MACOS_SCAN_RUNNING &&
		    core->scan_state != RTW_MACOS_SCAN_QUEUED)
			break;
		rtw_macos_sleep_ms(100);
	}
	if (!find_bss(core, ssid, ssid_len)) {
		rtw_macos_core_scan(core);
		for (i = 0; i < 900 && !core->link_abort; i++) {
			if (core->scan_state == RTW_MACOS_SCAN_DONE ||
			    core->scan_state == RTW_MACOS_SCAN_FAILED)
				break;
			rtw_macos_sleep_ms(100);
		}
		if (!find_bss(core, ssid, ssid_len)) {
			core->link_error = core->link_abort ? RTW_MACOS_LERR_ABORTED
							    : RTW_MACOS_LERR_NOT_FOUND;
			link_set_state(core, RTW_MACOS_LINK_FAILED);
			memset(core->pmk, 0, sizeof(core->pmk));
			return RTW_PHL_STATUS_FAILURE;
		}
	}
	if (!check_rsn(core->link_bss.rsn, core->link_bss.rsn_len)) {
		core->link_error = RTW_MACOS_LERR_UNSUPPORTED;
		link_set_state(core, RTW_MACOS_LINK_FAILED);
		memset(core->pmk, 0, sizeof(core->pmk));
		return RTW_PHL_STATUS_FAILURE;
	}
	build_rsn_ie(core);

	/* 2. Station de la box et canal */
	link_set_state(core, RTW_MACOS_LINK_PREPARE);
	st = link_prepare(core);
	if (st != RTW_PHL_STATUS_SUCCESS) {
		core->link_status = (u16)st;
		return link_fail(core, RTW_MACOS_LERR_PHL);
	}

	/* 3. Authentification ouverte */
	link_set_state(core, RTW_MACOS_LINK_AUTH);
	err = do_auth(core);
	if (err != RTW_MACOS_LERR_NONE)
		return link_fail(core, err);

	/* 4. Association */
	link_set_state(core, RTW_MACOS_LINK_ASSOC);
	err = do_assoc(core);
	if (err != RTW_MACOS_LERR_NONE)
		return link_fail(core, err);
	g_link_flags |= LF_ASSOCIATED;

	st = link_connected(core);
	if (st != RTW_PHL_STATUS_SUCCESS) {
		core->link_status = (u16)st;
		return link_fail(core, RTW_MACOS_LERR_PHL);
	}

	/* 5. Clés */
	link_set_state(core, RTW_MACOS_LINK_HANDSHAKE);
	err = do_handshake(core);
	if (err != RTW_MACOS_LERR_NONE)
		return link_fail(core, err);

	memset(core->pmk, 0, sizeof(core->pmk));
	link_set_state(core, RTW_MACOS_LINK_CONNECTED);
	return RTW_PHL_STATUS_SUCCESS;
}

/* --- Renouvellement de la clé de groupe (IEEE 802.11-2016, 12.7.7) ------------ */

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

void rtw_macos_core_service(struct rtw_macos_core *core)
{
	u8 e[RTW_MACOS_FRAME_MAX], plain[RTW_MACOS_FRAME_MAX];
	u8 rx_mic[16], mic[16], r[EK_DATA];
	u32 len, dlen;
	u16 info;

	if (core->bss_lock == NULL)
		return;
	rtw_macos_mutex_lock(core->bss_lock);
	len = core->gkey_rx_len;
	memcpy(e, core->gkey_rx, len);
	core->gkey_rx_len = 0;
	rtw_macos_mutex_unlock(core->bss_lock);

	if (len == 0 || core->link_state != RTW_MACOS_LINK_CONNECTED ||
	    !(g_link_flags & LF_KEYS) || !eapol_key_ok(e, len))
		return;
	info = get_be16(e + EK_INFO);
	/* Message 1 de l'échange de groupe : ACK + MIC + Secure, pas Pairwise */
	if ((info & (KI_PAIRWISE | KI_ACK | KI_MIC)) != (KI_ACK | KI_MIC)) {
		rtw_macos_log("eapol : message ignoré (info 0x%04x)", info);
		return;
	}
	if (memcmp(e + EK_REPLAY, core->key_replay, 8) <= 0) {
		rtw_macos_log("eapol : compteur rejoué, ignoré");
		return;
	}
	memcpy(rx_mic, e + EK_MIC, 16);
	eapol_mic(core->ptk, e, len, mic);
	if (memcmp(rx_mic, mic, 16) != 0) {
		rtw_macos_log("eapol : MIC faux, ignoré");
		return;
	}
	dlen = get_be16(e + EK_DATALEN);
	if (!(info & KI_ENCDATA) || dlen < 24 || (dlen % 8) != 0 ||
	    dlen - 8 > sizeof(plain) ||
	    rtw_wpa_aes_unwrap(core->ptk + 16, dlen / 8 - 1, e + EK_DATA, plain) != 0 ||
	    !parse_gtk(core, plain, dlen - 8)) {
		memset(plain, 0, sizeof(plain));
		rtw_macos_log("eapol : clé de groupe illisible");
		return;
	}
	memset(plain, 0, sizeof(plain));
	memcpy(core->key_replay, e + EK_REPLAY, 8);

	/* Message 2 : même compteur, MIC, pas de données */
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
		rtw_macos_log("eapol : envoi du message 2 impossible");

	if (install_gtk(core) == RTW_PHL_STATUS_SUCCESS) {
		core->gtk_rekeys++;
		rtw_macos_log("clé de groupe renouvelée (index %u)", core->gtk_idx);
	} else {
		rtw_macos_log("clé de groupe : installation impossible");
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

void rtw_macos_core_disconnect(struct rtw_macos_core *core)
{
	bool lost = core->link_error == RTW_MACOS_LERR_DEAUTH;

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
	if (g_link_flags != 0)
		link_teardown(core, true);
	if (core->link_evt != NULL) {
		rtw_macos_event_free(core->link_evt);
		core->link_evt = NULL;
	}
}
