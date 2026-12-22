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
    inLock = IOLockAlloc();
    outLock = IOLockAlloc();
    buffer = static_cast<uint8_t *>(IOMalloc(MAX_VENDOR_REQ_CMD_SIZE));
    if (lock == nullptr || bulkLock == nullptr || inLock == nullptr ||
        outLock == nullptr || buffer == nullptr) {
        free();
        return false;
    }

    interface = iface;
    return true;
}

void RtlUsbIo::free()
{
    cancelIn();
    detach();

    for (uint8_t i = 0; i < RTL_MAX_BULKIN; i++) {
        if (inPipes[i] != nullptr) {
            inPipes[i]->release();
            inPipes[i] = nullptr;
        }
    }
    numIn = 0;
    for (uint32_t i = 0; i < RTL_IN_SLOTS; i++) {
        if (inSlots[i].buf != nullptr) {
            inSlots[i].buf->release();
            inSlots[i].buf = nullptr;
        }
    }
    if (inLock != nullptr) {
        IOLockFree(inLock);
        inLock = nullptr;
    }

    for (uint8_t i = 0; i < RTL_MAX_BULKOUT; i++) {
        if (outPipes[i] != nullptr) {
            outPipes[i]->release();
            outPipes[i] = nullptr;
        }
    }
    numOut = 0;
    for (uint32_t i = 0; i < RTL_OUT_SLOTS; i++) {
        if (outSlots[i].buf != nullptr) {
            outSlots[i].buf->release();
            outSlots[i].buf = nullptr;
        }
    }
    if (bulkBuffer != nullptr) {
        bulkBuffer->release();
        bulkBuffer = nullptr;
    }
    if (bulkLock != nullptr) {
        IOLockFree(bulkLock);
        bulkLock = nullptr;
    }
    if (outLock != nullptr) {
        IOLockFree(outLock);
        outLock = nullptr;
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

    cancelOut();

    // Wait for any request in progress to finish.
    if (bulkLock != nullptr)
        IOLockLock(bulkLock);
    IOLockLock(lock);
    interface = nullptr;
    IOLockUnlock(lock);
    if (bulkLock != nullptr)
        IOLockUnlock(bulkLock);
}

// 24-bit address: wValue = bits 0-15, wIndex = bits 16-23 (hal_usb.c).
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
    uint64_t t0 = mach_absolute_time();
    IOReturn ret = interface->deviceRequest(request, buffer, transferred,
                                            RTW_USB_CONTROL_MSG_TIMEOUT);
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
    ctrlRequests++;
    ctrlUs += ns / 1000;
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
    for (uint32_t i = 0; numOut != 0 && i < RTL_OUT_SLOTS; i++) {
        OutSlot &s = outSlots[i];
        if (s.buf == nullptr)
            s.buf = iface->createIOBuffer(kIODirectionOut, RTL_BULKOUT_BUF_SIZE);
        s.owner = this;
        s.completion.owner = this;
        s.completion.action = outComplete;
        s.completion.parameter = &s;
        s.busy = false;
    }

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

    // interface is cleared by detach() (under bulkLock).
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

// --- Bulk IN -------------------------------------------------------------------

uint8_t RtlUsbIo::openBulkIn()
{
    if (inLock == nullptr)
        return 0;

    IOLockLock(lock);
    IOUSBHostInterface *iface = interface;
    if (iface != nullptr)
        iface->retain();
    IOLockUnlock(lock);
    if (iface == nullptr)
        return 0;

    IOLockLock(inLock);
    if (numIn == 0) {
        const StandardUSB::ConfigurationDescriptor *config = iface->getConfigurationDescriptor();
        const StandardUSB::InterfaceDescriptor *idesc = iface->getInterfaceDescriptor();
        const StandardUSB::EndpointDescriptor *ep = nullptr;

        // Same order as RtInPipe[]: bulk IN first.
        while (config != nullptr && idesc != nullptr && numIn < RTL_MAX_BULKIN &&
               (ep = StandardUSB::getNextEndpointDescriptor(config, idesc, ep)) != nullptr) {
            bool isIn = (ep->bEndpointAddress & 0x80) != 0;
            bool isBulk = (ep->bmAttributes & 0x03) == 2;
            if (!isIn || !isBulk)
                continue;
            IOUSBHostPipe *pipe = iface->copyPipe(ep->bEndpointAddress);
            if (pipe == nullptr)
                break;
            inPipes[numIn++] = pipe;
        }

        for (uint32_t i = 0; i < RTL_IN_SLOTS && numIn != 0; i++) {
            InSlot &s = inSlots[i];
            if (s.buf == nullptr)
                s.buf = iface->createIOBuffer(kIODirectionIn, RTL_BULKIN_BUF_SIZE);
            s.owner = this;
            s.completion.owner = this;
            s.completion.action = inComplete;
            s.completion.parameter = &s;
            s.busy = false;
        }
    }
    inCancel = false;
    uint8_t n = numIn;
    IOLockUnlock(inLock);
    iface->release();
    return n;
}

void RtlUsbIo::setRxDone(RtlRxDone fn, void *ctx)
{
    if (inLock == nullptr)
        return;
    IOLockLock(inLock);
    rxDone = fn;
    rxCtx = ctx;
    IOLockUnlock(inLock);
}

IOReturn RtlUsbIo::readAsync(uint8_t pipeIdx, void *rxobj, uint8_t *inbuf, uint32_t len)
{
    if (inLock == nullptr || inbuf == nullptr || len == 0)
        return kIOReturnBadArgument;
    if (len > RTL_BULKIN_BUF_SIZE)
        len = RTL_BULKIN_BUF_SIZE;

    IOLockLock(inLock);
    if (inCancel || pipeIdx >= numIn || interface == nullptr) {
        IOLockUnlock(inLock);
        return kIOReturnNotReady;
    }

    InSlot *slot = nullptr;
    for (uint32_t i = 0; i < RTL_IN_SLOTS; i++) {
        if (!inSlots[i].busy && inSlots[i].buf != nullptr) {
            slot = &inSlots[i];
            break;
        }
    }
    if (slot == nullptr) {
        IOLockUnlock(inLock);
        return kIOReturnNoResources;
    }

    slot->busy = true;
    slot->rxobj = rxobj;
    slot->inbuf = inbuf;
    slot->len = len;
    slot->buf->setLength(len);
    inFlight++;
    IOUSBHostPipe *pipe = inPipes[pipeIdx];
    pipe->retain();
    IOLockUnlock(inLock);

    IOReturn ret = pipe->io(slot->buf, len, &slot->completion, 0);
    pipe->release();

    if (ret != kIOReturnSuccess) {
        IOLockLock(inLock);
        slot->busy = false;
        inFlight--;
        IOLockWakeup(inLock, &inFlight, false);
        IOLockUnlock(inLock);
    }
    return ret;
}

void RtlUsbIo::inComplete(void *owner, void *parameter, IOReturn status,
                          uint32_t bytesTransferred)
{
    RtlUsbIo *self = static_cast<RtlUsbIo *>(owner);
    InSlot *slot = static_cast<InSlot *>(parameter);

    bool ok = status == kIOReturnSuccess;
    uint32_t n = bytesTransferred < slot->len ? bytesTransferred : slot->len;
    if (ok && n != 0)
        memcpy(slot->inbuf, slot->buf->getBytesNoCopy(), n);

    IOLockLock(self->inLock);
    void *rxobj = slot->rxobj;
    RtlRxDone fn = self->rxDone;
    void *ctx = self->rxCtx;
    slot->busy = false;
    if (ok)
        self->rxDoneCount++;
    else
        self->rxErrorCount++;
    IOLockUnlock(self->inLock);

    // May start readAsync() again (phl_pend_rxbuf_usb → _phl_in_token_usb).
    if (fn != nullptr)
        fn(ctx, rxobj, ok ? n : 0, ok);

    IOLockLock(self->inLock);
    self->inFlight--;
    IOLockWakeup(self->inLock, &self->inFlight, false);
    IOLockUnlock(self->inLock);
}

void RtlUsbIo::cancelIn()
{
    if (inLock == nullptr)
        return;

    IOLockLock(inLock);
    inCancel = true;
    IOUSBHostPipe *pipes[RTL_MAX_BULKIN] {};
    for (uint8_t i = 0; i < numIn; i++) {
        pipes[i] = inPipes[i];
        pipes[i]->retain();
    }
    uint8_t n = numIn;
    IOLockUnlock(inLock);

    for (uint8_t i = 0; i < n; i++) {
        pipes[i]->abort(IOUSBHostIOSource::kAbortSynchronous, kIOReturnAborted);
        pipes[i]->release();
    }

    IOLockLock(inLock);
    while (inFlight != 0)
        IOLockSleep(inLock, &inFlight, THREAD_UNINT);
    IOLockUnlock(inLock);
}

void RtlUsbIo::setTxDone(RtlTxDone fn, void *ctx)
{
    if (outLock == nullptr)
        return;
    IOLockLock(outLock);
    txDone = fn;
    txCtx = ctx;
    IOLockUnlock(outLock);
}

IOReturn RtlUsbIo::bulkWriteAsync(uint8_t bulkId, const void *data, uint32_t len,
                                  void *txbuf)
{
    if (len == 0 || len > RTL_BULKOUT_BUF_SIZE || outLock == nullptr)
        return kIOReturnBadArgument;

    IOLockLock(outLock);
    OutSlot *slot = nullptr;
    for (;;) {
        if (interface == nullptr || bulkId >= numOut) {
            IOLockUnlock(outLock);
            return interface == nullptr ? kIOReturnNoDevice : kIOReturnBadArgument;
        }
        for (uint32_t i = 0; i < RTL_OUT_SLOTS && slot == nullptr; i++)
            if (!outSlots[i].busy && outSlots[i].buf != nullptr)
                slot = &outSlots[i];
        if (slot != nullptr)
            break;
        uint64_t deadline;
        clock_interval_to_deadline(RTL_BULKOUT_TIMEOUT_MS, kMillisecondScale, &deadline);
        if (IOLockSleepDeadline(outLock, &outFlight, deadline, THREAD_UNINT) ==
            THREAD_TIMED_OUT) {
            IOLockUnlock(outLock);
            return kIOReturnTimeout;
        }
    }
    bool clear = outStall[bulkId] && outFlight == 0;
    if (clear)
        outStall[bulkId] = false;
    slot->busy = true;
    slot->txbuf = txbuf;
    slot->bulkId = bulkId;
    slot->zlp = outMaxPacket[bulkId] != 0 && (len % outMaxPacket[bulkId]) == 0;
    outFlight++;
    IOLockUnlock(outLock);

    IOUSBHostPipe *pipe = outPipes[bulkId];   // retained until free()
    // A transfer failed on this pipe: clear the stall while it is idle.
    if (clear)
        pipe->clearStall(true);

    memcpy(slot->buf->getBytesNoCopy(), data, len);
    slot->buf->setLength(len);
    IOReturn ret = pipe->io(slot->buf, len, &slot->completion, RTL_BULKOUT_TIMEOUT_MS);
    if (ret != kIOReturnSuccess) {
        IOLockLock(outLock);
        slot->txbuf = nullptr;
        slot->busy = false;
        outFlight--;
        outStall[bulkId] = true;
        IOLockWakeup(outLock, &outFlight, false);
        IOLockUnlock(outLock);
    }
    return ret;
}

void RtlUsbIo::outComplete(void *owner, void *parameter, IOReturn status,
                           uint32_t bytesTransferred)
{
    RtlUsbIo *self = static_cast<RtlUsbIo *>(owner);
    OutSlot *slot = static_cast<OutSlot *>(parameter);
    bool ok = status == kIOReturnSuccess;

    if (ok && slot->zlp) {
        // The transfer ended on a packet boundary: send a zero-length packet.
        slot->zlp = false;
        IOReturn ret = kIOReturnNoDevice;
        if (self->interface != nullptr) {
            slot->buf->setLength(0);
            ret = self->outPipes[slot->bulkId]->io(slot->buf, static_cast<uint32_t>(0),
                                                    &slot->completion,
                                                    RTL_BULKOUT_TIMEOUT_MS);
        }
        if (ret == kIOReturnSuccess)
            return;
        ok = false;
    }
    self->outFinish(slot, ok);
}

void RtlUsbIo::outFinish(OutSlot *slot, bool ok)
{
    IOLockLock(outLock);
    void *txbuf = slot->txbuf;
    RtlTxDone fn = txDone;
    void *ctx = txCtx;
    if (!ok) {
        txErrorCount++;
        outStall[slot->bulkId] = true;
    }
    slot->txbuf = nullptr;
    slot->busy = false;
    IOLockUnlock(outLock);

    if (fn != nullptr && txbuf != nullptr)
        fn(ctx, txbuf, ok);

    IOLockLock(outLock);
    outFlight--;
    IOLockWakeup(outLock, &outFlight, false);
    IOLockUnlock(outLock);
}

void RtlUsbIo::cancelOut()
{
    // Aborts the transfers in flight and waits for their completions.
    if (outLock == nullptr)
        return;
    IOLockLock(outLock);
    bool any = outFlight != 0;
    IOLockUnlock(outLock);
    if (any)
        for (uint8_t i = 0; i < numOut; i++)
            if (outPipes[i] != nullptr)
                outPipes[i]->abort(IOUSBHostPipe::kAbortAsynchronous, kIOReturnAborted);
    IOLockLock(outLock);
    while (outFlight != 0) {
        uint64_t deadline;
        clock_interval_to_deadline(2000, kMillisecondScale, &deadline);
        if (IOLockSleepDeadline(outLock, &outFlight, deadline, THREAD_UNINT) ==
            THREAD_TIMED_OUT)
            break;
    }
    IOLockUnlock(outLock);
}
