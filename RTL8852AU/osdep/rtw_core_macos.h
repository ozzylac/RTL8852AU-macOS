//
//  rtw_core_macos.h
//  RTL8852AU-macOS
//
//  Interface between the kext (C++) and the macOS core on top of the PHL (C).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#ifndef RTW_CORE_MACOS_H
#define RTW_CORE_MACOS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RTW_MACOS_MAX_BSS 64

enum rtw_macos_core_step {
	RTW_MACOS_CORE_NONE = 0,
	RTW_MACOS_CORE_PHL_INIT,    /* rtw_phl_init */
	RTW_MACOS_CORE_TRX_ALLOC,   /* rtw_phl_trx_alloc */
	RTW_MACOS_CORE_PRELOAD,     /* reading the efuse */
	RTW_MACOS_CORE_START,       /* rtw_phl_start : MAC, BB, RF, firmware */
	RTW_MACOS_CORE_ROLE,        /* station role, channel 1 */
	RTW_MACOS_CORE_READY,
};

enum rtw_macos_scan_state {
	RTW_MACOS_SCAN_IDLE = 0,
	RTW_MACOS_SCAN_QUEUED,
	RTW_MACOS_SCAN_RUNNING,
	RTW_MACOS_SCAN_DONE,
	RTW_MACOS_SCAN_FAILED,
};

#define RTW_MACOS_RSN_MAX 64
#define RTW_MACOS_FRAME_MAX 600

struct rtw_macos_bss {
	uint8_t bssid[6];
	uint8_t ssid_len;
	char ssid[33];
	uint8_t channel;
	int8_t rssi_dbm;
	uint16_t capability;
	uint32_t seen;
	uint32_t scan_gen;          /* scan_count when last heard */
	uint16_t bcn_interval;
	uint8_t rates_len;
	uint8_t rates[12];          /* elements 1 and 50, raw values */
	uint8_t rsn_len;            /* full element 48 (id + length + body) */
	uint8_t rsn[RTW_MACOS_RSN_MAX];
	uint8_t flags;              /* RTW_MACOS_BSS_* */
	uint8_t ht_cap[26];         /* element 45 body */
	uint8_t ht_op[22];          /* element 61 body */
	uint8_t vht_cap[12];        /* element 191 body */
	uint8_t vht_op[5];          /* element 192 body */
	uint8_t he_cap[21];         /* element 255/35 body: MAC 6, PHY 11, MCS <= 80 MHz 4 */
};

#define RTW_MACOS_BSS_HT     0x01
#define RTW_MACOS_BSS_HTOP   0x02
#define RTW_MACOS_BSS_VHT    0x04
#define RTW_MACOS_BSS_VHTOP  0x08
#define RTW_MACOS_BSS_WMM    0x10
#define RTW_MACOS_BSS_HE     0x20

/* Step 5: connection state */
enum rtw_macos_link_state {
	RTW_MACOS_LINK_IDLE = 0,
	RTW_MACOS_LINK_SEARCH,      /* looking for the network (scan if needed) */
	RTW_MACOS_LINK_PREPARE,     /* AP station, channel */
	RTW_MACOS_LINK_AUTH,        /* open authentication */
	RTW_MACOS_LINK_ASSOC,       /* association */
	RTW_MACOS_LINK_HANDSHAKE,   /* WPA2 4-way handshake */
	RTW_MACOS_LINK_CONNECTED,
	RTW_MACOS_LINK_FAILED,
	RTW_MACOS_LINK_DISCONNECTED,
};

/* Failure reason (link_error) */
enum rtw_macos_link_error {
	RTW_MACOS_LERR_NONE = 0,
	RTW_MACOS_LERR_NOT_FOUND,       /* SSID not in the scan */
	RTW_MACOS_LERR_UNSUPPORTED,     /* no WPA2-PSK/CCMP, or PMF required */
	RTW_MACOS_LERR_PHL,             /* PHL call failed (link_status = code) */
	RTW_MACOS_LERR_TX,              /* could not send */
	RTW_MACOS_LERR_AUTH_TIMEOUT,
	RTW_MACOS_LERR_AUTH_REFUSED,    /* link_status = code 802.11 */
	RTW_MACOS_LERR_ASSOC_TIMEOUT,
	RTW_MACOS_LERR_ASSOC_REFUSED,   /* link_status = code 802.11 */
	RTW_MACOS_LERR_EAPOL_TIMEOUT,
	RTW_MACOS_LERR_BAD_MIC,         /* usually a wrong password */
	RTW_MACOS_LERR_BAD_KEYDATA,
	RTW_MACOS_LERR_KEY_INSTALL,
	RTW_MACOS_LERR_DEAUTH,          /* link_status = raison 802.11 */
	RTW_MACOS_LERR_ABORTED,
};

struct rtw_macos_core {
	void *phl;
	void *wrole;            /* struct rtw_wifi_role_t * */
	uint32_t step;
	uint32_t status;        /* enum rtw_phl_status */
	uint8_t started;
	uint8_t mac_addr[6];
	char fw_ver[24];

	volatile uint32_t scan_state;
	void *scan_param;
	uint8_t cur_scan_ch;
	uint32_t scan_ch_done;
	uint32_t scan_time_ms;
	uint32_t scan_result;
	uint32_t scan_count;
	uint8_t regd_efuse;             /* domain written in the adapter */
	char country[3];                /* set by the app, "" if none */
	uint8_t scan_keep_list;         /* scan while connected */
	uint32_t scan_null_tx;          /* null frames sent for scans */
	uint32_t scan_null_calls;       /* PHL requests for them */
	void *scan_ps_timer;            /* power-save announcements */
	volatile uint8_t scan_ps_next;  /* 1: announce leaving, 2..4: back (repeated) */
	uint8_t scan_ps_off;            /* 1: no power-save announcements */

	uint32_t rx_pkts;
	uint32_t beacons;

	void *bss_lock;
	uint32_t bss_num;
	struct rtw_macos_bss bss[RTW_MACOS_MAX_BSS];

	/* --- Connection (rtw_mlme_macos.c) --- */
	volatile uint32_t link_state;
	volatile uint32_t link_error;
	volatile uint16_t link_status;  /* 802.11 status or reason code */
	volatile uint8_t link_abort;
	struct rtw_macos_bss link_bss;  /* target network */
	uint16_t link_aid;
	uint32_t link_tx_frames;
	uint32_t link_eapol_rx;
	uint32_t link_rx_data;          /* data frames received from the AP */
	uint32_t link_rx_decrypted;     /* of which encrypted and decrypted by the chip */
	void *ap_sta;                   /* struct rtw_phl_stainfo_t * */
	void *link_evt;
	uint16_t tx_seq;

	/* Frames received for the connect thread (protected by bss_lock) */
	uint8_t mgmt_rx[RTW_MACOS_FRAME_MAX];
	uint32_t mgmt_rx_len;
	uint8_t eapol_rx[RTW_MACOS_FRAME_MAX];
	uint32_t eapol_rx_len;

	/* Secrets: never published */
	uint8_t pmk[32];
	uint8_t ptk[48];
	uint8_t gtk[32];
	uint8_t gtk_len;
	uint8_t gtk_idx;
	uint8_t rsn_ie[24];             /* our RSN element (assoc + message 2) */
	uint8_t rsn_ie_len;
	uint8_t eapol_version;
	uint8_t key_replay[8];          /* last accepted EAPOL-Key replay counter */

	/* --- Step 6: data traffic (Ethernet interface) --- */
	void *tx_lock;                  /* sequence number + PN, send order */
	uint64_t tx_pn;                 /* CCMP packet number (48 bits) */
	// Called for each received frame converted to Ethernet:
	// da, sa (6 bytes) then type (2 bytes) + payload (len bytes).
	void (*rx_eth_fn)(void *ctx, const uint8_t *da, const uint8_t *sa,
	                  const uint8_t *type_payload, uint32_t len);
	// An EAPOL frame from the AP is waiting for rtw_macos_core_service().
	void (*key_fn)(void *ctx);
	void *cb_ctx;
	uint8_t gkey_rx[RTW_MACOS_FRAME_MAX];   /* under bss_lock */
	uint32_t gkey_rx_len;
	uint32_t data_tx;
	uint32_t data_tx_drop;
	uint32_t data_rx;
	uint32_t data_rx_drop;
	uint32_t gtk_rekeys;

	/* --- 802.11n/ac --- */
	uint8_t link_open;              /* open network: no encryption */
	uint8_t link_he;                /* 802.11ax */
	/* Roaming: the kext finds a stronger AP of the same network; the app
	 * (which has the password) asks for a connection to it. */
	uint8_t want_bssid[6];          /* connect to this AP if seen */
	uint8_t want_bssid_set;
	uint8_t roam_bssid[6];          /* candidate published to the app */
	int8_t roam_rssi;
	uint32_t roam_seq;              /* new candidate: +1 */
	uint32_t roam_scans;
	uint64_t roam_last_us;          /* last roaming scan */
	uint64_t link_up_us;            /* connected since */
	uint32_t roam_scan_count;       /* scan_count of our scan */
	uint8_t he_off;                 /* 802.11ax refused once: not for this connection */
	uint8_t he_disabled;            /* 802.11ax turned off (rtlctl ax off) */
	uint8_t link_qos;               /* WMM: QoS data frames */
	uint8_t link_ht;
	uint8_t link_vht;
	uint8_t link_bw;                /* 0 = 20, 1 = 40, 2 = 80 MHz */
	uint8_t link_nss;               /* spatial streams toward the AP */
	uint8_t link_sgi;
	uint16_t tx_seq_qos;            /* sequence numbers of TID 0 */
	uint8_t tx_agg;                 /* TX A-MPDU accepted by the AP (TID 0) */
	uint8_t tx_agg_density;
	uint16_t rx_ba_tids;            /* RX block-ack sessions, one bit per TID */
	uint16_t rx_delba_tids;         /* sessions to stop (service thread) */
	uint8_t addba_rx[16];           /* pending ADDBA request body, under bss_lock */
	uint8_t addba_rx_len;
	uint32_t rx_amsdu;              /* A-MSDU frames received */
};

// drv_priv: the struct rtw_macos_dev passed to the PHL. Blocking.
uint32_t rtw_macos_core_start(struct rtw_macos_core *core, void *drv_priv,
                              uint8_t usb_speed, uint16_t bulkout_size,
                              uint8_t in_num, uint8_t out_num);
void rtw_macos_core_stop(struct rtw_macos_core *core);
uint32_t rtw_macos_core_scan(struct rtw_macos_core *core);
uint32_t rtw_macos_core_copy_bss(struct rtw_macos_core *core,
                                 struct rtw_macos_bss *out, uint32_t max);

// Step 5. Blocking (up to ~20 s): call from a thread.
// pmk: PBKDF2-SHA1(password, SSID, 4096, 32), computed in user space;
// NULL for an open network.
uint32_t rtw_macos_core_connect(struct rtw_macos_core *core, const char *ssid,
                                uint8_t ssid_len, const uint8_t pmk[32]);
void rtw_macos_core_disconnect(struct rtw_macos_core *core);
// The chip always starts in USB 2 mode. If it can switch, asks it to come
// back in USB 3 mode: it then disconnects and enumerates again (~2 s).
// Returns 1 when the switch was requested.
int rtw_macos_core_usb3_switch(struct rtw_macos_core *core);
// Roaming: call every few seconds from a thread. Starts a scan when useful
// and publishes a stronger AP of the same network in roam_bssid/roam_seq.
void rtw_macos_core_roam_check(struct rtw_macos_core *core);
// Aborts a connection in progress (callable from any thread).
void rtw_macos_core_abort_connect(struct rtw_macos_core *core);
// Tears down a lost link; call regularly from a thread.
void rtw_macos_core_poll(struct rtw_macos_core *core);

// Security of a network seen in the scan
enum rtw_macos_bss_sec {
	RTW_MACOS_SEC_OPEN = 0,     /* open (not supported yet) */
	RTW_MACOS_SEC_WPA2_PSK,     /* WPA2-Personal CCMP: supported */
	RTW_MACOS_SEC_OTHER,        /* WEP, WPA3 seul, entreprise... */
};
int rtw_macos_bss_security(const struct rtw_macos_bss *b);

// Step 6. Sends an Ethernet frame (14-byte header + data) to the AP,
// encrypted by the chip. 0 if accepted, -1 if dropped.
int rtw_macos_core_tx_eth(struct rtw_macos_core *core, const uint8_t *eth,
                          uint32_t len);
// Nominal maximum rate of the current link in Mb/s, 0 if not connected.
uint32_t rtw_macos_core_link_rate(struct rtw_macos_core *core);
// "802.11ac", "802.11n" or "802.11a/g".
const char *rtw_macos_core_link_mode(struct rtw_macos_core *core);
// Live signal (dBm, 0 = unknown), current TX rate (100 kb/s, 0 = unknown)
// and retry ratio (%).
void rtw_macos_core_link_live(struct rtw_macos_core *core, int32_t *rssi_dbm,
			      uint32_t *tx_rate, uint32_t *retry_pct);
// Country (ISO 3166 "FR") for the regulatory rules; false if unknown.
bool rtw_macos_core_set_country(struct rtw_macos_core *core, const char cc[2]);
void rtw_macos_core_regulation(struct rtw_macos_core *core, uint8_t *domain,
			       char country[3]);
// Null data frame to the AP, power-save bit = ps (scan while connected).
int rtw_macos_core_send_null(struct rtw_macos_core *core, bool ps);
// PHL role link state (MLME_NO_LINK 0, LINKING 1, LINKED 2), 255 if none.
uint8_t rtw_macos_core_role_state(struct rtw_macos_core *core);

// Handles EAPOL messages received once connected (new group key).
// Blocking: from a thread, after key_fn.
void rtw_macos_core_service(struct rtw_macos_core *core);

#ifdef __cplusplus
}
#endif

#endif /* RTW_CORE_MACOS_H */
