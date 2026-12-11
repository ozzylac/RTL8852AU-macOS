//
//  RtlUsbIo.hpp
//  RTL8852AU-macOS
//
//  Accès aux registres de la puce par requêtes USB « vendor » sur
//  l'endpoint de contrôle. Équivalent de phl/hal_g6/hal_usb.c et de
//  usbctrl_vendorreq() (os_dep/linux/usb_ops_linux.c).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#ifndef RtlUsbIo_hpp
#define RtlUsbIo_hpp

#include <IOKit/IOLocks.h>
#include <IOKit/usb/IOUSBHostInterface.h>

// include/usb_ops.h
#define REALTEK_USB_VENQT_READ      0xC0
#define REALTEK_USB_VENQT_WRITE     0x40
#define REALTEK_USB_VENQT_CMD_REQ   0x05

// include/usb_ops_linux.h
#define RTW_USB_CONTROL_MSG_TIMEOUT 500 /* ms */

// include/hal_com.h / usb_ops.h : taille max d'une requête vendor
#define MAX_VENDOR_REQ_CMD_SIZE     254

class RtlUsbIo {
public:
    bool init(IOUSBHostInterface *interface);
    void free();

    // À appeler depuis didTerminate : les requêtes suivantes échouent proprement.
    void detach();

    IOReturn read8(uint32_t addr, uint8_t *val);
    IOReturn read16(uint32_t addr, uint16_t *val);
    IOReturn read32(uint32_t addr, uint32_t *val);

    IOReturn write8(uint32_t addr, uint8_t val);
    IOReturn write16(uint32_t addr, uint16_t val);
    IOReturn write32(uint32_t addr, uint32_t val);
    IOReturn writeMem(uint32_t addr, const void *data, uint16_t len);

private:
    IOReturn vendorRequest(bool read, uint32_t addr, void *data, uint16_t len);

    IOUSBHostInterface *interface {nullptr};
    IOLock *lock {nullptr};
    uint8_t *buffer {nullptr};
};

#endif /* RtlUsbIo_hpp */
