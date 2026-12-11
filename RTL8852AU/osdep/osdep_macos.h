//
//  osdep_macos.h
//  RTL8852AU-macOS
//
//  Couche système macOS appelée par le code Realtek (pltfm_ops_macos.h et
//  callbacks de mac_ax). Implémentée en C++ dans osdep_macos.cpp.
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#ifndef OSDEP_MACOS_H
#define OSDEP_MACOS_H

#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Mémoire */
void *rtw_macos_malloc(uint32_t size);
void rtw_macos_free(void *buf, uint32_t size);

/* Temps */
void rtw_macos_delay_us(uint32_t us);   /* attente active */
void rtw_macos_sleep_ms(uint32_t ms);   /* endort le thread */
uint64_t rtw_macos_time_us(void);

/* Verrous (pointeurs opaques) */
void *rtw_macos_mutex_alloc(void);
void rtw_macos_mutex_free(void *m);
void rtw_macos_mutex_lock(void *m);
void rtw_macos_mutex_unlock(void *m);

void *rtw_macos_spinlock_alloc(void);
void rtw_macos_spinlock_free(void *l);
void rtw_macos_spinlock_lock(void *l);
void rtw_macos_spinlock_unlock(void *l);

/* Messages */
void rtw_macos_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void rtw_macos_vlog(const char *fmt, va_list ap);

/* Registres, pour les callbacks de mac_ax. Une erreur USB donne 0 en lecture
 * (comme Linux) et incrémente rtw_macos_io_errors. */
uint8_t rtw_macos_reg_r8(void *h, uint32_t addr);
uint16_t rtw_macos_reg_r16(void *h, uint32_t addr);
uint32_t rtw_macos_reg_r32(void *h, uint32_t addr);
void rtw_macos_reg_w8(void *h, uint32_t addr, uint8_t val);
void rtw_macos_reg_w16(void *h, uint32_t addr, uint16_t val);
void rtw_macos_reg_w32(void *h, uint32_t addr, uint32_t val);
extern volatile uint32_t rtw_macos_io_errors;
extern volatile uint32_t rtw_macos_io_last_error;  /* IOReturn */
extern volatile uint32_t rtw_macos_io_last_addr;

/* USB : h est le drv_priv passé au code Realtek (RtlUsbIo *).
 * rtw_macos_usb_tx : 1 si envoyé, 0 sinon. */
uint32_t rtw_macos_usbctrl_vendorreq(void *h, uint8_t request, uint16_t value,
                                     uint16_t index, void *pdata, uint16_t len,
                                     uint8_t requesttype);
int rtw_macos_usb_tx(void *h, uint8_t *tx_buf_ptr, uint8_t bulk_id, uint32_t len,
                     uint8_t *pkt_data_buf);

#ifdef __cplusplus
}
#endif

#endif /* OSDEP_MACOS_H */
