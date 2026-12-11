//
//  osdep_macos.h
//  RTL8852AU-macOS
//
//  macOS system layer called by the Realtek code (pltfm_ops_macos.h and
//  mac_ax callbacks). Implemented in C++ in osdep_macos.cpp.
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

/* Memory */
void *rtw_macos_malloc(uint32_t size);
void rtw_macos_free(void *buf, uint32_t size);

/* Temps */
void rtw_macos_delay_us(uint32_t us);   /* attente active */
void rtw_macos_sleep_ms(uint32_t ms);   /* puts the thread to sleep */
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

/* Timers (Linux timer_list): callback in a thread_call */
void *rtw_macos_timer_alloc(void (*fn)(void *), void *ctx);
void rtw_macos_timer_set(void *t, uint32_t ms);
void rtw_macos_timer_cancel(void *t, int wait);
void rtw_macos_timer_free(void *t);

/* Counting semaphores */
void *rtw_macos_sema_alloc(int count);
void rtw_macos_sema_free(void *s);
void rtw_macos_sema_up(void *s);
void rtw_macos_sema_down(void *s);

/* Events (Linux struct completion). wait: 0 = timed out. ms = 0: no limit */
void *rtw_macos_event_alloc(void);
void rtw_macos_event_free(void *e);
void rtw_macos_event_set(void *e);
void rtw_macos_event_reset(void *e);
int rtw_macos_event_wait(void *e, uint32_t ms);

/* Deferred work (tasklet, work_struct) */
void *rtw_macos_work_alloc(void (*fn)(void *), void *arg);
void rtw_macos_work_schedule(void *w);
void rtw_macos_work_free(void *w);

/* Threads (kthread) */
void *rtw_macos_thread_start(int (*fn)(void *), void *ctx, const char *name);
void rtw_macos_thread_stop(void *t);
int rtw_macos_thread_check_stop(void *t);
void rtw_macos_thread_wait_stop(void *t);
void rtw_macos_thread_deinit(void *t);

/* Messages */
void rtw_macos_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void rtw_macos_vlog(const char *fmt, va_list ap);

/* Registers, for the mac_ax callbacks. A USB error reads as 0
 * (like Linux) and increments rtw_macos_io_errors. */
uint8_t rtw_macos_reg_r8(void *h, uint32_t addr);
uint16_t rtw_macos_reg_r16(void *h, uint32_t addr);
uint32_t rtw_macos_reg_r32(void *h, uint32_t addr);
void rtw_macos_reg_w8(void *h, uint32_t addr, uint8_t val);
void rtw_macos_reg_w16(void *h, uint32_t addr, uint16_t val);
void rtw_macos_reg_w32(void *h, uint32_t addr, uint32_t val);
extern volatile uint32_t rtw_macos_io_errors;
extern volatile uint32_t rtw_macos_io_last_error;  /* IOReturn */
extern volatile uint32_t rtw_macos_io_last_addr;

/* USB: h is the drv_priv passed to the Realtek code (RtlUsbIo *).
 * PHL conventions: 0 = RTW_PHL_STATUS_SUCCESS. */
int rtw_macos_usb_attach(void *h);      /* before rtw_phl_init */
void rtw_macos_usb_set_phl(void *phl);  /* right after rtw_phl_init */
void rtw_macos_usb_quiesce(void);       /* after rtw_phl_stop */
void rtw_macos_usb_detach(void);        /* after rtw_phl_deinit */
extern volatile uint32_t rtw_macos_tx_count;
extern volatile uint32_t rtw_macos_tx_errors;
uint32_t rtw_macos_usbctrl_vendorreq(void *h, uint8_t request, uint16_t value,
                                     uint16_t index, void *pdata, uint16_t len,
                                     uint8_t requesttype);
int rtw_macos_usb_tx(void *h, uint8_t *tx_buf_ptr, uint8_t bulk_id, uint32_t len,
                     uint8_t *pkt_data_buf);
void rtw_macos_usb_cancel_out(void *h);

/* Asynchronous bulk IN read (rtw_usb_read_port): 0 if started, 1 otherwise.
 * On completion: rtw_phl_post_in_complete(phl, rxobj, length, status). */
uint8_t rtw_macos_usb_read_port(void *h, void *rxobj, uint8_t *inbuf,
                                uint32_t inbuf_len, uint8_t pipe_idx, uint8_t min_len);
void rtw_macos_usb_cancel_in(void *h);

#ifdef __cplusplus
}

#include <kern/thread_call.h>
// thread_call that never runs concurrently with itself (ONCE option).
thread_call_t rtw_macos_call_alloc(thread_call_func_t fn, thread_call_param_t p0);
#endif

#endif /* OSDEP_MACOS_H */
