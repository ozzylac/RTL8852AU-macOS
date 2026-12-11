//
//  RTL8852AU.hpp
//  RTL8852AU-macOS
//
//  Pilote macOS pour les clés USB Realtek RTL8832AU / RTL8852AU
//  (TP-Link Archer TX20U Plus, 2357:013f).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#ifndef RTL8852AU_hpp
#define RTL8852AU_hpp

#include <IOKit/IOService.h>
#include <IOKit/usb/IOUSBHostInterface.h>
#include <kern/thread_call.h>

#include "RtlUsbIo.hpp"
#include "osdep/rtw_core_macos.h"

class RTL8852AU : public IOService {
    OSDeclareDefaultStructors(RTL8852AU)

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override;

private:
    void logDescriptors();
    bool probeChip();
    void powerOn();
    void publishLog();
    void publishCore();
    void publishNetworks();
    static void powerOnThread(thread_call_param_t self, thread_call_param_t);

    IOUSBHostInterface *interface {nullptr};
    RtlUsbIo io;
    uint8_t cutVersion {0};
    thread_call_t powerCall {nullptr};
    volatile bool stopping {false};
    uint8_t usbSpeed {2};
    rtw_macos_core core {};
};

#endif /* RTL8852AU_hpp */
