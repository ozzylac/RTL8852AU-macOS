//
//  rtw_core_priv.h
//  RTL8852AU-macOS
//
//  Internal links between rtw_core_macos.c and rtw_mlme_macos.c (C, PHL).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#ifndef RTW_CORE_PRIV_H
#define RTW_CORE_PRIV_H

struct rtw_macos_core;
struct rtw_xmit_req;

/* Received 802.11 frame (no CRC/ICV error), seen by the MLME. */
void rtw_mlme_rx(struct rtw_macos_core *core, const u8 *frame, u32 len);
/* Returns a buffer sent by the MLME. */
enum rtw_phl_status rtw_mlme_tx_recycle(struct rtw_xmit_req *txreq);
/* Before the role is freed: disconnects and frees the event. */
void rtw_mlme_deinit(struct rtw_macos_core *core);

#endif /* RTW_CORE_PRIV_H */
