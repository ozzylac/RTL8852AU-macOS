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
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/usb/IOUSBHostInterface.h>
#include <IOKit/usb/IOUSBHostPipe.h>

// include/usb_ops.h
#define REALTEK_USB_VENQT_READ      0xC0
#define REALTEK_USB_VENQT_WRITE     0x40
#define REALTEK_USB_VENQT_CMD_REQ   0x05

// include/usb_ops_linux.h
#define RTW_USB_CONTROL_MSG_TIMEOUT 500 /* ms */

// include/hal_com.h / usb_ops.h : taille max d'une requête vendor
#define MAX_VENDOR_REQ_CMD_SIZE     254

// Endpoints bulk OUT, numérotés dans l'ordre des descripteurs comme
// RtOutPipe[] (os_dep/linux/usb_intf.c) : c'est le « bulk id » de mac_ax.
#define RTL_MAX_BULKOUT             8
#define RTL_BULKOUT_BUF_SIZE        (32 * 1024)
#define RTL_BULKOUT_TIMEOUT_MS      1000

// Lectures bulk IN asynchrones (rtw_usb_read_port, NR_RECV_URB = 8).
#define RTL_MAX_BULKIN              2
#define RTL_IN_SLOTS                16
#define RTL_BULKIN_BUF_SIZE         (32 * 1024)

// Appelé à la fin d'une lecture (contexte de la workloop USB).
typedef void (*RtlRxDone)(void *ctx, void *rxobj, uint32_t len, bool ok);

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
    IOReturn readRaw(uint32_t addr, void *data, uint16_t len);

    // Ouvre les endpoints bulk OUT (après init). Renvoie leur nombre.
    uint8_t openBulkOut();
    // Envoi synchrone sur le bulk OUT n° bulkId, suivi d'un paquet vide si
    // la longueur est un multiple de la taille de paquet (URB_ZERO_PACKET).
    IOReturn bulkWrite(uint8_t bulkId, const void *data, uint32_t len);
    uint8_t bulkOutAddress(uint8_t bulkId) const;

    // Ouvre les endpoints bulk IN et prépare les tampons. Renvoie leur nombre.
    uint8_t openBulkIn();
    void setRxDone(RtlRxDone fn, void *ctx);
    // Lance une lecture : les données seront copiées dans inbuf.
    IOReturn readAsync(uint8_t pipeIdx, void *rxobj, uint8_t *inbuf, uint32_t len);
    // Annule les lectures en cours et attend leurs fins.
    void cancelIn();
    void cancelOut();
    uint32_t rxCompleted() const { return rxDoneCount; }
    uint32_t rxErrors() const { return rxErrorCount; }

private:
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
};

#endif /* RtlUsbIo_hpp */
