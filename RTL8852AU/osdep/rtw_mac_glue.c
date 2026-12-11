//
//  rtw_mac_glue.c
//  RTL8852AU-macOS
//
//  Branche le code MAC de Realtek (phl/hal_g6/mac, « mac_ax ») sur le kext :
//  fonctions de rappel (struct mac_ax_pltfm_cb), paquets H2C, puis
//  démarrage comme rtw_hal_mac_hal_fast_init() (phl/hal_g6/hal_api_mac.c) :
//  mise sous tension, préparation, puis chargement du firmware.
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#include "hal_headers_le.h"
#include "mac/mac_ax.h"
#include "rtw_mac_glue.h"

/* drv_adapter et phl_adapter donnés à mac_ax : notre RtlUsbIo. */
static void *glue_io;
static struct mac_ax_adapter *glue_mac;
static struct mac_ax_ops *glue_ops;
static struct mac_ax_pltfm_cb glue_cb;
static struct rtw_macos_mac_result *glue_res;

/* --- Registres --------------------------------------------------------------- */

static u8 glue_reg_r8(void *drv, u32 addr)
{
	return rtw_macos_reg_r8(drv, addr);
}

static u16 glue_reg_r16(void *drv, u32 addr)
{
	return rtw_macos_reg_r16(drv, addr);
}

static u32 glue_reg_r32(void *drv, u32 addr)
{
	return rtw_macos_reg_r32(drv, addr);
}

static void glue_reg_w8(void *drv, u32 addr, u8 val)
{
	rtw_macos_reg_w8(drv, addr, val);
}

static void glue_reg_w16(void *drv, u32 addr, u16 val)
{
	rtw_macos_reg_w16(drv, addr, val);
}

static void glue_reg_w32(void *drv, u32 addr, u32 val)
{
	rtw_macos_reg_w32(drv, addr, val);
}

/* --- Paquets H2C --------------------------------------------------------------
 * Sous Linux, la PHL tient une réserve de paquets (phl_tx.c) recyclés après
 * l'envoi USB. Ici les envois sont synchrones et faits un par un pendant
 * l'initialisation : un paquet par type suffit, remis à zéro à chaque demande
 * comme _phl_reset_h2c_pkt(). */

static const u32 h2c_body_len[H2CB_TYPE_MAX] = {
	H2C_CMD_LEN, H2C_DATA_LEN, H2C_LONG_DATA_LEN
};

static struct rtw_h2c_pkt h2c_pkt[H2CB_TYPE_MAX];

static u32 h2c_buf_len(int type)
{
	return FWCMD_HDR_LEN + _WD_BODY_LEN + h2c_body_len[type];
}

static void h2c_pool_free(void)
{
	int i;

	for (i = 0; i < H2CB_TYPE_MAX; i++) {
		if (h2c_pkt[i].vir_head != NULL)
			rtw_macos_free(h2c_pkt[i].vir_head, h2c_buf_len(i));
		memset(&h2c_pkt[i], 0, sizeof(h2c_pkt[i]));
	}
}

static int h2c_pool_alloc(void)
{
	int i;

	for (i = 0; i < H2CB_TYPE_MAX; i++) {
		h2c_pkt[i].vir_head = rtw_macos_malloc(h2c_buf_len(i));
		if (h2c_pkt[i].vir_head == NULL) {
			h2c_pool_free();
			return -1;
		}
		h2c_pkt[i].type = (u8)i;
	}
	return 0;
}

static struct rtw_h2c_pkt *glue_query_h2c(struct rtw_phl_com_t *phl_com,
					  struct rtw_hal_com_t *hal_com,
					  enum rtw_h2c_pkt_type type)
{
	struct rtw_h2c_pkt *pkt;
	u32 buf_len;

	if (type >= H2CB_TYPE_MAX)
		return NULL;

	pkt = &h2c_pkt[type];
	buf_len = h2c_buf_len(type);

	memset(pkt->vir_head, 0, buf_len);
	pkt->buf_len = buf_len;
	pkt->id = 0;
	pkt->host_idx = 0;
	pkt->data_len = 0;
	pkt->h2c_seq = 0;
	pkt->vir_data = pkt->vir_head + FWCMD_HDR_LEN + _WD_BODY_LEN;
	pkt->vir_tail = pkt->vir_data;
	pkt->vir_end = pkt->vir_data + h2c_body_len[type];

	return pkt;
}

static enum rtw_hal_status glue_recycle_h2c(struct rtw_phl_com_t *phl_com,
					    struct rtw_h2c_pkt *pkt)
{
	return RTW_HAL_STATUS_SUCCESS;
}

/* phl_pltfm_tx_usb() : bulk OUT du canal DMA H2C, envoyé depuis vir_data
 * (égal à vir_head une fois l'en-tête et le descripteur ajoutés). */
static enum rtw_hal_status glue_tx(struct rtw_phl_com_t *phl_com,
				   struct rtw_hal_com_t *hal_com,
				   struct rtw_h2c_pkt *pkt)
{
	u8 bulk_id;
	int ok;

	if (glue_mac == NULL || pkt == NULL || pkt->data_len == 0)
		return RTW_HAL_STATUS_FAILURE;

	bulk_id = glue_ops->intf_ops->get_bulkout_id(glue_mac, MAC_AX_DMA_H2C, 0);
	ok = rtw_macos_usb_tx(glue_io, NULL, bulk_id, pkt->data_len, pkt->vir_data);

	if (glue_res != NULL) {
		glue_res->h2c_bulk_id = bulk_id;
		if (ok) {
			glue_res->tx_count++;
			glue_res->tx_bytes += pkt->data_len;
		} else {
			glue_res->tx_errors++;
		}
	}

	return ok ? RTW_HAL_STATUS_SUCCESS : RTW_HAL_STATUS_FAILURE;
}

/* --- Système ------------------------------------------------------------------ */

static void glue_free(void *drv, void *buf, u32 size)
{
	rtw_macos_free(buf, size);
}

static void *glue_malloc(void *drv, u32 size)
{
	return rtw_macos_malloc(size);
}

static void glue_memcpy(void *drv, void *dest, void *src, u32 size)
{
	memcpy(dest, src, size);
}

static void glue_memset(void *drv, void *addr, u8 val, u32 size)
{
	memset(addr, val, size);
}

static s32 glue_memcmp(void *drv, void *ptr1, void *ptr2, u32 num)
{
	return memcmp(ptr1, ptr2, num);
}

static void glue_delay_us(void *drv, u32 us)
{
	rtw_macos_delay_us(us);
}

static void glue_delay_ms(void *drv, u32 ms)
{
	/* Toujours appelé depuis notre thread d'init : on peut dormir. */
	rtw_macos_sleep_ms(ms);
}

static void glue_mutex_init(void *drv, mac_ax_mutex *mutex)
{
	*mutex = rtw_macos_mutex_alloc();
}

static void glue_mutex_deinit(void *drv, mac_ax_mutex *mutex)
{
	rtw_macos_mutex_free(*mutex);
	*mutex = NULL;
}

static void glue_mutex_lock(void *drv, mac_ax_mutex *mutex)
{
	rtw_macos_mutex_lock(*mutex);
}

static void glue_mutex_unlock(void *drv, mac_ax_mutex *mutex)
{
	rtw_macos_mutex_unlock(*mutex);
}

/* hal_mac_msg_print() : on garde erreurs, avertissements et infos. */
static void glue_msg_print(void *drv, u8 dbg_level, s8 *fmt, ...)
{
	va_list ap;

	if (dbg_level > _PHL_INFO_)
		return;

	va_start(ap, fmt);
	rtw_macos_vlog((const char *)fmt, ap);
	va_end(ap);
}

static void glue_event_notify(void *drv, enum mac_ax_feature mac_ft,
			      enum mac_ax_status stat, u8 *buf, u32 size)
{
	rtw_macos_log("[MAC] event %d status %d", mac_ft, stat);
}

static void glue_ser_l2_notify(void *phl_com, void *hal_com)
{
	rtw_macos_log("[MAC] SER L2");
}

/* --- Chaînes (commandes de debug de mac_ax) ------------------------------------ */

static s32 glue_sprintf(void *drv, char *buf, size_t size, const char *fmt, ...)
{
	va_list ap;
	int ret;

	va_start(ap, fmt);
	ret = vsnprintf(buf, size, fmt, ap);
	va_end(ap);
	if (ret >= 0)
		ret = (int)strlen(buf);
	return ret;
}

static s32 glue_strcmp(void *drv, const char *s1, const char *s2)
{
	return strcmp(s1, s2);
}

static char *glue_strpbrk(void *drv, const char *cs, const char *ct)
{
	const char *p, *q;

	for (p = cs; *p != '\0'; p++)
		for (q = ct; *q != '\0'; q++)
			if (*p == *q)
				return (char *)p;
	return NULL;
}

static char *glue_strsep(void *drv, char **s, const char *ct)
{
	char *sbegin = *s;
	char *end;

	if (sbegin == NULL)
		return NULL;
	end = glue_strpbrk(drv, sbegin, ct);
	if (end != NULL)
		*end++ = '\0';
	*s = end;
	return sbegin;
}

static u32 glue_strlen(void *drv, char *buf)
{
	return (u32)strlen(buf);
}

static char *glue_strcpy(void *drv, char *dest, const char *src)
{
	memcpy(dest, src, strlen(src) + 1);
	return dest;
}

static u32 glue_strtoul(void *drv, const char *buf, u32 base)
{
	u32 val = 0;

	if (base != 16)
		base = 10;
	for (; *buf != '\0'; buf++) {
		u32 d;
		char c = *buf;

		if (c >= '0' && c <= '9')
			d = (u32)(c - '0');
		else if (base == 16 && c >= 'a' && c <= 'f')
			d = (u32)(c - 'a' + 10);
		else if (base == 16 && c >= 'A' && c <= 'F')
			d = (u32)(c - 'A' + 10);
		else
			break;
		val = val * base + d;
	}
	return val;
}

static void glue_cb_init(void)
{
	memset(&glue_cb, 0, sizeof(glue_cb));

	glue_cb.reg_r8 = glue_reg_r8;
	glue_cb.reg_r16 = glue_reg_r16;
	glue_cb.reg_r32 = glue_reg_r32;
	glue_cb.reg_w8 = glue_reg_w8;
	glue_cb.reg_w16 = glue_reg_w16;
	glue_cb.reg_w32 = glue_reg_w32;

	glue_cb.tx = glue_tx;
	glue_cb.rtl_query_h2c = glue_query_h2c;
	glue_cb.rtl_recycle_h2c = glue_recycle_h2c;

	glue_cb.rtl_free = glue_free;
	glue_cb.rtl_malloc = glue_malloc;
	glue_cb.rtl_memcpy = glue_memcpy;
	glue_cb.rtl_memset = glue_memset;
	glue_cb.rtl_memcmp = glue_memcmp;
	glue_cb.rtl_delay_us = glue_delay_us;
	glue_cb.rtl_delay_ms = glue_delay_ms;

	glue_cb.rtl_mutex_init = glue_mutex_init;
	glue_cb.rtl_mutex_deinit = glue_mutex_deinit;
	glue_cb.rtl_mutex_lock = glue_mutex_lock;
	glue_cb.rtl_mutex_unlock = glue_mutex_unlock;

	glue_cb.msg_print = glue_msg_print;
	glue_cb.event_notify = glue_event_notify;
	glue_cb.ser_l2_notify = glue_ser_l2_notify;

	glue_cb.rtl_sprintf = glue_sprintf;
	glue_cb.rtl_strcmp = glue_strcmp;
	glue_cb.rtl_strsep = glue_strsep;
	glue_cb.rtl_strlen = glue_strlen;
	glue_cb.rtl_strcpy = glue_strcpy;
	glue_cb.rtl_strpbrk = glue_strpbrk;
	glue_cb.rtl_strtoul = glue_strtoul;
}

/* --- Démarrage ------------------------------------------------------------------ */

u32 rtw_macos_mac_start(void *io, struct rtw_macos_mac_result *res)
{
	struct mac_ax_trx_info trx_info;
	struct mac_ax_fwdl_info fwdl_info;
	struct mac_ax_intf_info intf_info;
	u32 ret;

	memset(res, 0, sizeof(*res));
	glue_res = res;
	glue_io = io;

	if (h2c_pool_alloc() != 0) {
		res->step = RTW_MACOS_STEP_ALLOC;
		res->status = MACBUFALLOC;
		return res->status;
	}

	/* rtw_hal_mac_init() */
	glue_cb_init();
	res->step = RTW_MACOS_STEP_OPS_INIT;
	ret = mac_ax_ops_init(io, &glue_cb, MAC_AX_INTF_USB, &glue_mac, &glue_ops);
	if (ret != MACSUCCESS || glue_mac == NULL) {
		res->status = ret != MACSUCCESS ? ret : MACADAPTER;
		glue_mac = NULL;
		h2c_pool_free();
		return res->status;
	}
	mac_ax_phl_init(io, glue_mac);

	res->chip_id = glue_mac->hw_info->chip_id;
	res->cv = glue_mac->hw_info->cv;

	/* rtw_hal_mac_hal_fast_init() avec le firmware NIC intégré (fw_from_hdr) */
	memset(&trx_info, 0, sizeof(trx_info));
	trx_info.trx_mode = MAC_AX_TRX_NORMAL;
	trx_info.qta_mode = MAC_AX_QTA_SCC;

	memset(&fwdl_info, 0, sizeof(fwdl_info));
	fwdl_info.fw_en = 1;
	fwdl_info.dlram_en = 1;
	fwdl_info.dlrom_en = 0;
	fwdl_info.fw_from_hdr = 1;
	fwdl_info.fw_cat = RTW_FW_NIC;

	memset(&intf_info, 0, sizeof(intf_info));

	res->step = RTW_MACOS_STEP_FAST_INIT;
	ret = glue_ops->hal_fast_init(glue_mac, &trx_info, &fwdl_info, &intf_info);
	res->status = ret;

	res->fw_major = glue_mac->fw_info.major_ver;
	res->fw_minor = glue_mac->fw_info.minor_ver;
	res->fw_sub = glue_mac->fw_info.sub_ver;
	res->fw_idx = glue_mac->fw_info.sub_idx;
	res->fw_ready = glue_mac->sm.fwdl == MAC_AX_FWDL_INIT_RDY;
	res->pwr_state = glue_mac->sm.pwr;

	if (ret == MACSUCCESS)
		res->step = RTW_MACOS_STEP_DONE;
	return ret;
}

void rtw_macos_mac_stop(void)
{
	if (glue_mac != NULL) {
		mac_ax_ops_exit(glue_mac);
		glue_mac = NULL;
		glue_ops = NULL;
	}
	h2c_pool_free();
	glue_res = NULL;
	glue_io = NULL;
}
