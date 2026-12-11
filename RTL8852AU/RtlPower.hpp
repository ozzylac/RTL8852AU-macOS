//
//  RtlPower.hpp
//  RTL8852AU-macOS
//
//  Mise sous tension de la partie MAC de la RTL8852A en USB.
//  Port de mac_pwr_switch() (phl/hal_g6/mac/mac_ax/pwr.c) et de la table
//  mac_pwron_nic_8852a (mac_ax/mac_8852a/pwr_seq_8852a.c).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#ifndef RtlPower_hpp
#define RtlPower_hpp

#include "RtlUsbIo.hpp"

// enum mac_ax_mac_pwr_st (mac_def.h)
enum {
    MAC_AX_MAC_OFF = 0,
    MAC_AX_MAC_ON  = 1,
    MAC_AX_MAC_LPS = 2,
};

// enum rtw_cv (hal_general_def.h)
enum {
    CAV = 0, CBV, CCV, CDV, CEV,
};

// Codes d'erreur repris de mac/errors.h pour ceux qu'on renvoie.
enum {
    MACSUCCESS = 0,
    MACNOITEM  = 11,
    MACPOLLTO  = 12,
    MACPWRSTAT = 34,
    MACALRDYON = 47,
    MACIOERR   = 0x1000, // propre à ce port : échec d'une requête USB
};

struct RtlPowerResult {
    uint32_t status;        // MACSUCCESS ou code d'erreur ci-dessus
    uint8_t  stateBefore;   // R_AX_IC_PWR_STATE.WLMAC_PWR_STE avant
    uint8_t  stateAfter;    // ... et après
    uint8_t  usbMode;       // 2 = USB 2.0, 3 = USB 3.0, 1 = USB 1.1
    uint16_t failedAddr;    // registre en cause si poll timeout
    bool     cycled;        // déjà allumée : extinction puis rallumage
    uint32_t offStatus;     // résultat de l'extinction si cycled
    uint8_t  stateBetween;  // état entre l'extinction et le rallumage
};

// cv : cut version lue dans R_AX_SYS_CFG1 (bits 12-15), ramenée à CBV au minimum.
RtlPowerResult rtlMacPowerOn(RtlUsbIo &io, uint8_t cv);

uint8_t rtlMacPowerState(RtlUsbIo &io, IOReturn *ioRet = nullptr);

#endif /* RtlPower_hpp */
