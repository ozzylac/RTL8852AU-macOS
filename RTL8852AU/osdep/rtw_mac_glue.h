//
//  rtw_mac_glue.h
//  RTL8852AU-macOS
//
//  Interface entre le kext (C++) et le code MAC de Realtek (C).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#ifndef RTW_MAC_GLUE_H
#define RTW_MAC_GLUE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum rtw_macos_step {
	RTW_MACOS_STEP_NONE = 0,
	RTW_MACOS_STEP_ALLOC,      /* réserve de paquets H2C */
	RTW_MACOS_STEP_OPS_INIT,   /* mac_ax_ops_init */
	RTW_MACOS_STEP_FAST_INIT,  /* allumage, préparation, firmware */
	RTW_MACOS_STEP_DONE,
};

struct rtw_macos_mac_result {
	uint32_t step;
	uint32_t status;       /* code MAC (errors.h), 0 = succès */
	uint8_t chip_id;       /* enum mac_ax_chip_id */
	uint8_t cv;
	uint8_t pwr_state;     /* adapter->sm.pwr */
	uint8_t fw_ready;
	uint8_t fw_major, fw_minor, fw_sub, fw_idx;
	uint8_t h2c_bulk_id;
	uint32_t tx_count;
	uint32_t tx_bytes;
	uint32_t tx_errors;
};

// io : RtlUsbIo * (registres et bulk OUT déjà prêts). Bloquant : à appeler
// depuis un thread où l'on peut dormir.
uint32_t rtw_macos_mac_start(void *io, struct rtw_macos_mac_result *res);
void rtw_macos_mac_stop(void);

#ifdef __cplusplus
}
#endif

#endif /* RTW_MAC_GLUE_H */
