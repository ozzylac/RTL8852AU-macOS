//
//  rtw_macos_log.h
//  RTL8852AU-macOS
//
//  Tampon des derniers messages du code Realtek, publié dans ioreg.
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#ifndef RTW_MACOS_LOG_H
#define RTW_MACOS_LOG_H

#include <stdint.h>

#define RTW_LOG_LINES     64
#define RTW_LOG_LINE_LEN  160

#ifdef __cplusplus
extern "C" {
#endif

void rtw_macos_log_init(void);
void rtw_macos_log_fini(void);

// Copie au plus max messages, du plus ancien au plus récent ; renvoie le nombre copié.
uint32_t rtw_macos_log_copy(char (*out)[RTW_LOG_LINE_LEN], uint32_t max);

#ifdef __cplusplus
}
#endif

#endif /* RTW_MACOS_LOG_H */
