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

struct rtw_macos_bss {
	uint8_t bssid[6];
	uint8_t ssid_len;
	char ssid[33];
	uint8_t channel;
	int8_t rssi_dbm;
	uint16_t capability;
	uint32_t seen;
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
};

// drv_priv : la struct rtw_macos_dev passée à la PHL. Bloquant.
uint32_t rtw_macos_core_start(struct rtw_macos_core *core, void *drv_priv,
                              uint8_t usb_speed, uint16_t bulkout_size,
                              uint8_t in_num, uint8_t out_num);
void rtw_macos_core_stop(struct rtw_macos_core *core);
uint32_t rtw_macos_core_scan(struct rtw_macos_core *core);
uint32_t rtw_macos_core_copy_bss(struct rtw_macos_core *core,
                                 struct rtw_macos_bss *out, uint32_t max);

#ifdef __cplusplus
}
#endif

#endif /* RTW_CORE_MACOS_H */
