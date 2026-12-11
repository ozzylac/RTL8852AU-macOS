//
//  RTL8852AU.cpp
//  RTL8852AU-macOS
//
//  Étape 1 : s'attacher à l'interface 0 de la clé et publier ses
//  descripteurs USB dans le registre IOKit.
//  Étape 2 : lire les registres d'identification de la puce (lecture seule).
//  Étape 3 : allumer la puce et charger le firmware avec le code MAC de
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

// IOLog n'est plus conservé dans le journal unifié : on passe par os_log.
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
        LOG("le provider n'est pas une IOUSBHostInterface");
        return false;
    }

    if (!interface->open(this)) {
        LOG("impossible d'ouvrir l'interface");
        interface = nullptr;
        return false;
    }

    rtw_macos_log_init();

    if (!io.init(interface)) {
        LOG("impossible d'initialiser la couche USB");
        interface->close(this);
        interface = nullptr;
        return false;
    }

    logDescriptors();

    // La mise sous tension fait des centaines de requêtes USB et des attentes :
    // on la lance à part pour que start() rende la main tout de suite et ne
    // puisse jamais retarder le démarrage de macOS.
    reqLock = IOLockAlloc();
    connectCall = rtw_macos_call_alloc(connectThread, this);
    statusCall = rtw_macos_call_alloc(statusThread, this);
    keyCall = rtw_macos_call_alloc(keyThread, this);

    if (probeChip()) {
        powerCall = rtw_macos_call_alloc(powerOnThread, this);
        if (powerCall != nullptr) {
            retain(); // relâché à la fin de powerOnThread
            thread_call_enter(powerCall);
        }
    }

    registerService();
    return true;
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

    // didTerminate a déjà coupé les requêtes USB : le thread se termine vite.
    stopping = true;
    if (powerCall != nullptr) {
        // true : l'appel n'avait pas commencé, son retain() n'a pas été relâché.
        if (thread_call_cancel_wait(powerCall))
            release();
        thread_call_free(powerCall);
        powerCall = nullptr;
    }

    // Plus de trames vers macOS, puis on retire l'interface réseau.
    core.rx_eth_fn = nullptr;
    core.key_fn = nullptr;
    netEnabled = false;
    if (netif != nullptr) {
        detachInterface(netif, true);
        netif->release();
        netif = nullptr;
    }

    // Connexion en cours : on l'interrompt, puis on attend la fin des tâches.
    // statusWork se reprogramme tant que stopping est faux : deux passes.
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

// L'interface doit être fermée ici : tant qu'on la garde ouverte, IOKit ne
// peut pas la terminer (clé débranchée, ré-énumérée au boot, extinction), et
// stop() n'est jamais appelé. Sinon : "busy timeout" et démarrage bloqué ~4 min.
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

// Registres lus par mac_ax.c avant la mise sous tension (phl/hal_g6/mac/mac_reg.h).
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
        LOG("lecture de R_AX_SYS_CHIPINFO impossible : 0x%x", ret);
        return false;
    }

    ret = io.read32(R_AX_SYS_CFG1, &cfg1);
    if (ret != kIOReturnSuccess) {
        LOG("lecture de R_AX_SYS_CFG1 impossible : 0x%x", ret);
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

// Étape 4 : comme rtw_hw_init() + rtw_hw_start() du pilote Linux, la PHL
// Realtek fait tout (efuse, MAC, firmware, BB, RF), puis un scan passif.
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
    LOG("core start : étape %u, status %u", core.step, status);
    publishCore();
    publishLog();
    if (status != 0 || stopping)
        return;
    coreReady = true;
    scheduleStatus();
    if (!attachEthernet())
        LOG("interface Ethernet non créée");

    status = rtw_macos_core_scan(&core);
    LOG("scan demandé : %u", status);
    setProperty("RTL Scan Request", status, 32);

    // Mesuré : ~0,8 s par canal, soit ~30 s pour 38 canaux. Marge : 2 min.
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

// --- Étape 5 : connexion ---------------------------------------------------------

static const char *linkStateName(uint32_t st)
{
    switch (st) {
        case RTW_MACOS_LINK_IDLE:         return "inactif";
        case RTW_MACOS_LINK_SEARCH:       return "recherche";
        case RTW_MACOS_LINK_PREPARE:      return "préparation";
        case RTW_MACOS_LINK_AUTH:         return "authentification";
        case RTW_MACOS_LINK_ASSOC:        return "association";
        case RTW_MACOS_LINK_HANDSHAKE:    return "échange de clés";
        case RTW_MACOS_LINK_CONNECTED:    return "connecté";
        case RTW_MACOS_LINK_FAILED:       return "échec";
        case RTW_MACOS_LINK_DISCONNECTED: return "déconnecté par la box";
        default:                          return "?";
    }
}

static const char *linkErrorName(uint32_t err)
{
    switch (err) {
        case RTW_MACOS_LERR_NONE:           return "aucune";
        case RTW_MACOS_LERR_NOT_FOUND:      return "réseau introuvable";
        case RTW_MACOS_LERR_UNSUPPORTED:    return "sécurité non prise en charge (WPA2-PSK/CCMP seulement)";
        case RTW_MACOS_LERR_PHL:            return "erreur interne Realtek";
        case RTW_MACOS_LERR_TX:             return "envoi impossible";
        case RTW_MACOS_LERR_AUTH_TIMEOUT:   return "pas de réponse à l'authentification";
        case RTW_MACOS_LERR_AUTH_REFUSED:   return "authentification refusée";
        case RTW_MACOS_LERR_ASSOC_TIMEOUT:  return "pas de réponse à l'association";
        case RTW_MACOS_LERR_ASSOC_REFUSED:  return "association refusée";
        case RTW_MACOS_LERR_EAPOL_TIMEOUT:  return "échange de clés : la box ne répond pas";
        case RTW_MACOS_LERR_BAD_MIC:        return "mot de passe incorrect";
        case RTW_MACOS_LERR_BAD_KEYDATA:    return "clé de groupe illisible";
        case RTW_MACOS_LERR_KEY_INSTALL:    return "installation des clés impossible";
        case RTW_MACOS_LERR_DEAUTH:         return "déconnecté par la box";
        case RTW_MACOS_LERR_ABORTED:        return "interrompu";
        default:                            return "?";
    }
}

IOReturn RTL8852AU::setProperties(OSObject *properties)
{
    OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
    if (dict == nullptr)
        return kIOReturnBadArgument;

    // Rejoindre un réseau change la configuration réseau du Mac : root ou
    // membre du groupe admin (gid 80), comme pour les réglages Wi-Fi de macOS.
    kauth_cred_t cred = kauth_cred_get();
    int isAdmin = 0;
    if (!kauth_cred_issuser(cred) &&
        (kauth_cred_ismember_gid(cred, 80, &isAdmin) != 0 || !isAdmin))
        return kIOReturnNotPrivileged;
    if (reqLock == nullptr || connectCall == nullptr)
        return kIOReturnNotReady;

    if (dict->getObject("RTL Scan") != nullptr) {
        // Un scan change de canal : impossible pendant une connexion.
        if (!coreReady)
            return kIOReturnNotReady;
        uint32_t ls = core.link_state;
        if (ls >= RTW_MACOS_LINK_SEARCH && ls <= RTW_MACOS_LINK_CONNECTED)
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

    OSString *ssid = OSDynamicCast(OSString, req->getObject("SSID"));
    OSData *pmk = OSDynamicCast(OSData, req->getObject("PMK"));
    if (ssid == nullptr || pmk == nullptr || pmk->getLength() != 32 ||
        ssid->getLength() == 0 || ssid->getLength() > 32)
        return kIOReturnBadArgument;
    if (!coreReady)
        return kIOReturnNotReady;

    IOLockLock(reqLock);
    reqDisconnect = false;
    reqSsidLen = static_cast<uint8_t>(ssid->getLength());
    memcpy(reqSsid, ssid->getCStringNoCopy(), reqSsidLen);
    reqSsid[reqSsidLen] = '\0';
    memcpy(reqPmk, pmk->getBytesNoCopy(), 32);
    IOLockUnlock(reqLock);

    // Une connexion déjà en cours s'arrête ; la nouvelle suit.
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
    bool disconnect;

    if (stopping || !coreReady)
        return;

    IOLockLock(reqLock);
    disconnect = reqDisconnect;
    ssidLen = reqSsidLen;
    memcpy(ssid, reqSsid, sizeof(ssid));
    memcpy(pmk, reqPmk, sizeof(pmk));
    bzero(reqPmk, sizeof(reqPmk));
    reqSsidLen = 0;
    reqDisconnect = false;
    IOLockUnlock(reqLock);

    if (disconnect) {
        rtw_macos_core_disconnect(&core);
    } else if (ssidLen != 0) {
        LOG("connexion à « %s »", ssid);
        uint32_t st = rtw_macos_core_connect(&core, ssid, ssidLen, pmk);
        LOG("connexion : résultat %u, état %u, erreur %u", st,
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

// Toutes les 2 s : liaison perdue ? et mise à jour des propriétés.
void RTL8852AU::statusWork()
{
    if (stopping)
        return;
    rtw_macos_core_poll(&core);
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
    setProperty("RTL Net Enabled", static_cast<bool>(netEnabled));
    if (netif != nullptr) {
        OSObject *bsd = netif->getProperty("BSD Name");
        if (bsd != nullptr)
            setProperty("RTL BSD Name", bsd);
    }
}

// --- Étape 6 : interface Ethernet ------------------------------------------------

static const uint32_t kLinkSpeed = 54 * 1000 * 1000;   // 802.11a/g, 20 MHz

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
    // Un envoi à la fois : le core numérote les trames dans l'ordre.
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
    LOG("interface Ethernet créée");
    return netif != nullptr;
}

void RTL8852AU::updateLinkStatus()
{
    bool up = core.link_state == RTW_MACOS_LINK_CONNECTED;

    if (netif == nullptr || up == linkUp)
        return;
    linkUp = up;
    if (up)
        setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, kLinkSpeed);
    else
        setLinkStatus(kIONetworkLinkValid, nullptr, 0);
    LOG("lien %s", up ? "actif" : "inactif");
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
    linkUp = !(core.link_state == RTW_MACOS_LINK_CONNECTED);   // force la mise à jour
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

// Appelé par la réception du core (hors workloop) : on remet la trame
// Ethernet reconstituée à la pile réseau.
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

// La puce reçoit déjà diffusion et multidiffusion de la box.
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
    setProperty("RTL RX Packets", core.rx_pkts, 32);
    setProperty("RTL Beacons", core.beacons, 32);
    setProperty("RTL RX URB Done", io.rxCompleted(), 32);
    setProperty("RTL RX URB Errors", io.rxErrors(), 32);
    setProperty("RTL TX Count", rtw_macos_tx_count, 32);
    setProperty("RTL TX Errors", rtw_macos_tx_errors, 32);
    setProperty("RTL IO Errors", rtw_macos_io_errors, 32);
    if (rtw_macos_io_errors != 0) {
        setProperty("RTL IO Last Error", rtw_macos_io_last_error, 32);
        setProperty("RTL IO Last Addr", rtw_macos_io_last_addr, 32);
    }
}

// « SSID | BSSID | canal | dBm »
void RTL8852AU::publishNetworks()
{
    rtw_macos_bss *list = static_cast<rtw_macos_bss *>(
        IOMalloc(sizeof(rtw_macos_bss) * RTW_MACOS_MAX_BSS));
    if (list == nullptr)
        return;

    uint32_t n = rtw_macos_core_copy_bss(&core, list, RTW_MACOS_MAX_BSS);
    // Liste structurée pour l'app de la barre de menus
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
                     b.ssid_len ? b.ssid : "(caché)",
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

// Derniers messages du code Realtek, lisibles avec :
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
        // kUSBHostConnectionSpeed* : mêmes valeurs que enum rtw_usb_speed.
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
        LOG("descripteurs de configuration/interface indisponibles");
        return;
    }

    LOG("config %u, interface %u alt %u, classe %02x/%02x/%02x, %u endpoints",
        config->bConfigurationValue, iface->bInterfaceNumber, iface->bAlternateSetting,
        iface->bInterfaceClass, iface->bInterfaceSubClass, iface->bInterfaceProtocol,
        iface->bNumEndpoints);

    // Copie dans le registre IOKit, lisible sans sudo avec :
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
