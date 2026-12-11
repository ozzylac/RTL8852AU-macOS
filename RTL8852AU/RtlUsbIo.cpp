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
    bulkLock = IOLockAlloc();
    buffer = static_cast<uint8_t *>(IOMalloc(MAX_VENDOR_REQ_CMD_SIZE));
    if (lock == nullptr || bulkLock == nullptr || buffer == nullptr) {
        free();
        return false;
    }

    interface = iface;
    return true;
}

void RtlUsbIo::free()
{
    detach();

    for (uint8_t i = 0; i < RTL_MAX_BULKOUT; i++) {
        if (outPipes[i] != nullptr) {
            outPipes[i]->release();
            outPipes[i] = nullptr;
        }
    }
    numOut = 0;
    if (bulkBuffer != nullptr) {
        bulkBuffer->release();
        bulkBuffer = nullptr;
    }
    if (bulkLock != nullptr) {
        IOLockFree(bulkLock);
        bulkLock = nullptr;
    }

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
    if (bulkLock != nullptr)
        IOLockLock(bulkLock);
    IOLockLock(lock);
    interface = nullptr;
    IOLockUnlock(lock);
    if (bulkLock != nullptr)
        IOLockUnlock(bulkLock);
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

IOReturn RtlUsbIo::readRaw(uint32_t addr, void *data, uint16_t len)
{
    return vendorRequest(true, addr, data, len);
}

// --- Bulk OUT ------------------------------------------------------------------

uint8_t RtlUsbIo::openBulkOut()
{
    IOLockLock(bulkLock);
    IOLockLock(lock);
    IOUSBHostInterface *iface = interface;
    if (iface != nullptr)
        iface->retain();
    IOLockUnlock(lock);

    if (iface == nullptr || numOut != 0) {
        if (iface != nullptr)
            iface->release();
        uint8_t n = numOut;
        IOLockUnlock(bulkLock);
        return n;
    }

    const StandardUSB::ConfigurationDescriptor *config = iface->getConfigurationDescriptor();
    const StandardUSB::InterfaceDescriptor *idesc = iface->getInterfaceDescriptor();
    const StandardUSB::EndpointDescriptor *ep = nullptr;

    while (config != nullptr && idesc != nullptr && numOut < RTL_MAX_BULKOUT &&
           (ep = StandardUSB::getNextEndpointDescriptor(config, idesc, ep)) != nullptr) {
        bool isOut = (ep->bEndpointAddress & 0x80) == 0;
        bool isBulk = (ep->bmAttributes & 0x03) == 2;
        if (!isOut || !isBulk)
            continue;

        IOUSBHostPipe *pipe = iface->copyPipe(ep->bEndpointAddress);
        if (pipe == nullptr)
            break;
        outPipes[numOut] = pipe;
        outAddr[numOut] = ep->bEndpointAddress;
        outMaxPacket[numOut] = USBToHost16(ep->wMaxPacketSize) & 0x7ff;
        numOut++;
    }

    if (numOut != 0 && bulkBuffer == nullptr)
        bulkBuffer = iface->createIOBuffer(kIODirectionOut, RTL_BULKOUT_BUF_SIZE);

    iface->release();
    uint8_t n = bulkBuffer != nullptr ? numOut : 0;
    IOLockUnlock(bulkLock);
    return n;
}

uint8_t RtlUsbIo::bulkOutAddress(uint8_t bulkId) const
{
    return bulkId < numOut ? outAddr[bulkId] : 0;
}

IOReturn RtlUsbIo::bulkWrite(uint8_t bulkId, const void *data, uint32_t len)
{
    if (len == 0 || len > RTL_BULKOUT_BUF_SIZE)
        return kIOReturnBadArgument;

    IOLockLock(bulkLock);

    // interface est remis à zéro par detach() (sous bulkLock).
    if (interface == nullptr || bulkBuffer == nullptr || bulkId >= numOut) {
        IOLockUnlock(bulkLock);
        return interface == nullptr ? kIOReturnNoDevice : kIOReturnBadArgument;
    }

    IOUSBHostPipe *pipe = outPipes[bulkId];
    memcpy(bulkBuffer->getBytesNoCopy(), data, len);
    bulkBuffer->setLength(len);

    uint32_t transferred = 0;
    IOReturn ret = pipe->io(bulkBuffer, len, transferred, RTL_BULKOUT_TIMEOUT_MS);
    if (ret == kIOReturnSuccess && transferred != len)
        ret = kIOReturnUnderrun;

    if (ret == kIOReturnSuccess && outMaxPacket[bulkId] != 0 &&
        (len % outMaxPacket[bulkId]) == 0) {
        bulkBuffer->setLength(0);
        uint32_t zlp = 0;
        ret = pipe->io(bulkBuffer, static_cast<uint32_t>(0), zlp, RTL_BULKOUT_TIMEOUT_MS);
    }

    if (ret != kIOReturnSuccess)
        pipe->clearStall(true);

    IOLockUnlock(bulkLock);
    return ret;
}
