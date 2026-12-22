//
//  RtlUsbIo.hpp
//  RTL8852AU-macOS
//
//  Chip register access through USB "vendor" requests on the control
//  endpoint. Equivalent of phl/hal_g6/hal_usb.c and of
//  usbctrl_vendorreq() (os_dep/linux/usb_ops_linux.c).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#ifndef RtlUsbIo_hpp
#define RtlUsbIo_hpp

#include <IOKit/IOLocks.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/usb/IOUSBHostInterface.h>
#include <IOKit/usb/IOUSBHostPipe.h>

// include/usb_ops.h
#define REALTEK_USB_VENQT_READ      0xC0
#define REALTEK_USB_VENQT_WRITE     0x40
#define REALTEK_USB_VENQT_CMD_REQ   0x05

// include/usb_ops_linux.h
#define RTW_USB_CONTROL_MSG_TIMEOUT 500 /* ms */

// include/hal_com.h / usb_ops.h: max size of a vendor request
#define MAX_VENDOR_REQ_CMD_SIZE     254

// Bulk OUT endpoints, numbered in descriptor order like RtOutPipe[]
// (os_dep/linux/usb_intf.c): this is the mac_ax "bulk id".
#define RTL_MAX_BULKOUT             8
#define RTL_BULKOUT_BUF_SIZE        (32 * 1024)
#define RTL_BULKOUT_TIMEOUT_MS      1000

// Lectures bulk IN asynchrones (rtw_usb_read_port, NR_RECV_URB = 8).
#define RTL_MAX_BULKIN              2
#define RTL_IN_SLOTS                16
#define RTL_OUT_SLOTS               8     // bulk OUT transfers in flight
#define RTL_BULKIN_BUF_SIZE         (32 * 1024)

// Called when a read completes (USB workloop context).
typedef void (*RtlRxDone)(void *ctx, void *rxobj, uint32_t len, bool ok);
// A bulk OUT transfer finished: the PHL buffer can be recycled.
typedef void (*RtlTxDone)(void *ctx, void *txbuf, bool ok);

class RtlUsbIo {
public:
    bool init(IOUSBHostInterface *interface);
    void free();

    // Call from didTerminate: later requests fail cleanly.
    void detach();

    IOReturn read8(uint32_t addr, uint8_t *val);
    IOReturn read16(uint32_t addr, uint16_t *val);
    IOReturn read32(uint32_t addr, uint32_t *val);

    IOReturn write8(uint32_t addr, uint8_t val);
    IOReturn write16(uint32_t addr, uint16_t val);
    IOReturn write32(uint32_t addr, uint32_t val);
    IOReturn writeMem(uint32_t addr, const void *data, uint16_t len);
    IOReturn readRaw(uint32_t addr, void *data, uint16_t len);

    // Opens the bulk OUT endpoints (after init). Returns their count.
    uint8_t openBulkOut();
    // Synchronous send on bulk OUT bulkId, followed by a zero-length packet
    // if the length is a multiple of the packet size (URB_ZERO_PACKET).
    IOReturn bulkWrite(uint8_t bulkId, const void *data, uint32_t len);
    uint8_t bulkOutAddress(uint8_t bulkId) const;

    // Opens the bulk IN endpoints and prepares buffers. Returns their count.
    uint8_t openBulkIn();
    void setRxDone(RtlRxDone fn, void *ctx);
    void setTxDone(RtlTxDone fn, void *ctx);
    // Asynchronous bulk OUT: data is copied, txDone(txbuf) is called when
    // the transfer (and its zero-length packet) is done. Waits for a free
    // slot when RTL_OUT_SLOTS transfers are in flight.
    IOReturn bulkWriteAsync(uint8_t bulkId, const void *data, uint32_t len,
                            void *txbuf);
    // Starts a read: data will be copied into inbuf.
    IOReturn readAsync(uint8_t pipeIdx, void *rxobj, uint8_t *inbuf, uint32_t len);
    // Aborts reads in progress and waits for them to end.
    void cancelIn();
    void cancelOut();
    uint32_t rxCompleted() const { return rxDoneCount; }
    // Register access statistics (control transfers).
    uint32_t ctrlCount() const { return ctrlRequests; }
    uint64_t ctrlTimeUs() const { return ctrlUs; }
    uint32_t rxErrors() const { return rxErrorCount; }

private:
    struct OutSlot {
        RtlUsbIo *owner;
        IOBufferMemoryDescriptor *buf;
        IOUSBHostCompletion completion;
        void *txbuf;
        uint8_t bulkId;
        bool zlp;       // a zero-length packet still has to follow
        bool busy;
    };
    static void outComplete(void *owner, void *parameter, IOReturn status,
                            uint32_t bytesTransferred);
    void outFinish(OutSlot *slot, bool ok);

    struct InSlot {
        RtlUsbIo *owner;
        IOBufferMemoryDescriptor *buf;
        IOUSBHostCompletion completion;
        void *rxobj;
        uint8_t *inbuf;
        uint32_t len;
        bool busy;
    };
    static void inComplete(void *owner, void *parameter, IOReturn status,
                           uint32_t bytesTransferred);

    IOReturn vendorRequest(bool read, uint32_t addr, void *data, uint16_t len);

    IOUSBHostInterface *interface {nullptr};
    IOLock *lock {nullptr};
    uint8_t *buffer {nullptr};

    IOLock *bulkLock {nullptr};
    IOBufferMemoryDescriptor *bulkBuffer {nullptr};
    IOUSBHostPipe *outPipes[RTL_MAX_BULKOUT] {};
    uint8_t outAddr[RTL_MAX_BULKOUT] {};
    uint16_t outMaxPacket[RTL_MAX_BULKOUT] {};
    uint8_t numOut {0};
    // Slot state only. Never held while calling pipe->io() or abort():
    // completions run on the USB workloop and take it.
    IOLock *outLock {nullptr};
    OutSlot outSlots[RTL_OUT_SLOTS] {};
    uint32_t outFlight {0};
    bool outStall[RTL_MAX_BULKOUT] {};
    RtlTxDone txDone {nullptr};
    void *txCtx {nullptr};
    volatile uint32_t txErrorCount {0};

    IOLock *inLock {nullptr};
    IOUSBHostPipe *inPipes[RTL_MAX_BULKIN] {};
    uint8_t numIn {0};
    InSlot inSlots[RTL_IN_SLOTS] {};
    uint32_t inFlight {0};
    bool inCancel {false};
    RtlRxDone rxDone {nullptr};
    void *rxCtx {nullptr};
    volatile uint32_t rxDoneCount {0};
    volatile uint32_t rxErrorCount {0};
    volatile uint32_t ctrlRequests {0};
    volatile uint64_t ctrlUs {0};
};

#endif /* RtlUsbIo_hpp */
