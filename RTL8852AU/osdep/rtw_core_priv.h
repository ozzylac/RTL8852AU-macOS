//
//  rtw_core_priv.h
//  RTL8852AU-macOS
//
//  Liens internes entre rtw_core_macos.c et rtw_mlme_macos.c (C, PHL).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#ifndef RTW_CORE_PRIV_H
#define RTW_CORE_PRIV_H

struct rtw_macos_core;
struct rtw_xmit_req;

/* Trame 802.11 reçue (sans erreur CRC/ICV), vue par la MLME. */
void rtw_mlme_rx(struct rtw_macos_core *core, const u8 *frame, u32 len);
/* Rend un tampon envoyé par la MLME. */
enum rtw_phl_status rtw_mlme_tx_recycle(struct rtw_xmit_req *txreq);
/* Avant la libération du rôle : déconnecte et libère l'événement. */
void rtw_mlme_deinit(struct rtw_macos_core *core);

#endif /* RTW_CORE_PRIV_H */
