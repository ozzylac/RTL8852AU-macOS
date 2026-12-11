//
//  RtlPower.cpp
//  RTL8852AU-macOS
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#include "RtlPower.hpp"

#include <IOKit/IOLib.h>

#ifndef BIT
#define BIT(n) (1u << (n))
#endif

// --- mac_reg.h ---------------------------------------------------------------

#define R_AX_SYS_PW_CTRL                          0x0004
#define B_AX_APFN_ONMAC                           BIT(8)
#define R_AX_RSV_CTRL                             0x001C
#define B_AX_R_DIS_PRST                           BIT(6)
#define R_AX_AFE_CTRL1                            0x0024
#define B_AX_CMAC_CLK_SEL                         BIT(21)
#define R_AX_GPIO_MUXCFG                          0x0040
#define B_AX_BOOT_MODE                            BIT(19)
#define R_AX_GPIO_EXT_CTRL                        0x0060
#define R_AX_SCOREBOARD                           0x00AC
#define R_AX_SYS_STATUS1                          0x00F4
#define B_AX_AUTO_WLPON                           BIT(10)
#define R_AX_FWS0IMR                              0x0190
#define B_AX_FS_GPIOA_INT_EN                      BIT(10)
#define R_AX_FWS0ISR                              0x0194
#define B_AX_FS_GPIOA_INT                         BIT(10)
#define R_AX_WCPU_FW_CTRL                         0x01E0
#define R_AX_GPIO0_15_EECS_EESK_LED1_PULL_HIGH_EN 0x02E0
#define B_AX_GPIO10_PULL_HIGH_EN                  BIT(10)
#define R_AX_GPIO0_15_EECS_EESK_LED1_PULL_LOW_EN  0x02E4
#define B_AX_GPIO8_PULL_LOW_EN                    BIT(8)
#define B_AX_LED1_PULL_LOW_EN                     BIT(18)
#define R_AX_IC_PWR_STATE                         0x03F0
#define B_AX_WLMAC_PWR_STE_SH                     8
#define B_AX_WLMAC_PWR_STE_MSK                    0x3
#define R_AX_USB_STATUS                           0x11F0
#define B_AX_R_USB2_SEL                           BIT(1)
#define B_AX_MODE_HS                              BIT(0)

// coex.h
#define MAC_AX_NOTIFY_TP_MAJOR                    0x81
#define MAC_AX_NOTIFY_PWR_MAJOR                   0x80

// gpio_8852a.c : PINMUX_GPIO10_SW_IO10_PINEN_8852A, seule entrée SW_IO du GPIO10
#define GPIO10_SW_IO_OFFSET                       0x02D5
#define GPIO10_SW_IO_MSK                          0x0F
#define GPIO10_SW_IO_VAL                          0x0F

// --- pwr.h -------------------------------------------------------------------

#define PWR_CMD_WRITE      0
#define PWR_CMD_POLL       1
#define PWR_CMD_DELAY      2
#define PWR_CMD_END        3

#define PWR_CAV_MSK        BIT(0)
#define PWR_CBV_MSK        BIT(1)
#define PWR_CCV_MSK        BIT(2)
#define PWR_CDV_MSK        BIT(3)
#define PWR_CEV_MSK        BIT(4)
#define PWR_CFV_MSK        BIT(5)
#define PWR_CGV_MSK        BIT(6)
#define PWR_CVALL_MSK      0xFF

#define PWR_INTF_MSK_SDIO  BIT(0)
#define PWR_INTF_MSK_USB2  BIT(1)
#define PWR_INTF_MSK_USB3  BIT(2)
#define PWR_INTF_MSK_USB   (PWR_INTF_MSK_USB3 | PWR_INTF_MSK_USB2)
#define PWR_INTF_MSK_PCIE  BIT(3)
#define PWR_INTF_MSK_ALL   0xF

#define PWR_BASE_MAC       0

#define PWR_DELAY_US       0
#define PWR_DELAY_MS       1

#define PWR_POLL_CNT       2000
#define PWR_POLL_DLY_US    1000
#define LPS_LEAVE_GPIO     10
#define LPS_POLL_CNT       10000
#define LPS_POLL_DLY_US    50

// enum mac_ax_usb_mode (_usb.h)
#define MAC_AX_USB3        0
#define MAC_AX_USB2        1
#define MAC_AX_USB11       2

struct mac_pwr_cfg {
    uint16_t addr;
    uint8_t cut_msk;
    uint8_t intf_msk;
    uint8_t base:4;
    uint8_t cmd:4;
    uint8_t msk;
    uint8_t val;
};

// --- pwr_seq_8852a.c : mac_pwron_nic_8852a, recopiée telle quelle -------------

static const struct mac_pwr_cfg mac_pwron_nic_8852a[] = {
    {0x00C6, PWR_CBV_MSK, PWR_INTF_MSK_PCIE, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(6), BIT(6)},
    {0x1086, PWR_CVALL_MSK, PWR_INTF_MSK_SDIO, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(0), 0},
    {0x1086, PWR_CVALL_MSK, PWR_INTF_MSK_SDIO, PWR_BASE_MAC, PWR_CMD_POLL, BIT(1), BIT(1)},
    {0x0005, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(4) | BIT(3), 0},
    {0x0005, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(7), 0},
    {0x0005, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(2), 0},
    {0x0006, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_POLL, BIT(1), BIT(1)},
    {0x0006, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(0), BIT(0)},
    {0x0005, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(0), BIT(0)},
    {0x0005, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_POLL, BIT(0), 0},
    {0x106D, PWR_CBV_MSK | PWR_CCV_MSK, PWR_INTF_MSK_USB, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(6), 0},
    {0x0088, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(0), BIT(0)},
    {0x0088, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(0), 0},
    {0x0088, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(0), BIT(0)},
    {0x0088, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(0), 0},
    {0x0088, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(0), BIT(0)},
    {0x0083, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(6), 0},
    {0x0080, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(5), BIT(5)},
    {0x0024, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(4) | BIT(3) | BIT(2) | BIT(1) | BIT(0), 0},
    {0x02A0, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(1), BIT(1)},
    {0x02A2, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(7) | BIT(6) | BIT(5), 0},
    {0x0071, PWR_CVALL_MSK, PWR_INTF_MSK_PCIE, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(4), 0},
    {0x0010, PWR_CAV_MSK, PWR_INTF_MSK_PCIE, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(2), BIT(2)},
    {0x02A0, PWR_CAV_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(7) | BIT(6), 0},
    {0xFFFF, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, 0, PWR_CMD_END, 0, 0},
};

// --- pwr_seq_8852a.c : mac_pwroff_nic_8852a, recopiée telle quelle ------------

static const struct mac_pwr_cfg mac_pwroff_nic_8852a[] = {
    {0x02F0, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, 0xFF, 0},
    {0x02F1, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, 0xFF, 0},
    {0x0006, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(0), BIT(0)},
    {0x0002, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(1) | BIT(0), 0},
    {0x0082, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(1) | BIT(0), 0},
    {0x106D, PWR_CBV_MSK | PWR_CCV_MSK, PWR_INTF_MSK_USB, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(6), BIT(6)},
    {0x0005, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(1), BIT(1)},
    {0x0005, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, PWR_BASE_MAC, PWR_CMD_POLL, BIT(1), 0},
    {0x0091, PWR_CVALL_MSK, PWR_INTF_MSK_PCIE, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(0), 0},
    {0x0005, PWR_CVALL_MSK, PWR_INTF_MSK_PCIE, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(2), BIT(2)},
    {0x0007, PWR_CVALL_MSK, PWR_INTF_MSK_USB, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(4), 0},
    {0x0007, PWR_CVALL_MSK, PWR_INTF_MSK_SDIO, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(6) | BIT(4), 0},
    {0x0005, PWR_CVALL_MSK, PWR_INTF_MSK_SDIO, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(4) | BIT(3), BIT(3)},
    {0x0005, PWR_CCV_MSK | PWR_CDV_MSK | PWR_CEV_MSK | PWR_CFV_MSK | PWR_CGV_MSK, PWR_INTF_MSK_USB, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(4) | BIT(3), BIT(3)},
    {0x1086, PWR_CVALL_MSK, PWR_INTF_MSK_SDIO, PWR_BASE_MAC, PWR_CMD_WRITE, BIT(0), BIT(0)},
    {0x1086, PWR_CVALL_MSK, PWR_INTF_MSK_SDIO, PWR_BASE_MAC, PWR_CMD_POLL, BIT(1), 0},
    {0xFFFF, PWR_CVALL_MSK, PWR_INTF_MSK_ALL, 0, PWR_CMD_END, 0, 0},
};

// -----------------------------------------------------------------------------

// PLTFM_DELAY_US : on dort au lieu de boucler dès qu'on atteint la milliseconde.
static void delayUs(uint32_t us)
{
    if (us >= 1000)
        IOSleep(us / 1000);
    else
        IODelay(us);
}

// Les macros MAC_REG_R/W du pilote ignorent les erreurs ; ici la première
// erreur USB est gardée et fait échouer la séquence.
struct Regs {
    RtlUsbIo &io;
    IOReturn err {kIOReturnSuccess};

    uint8_t r8(uint32_t addr)
    {
        uint8_t v = 0;
        IOReturn ret = io.read8(addr, &v);
        if (err == kIOReturnSuccess)
            err = ret;
        return v;
    }

    uint32_t r32(uint32_t addr)
    {
        uint32_t v = 0;
        IOReturn ret = io.read32(addr, &v);
        if (err == kIOReturnSuccess)
            err = ret;
        return v;
    }

    void w8(uint32_t addr, uint8_t v)
    {
        IOReturn ret = io.write8(addr, v);
        if (err == kIOReturnSuccess)
            err = ret;
    }

    void w32(uint32_t addr, uint32_t v)
    {
        IOReturn ret = io.write32(addr, v);
        if (err == kIOReturnSuccess)
            err = ret;
    }

    uint8_t pwrState()
    {
        return (r32(R_AX_IC_PWR_STATE) >> B_AX_WLMAC_PWR_STE_SH) & B_AX_WLMAC_PWR_STE_MSK;
    }
};

uint8_t rtlMacPowerState(RtlUsbIo &io, IOReturn *ioRet)
{
    Regs regs {io};
    uint8_t state = regs.pwrState();
    if (ioRet != nullptr)
        *ioRet = regs.err;
    return state;
}

// _usb.c : get_usb_mode()
static uint32_t getUsbMode(Regs &regs)
{
    uint32_t reg = regs.r32(R_AX_USB_STATUS);

    if (reg & B_AX_R_USB2_SEL)
        return MAC_AX_USB3;
    if (reg & B_AX_MODE_HS)
        return MAC_AX_USB2;
    return MAC_AX_USB11;
}

// pwr.c : restore_flr_lps()
static void restoreFlrLps(Regs &regs)
{
    regs.w32(R_AX_WCPU_FW_CTRL, 0);
    regs.w32(R_AX_AFE_CTRL1, regs.r32(R_AX_AFE_CTRL1) & ~B_AX_CMAC_CLK_SEL);
    regs.w32(R_AX_GPIO0_15_EECS_EESK_LED1_PULL_LOW_EN,
             regs.r32(R_AX_GPIO0_15_EECS_EESK_LED1_PULL_LOW_EN) &
             ~(B_AX_GPIO8_PULL_LOW_EN | B_AX_LED1_PULL_LOW_EN));
}

// pwr.c : clr_aon_int()
static void clrAonInt(Regs &regs)
{
    regs.w32(R_AX_FWS0IMR, regs.r32(R_AX_FWS0IMR) & ~B_AX_FS_GPIOA_INT_EN);
    regs.w32(R_AX_FWS0ISR, regs.r32(R_AX_FWS0ISR) | B_AX_FS_GPIOA_INT);
}

// pwr.c : _patch_aon_int_leave_lps()
static uint32_t patchAonIntLeaveLps(Regs &regs)
{
    restoreFlrLps(regs);

    regs.w32(R_AX_FWS0IMR, regs.r32(R_AX_FWS0IMR) | B_AX_FS_GPIOA_INT_EN);

    // mac_set_gpio_func_8852a(RTW_MAC_GPIO_SW_IO, LPS_LEAVE_GPIO)
    uint8_t v = regs.r8(GPIO10_SW_IO_OFFSET);
    regs.w8(GPIO10_SW_IO_OFFSET, (v & ~GPIO10_SW_IO_MSK) | GPIO10_SW_IO_VAL);

    regs.w32(R_AX_GPIO0_15_EECS_EESK_LED1_PULL_HIGH_EN,
             regs.r32(R_AX_GPIO0_15_EECS_EESK_LED1_PULL_HIGH_EN) | B_AX_GPIO10_PULL_HIGH_EN);

    uint32_t ext = regs.r32(R_AX_GPIO_EXT_CTRL);
    ext |= (BIT(10) | BIT(18) | BIT(26));
    regs.w32(R_AX_GPIO_EXT_CTRL, ext);
    ext &= ~BIT(10);
    regs.w32(R_AX_GPIO_EXT_CTRL, ext);
    ext |= BIT(10);
    regs.w32(R_AX_GPIO_EXT_CTRL, ext);

    if (regs.err != kIOReturnSuccess)
        return MACIOERR;

    uint32_t cnt = LPS_POLL_CNT;
    while (cnt && regs.pwrState() == MAC_AX_MAC_LPS) {
        if (regs.err != kIOReturnSuccess)
            return MACIOERR;
        cnt--;
        delayUs(LPS_POLL_DLY_US);
    }

    return cnt ? MACSUCCESS : MACPOLLTO;
}

// pwr.c : pwr_cmd_poll()
static uint32_t pwrCmdPoll(Regs &regs, const mac_pwr_cfg *seq)
{
    for (uint32_t cnt = PWR_POLL_CNT; cnt > 0; cnt--) {
        uint8_t val = regs.r8(seq->addr) & seq->msk;
        if (regs.err != kIOReturnSuccess)
            return MACIOERR;
        if (val == (seq->val & seq->msk))
            return MACSUCCESS;
        delayUs(PWR_POLL_DLY_US);
    }
    return MACPOLLTO;
}

// pwr.c : sub_pwr_seq_start()
static uint32_t subPwrSeqStart(Regs &regs, uint8_t cvMsk, uint8_t intfMsk,
                               const mac_pwr_cfg *seq, uint16_t *failedAddr)
{
    for (; seq->cmd != PWR_CMD_END; seq++) {
        if (!(seq->intf_msk & intfMsk) || !(seq->cut_msk & cvMsk))
            continue;

        switch (seq->cmd) {
            case PWR_CMD_WRITE: {
                uint8_t val = regs.r8(seq->addr);
                val &= ~(seq->msk);
                val |= (seq->val & seq->msk);
                regs.w8(seq->addr, val);
                break;
            }
            case PWR_CMD_POLL: {
                uint32_t ret = pwrCmdPoll(regs, seq);
                if (ret != MACSUCCESS) {
                    *failedAddr = seq->addr;
                    return ret;
                }
                break;
            }
            case PWR_CMD_DELAY:
                delayUs(seq->val == PWR_DELAY_US ? seq->addr : seq->addr * 1000);
                break;
            default:
                return MACNOITEM;
        }

        if (regs.err != kIOReturnSuccess) {
            *failedAddr = seq->addr;
            return MACIOERR;
        }
    }

    return MACSUCCESS;
}

// pwr.c : mac_pwr_switch(), avec usb_pwr_switch_8852a() qui ne fait rien.
static uint32_t macPwrSwitch(Regs &regs, uint8_t cvMsk, uint8_t intfMsk, bool on,
                             uint16_t *failedAddr)
{
    if (regs.r32(R_AX_GPIO_MUXCFG) & B_AX_BOOT_MODE) {
        regs.w32(R_AX_SYS_PW_CTRL, regs.r32(R_AX_SYS_PW_CTRL) & ~B_AX_APFN_ONMAC);
        regs.w32(R_AX_SYS_STATUS1, regs.r32(R_AX_SYS_STATUS1) & ~B_AX_AUTO_WLPON);
        regs.w32(R_AX_GPIO_MUXCFG, regs.r32(R_AX_GPIO_MUXCFG) & ~B_AX_BOOT_MODE);
        regs.w32(R_AX_RSV_CTRL, regs.r32(R_AX_RSV_CTRL) & ~B_AX_R_DIS_PRST);
    }

    uint8_t state = regs.pwrState();
    if (regs.err != kIOReturnSuccess)
        return MACIOERR;
    if (state == MAC_AX_MAC_OFF && !on)
        return MACSUCCESS; // "MAC has already powered off"

    uint32_t ret = MACSUCCESS;

    if (on) {
        ret = patchAonIntLeaveLps(regs);
        if (ret == MACSUCCESS) {
            state = regs.pwrState();
            if (regs.err != kIOReturnSuccess)
                ret = MACIOERR;
            else if (state == MAC_AX_MAC_ON)
                ret = MACALRDYON;
            else if (state == MAC_AX_MAC_LPS)
                ret = MACPWRSTAT;
        }
    }

    if (ret == MACSUCCESS)
        ret = subPwrSeqStart(regs, cvMsk, intfMsk,
                             on ? mac_pwron_nic_8852a : mac_pwroff_nic_8852a, failedAddr);

    if (ret == MACSUCCESS) {
        // patch form BT BG/LDO issue
        regs.w8(R_AX_SCOREBOARD + 3, on ? MAC_AX_NOTIFY_TP_MAJOR : MAC_AX_NOTIFY_PWR_MAJOR);
        if (regs.err != kIOReturnSuccess)
            ret = MACIOERR;
    }

    // label END
    if (on)
        clrAonInt(regs);

    return ret;
}

// init.c : mac_sys_init() -> pwr_switch(1), et si la puce est déjà allumée,
// pwr_switch(0) puis pwr_switch(1).
RtlPowerResult rtlMacPowerOn(RtlUsbIo &io, uint8_t cv)
{
    Regs regs {io};
    RtlPowerResult result {};

    // mac_ax.c : la 8852A ne descend jamais sous CBV.
    if (cv < CBV)
        cv = CBV;

    uint8_t cvMsk;
    switch (cv) {
        case CBV: cvMsk = PWR_CBV_MSK; break;
        case CCV: cvMsk = PWR_CCV_MSK; break;
        case CDV: cvMsk = PWR_CDV_MSK; break;
        case CEV: cvMsk = PWR_CEV_MSK; break;
        default:
            result.status = MACNOITEM;
            return result;
    }

    result.stateBefore = regs.pwrState();

    uint32_t mode = getUsbMode(regs);
    uint8_t intfMsk = (mode == MAC_AX_USB3) ? PWR_INTF_MSK_USB3 : PWR_INTF_MSK_USB2;
    result.usbMode = (mode == MAC_AX_USB3) ? 3 : (mode == MAC_AX_USB2) ? 2 : 1;

    if (regs.err != kIOReturnSuccess) {
        result.status = MACIOERR;
        return result;
    }

    uint32_t ret = macPwrSwitch(regs, cvMsk, intfMsk, true, &result.failedAddr);
    if (ret == MACALRDYON) {
        result.cycled = true;
        result.offStatus = macPwrSwitch(regs, cvMsk, intfMsk, false, &result.failedAddr);
        result.stateBetween = regs.pwrState();
        ret = result.offStatus;
        if (ret == MACSUCCESS)
            ret = macPwrSwitch(regs, cvMsk, intfMsk, true, &result.failedAddr);
    }

    result.stateAfter = regs.pwrState();
    result.status = ret;
    return result;
}
