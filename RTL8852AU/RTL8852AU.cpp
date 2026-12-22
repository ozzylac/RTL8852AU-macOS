//
//  RTL8852AU.cpp
//  RTL8852AU-macOS
//
//  Step 1: attach to interface 0 of the adapter and publish its
//  USB descriptors in the IOKit registry.
//  Step 2: read the chip identification registers (read-only).
//  Step 3: power on the chip and load the firmware with the MAC code of
//  Realtek (realtek/phl/hal_g6/mac), via osdep/rtw_mac_glue.c.
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#include "RTL8852AU.hpp"
#include "RtlPower.hpp"
#include "osdep/rtw_macos_log.h"
#include "osdep/osdep_macos.h"

#include <IOKit/IOLib.h>
#include <IOKit/usb/IOUSBHostDevice.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <os/log.h>
#include <kern/clock.h>
#include <sys/kauth.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSBoolean.h>
#include <IOKit/network/IOBasicOutputQueue.h>
#include <IOKit/network/IONetworkData.h>
#include <sys/kpi_mbuf.h>

// IOLog is no longer kept in the unified log: use os_log.
#define LOG(fmt, ...) os_log(OS_LOG_DEFAULT, "RTL8852AU: " fmt, ##__VA_ARGS__)

static void setNumber(OSDictionary *dict, const char *key, unsigned long long value, unsigned bits)
{
    OSNumber *num = OSNumber::withNumber(value, bits);
    if (num != nullptr) {
        dict->setObject(key, num);
        num->release();
    }
}

OSDefineMetaClassAndStructors(RTL8852AU, IOEthernetController)

static const char *transferTypeName(uint8_t bmAttributes)
{
    switch (bmAttributes & 0x03) {
        case 0:  return "control";
        case 1:  return "isoch";
        case 2:  return "bulk";
        default: return "interrupt";
    }
}

bool RTL8852AU::start(IOService *provider)
{
    LOG("start");

    if (!IOEthernetController::start(provider))
        return false;

    interface = OSDynamicCast(IOUSBHostInterface, provider);
    if (interface == nullptr) {
        LOG("provider is not an IOUSBHostInterface");
        return false;
    }

    if (!interface->open(this)) {
        LOG("could not open the interface");
        interface = nullptr;
        return false;
    }

    rtw_macos_log_init();

    if (!io.init(interface)) {
        LOG("could not initialize the USB layer");
        interface->close(this);
        interface = nullptr;
        return false;
    }

    logDescriptors();

    // Power-on makes hundreds of USB requests and waits: run it separately
    // so that start() returns right away and can never delay macOS boot.
    reqLock = IOLockAlloc();
    connectCall = rtw_macos_call_alloc(connectThread, this);
    statusCall = rtw_macos_call_alloc(statusThread, this);
    keyCall = rtw_macos_call_alloc(keyThread, this);

    if (probeChip()) {
        powerCall = rtw_macos_call_alloc(powerOnThread, this);
        if (powerCall != nullptr) {
            retain(); // released at the end of powerOnThread
            thread_call_enter(powerCall);
        }
    }

    // Power management: two states, off (sleep) and on.
    static IOPMPowerState powerStates[2] = {
        { kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
        { kIOPMPowerStateVersion1, kIOPMPowerOn | kIOPMDeviceUsable,
          kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },
    };
    PMinit();
    provider->joinPMtree(this);
    pmJoined = registerPowerDriver(this, powerStates, 2) == kIOReturnSuccess;
    if (!pmJoined)
        LOG("power management: registration failed");

    registerService();
    return true;
}

IOReturn RTL8852AU::setPowerState(unsigned long state, IOService *)
{
    if (state == 0) {
        sleeping = true;
        LOG("sleep");
        if (stopping || !coreReady || reqLock == nullptr || connectCall == nullptr)
            return kIOPMAckImplied;
        // Same path as "RTL Disconnect": deauthentication, then teardown.
        IOLockLock(reqLock);
        reqDisconnect = true;
        reqSsidLen = 0;
        bzero(reqPmk, sizeof(reqPmk));
        IOLockUnlock(reqLock);
        rtw_macos_core_abort_connect(&core);
        thread_call_enter(connectCall);
        for (int i = 0; i < 100; i++) {
            uint32_t ls = core.link_state;
            if (ls != RTW_MACOS_LINK_CONNECTED &&
                !(ls >= RTW_MACOS_LINK_SEARCH && ls < RTW_MACOS_LINK_CONNECTED))
                break;
            IOSleep(100);
        }
        LOG("sleep: link state %u", core.link_state);
    } else if (sleeping) {
        sleeping = false;
        LOG("wake");
        scheduleStatus();
    }
    return kIOPMAckImplied;
}

void RTL8852AU::powerOnThread(thread_call_param_t self, thread_call_param_t)
{
    RTL8852AU *driver = static_cast<RTL8852AU *>(self);
    driver->powerOn();
    driver->release();
}

void RTL8852AU::stop(IOService *provider)
{
    LOG("stop");

    // didTerminate already cut USB requests: the thread ends quickly.
    stopping = true;
    if (pmJoined) {
        PMstop();
        pmJoined = false;
    }
    if (powerCall != nullptr) {
        // true: the call had not started, its retain() was not released.
        if (thread_call_cancel_wait(powerCall))
            release();
        thread_call_free(powerCall);
        powerCall = nullptr;
    }

    // No more frames to macOS, then remove the network interface.
    core.rx_eth_fn = nullptr;
    core.key_fn = nullptr;
    netEnabled = false;
    if (netif != nullptr) {
        detachInterface(netif, true);
        netif->release();
        netif = nullptr;
    }

    // Connection in progress: abort it, then wait for the tasks to finish.
    // statusWork re-arms itself while stopping is false: two passes.
    rtw_macos_core_abort_connect(&core);
    for (int pass = 0; pass < 2; pass++) {
        if (connectCall != nullptr)
            thread_call_cancel_wait(connectCall);
        if (statusCall != nullptr)
            thread_call_cancel_wait(statusCall);
        if (keyCall != nullptr)
            thread_call_cancel_wait(keyCall);
    }
    if (keyCall != nullptr) {
        thread_call_free(keyCall);
        keyCall = nullptr;
    }
    if (connectCall != nullptr) {
        thread_call_free(connectCall);
        connectCall = nullptr;
    }
    if (statusCall != nullptr) {
        thread_call_free(statusCall);
        statusCall = nullptr;
    }

    rtw_macos_core_stop(&core);
    io.free();
    rtw_macos_log_fini();
    if (reqLock != nullptr) {
        bzero(reqPmk, sizeof(reqPmk));
        IOLockFree(reqLock);
        reqLock = nullptr;
    }

    if (interface != nullptr) {
        interface->close(this);
        interface = nullptr;
    }

    IOEthernetController::stop(provider);
}

void RTL8852AU::free()
{
    if (medium != nullptr) {
        medium->release();
        medium = nullptr;
    }
    if (workLoop != nullptr) {
        workLoop->release();
        workLoop = nullptr;
    }
    IOEthernetController::free();
}

// The interface must be closed here: while it stays open, IOKit cannot
// terminate it (unplugged, re-enumerated at boot, shutdown) and stop() is
// never called. Otherwise: "busy timeout" and boot stuck for ~4 min.
bool RTL8852AU::didTerminate(IOService *provider, IOOptionBits options, bool *defer)
{
    LOG("didTerminate");

    stopping = true;
    io.detach();

    if (interface != nullptr) {
        interface->close(this);
        interface = nullptr;
    }

    return IOEthernetController::didTerminate(provider, options, defer);
}

// Registers read by mac_ax.c before power-on (phl/hal_g6/mac/mac_reg.h).
#define R_AX_SYS_CFG1       0x00F0
#define B_AX_CHIP_VER_SH    12
#define B_AX_CHIP_VER_MSK   0xf
#define R_AX_SYS_CHIPINFO   0x00FC
#define CHIP_ID_HW_DEF_8852A 0x50

bool RTL8852AU::probeChip()
{
    uint8_t chipId = 0;
    uint32_t cfg1 = 0;

    IOReturn ret = io.read8(R_AX_SYS_CHIPINFO, &chipId);
    setProperty("RTL IO Status", static_cast<unsigned long long>(ret), 32);
    if (ret != kIOReturnSuccess) {
        LOG("could not read R_AX_SYS_CHIPINFO: 0x%x", ret);
        return false;
    }

    ret = io.read32(R_AX_SYS_CFG1, &cfg1);
    if (ret != kIOReturnSuccess) {
        LOG("could not read R_AX_SYS_CFG1: 0x%x", ret);
        return false;
    }

    uint8_t cv = (cfg1 >> B_AX_CHIP_VER_SH) & B_AX_CHIP_VER_MSK;

    LOG("chip id 0x%02x (%s), SYS_CFG1 0x%08x, cut version %u",
        chipId, chipId == CHIP_ID_HW_DEF_8852A ? "RTL8852A" : "inconnu", cfg1, cv);

    setProperty("RTL Chip ID", chipId, 8);
    setProperty("RTL Chip Is 8852A", chipId == CHIP_ID_HW_DEF_8852A);
    setProperty("RTL SYS_CFG1", cfg1, 32);
    setProperty("RTL Cut Version", cv, 8);

    cutVersion = cv;
    return chipId == CHIP_ID_HW_DEF_8852A;
}

// Step 4: like rtw_hw_init() + rtw_hw_start() in the Linux driver, the
// Realtek PHL does everything (efuse, MAC, firmware, BB, RF), then a passive scan.
void RTL8852AU::powerOn()
{
    uint8_t numOut = io.openBulkOut();
    uint8_t numIn = io.openBulkIn();
    setProperty("RTL Bulk Out Count", numOut, 8);
    setProperty("RTL Bulk In Count", numIn, 8);
    if (numOut == 0 || numIn == 0) {
        LOG("endpoints bulk manquants (out %u, in %u)", numOut, numIn);
        publishLog();
        return;
    }

    uint16_t bulkSize = usbSpeed >= 3 ? 1024 : 512;
    uint32_t status = rtw_macos_core_start(&core, &io, usbSpeed, bulkSize,
                                           numIn, numOut);
    LOG("core start: step %u, status %u", core.step, status);
    publishCore();
    publishLog();
    if (status != 0 || stopping)
        return;

    // Once per boot (a USB 2 only port would bring it back in USB 2).
    static bool usb3Tried = false;
    if (usbSpeed >= 3)
        usb3Tried = false;      // in USB 3: a later replug may switch again
    else if (usbSpeed == 2 && !usb3Tried) {
        usb3Tried = true;
        if (rtw_macos_core_usb3_switch(&core)) {
            publishLog();
            return;             // the device goes away and comes back
        }
    }
    coreReady = true;
    scheduleStatus();
    if (!attachEthernet())
        LOG("Ethernet interface not created");

    status = rtw_macos_core_scan(&core);
    LOG("scan requested: %u", status);
    setProperty("RTL Scan Request", status, 32);

    // Measured: ~0.8 s per channel, ~30 s for 38 channels. Margin: 2 min.
    uint64_t t0 = 0, t1 = 0;
    clock_get_uptime(&t0);
    for (int i = 0; i < 1200 && !stopping; i++) {
        if (core.scan_state == RTW_MACOS_SCAN_DONE ||
            core.scan_state == RTW_MACOS_SCAN_FAILED)
            break;
        IOSleep(100);
        if ((i % 10) == 9) {
            publishCore();
            publishNetworks();
        }
    }
    clock_get_uptime(&t1);
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(t1 - t0, &ns);
    setProperty("RTL Scan Wall ms", ns / 1000000ULL, 32);
    publishCore();
    publishNetworks();
    publishLog();
}

// --- Step 5: connection ----------------------------------------------------------

static const char *linkStateName(uint32_t st)
{
    switch (st) {
        case RTW_MACOS_LINK_IDLE:         return "idle";
        case RTW_MACOS_LINK_SEARCH:       return "searching";
        case RTW_MACOS_LINK_PREPARE:      return "preparing";
        case RTW_MACOS_LINK_AUTH:         return "authenticating";
        case RTW_MACOS_LINK_ASSOC:        return "associating";
        case RTW_MACOS_LINK_HANDSHAKE:    return "key exchange";
        case RTW_MACOS_LINK_CONNECTED:    return "connected";
        case RTW_MACOS_LINK_FAILED:       return "failed";
        case RTW_MACOS_LINK_DISCONNECTED: return "disconnected by the AP";
        default:                          return "?";
    }
}

static const char *linkErrorName(uint32_t err)
{
    switch (err) {
        case RTW_MACOS_LERR_NONE:           return "none";
        case RTW_MACOS_LERR_NOT_FOUND:      return "network not found";
        case RTW_MACOS_LERR_UNSUPPORTED:    return "unsupported security (WPA2-PSK/CCMP only)";
        case RTW_MACOS_LERR_PHL:            return "internal Realtek error";
        case RTW_MACOS_LERR_TX:             return "could not send";
        case RTW_MACOS_LERR_AUTH_TIMEOUT:   return "no authentication response";
        case RTW_MACOS_LERR_AUTH_REFUSED:   return "authentication refused";
        case RTW_MACOS_LERR_ASSOC_TIMEOUT:  return "no association response";
        case RTW_MACOS_LERR_ASSOC_REFUSED:  return "association refused";
        case RTW_MACOS_LERR_EAPOL_TIMEOUT:  return "key exchange: no answer from the AP";
        case RTW_MACOS_LERR_BAD_MIC:        return "wrong password";
        case RTW_MACOS_LERR_BAD_KEYDATA:    return "unreadable group key";
        case RTW_MACOS_LERR_KEY_INSTALL:    return "could not install the keys";
        case RTW_MACOS_LERR_DEAUTH:         return "disconnected by the AP";
        case RTW_MACOS_LERR_ABORTED:        return "interrupted";
        default:                            return "?";
    }
}

IOReturn RTL8852AU::setProperties(OSObject *properties)
{
    OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
    if (dict == nullptr)
        return kIOReturnBadArgument;

    // Joining a network changes the Mac's network setup: root or a member
    // of the admin group (gid 80), as for the macOS Wi-Fi settings.
    kauth_cred_t cred = kauth_cred_get();
    int isAdmin = 0;
    if (!kauth_cred_issuser(cred) &&
        (kauth_cred_ismember_gid(cred, 80, &isAdmin) != 0 || !isAdmin))
        return kIOReturnNotPrivileged;
    if (reqLock == nullptr || connectCall == nullptr)
        return kIOReturnNotReady;

    if (OSString *cc = OSDynamicCast(OSString, dict->getObject("RTL Country"))) {
        // Two-letter country (ISO 3166) for the regulatory rules.
        if (cc->getLength() != 2)
            return kIOReturnBadArgument;
        if (!coreReady || sleeping)
            return kIOReturnNotReady;
        const char *c = cc->getCStringNoCopy();
        char up[2] = { static_cast<char>(c[0] & ~0x20), static_cast<char>(c[1] & ~0x20) };
        if (!rtw_macos_core_set_country(&core, up))
            return kIOReturnUnsupported;
        LOG("country %c%c", up[0], up[1]);
        scheduleStatus();
        return kIOReturnSuccess;
    }

    if (OSBoolean *ax = OSDynamicCast(OSBoolean, dict->getObject("RTL 802.11ax"))) {
        // Used from the next connection on.
        core.he_disabled = ax->isTrue() ? 0 : 1;
        scheduleStatus();
        return kIOReturnSuccess;
    }

    if (OSBoolean *ps = OSDynamicCast(OSBoolean, dict->getObject("RTL Scan Power Save"))) {
        // Test switch: announce absences to the AP during connected scans.
        core.scan_ps_off = ps->isTrue() ? 0 : 1;
        return kIOReturnSuccess;
    }

    if (dict->getObject("RTL Scan") != nullptr) {
        // While connected the scan comes back to the AP's channel between
        // channels; while connecting, the connection runs its own scan.
        if (!coreReady || sleeping)
            return kIOReturnNotReady;
        uint32_t ls = core.link_state;
        if (ls >= RTW_MACOS_LINK_SEARCH && ls < RTW_MACOS_LINK_CONNECTED)
            return kIOReturnBusy;
        if (core.scan_state == RTW_MACOS_SCAN_RUNNING ||
            core.scan_state == RTW_MACOS_SCAN_QUEUED)
            return kIOReturnSuccess;
        return rtw_macos_core_scan(&core) == 0 ? kIOReturnSuccess : kIOReturnError;
    }

    if (dict->getObject("RTL Disconnect") != nullptr) {
        IOLockLock(reqLock);
        reqDisconnect = true;
        IOLockUnlock(reqLock);
        rtw_macos_core_abort_connect(&core);
        thread_call_enter(connectCall);
        return kIOReturnSuccess;
    }

    OSDictionary *req = OSDynamicCast(OSDictionary, dict->getObject("RTL Connect"));
    if (req == nullptr)
        return kIOReturnUnsupported;
    if (sleeping)
        return kIOReturnNotReady;

    OSString *ssid = OSDynamicCast(OSString, req->getObject("SSID"));
    OSData *pmk = OSDynamicCast(OSData, req->getObject("PMK"));
    // No PMK: open network (no password).
    if (ssid == nullptr || (pmk != nullptr && pmk->getLength() != 32) ||
        ssid->getLength() == 0 || ssid->getLength() > 32)
        return kIOReturnBadArgument;
    if (!coreReady)
        return kIOReturnNotReady;

    IOLockLock(reqLock);
    reqDisconnect = false;
    reqSsidLen = static_cast<uint8_t>(ssid->getLength());
    memcpy(reqSsid, ssid->getCStringNoCopy(), reqSsidLen);
    reqSsid[reqSsidLen] = '\0';
    reqOpen = pmk == nullptr;
    // Optional "BSSID" (6 bytes): roaming to a given access point.
    OSData *bssid = OSDynamicCast(OSData, req->getObject("BSSID"));
    reqBssidSet = bssid != nullptr && bssid->getLength() == 6;
    if (reqBssidSet)
        memcpy(reqBssid, bssid->getBytesNoCopy(), 6);
    if (pmk != nullptr)
        memcpy(reqPmk, pmk->getBytesNoCopy(), 32);
    else
        bzero(reqPmk, sizeof(reqPmk));
    IOLockUnlock(reqLock);

    // A connection already in progress stops; the new one follows.
    rtw_macos_core_abort_connect(&core);
    thread_call_enter(connectCall);
    return kIOReturnSuccess;
}

void RTL8852AU::connectThread(thread_call_param_t self, thread_call_param_t)
{
    static_cast<RTL8852AU *>(self)->connectWork();
}

void RTL8852AU::connectWork()
{
    char ssid[33];
    uint8_t ssidLen, pmk[32];
    bool disconnect, open;

    if (stopping || !coreReady)
        return;

    IOLockLock(reqLock);
    disconnect = reqDisconnect;
    ssidLen = reqSsidLen;
    memcpy(ssid, reqSsid, sizeof(ssid));
    memcpy(pmk, reqPmk, sizeof(pmk));
    open = reqOpen;
    core.want_bssid_set = reqBssidSet ? 1 : 0;
    memcpy(core.want_bssid, reqBssid, 6);
    reqBssidSet = false;
    bzero(reqPmk, sizeof(reqPmk));
    reqSsidLen = 0;
    reqDisconnect = false;
    IOLockUnlock(reqLock);

    if (disconnect) {
        rtw_macos_core_disconnect(&core);
    } else if (ssidLen != 0) {
        LOG("connecting to \"%s\"", ssid);
        uint32_t st = rtw_macos_core_connect(&core, ssid, ssidLen,
                                             open ? nullptr : pmk);
        LOG("connect: result %u, state %u, error %u", st,
            core.link_state, core.link_error);
    }
    bzero(pmk, sizeof(pmk));
    updateLinkStatus();
    publishLink();
    publishLog();
}

void RTL8852AU::statusThread(thread_call_param_t self, thread_call_param_t)
{
    static_cast<RTL8852AU *>(self)->statusWork();
}

void RTL8852AU::scheduleStatus()
{
    if (stopping || statusCall == nullptr)
        return;
    uint64_t deadline = 0;
    clock_interval_to_deadline(2, kSecondScale, &deadline);
    thread_call_enter_delayed(statusCall, deadline);
}

// Every 2 s: link lost? and property update.
void RTL8852AU::statusWork()
{
    if (stopping)
        return;
    rtw_macos_core_poll(&core);
    rtw_macos_core_roam_check(&core);
    updateLinkStatus();
    publishLink();
    publishCore();
    publishNetworks();
    scheduleStatus();
}

void RTL8852AU::publishLink()
{
    setProperty("RTL Link State", core.link_state, 32);
    setProperty("RTL Link State Name", linkStateName(core.link_state));
    setProperty("RTL Link Error", core.link_error, 32);
    setProperty("RTL Link Error Name", linkErrorName(core.link_error));
    setProperty("RTL Link Status Code", core.link_status, 16);

    const rtw_macos_bss &b = core.link_bss;
    if (b.ssid_len != 0) {
        char bssid[24];
        snprintf(bssid, sizeof(bssid), "%02x:%02x:%02x:%02x:%02x:%02x",
                 b.bssid[0], b.bssid[1], b.bssid[2], b.bssid[3], b.bssid[4], b.bssid[5]);
        setProperty("RTL Link SSID", b.ssid);
        setProperty("RTL Link BSSID", bssid);
        setProperty("RTL Link Channel", b.channel, 8);
    }
    setProperty("RTL Link AID", core.link_aid, 16);
    setProperty("RTL Link TX Frames", core.link_tx_frames, 32);
    setProperty("RTL Link EAPOL RX", core.link_eapol_rx, 32);
    setProperty("RTL Link RX Data", core.link_rx_data, 32);
    setProperty("RTL Link RX Decrypted", core.link_rx_decrypted, 32);
    setProperty("RTL Data TX", core.data_tx, 32);
    setProperty("RTL Data TX Dropped", core.data_tx_drop, 32);
    setProperty("RTL Data RX", core.data_rx, 32);
    setProperty("RTL Data RX Dropped", core.data_rx_drop, 32);
    setProperty("RTL GTK Rekeys", core.gtk_rekeys, 32);
    setProperty("RTL Link Mode", rtw_macos_core_link_mode(&core));
    setProperty("RTL Link Open", static_cast<bool>(core.link_open));
    setProperty("RTL Link Rate", rtw_macos_core_link_rate(&core), 32);
    {
        char rb[18];
        snprintf(rb, sizeof(rb), "%02x:%02x:%02x:%02x:%02x:%02x",
                 core.roam_bssid[0], core.roam_bssid[1], core.roam_bssid[2],
                 core.roam_bssid[3], core.roam_bssid[4], core.roam_bssid[5]);
        setProperty("RTL Roam Candidate", rb);
        setProperty("RTL Roam Candidate RSSI", static_cast<unsigned long long>(
                    static_cast<int64_t>(core.roam_rssi)), 32);
        setProperty("RTL Roam Seq", core.roam_seq, 32);
        setProperty("RTL Roam Scans", core.roam_scans, 32);
    }
    {
        int32_t rssi;
        uint32_t txRate, retry;
        rtw_macos_core_link_live(&core, &rssi, &txRate, &retry);
        setProperty("RTL Link RSSI", static_cast<unsigned long long>(
                    static_cast<int64_t>(rssi)), 32);
        setProperty("RTL Link TX Rate", txRate, 32);
        setProperty("RTL Link Retry", retry, 32);
    }
    setProperty("RTL Link Width", 20u << core.link_bw, 32);
    setProperty("RTL Link Streams", core.link_nss, 8);
    setProperty("RTL TX Aggregation", static_cast<bool>(core.tx_agg));
    setProperty("RTL RX BA Sessions", core.rx_ba_tids, 16);
    setProperty("RTL RX AMSDU", core.rx_amsdu, 32);
    setProperty("RTL Net Enabled", static_cast<bool>(netEnabled));
    if (netif != nullptr) {
        OSObject *bsd = netif->getProperty("BSD Name");
        if (bsd != nullptr)
            setProperty("RTL BSD Name", bsd);
    }
}

// --- Step 6: Ethernet interface ---------------------------------------------------

static const uint32_t kLinkSpeed = 54 * 1000 * 1000;   // medium default; real rate below

bool RTL8852AU::createWorkLoop()
{
    workLoop = IOWorkLoop::workLoop();
    return workLoop != nullptr;
}

IOWorkLoop *RTL8852AU::getWorkLoop() const
{
    return workLoop;
}

IOOutputQueue *RTL8852AU::createOutputQueue()
{
    // One send at a time: the core numbers frames in order.
    return IOBasicOutputQueue::withTarget(this, 256);
}

bool RTL8852AU::configureInterface(IONetworkInterface *ifn)
{
    if (!IOEthernetController::configureInterface(ifn))
        return false;
    IONetworkData *data = ifn->getParameter(kIONetworkStatsKey);
    if (data != nullptr)
        netStats = (IONetworkStats *)(uintptr_t)data->getBuffer();
    return true;
}

bool RTL8852AU::attachEthernet()
{
    OSDictionary *media = OSDictionary::withCapacity(1);
    if (media == nullptr)
        return false;
    medium = IONetworkMedium::medium(kIOMediumEthernetAuto, kLinkSpeed);
    if (medium != nullptr)
        IONetworkMedium::addMedium(media, medium);
    bool ok = publishMediumDictionary(media);
    media->release();
    if (!ok || medium == nullptr)
        return false;
    setCurrentMedium(medium);
    setLinkStatus(kIONetworkLinkValid, nullptr, 0);

    core.cb_ctx = this;
    core.key_fn = keyCallback;
    core.rx_eth_fn = rxEthCallback;

    IONetworkInterface *ifn = nullptr;
    if (!attachInterface(&ifn, true) || ifn == nullptr) {
        core.rx_eth_fn = nullptr;
        core.key_fn = nullptr;
        return false;
    }
    netif = OSDynamicCast(IOEthernetInterface, ifn);
    LOG("Ethernet interface created");
    return netif != nullptr;
}

void RTL8852AU::updateLinkStatus()
{
    bool up = core.link_state == RTW_MACOS_LINK_CONNECTED;

    if (netif == nullptr || up == linkUp)
        return;
    linkUp = up;
    if (up) {
        uint64_t speed = (uint64_t)rtw_macos_core_link_rate(&core) * 1000 * 1000;
        setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium,
                      speed != 0 ? speed : kLinkSpeed);
    } else {
        setLinkStatus(kIONetworkLinkValid, nullptr, 0);
    }
    LOG("link %s", up ? "up" : "down");
}

IOReturn RTL8852AU::enable(IONetworkInterface *ifn)
{
    if (netEnabled)
        return kIOReturnSuccess;
    IOOutputQueue *q = getOutputQueue();
    if (q != nullptr) {
        q->setCapacity(256);
        q->start();
    }
    netEnabled = true;
    linkUp = !(core.link_state == RTW_MACOS_LINK_CONNECTED);   // forces the update
    updateLinkStatus();
    return kIOReturnSuccess;
}

IOReturn RTL8852AU::disable(IONetworkInterface *ifn)
{
    netEnabled = false;
    IOOutputQueue *q = getOutputQueue();
    if (q != nullptr) {
        q->stop();
        q->flush();
    }
    return kIOReturnSuccess;
}

UInt32 RTL8852AU::outputPacket(mbuf_t m, void *param)
{
    size_t len = mbuf_pkthdr_len(m);

    if (!netEnabled || stopping || core.link_state != RTW_MACOS_LINK_CONNECTED ||
        len < 14 || len > sizeof(txBuf)) {
        freePacket(m);
        if (netStats != nullptr)
            netStats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    mbuf_copydata(m, 0, len, txBuf);
    freePacket(m);
    if (rtw_macos_core_tx_eth(&core, txBuf, static_cast<uint32_t>(len)) != 0) {
        if (netStats != nullptr)
            netStats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    if (netStats != nullptr)
        netStats->outputPackets++;
    return kIOReturnOutputSuccess;
}

void RTL8852AU::rxEthCallback(void *ctx, const uint8_t *da, const uint8_t *sa,
                              const uint8_t *typePayload, uint32_t len)
{
    static_cast<RTL8852AU *>(ctx)->inputFrame(da, sa, typePayload, len);
}

// Called by the core receive path (outside the workloop): hand the
// rebuilt Ethernet frame to the network stack.
void RTL8852AU::inputFrame(const uint8_t *da, const uint8_t *sa,
                           const uint8_t *typePayload, uint32_t len)
{
    IOEthernetInterface *ifn = netif;

    if (!netEnabled || ifn == nullptr || len < 2 || len > 2304)
        return;
    mbuf_t m = allocatePacket(12 + len);
    if (m == nullptr) {
        if (netStats != nullptr)
            netStats->inputErrors++;
        return;
    }
    if (mbuf_copyback(m, 0, 6, da, MBUF_DONTWAIT) != 0 ||
        mbuf_copyback(m, 6, 6, sa, MBUF_DONTWAIT) != 0 ||
        mbuf_copyback(m, 12, len, typePayload, MBUF_DONTWAIT) != 0) {
        freePacket(m);
        if (netStats != nullptr)
            netStats->inputErrors++;
        return;
    }
    if (netStats != nullptr)
        netStats->inputPackets++;
    ifn->inputPacket(m, 12 + len);
}

void RTL8852AU::keyCallback(void *ctx)
{
    RTL8852AU *self = static_cast<RTL8852AU *>(ctx);
    if (!self->stopping && self->keyCall != nullptr)
        thread_call_enter(self->keyCall);
}

void RTL8852AU::keyThread(thread_call_param_t self, thread_call_param_t)
{
    RTL8852AU *driver = static_cast<RTL8852AU *>(self);
    if (!driver->stopping)
        rtw_macos_core_service(&driver->core);
}

IOReturn RTL8852AU::getHardwareAddress(IOEthernetAddress *addr)
{
    memcpy(addr->bytes, core.mac_addr, kIOEthernetAddressSize);
    return kIOReturnSuccess;
}

// The chip already receives broadcast and multicast from the AP.
IOReturn RTL8852AU::setPromiscuousMode(bool active) { return kIOReturnSuccess; }
IOReturn RTL8852AU::setMulticastMode(bool active) { return kIOReturnSuccess; }
IOReturn RTL8852AU::setMulticastList(IOEthernetAddress *addrs, UInt32 count) { return kIOReturnSuccess; }

IOReturn RTL8852AU::selectMedium(const IONetworkMedium *m)
{
    setCurrentMedium(m);
    return kIOReturnSuccess;
}

const OSString *RTL8852AU::newVendorString() const
{
    return OSString::withCString("Realtek");
}

const OSString *RTL8852AU::newModelString() const
{
    return OSString::withCString("RTL8832AU Wi-Fi (TP-Link Archer TX20U Plus)");
}

void RTL8852AU::publishCore()
{
    setProperty("RTL Core Step", core.step, 32);
    setProperty("RTL Core Status", core.status, 32);

    char mac[24];
    snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x",
             core.mac_addr[0], core.mac_addr[1], core.mac_addr[2],
             core.mac_addr[3], core.mac_addr[4], core.mac_addr[5]);
    setProperty("RTL MAC Address", mac);
    if (core.fw_ver[0] != '\0')
        setProperty("RTL FW Version", core.fw_ver);

    setProperty("RTL Scan State", core.scan_state, 32);
    setProperty("RTL Scan Channels Done", core.scan_ch_done, 32);
    setProperty("RTL Scan Current Channel", core.cur_scan_ch, 8);
    setProperty("RTL Scan Time ms", core.scan_time_ms, 32);
    setProperty("RTL Scan Null Frames", core.scan_null_tx, 32);
    {
        uint8_t domain;
        char country[3];
        rtw_macos_core_regulation(&core, &domain, country);
        setProperty("RTL Regulatory Domain", domain, 8);
        setProperty("RTL Regulatory Domain EFUSE", core.regd_efuse, 8);
        setProperty("RTL Country", country);
    }
    setProperty("RTL Scan Null Calls", core.scan_null_calls, 32);
    setProperty("RTL Scan Power Save", core.scan_ps_off == 0);
    setProperty("RTL 802.11ax", core.he_disabled == 0);
    setProperty("RTL Role State", rtw_macos_core_role_state(&core), 8);
    setProperty("RTL RX Packets", core.rx_pkts, 32);
    setProperty("RTL Beacons", core.beacons, 32);
    setProperty("RTL RX URB Done", io.rxCompleted(), 32);
    setProperty("RTL RX URB Errors", io.rxErrors(), 32);
    setProperty("RTL TX Count", rtw_macos_tx_count, 32);
    setProperty("RTL TX Errors", rtw_macos_tx_errors, 32);
    setProperty("RTL IO Errors", rtw_macos_io_errors, 32);
    setProperty("RTL IO Requests", io.ctrlCount(), 32);
    setProperty("RTL IO Time ms", io.ctrlTimeUs() / 1000, 64);
    if (rtw_macos_io_errors != 0) {
        setProperty("RTL IO Last Error", rtw_macos_io_last_error, 32);
        setProperty("RTL IO Last Addr", rtw_macos_io_last_addr, 32);
    }
}

// "SSID | BSSID | channel | dBm"
void RTL8852AU::publishNetworks()
{
    rtw_macos_bss *list = static_cast<rtw_macos_bss *>(
        IOMalloc(sizeof(rtw_macos_bss) * RTW_MACOS_MAX_BSS));
    if (list == nullptr)
        return;

    uint32_t n = rtw_macos_core_copy_bss(&core, list, RTW_MACOS_MAX_BSS);
    // Structured list for the menu-bar app
    OSArray *dicts = OSArray::withCapacity(n > 0 ? n : 1);
    for (uint32_t i = 0; dicts != nullptr && i < n; i++) {
        const rtw_macos_bss &b = list[i];
        OSDictionary *d = OSDictionary::withCapacity(5);
        if (d == nullptr)
            continue;
        char bssid[24];
        snprintf(bssid, sizeof(bssid), "%02x:%02x:%02x:%02x:%02x:%02x",
                 b.bssid[0], b.bssid[1], b.bssid[2], b.bssid[3], b.bssid[4], b.bssid[5]);
        OSData *ssid = OSData::withBytes(b.ssid, b.ssid_len);
        if (ssid != nullptr) {
            d->setObject("SSID", ssid);
            ssid->release();
        }
        OSString *bs = OSString::withCString(bssid);
        if (bs != nullptr) {
            d->setObject("BSSID", bs);
            bs->release();
        }
        setNumber(d, "Channel", b.channel, 8);
        setNumber(d, "RSSI", static_cast<unsigned long long>(static_cast<long long>(b.rssi_dbm)), 32);
        setNumber(d, "Security", static_cast<unsigned>(rtw_macos_bss_security(&b)), 8);
        dicts->setObject(d);
        d->release();
    }
    if (dicts != nullptr) {
        setProperty("RTL Network List", dicts);
        dicts->release();
    }
    setProperty("RTL Scan State", core.scan_state, 32);

    OSArray *array = OSArray::withCapacity(n > 0 ? n : 1);
    if (array != nullptr) {
        for (uint32_t i = 0; i < n; i++) {
            const rtw_macos_bss &b = list[i];
            char line[96];
            snprintf(line, sizeof(line),
                     "%s | %02x:%02x:%02x:%02x:%02x:%02x | ch %u | %d dBm",
                     b.ssid_len ? b.ssid : "(hidden)",
                     b.bssid[0], b.bssid[1], b.bssid[2],
                     b.bssid[3], b.bssid[4], b.bssid[5],
                     b.channel, b.rssi_dbm);
            OSString *str = OSString::withCString(line);
            if (str != nullptr) {
                array->setObject(str);
                str->release();
            }
        }
        setProperty("RTL Networks", array);
        setProperty("RTL Network Count", n, 32);
        array->release();
    }
    IOFree(list, sizeof(rtw_macos_bss) * RTW_MACOS_MAX_BSS);
}

// Latest messages from the Realtek code, readable with:
//   ioreg -r -c RTL8852AU -l -w0 | grep "RTL Log"
void RTL8852AU::publishLog()
{
    char (*lines)[RTW_LOG_LINE_LEN] = static_cast<char (*)[RTW_LOG_LINE_LEN]>(
        IOMalloc(RTW_LOG_LINES * RTW_LOG_LINE_LEN));
    if (lines == nullptr)
        return;

    uint32_t n = rtw_macos_log_copy(lines, RTW_LOG_LINES);
    OSArray *array = OSArray::withCapacity(n > 0 ? n : 1);
    if (array != nullptr) {
        for (uint32_t i = 0; i < n; i++) {
            OSString *str = OSString::withCString(lines[i]);
            if (str != nullptr) {
                array->setObject(str);
                str->release();
            }
        }
        setProperty("RTL Log", array);
        array->release();
    }

    IOFree(lines, RTW_LOG_LINES * RTW_LOG_LINE_LEN);
}

void RTL8852AU::logDescriptors()
{
    IOUSBHostDevice *device = interface->getDevice();
    if (device != nullptr) {
        // kUSBHostConnectionSpeed*: same values as enum rtw_usb_speed.
        usbSpeed = static_cast<uint8_t>(device->getSpeed());
        setProperty("RTL USB Speed", usbSpeed, 8);
        const StandardUSB::DeviceDescriptor *dd = device->getDeviceDescriptor();
        if (dd != nullptr)
            LOG("device %04x:%04x bcdUSB=%x bcdDevice=%x vitesse=%u",
                USBToHost16(dd->idVendor), USBToHost16(dd->idProduct),
                USBToHost16(dd->bcdUSB), USBToHost16(dd->bcdDevice),
                device->getSpeed());
    }

    const StandardUSB::ConfigurationDescriptor *config = interface->getConfigurationDescriptor();
    const StandardUSB::InterfaceDescriptor *iface = interface->getInterfaceDescriptor();
    if (config == nullptr || iface == nullptr) {
        LOG("configuration/interface descriptors unavailable");
        return;
    }

    LOG("config %u, interface %u alt %u, classe %02x/%02x/%02x, %u endpoints",
        config->bConfigurationValue, iface->bInterfaceNumber, iface->bAlternateSetting,
        iface->bInterfaceClass, iface->bInterfaceSubClass, iface->bInterfaceProtocol,
        iface->bNumEndpoints);

    // Copy in the IOKit registry, readable without sudo with:
    //   ioreg -r -c RTL8852AU -l
    OSArray *endpoints = OSArray::withCapacity(iface->bNumEndpoints);

    const StandardUSB::EndpointDescriptor *ep = nullptr;
    while ((ep = StandardUSB::getNextEndpointDescriptor(config, iface, ep)) != nullptr) {
        uint16_t maxPacket = USBToHost16(ep->wMaxPacketSize) & 0x7ff;

        LOG("  endpoint 0x%02x %-3s %-9s maxPacket=%u interval=%u",
            ep->bEndpointAddress,
            (ep->bEndpointAddress & 0x80) ? "IN" : "OUT",
            transferTypeName(ep->bmAttributes),
            maxPacket,
            ep->bInterval);

        OSDictionary *entry = OSDictionary::withCapacity(4);
        if (endpoints != nullptr && entry != nullptr) {
            setNumber(entry, "Address", ep->bEndpointAddress, 8);
            setNumber(entry, "Attributes", ep->bmAttributes, 8);
            setNumber(entry, "MaxPacketSize", maxPacket, 16);
            setNumber(entry, "Interval", ep->bInterval, 8);
            endpoints->setObject(entry);
        }
        if (entry != nullptr)
            entry->release();
    }

    if (endpoints != nullptr) {
        setProperty("RTL Endpoints", endpoints);
        endpoints->release();
    }
    setProperty("RTL Num Endpoints", iface->bNumEndpoints, 8);
}
