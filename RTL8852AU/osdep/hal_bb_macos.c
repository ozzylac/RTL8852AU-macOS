//
//  hal_bb_macos.c
//  RTL8852AU-macOS
//
//  Fonctions de la HAL (hors mac_ax) que mac_ax appelle. On n'embarque pas
//  encore phy/bb : leur logique est recopiée ici depuis le code Realtek.
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#include "hal_headers_le.h"

/* phl/hal_g6/phy/bb/halbb_api.c : halbb_get_txsc() (sans les traces BB_DBG) */
u8 rtw_hal_bb_get_txsc(struct rtw_hal_com_t *hal_com, u8 pri_ch,
		       u8 central_ch, enum channel_width cbw, enum channel_width dbw)
{
	u8 txsc_idx = 0;
	u8 tmp = 0;

	if ((cbw == dbw) || (cbw == CHANNEL_WIDTH_20))
		return 0;

	switch (cbw) {
	case CHANNEL_WIDTH_40:
		txsc_idx = pri_ch > central_ch ? 1 : 2;
		break;
	case CHANNEL_WIDTH_80:
		if (dbw == CHANNEL_WIDTH_20) {
			if (pri_ch > central_ch)
				txsc_idx = (pri_ch - central_ch) >> 1;
			else
				txsc_idx = ((central_ch - pri_ch) >> 1) + 1;
		} else {
			txsc_idx = pri_ch > central_ch ? 9 : 10;
		}
		break;
	case CHANNEL_WIDTH_160:
		if (pri_ch > central_ch)
			tmp = (pri_ch - central_ch) >> 1;
		else
			tmp = ((central_ch - pri_ch) >> 1) + 1;

		if (dbw == CHANNEL_WIDTH_20) {
			txsc_idx = tmp;
		} else if (dbw == CHANNEL_WIDTH_40) {
			if ((tmp == 1) || (tmp == 3))
				txsc_idx = 9;
			else if ((tmp == 5) || (tmp == 7))
				txsc_idx = 11;
			else if ((tmp == 2) || (tmp == 4))
				txsc_idx = 10;
			else if ((tmp == 6) || (tmp == 8))
				txsc_idx = 12;
			else
				return 0xff;
		} else {
			txsc_idx = pri_ch > central_ch ? 13 : 14;
		}
		break;
	case CHANNEL_WIDTH_80_80:
		if (dbw == CHANNEL_WIDTH_20) {
			if (pri_ch > central_ch)
				txsc_idx = (10 - (pri_ch - central_ch)) >> 1;
			else
				txsc_idx = ((central_ch - pri_ch) >> 1) + 5;
		} else if (dbw == CHANNEL_WIDTH_40) {
			txsc_idx = pri_ch > central_ch ? 10 : 12;
		} else {
			txsc_idx = 14;
		}
		break;
	default:
		break;
	}
	return txsc_idx;
}
