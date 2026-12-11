/******************************************************************************
 *
 * Copyright(c) 2019 - 2020 Realtek Corporation.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of version 2 of the GNU General Public License as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 *****************************************************************************/
#ifndef _PLTFM_OPS_MACOS_H_
#define _PLTFM_OPS_MACOS_H_

/* RTL8852AU-macOS : implémentations dans RTL8852AU/osdep/osdep_macos.cpp */
#include "phl_types.h"
#include <osdep_macos.h>

static __inline char *_os_strsep(char **s, const char *ct)
{
	return NULL;
}
static __inline int _os_sscanf(const char *buf, const char *fmt, ...)
{
	return 0;
}
static __inline int _os_strcmp(const char *s1, const char *s2)
{
	return strcmp(s1, s2);
}
static __inline int _os_strncmp(const char *s1, const char *s2, size_t n)
{
	return strncmp(s1, s2, n);
}
static __inline char *_os_strcpy(char *dest, const char *src)
{
	memcpy(dest, src, strlen(src) + 1);
	return dest;
}
static inline char *_os_strncpy(char *dest, const char *src, size_t n)
{
	return strncpy(dest, src, n);
}
static __inline char *_os_strpbrk(const char *cs, const char *ct)
{
	const char *p, *q;

	for (p = cs; *p != '\0'; p++)
		for (q = ct; *q != '\0'; q++)
			if (*p == *q)
				return (char *)p;
	return NULL;
}

static __inline char *_os_strchr(const char *s, int c)
{
	while (*s != (char)c)
		if (*s++ == '\0')
			return NULL;
	return (char *)s;
}
static __inline int _os_snprintf(char *str, size_t size, const char *format, ...)
{
	va_list ap;
	int ret;

	va_start(ap, format);
	ret = vsnprintf(str, size, format, ap);
	va_end(ap);
	return ret;
}

static __inline u32 _os_strlen(u8 *buf)
{
	return (u32)strlen((const char *)buf);
}
static __inline void _os_delay_ms(void *h, u32 ms)
{
	rtw_macos_delay_us(ms * 1000);
}
static __inline void _os_delay_us(void *h, u32 us)
{
	rtw_macos_delay_us(us);
}
static __inline void _os_sleep_ms(void *h, u32 ms)
{
	rtw_macos_sleep_ms(ms);
}
static __inline void _os_sleep_us(void *h, u32 us)
{
	rtw_macos_sleep_ms((us + 999) / 1000);
}
static inline u32 _os_get_cur_time_us(void)
{
	return (u32)rtw_macos_time_us();
}
static inline u32 _os_get_cur_time_ms(void)
{
	return (u32)(rtw_macos_time_us() / 1000);
}

static inline u64 _os_modular64(u64 x, u64 y)
{
	return x % y;
}
static inline u64 _os_division64(u64 x, u64 y)
{
	return x / y;
}

#ifdef CONFIG_PCI_HCI
static inline void _os_cache_inv(void *d, _dma *bus_addr_l, _dma *bus_addr_h,
					u32 buf_sz, u8 direction)
{
}
static inline void _os_cache_wback(void *d, _dma *bus_addr_l,
			_dma *bus_addr_h, u32 buf_sz, u8 direction)
{
}

/* txbd, rxbd, wd */
static inline void *_os_shmem_alloc(void *d, _dma *bus_addr_l,
				    _dma *bus_addr_h, u32 buf_sz,
				    u8 cache, u8 direction, void **os_rsvd)
{
	return NULL;
}
static inline void _os_shmem_free(void *d, u8 *vir_addr, _dma *bus_addr_l,
				  _dma *bus_addr_h, u32 buf_sz,
				  u8 cache, u8 direction, void *os_rsvd)
{
	return NULL;
}
#endif

static inline void *_os_pkt_buf_unmap_rx(void *d, _dma bus_addr_l, _dma bus_addr_h, u32 buf_sz)
{
	return NULL;
}

static inline void *_os_pkt_buf_map_rx(void *d, _dma *bus_addr_l, _dma *bus_addr_h,
					u32 buf_sz, void *os_priv)
{
	return NULL;
}

static inline void *_os_pkt_buf_alloc_rx(void *d, _dma *bus_addr_l, _dma *bus_addr_h,
					u32 buf_sz, void **os_priv)
{
	return NULL;
}
static inline u8 *_os_pkt_buf_free_rx(void *d, u8 *vir_addr, _dma bus_addr_l,
				_dma bus_addr_h, u32 buf_sz, void *os_priv)
{
	return NULL;
}

/* phl pre-alloc network layer buffer */
static inline void * _os_alloc_netbuf(void *d, u32 buf_sz, void **os_priv)
{
	void *buf = rtw_macos_malloc(buf_sz);

	*os_priv = buf;
	return buf;
}

/* Free netbuf for error case. (ex. drop rx-reorder packet) */
static inline void _os_free_netbuf(void *d, u8 *vir_addr, u32 buf_sz, void *os_priv)
{
	rtw_macos_free(vir_addr, buf_sz);
}

static __inline void *_os_mem_alloc(void *h, u32 buf_sz)
{
	return rtw_macos_malloc(buf_sz);
}

static __inline void _os_mem_free(void *h, void *buf, u32 buf_sz)
{
	rtw_macos_free(buf, buf_sz);
}
/*physically contiguous memory if the buffer will be accessed by a DMA device*/
static inline void *_os_kmem_alloc(void *h, u32 buf_sz)
{
	return rtw_macos_malloc(buf_sz);
}

/*physically contiguous memory if the buffer will be accessed by a DMA device*/
static inline void _os_kmem_free(void *h, void *buf, u32 buf_sz)
{
	rtw_macos_free(buf, buf_sz);
}
static __inline void _os_mem_set(void *h, void *buf, s8 value, u32 size)
{
	memset(buf, value, size);
}
static __inline void _os_mem_cpy(void *h, void *dest, void *src, u32 size)
{
	memcpy(dest, src, size);
}
static __inline int _os_mem_cmp(void *h, void *ptr1, void *ptr2, u32 size)
{
	return memcmp(ptr1, ptr2, size);
}
static __inline void _os_init_timer(void *h, _os_timer *timer,
		void (*call_back_func)(void *context), void *context,
		const char *sz_id)
{
	*timer = rtw_macos_timer_alloc(call_back_func, context);
}

static __inline void _os_set_timer(void *h, _os_timer *timer, u32 ms_delay)
{
	rtw_macos_timer_set(*timer, ms_delay);
}

static __inline void _os_cancel_timer(void *h, _os_timer *timer)
{
	rtw_macos_timer_cancel(*timer, 1);
}
static inline void _os_cancel_timer_async(void *d, _os_timer *timer)
{
	rtw_macos_timer_cancel(*timer, 0);
}

static __inline void _os_release_timer(void *h, _os_timer *timer)
{
	rtw_macos_timer_free(*timer);
	*timer = NULL;
}
static __inline void _os_mutex_init(void *h, _os_mutex *mutex)
{
	*mutex = rtw_macos_mutex_alloc();
}

static __inline void _os_mutex_deinit(void *h, _os_mutex *mutex)
{
	rtw_macos_mutex_free(*mutex);
	*mutex = NULL;
}

static __inline void _os_mutex_lock(void *h, _os_mutex *mutex)
{
	rtw_macos_mutex_lock(*mutex);
}

static __inline void _os_mutex_unlock(void *h, _os_mutex *mutex)
{
	rtw_macos_mutex_unlock(*mutex);
}

static inline void _os_sema_init(void *h, _os_sema *sema, int int_cnt)
{
	*sema = rtw_macos_sema_alloc(int_cnt);
}

static inline void _os_sema_free(void *h, _os_sema *sema)
{
	rtw_macos_sema_free(*sema);
	*sema = NULL;
}

static inline void _os_sema_up(void *h, _os_sema *sema)
{
	rtw_macos_sema_up(*sema);
}

static inline u8 _os_sema_down(void *h, _os_sema *sema)
{
	rtw_macos_sema_down(*sema);
	return 0; /* success */
}

static __inline void _os_spinlock_init(void *d, _os_lock *plock)
{
	*plock = rtw_macos_spinlock_alloc();
}
static __inline void _os_spinlock_free(void *d, _os_lock *plock)
{
	rtw_macos_spinlock_free(*plock);
	*plock = NULL;
}
static inline void _os_spinlock(void *d, _os_lock *plock,
					enum lock_type type, _os_spinlockfg *flags)
{
	rtw_macos_spinlock_lock(*plock);
}

static inline void _os_spinunlock(void *d, _os_lock *plock,
					enum lock_type type, _os_spinlockfg *flags)
{
	rtw_macos_spinlock_unlock(*plock);
}

/* event */
static __inline void _os_event_init(void *h, _os_event *event)
{
	*event = rtw_macos_event_alloc();
}
static __inline void _os_event_free(void *h, _os_event *event)
{
	rtw_macos_event_free(*event);
	*event = NULL;
}
static __inline void _os_event_reset(void *h, _os_event *event)
{
	rtw_macos_event_reset(*event);
}
static __inline void _os_event_set(void *h, _os_event *event)
{
	rtw_macos_event_set(*event);
}

/*
 * m_sec
 *	== 0 : wait for completion
 *	>  0 : wait for timeout or completion
 * return value
 *	0:timeout
 *	otherwise:success
 */
static __inline int _os_event_wait(void *h, _os_event *event, u32 m_sec)
{
	return rtw_macos_event_wait(*event, m_sec);
}

static inline int _os_test_and_clear_bit(int nr, unsigned long *addr)
{
	unsigned long mask = 1UL << nr;

	return (__sync_fetch_and_and(addr, ~mask) & mask) != 0;
}
static inline int _os_test_and_set_bit(int nr, unsigned long *addr)
{
	unsigned long mask = 1UL << nr;

	return (__sync_fetch_and_or(addr, mask) & mask) != 0;
}
/* Atomic integer operations */
static __inline void _os_atomic_set(void *d, _os_atomic *v, int i)
{
	__sync_lock_test_and_set(v, i);
}

static __inline int _os_atomic_read(void *d, _os_atomic *v)
{
	return __sync_fetch_and_add(v, 0);
}

static __inline void _os_atomic_add(void *d, _os_atomic *v, int i)
{
	__sync_fetch_and_add(v, i);
}
static __inline void _os_atomic_sub(void *d, _os_atomic *v, int i)
{
	__sync_fetch_and_sub(v, i);
}

static __inline void _os_atomic_inc(void *d, _os_atomic *v)
{
	__sync_fetch_and_add(v, 1);
}

static __inline void _os_atomic_dec(void *d, _os_atomic *v)
{
	__sync_fetch_and_sub(v, 1);
}

static __inline int _os_atomic_add_return(void *d, _os_atomic *v, int i)
{
	return __sync_add_and_fetch(v, i);
}

static __inline int _os_atomic_sub_return(void *d, _os_atomic *v, int i)
{
	return __sync_sub_and_fetch(v, i);
}

static __inline int _os_atomic_inc_return(void *d, _os_atomic *v)
{
	return __sync_add_and_fetch(v, 1);
}

static __inline int _os_atomic_dec_return(void *d, _os_atomic *v)
{
	return __sync_sub_and_fetch(v, 1);
}
/*
static __inline bool _os_atomic_inc_unless(void *d, _os_atomic *v, int u)
{
	int cur = __sync_fetch_and_add(v, 0);

	while (cur != u) {
		int old = __sync_val_compare_and_swap(v, cur, cur + 1);
		if (old == cur)
			return true;
		cur = old;
	}
	return false;
}
*/
static inline u8 _os_tasklet_init(void *drv_priv, _os_tasklet *task,
	void (*call_back_func)(void* context), void *context)
{
	*task = rtw_macos_work_alloc(call_back_func, (void *)task);
	return *task != NULL ? 0 : 1;
}
static inline u8 _os_tasklet_deinit(void *drv_priv, _os_tasklet *task)
{
	rtw_macos_work_free(*task);
	*task = NULL;
	return 0;
}
static inline u8 _os_tasklet_schedule(void *drv_priv, _os_tasklet *task)
{
	rtw_macos_work_schedule(*task);
	return 0;
}

static __inline u8 _os_thread_init(	void *drv_priv, _os_thread *thread,
					int (*call_back_func)(void * context),
					void *context,
					const char namefmt[])
{
	*thread = rtw_macos_thread_start(call_back_func, context, namefmt);
	return *thread != NULL ? RTW_PHL_STATUS_SUCCESS : RTW_PHL_STATUS_FAILURE;
}
static __inline u8 _os_thread_deinit(void *drv_priv, _os_thread *thread)
{
	rtw_macos_thread_deinit(*thread);
	*thread = NULL;
	return RTW_PHL_STATUS_SUCCESS;
}
static __inline enum rtw_phl_status _os_thread_schedule(void *drv_priv, _os_thread *thread)
{
	return RTW_PHL_STATUS_SUCCESS;
}
static inline void _os_thread_stop(void *drv_priv, _os_thread *thread)
{
	rtw_macos_thread_stop(*thread);
}
static inline int _os_thread_check_stop(void *drv_priv, _os_thread *thread)
{
	return rtw_macos_thread_check_stop(*thread);
}
static inline int _os_thread_wait_stop(void *drv_priv, _os_thread *thread)
{
	rtw_macos_thread_wait_stop(*thread);
	return RTW_PHL_STATUS_SUCCESS;
}

#if 0 /* TODO */
static inline _os_thread _os_thread_start(int (*threadfn)(void *data),
	void *data, const char namefmt[])
{
	return 0;
}
static inline bool _os_thread_stop(_os_thread th)
{
	return 0;
}
static inline void _os_thread_wait_stop(void)
{
}
static inline int _os_thread_check_stop(void)
{
	return 0;
}
#endif

static inline u8 _os_workitem_init(void *drv_priv, _os_workitem *workitem,
			void (*call_back_func)(void* context), void *context)
{
	*workitem = rtw_macos_work_alloc(call_back_func, context);
	return *workitem != NULL ? 0 : 1;
}
static inline u8 _os_workitem_schedule(void *drv_priv, _os_workitem *workitem)
{
	rtw_macos_work_schedule(*workitem);
	return 0;
}
static inline u8 _os_workitem_deinit(void *drv_priv, _os_workitem *workitem)
{
	rtw_macos_work_free(*workitem);
	*workitem = NULL;
	return 0;
}

/* File Operation */
static inline u32 _os_read_file(const char *path, u8 *buf, u32 sz)
{
	/* OS Dependent API */
	return 0;
}

#ifdef CONFIG_PCI_HCI
static __inline u8 _os_read8_pcie(void *h, u32 addr)
{
	return 0;
}
static __inline u16 _os_read16_pcie(void *h, u32 addr)
{
	return 0;

}
static __inline u32 _os_read32_pcie(void *h, u32 addr)
{
	return 0;
}

static __inline u32 _os_write8_pcie(void *h, u32 addr, u8 val)
{
	return 0;
}
static __inline u32 _os_write16_pcie(void *h, u32 addr, u16 val)
{
	return 0;
}
static __inline u32 _os_write32_pcie(void *h, u32 addr, u32 val)
{
	return 0;
}
#endif/*#ifdef CONFIG_PCI_HCI*/

#ifdef CONFIG_USB_HCI
static __inline u32 _os_usbctrl_vendorreq(void *h, u8 request, u16 value,
			u16 index, void *pdata, u16 len, u8 requesttype)
{
	return rtw_macos_usbctrl_vendorreq(h, request, value, index, pdata, len, requesttype);
}

static inline int os_usb_tx(void *h, u8 *tx_buf_ptr,
			u8 bulk_id, u32 len, u8 *pkt_data_buf)
{
	return rtw_macos_usb_tx(h, tx_buf_ptr, bulk_id, len, pkt_data_buf);
}

/* Comme pltfm_ops_linux.h : jetons de transfert gérés par osdep_macos.cpp */
static __inline u8 os_out_token_alloc(void *drv_priv)
{
	return 0; /* RTW_PHL_STATUS_SUCCESS */
}

static __inline void os_out_token_free(void *drv_priv)
{
}

static __inline void os_enable_usb_out_pipes(void *drv_priv)
{
}

static __inline void os_disable_usb_out_pipes(void *drv_priv)
{
	rtw_macos_usb_cancel_out(drv_priv);
}

static __inline u8 os_in_token_alloc(void *drv_priv)
{
	return 0;
}

static __inline void os_in_token_free(void *drv_priv)
{
}

/* rtw_usb_read_port() : lecture asynchrone ; à la fin, osdep_macos.cpp
 * appelle rtw_phl_post_in_complete(). 0 = RTW_PHL_STATUS_SUCCESS. */
static __inline u8 os_send_usb_in_token(void *drv_priv, void *rxobj, u8 *inbuf,
					u32 inbuf_len, u8 pipe_idx, u8 minLen)
{
	return rtw_macos_usb_read_port(drv_priv, rxobj, inbuf, inbuf_len,
				       pipe_idx, minLen);
}

static __inline void os_enable_usb_in_pipes(void *drv_priv)
{
}

static __inline void os_disable_usb_in_pipes(void *drv_priv)
{
	rtw_macos_usb_cancel_in(drv_priv);
}

#endif /*CONFIG_USB_HCI*/

#ifdef CONFIG_SDIO_HCI
static __inline u8 _os_sdio_cmd52_r8(void *d, u32 offset)
{
	return 0;
}

static __inline u8 _os_sdio_cmd53_r8(void *d, u32 offset)
{
	return 0;
}

static __inline u16 _os_sdio_cmd53_r16(void *d, u32 offset)
{
	return 0;
}

static __inline u32 _os_sdio_cmd53_r32(void *d, u32 offset)
{
	return 0;
}

static __inline u8 _os_sdio_cmd53_rn(void *d, u32 offset, u32 size, u8 *data)
{
	return 0;
}

static __inline u8 _os_sdio_cmd53_r(void *d, u32 offset, u32 size, u8 *data)
{
	/* TODO: implement read RX FIFO */
	return 0;
}

static __inline void _os_sdio_cmd52_w8(void *d, u32 offset, u8 val)
{
}

static __inline void _os_sdio_cmd53_w8(void *d, u32 offset, u8 val)
{
}

static __inline void _os_sdio_cmd53_w16(void *d, u32 offset, u16 val)
{
}

static __inline void _os_sdio_cmd53_w32(void *d, u32 offset, u32 val)
{
}

static __inline void _os_sdio_cmd53_wn(void *d, u32 offset, u32 size, u8 *data)
{
}

static __inline void _os_sdio_cmd53_w(void *d, u32 offset, u32 size, u8 *data)
{
}

static __inline u8 _os_sdio_f0_read(void *d, u32 addr, void *buf, size_t len)
{
	return 0;
}

static __inline u8 _os_sdio_read_cia_r8(void *d, u32 addr)
{
	return 0;
}
#endif /*CONFIG_SDIO_HCI*/

/* temp os dependency */

/* can delete if osdep ready */


#endif /*_PLTFM_OPS_MACOS_H_*/
