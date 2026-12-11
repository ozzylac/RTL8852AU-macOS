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

class RTL8852AU : public IOService {
    OSDeclareDefaultStructors(RTL8852AU)

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override;

private:
    void logDescriptors();

    IOUSBHostInterface *interface {nullptr};
};

#endif /* RTL8852AU_hpp */
