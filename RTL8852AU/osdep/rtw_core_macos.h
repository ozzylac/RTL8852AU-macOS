//
//  rtw_core_macos.h
//  RTL8852AU-macOS
//
//  Interface entre le kext (C++) et le core macOS au-dessus de la PHL (C).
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
	RTW_MACOS_CORE_PRELOAD,     /* lecture de l'efuse */
	RTW_MACOS_CORE_START,       /* rtw_phl_start : MAC, BB, RF, firmware */
	RTW_MACOS_CORE_ROLE,        /* rôle station, canal 1 */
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
	uint16_t bcn_interval;
	uint8_t rates_len;
	uint8_t rates[12];          /* éléments 1 et 50, valeurs brutes */
	uint8_t rsn_len;            /* élément 48 complet (id + longueur + corps) */
	uint8_t rsn[RTW_MACOS_RSN_MAX];
};

/* Étape 5 : état de la connexion */
enum rtw_macos_link_state {
	RTW_MACOS_LINK_IDLE = 0,
	RTW_MACOS_LINK_SEARCH,      /* recherche du réseau (scan si besoin) */
	RTW_MACOS_LINK_PREPARE,     /* station de la box, canal */
	RTW_MACOS_LINK_AUTH,        /* authentification ouverte */
	RTW_MACOS_LINK_ASSOC,       /* association */
	RTW_MACOS_LINK_HANDSHAKE,   /* échange de clés WPA2 en 4 temps */
	RTW_MACOS_LINK_CONNECTED,
	RTW_MACOS_LINK_FAILED,
	RTW_MACOS_LINK_DISCONNECTED,
};

/* Raison d'un échec (link_error) */
enum rtw_macos_link_error {
	RTW_MACOS_LERR_NONE = 0,
	RTW_MACOS_LERR_NOT_FOUND,       /* SSID absent du scan */
	RTW_MACOS_LERR_UNSUPPORTED,     /* pas de WPA2-PSK/CCMP, ou PMF obligatoire */
	RTW_MACOS_LERR_PHL,             /* appel PHL en échec (link_status = code) */
	RTW_MACOS_LERR_TX,              /* envoi impossible */
	RTW_MACOS_LERR_AUTH_TIMEOUT,
	RTW_MACOS_LERR_AUTH_REFUSED,    /* link_status = code 802.11 */
	RTW_MACOS_LERR_ASSOC_TIMEOUT,
	RTW_MACOS_LERR_ASSOC_REFUSED,   /* link_status = code 802.11 */
	RTW_MACOS_LERR_EAPOL_TIMEOUT,
	RTW_MACOS_LERR_BAD_MIC,         /* mot de passe faux, le plus souvent */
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

	uint32_t rx_pkts;
	uint32_t beacons;

	void *bss_lock;
	uint32_t bss_num;
	struct rtw_macos_bss bss[RTW_MACOS_MAX_BSS];

	/* --- Connexion (rtw_mlme_macos.c) --- */
	volatile uint32_t link_state;
	volatile uint32_t link_error;
	volatile uint16_t link_status;  /* code de statut ou de raison 802.11 */
	volatile uint8_t link_abort;
	struct rtw_macos_bss link_bss;  /* réseau visé */
	uint16_t link_aid;
	uint32_t link_tx_frames;
	uint32_t link_eapol_rx;
	uint32_t link_rx_data;          /* trames de données reçues de la box */
	uint32_t link_rx_decrypted;     /* dont chiffrées et déchiffrées par la puce */
	void *ap_sta;                   /* struct rtw_phl_stainfo_t * */
	void *link_evt;
	uint16_t tx_seq;

	/* Trames reçues pour le thread de connexion (protégées par bss_lock) */
	uint8_t mgmt_rx[RTW_MACOS_FRAME_MAX];
	uint32_t mgmt_rx_len;
	uint8_t eapol_rx[RTW_MACOS_FRAME_MAX];
	uint32_t eapol_rx_len;

	/* Secrets : jamais publiés */
	uint8_t pmk[32];
	uint8_t ptk[48];
	uint8_t gtk[32];
	uint8_t gtk_len;
	uint8_t gtk_idx;
	uint8_t rsn_ie[24];             /* notre élément RSN (assoc + message 2) */
	uint8_t rsn_ie_len;
	uint8_t eapol_version;
	uint8_t key_replay[8];          /* dernier compteur EAPOL-Key accepté */

	/* --- Étape 6 : trafic de données (interface Ethernet) --- */
	void *tx_lock;                  /* n° de séquence + PN, ordre des envois */
	uint64_t tx_pn;                 /* numéro de paquet CCMP (48 bits) */
	// Appelé pour chaque trame reçue convertie en Ethernet :
	// da, sa (6 octets) puis type (2 octets) + charge utile (len octets).
	void (*rx_eth_fn)(void *ctx, const uint8_t *da, const uint8_t *sa,
	                  const uint8_t *type_payload, uint32_t len);
	// Une trame EAPOL de la box attend rtw_macos_core_service().
	void (*key_fn)(void *ctx);
	void *cb_ctx;
	uint8_t gkey_rx[RTW_MACOS_FRAME_MAX];   /* sous bss_lock */
	uint32_t gkey_rx_len;
	uint32_t data_tx;
	uint32_t data_tx_drop;
	uint32_t data_rx;
	uint32_t data_rx_drop;
	uint32_t gtk_rekeys;
};

// drv_priv : la struct rtw_macos_dev passée à la PHL. Bloquant.
uint32_t rtw_macos_core_start(struct rtw_macos_core *core, void *drv_priv,
                              uint8_t usb_speed, uint16_t bulkout_size,
                              uint8_t in_num, uint8_t out_num);
void rtw_macos_core_stop(struct rtw_macos_core *core);
uint32_t rtw_macos_core_scan(struct rtw_macos_core *core);
uint32_t rtw_macos_core_copy_bss(struct rtw_macos_core *core,
                                 struct rtw_macos_bss *out, uint32_t max);

// Étape 5. Bloquant (jusqu'à ~20 s) : à appeler depuis un thread.
// pmk : PBKDF2-SHA1(mot de passe, SSID, 4096, 32), calculé côté utilisateur.
uint32_t rtw_macos_core_connect(struct rtw_macos_core *core, const char *ssid,
                                uint8_t ssid_len, const uint8_t pmk[32]);
void rtw_macos_core_disconnect(struct rtw_macos_core *core);
// Interrompt une connexion en cours (appelable de n'importe quel thread).
void rtw_macos_core_abort_connect(struct rtw_macos_core *core);
// Défait une liaison perdue ; à appeler régulièrement depuis un thread.
void rtw_macos_core_poll(struct rtw_macos_core *core);

// Sécurité d'un réseau vu au scan
enum rtw_macos_bss_sec {
	RTW_MACOS_SEC_OPEN = 0,     /* ouvert (non pris en charge pour l'instant) */
	RTW_MACOS_SEC_WPA2_PSK,     /* WPA2-Personnel CCMP : pris en charge */
	RTW_MACOS_SEC_OTHER,        /* WEP, WPA3 seul, entreprise... */
};
int rtw_macos_bss_security(const struct rtw_macos_bss *b);

// Étape 6. Envoie une trame Ethernet (14 octets d'en-tête + données) à la
// box, chiffrée par la puce. 0 si acceptée, -1 si jetée.
int rtw_macos_core_tx_eth(struct rtw_macos_core *core, const uint8_t *eth,
                          uint32_t len);
// Traite les messages EAPOL reçus une fois connecté (nouvelle clé de
// groupe). Bloquant : depuis un thread, après key_fn.
void rtw_macos_core_service(struct rtw_macos_core *core);

#ifdef __cplusplus
}
#endif

#endif /* RTW_CORE_MACOS_H */
