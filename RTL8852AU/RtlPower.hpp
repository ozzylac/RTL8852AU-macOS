//
//  RtlPower.hpp
//  RTL8852AU-macOS
//
//  Power-on of the RTL8852A MAC over USB.
//  Port of mac_pwr_switch() (phl/hal_g6/mac/mac_ax/pwr.c) and of the table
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

// Error codes from mac/errors.h, for those we return.
enum {
    MACSUCCESS = 0,
    MACNOITEM  = 11,
    MACPOLLTO  = 12,
    MACPWRSTAT = 34,
    MACALRDYON = 47,
    MACIOERR   = 0x1000, // specific to this port: a USB request failed
};

struct RtlPowerResult {
    uint32_t status;        // MACSUCCESS or an error code above
    uint8_t  stateBefore;   // R_AX_IC_PWR_STATE.WLMAC_PWR_STE before
    uint8_t  stateAfter;    // ... and after
    uint8_t  usbMode;       // 2 = USB 2.0, 3 = USB 3.0, 1 = USB 1.1
    uint16_t failedAddr;    // register involved on poll timeout
    bool     cycled;        // already on: power off then on again
    uint32_t offStatus;     // power-off result if cycled
    uint8_t  stateBetween;  // state between power-off and power-on
};

// cv: cut version read from R_AX_SYS_CFG1 (bits 12-15), at least CBV.
RtlPowerResult rtlMacPowerOn(RtlUsbIo &io, uint8_t cv);

uint8_t rtlMacPowerState(RtlUsbIo &io, IOReturn *ioRet = nullptr);

#endif /* RtlPower_hpp */
