//
//  RtlUsbIo.cpp
//  RTL8852AU-macOS
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#include "RtlUsbIo.hpp"

#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>

bool RtlUsbIo::init(IOUSBHostInterface *iface)
{
    lock = IOLockAlloc();
    buffer = static_cast<uint8_t *>(IOMalloc(MAX_VENDOR_REQ_CMD_SIZE));
    if (lock == nullptr || buffer == nullptr) {
        free();
        return false;
    }

    interface = iface;
    return true;
}

void RtlUsbIo::free()
{
    detach();

    if (buffer != nullptr) {
        IOFree(buffer, MAX_VENDOR_REQ_CMD_SIZE);
        buffer = nullptr;
    }
    if (lock != nullptr) {
        IOLockFree(lock);
        lock = nullptr;
    }
}

void RtlUsbIo::detach()
{
    if (lock == nullptr)
        return;

    // Attend la fin d'une éventuelle requête en cours.
    IOLockLock(lock);
    interface = nullptr;
    IOLockUnlock(lock);
}

// Adresse sur 24 bits : wValue = bits 0-15, wIndex = bits 16-23 (hal_usb.c).
IOReturn RtlUsbIo::vendorRequest(bool read, uint32_t addr, void *data, uint16_t len)
{
    if (len == 0 || len > MAX_VENDOR_REQ_CMD_SIZE)
        return kIOReturnBadArgument;

    StandardUSB::DeviceRequest request;
    request.bmRequestType = read ? REALTEK_USB_VENQT_READ : REALTEK_USB_VENQT_WRITE;
    request.bRequest = REALTEK_USB_VENQT_CMD_REQ;
    request.wValue = static_cast<uint16_t>(addr & 0x0000ffff);
    request.wIndex = static_cast<uint16_t>((addr & 0x00ff0000) >> 16);
    request.wLength = len;

    IOLockLock(lock);

    if (interface == nullptr) {
        IOLockUnlock(lock);
        return kIOReturnNoDevice;
    }

    if (read)
        bzero(buffer, len);
    else
        memcpy(buffer, data, len);

    uint32_t transferred = 0;
    IOReturn ret = interface->deviceRequest(request, buffer, transferred,
                                            RTW_USB_CONTROL_MSG_TIMEOUT);
    if (ret == kIOReturnSuccess && transferred != len)
        ret = kIOReturnUnderrun;

    if (ret == kIOReturnSuccess && read)
        memcpy(data, buffer, len);

    IOLockUnlock(lock);
    return ret;
}

IOReturn RtlUsbIo::read8(uint32_t addr, uint8_t *val)
{
    return vendorRequest(true, addr, val, sizeof(*val));
}

IOReturn RtlUsbIo::read16(uint32_t addr, uint16_t *val)
{
    uint16_t raw = 0;
    IOReturn ret = vendorRequest(true, addr, &raw, sizeof(raw));
    *val = OSSwapLittleToHostInt16(raw);
    return ret;
}

IOReturn RtlUsbIo::read32(uint32_t addr, uint32_t *val)
{
    uint32_t raw = 0;
    IOReturn ret = vendorRequest(true, addr, &raw, sizeof(raw));
    *val = OSSwapLittleToHostInt32(raw);
    return ret;
}

IOReturn RtlUsbIo::write8(uint32_t addr, uint8_t val)
{
    return vendorRequest(false, addr, &val, sizeof(val));
}

IOReturn RtlUsbIo::write16(uint32_t addr, uint16_t val)
{
    uint16_t raw = OSSwapHostToLittleInt16(val);
    return vendorRequest(false, addr, &raw, sizeof(raw));
}

IOReturn RtlUsbIo::write32(uint32_t addr, uint32_t val)
{
    uint32_t raw = OSSwapHostToLittleInt32(val);
    return vendorRequest(false, addr, &raw, sizeof(raw));
}

IOReturn RtlUsbIo::writeMem(uint32_t addr, const void *data, uint16_t len)
{
    return vendorRequest(false, addr, const_cast<void *>(data), len);
}
