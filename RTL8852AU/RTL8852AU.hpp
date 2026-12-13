//
//  RTL8852AU.hpp
//  RTL8852AU-macOS
//
//  macOS driver for Realtek RTL8832AU / RTL8852AU USB adapters
//  (TP-Link Archer TX20U Plus, 2357:013f).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#ifndef RTL8852AU_hpp
#define RTL8852AU_hpp

#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/usb/IOUSBHostInterface.h>
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IONetworkStats.h>
#include <IOKit/network/IONetworkMedium.h>
#include <kern/thread_call.h>

#include "RtlUsbIo.hpp"
#include "osdep/rtw_core_macos.h"

// Step 6: the driver is an Ethernet controller for macOS; Ethernet frames
// are converted to Wi-Fi frames (and back) by the core.
class RTL8852AU : public IOEthernetController {
    OSDeclareDefaultStructors(RTL8852AU)

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

    // IONetworkController / IOEthernetController
    bool createWorkLoop() override;
    IOWorkLoop *getWorkLoop() const override;
    IOOutputQueue *createOutputQueue() override;
    bool configureInterface(IONetworkInterface *netif) override;
    IOReturn enable(IONetworkInterface *netif) override;
    IOReturn disable(IONetworkInterface *netif) override;
    UInt32 outputPacket(mbuf_t m, void *param) override;
    IOReturn getHardwareAddress(IOEthernetAddress *addr) override;
    IOReturn setPromiscuousMode(bool active) override;
    IOReturn setMulticastMode(bool active) override;
    IOReturn setMulticastList(IOEthernetAddress *addrs, UInt32 count) override;
    IOReturn selectMedium(const IONetworkMedium *medium) override;
    const OSString *newVendorString() const override;
    const OSString *newModelString() const override;
    bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override;
    // Sleep: leave the network cleanly; the app reconnects after wake.
    IOReturn setPowerState(unsigned long state, IOService *device) override;
    // Commands from rtlctl and the app (root or admin): "RTL Connect" {SSID, PMK},
    // "RTL Disconnect", "RTL Scan".
    IOReturn setProperties(OSObject *properties) override;

private:
    void logDescriptors();
    bool probeChip();
    void powerOn();
    void publishLog();
    void publishCore();
    void publishNetworks();
    void publishLink();
    void connectWork();
    void statusWork();
    static void connectThread(thread_call_param_t self, thread_call_param_t);
    static void statusThread(thread_call_param_t self, thread_call_param_t);
    void scheduleStatus();
    bool attachEthernet();
    void updateLinkStatus();
    void inputFrame(const uint8_t *da, const uint8_t *sa,
                    const uint8_t *typePayload, uint32_t len);
    static void rxEthCallback(void *ctx, const uint8_t *da, const uint8_t *sa,
                              const uint8_t *typePayload, uint32_t len);
    static void keyCallback(void *ctx);
    static void keyThread(thread_call_param_t self, thread_call_param_t);
    static void powerOnThread(thread_call_param_t self, thread_call_param_t);

    IOUSBHostInterface *interface {nullptr};
    RtlUsbIo io;
    uint8_t cutVersion {0};
    thread_call_t powerCall {nullptr};
    volatile bool stopping {false};
    uint8_t usbSpeed {2};
    rtw_macos_core core {};

    // Step 5: connection request (copied under reqLock)
    thread_call_t connectCall {nullptr};
    thread_call_t statusCall {nullptr};
    IOLock *reqLock {nullptr};
    char reqSsid[33] {};
    uint8_t reqSsidLen {0};
    uint8_t reqPmk[32] {};
    bool reqOpen {false};
    uint8_t reqBssid[6] {};
    bool reqBssidSet {false};
    bool reqDisconnect {false};
    volatile bool coreReady {false};
    volatile bool sleeping {false};
    bool pmJoined {false};

    // Step 6: network interface
    IOWorkLoop *workLoop {nullptr};
    IOEthernetInterface *netif {nullptr};
    IONetworkMedium *medium {nullptr};
    IONetworkStats *netStats {nullptr};
    thread_call_t keyCall {nullptr};
    volatile bool netEnabled {false};
    bool linkUp {false};
    uint8_t txBuf[2048] {};
};

#endif /* RTL8852AU_hpp */
