//
//  RTL8852AU.cpp
//  RTL8852AU-macOS
//
//  Étape 1 : s'attacher à l'interface 0 de la clé et publier ses
//  descripteurs USB dans le registre IOKit.
//  Étape 2 : lire les registres d'identification de la puce (lecture seule).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#include "RTL8852AU.hpp"
#include "RtlPower.hpp"

#include <IOKit/IOLib.h>
#include <IOKit/usb/IOUSBHostDevice.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <os/log.h>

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

OSDefineMetaClassAndStructors(RTL8852AU, IOService)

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

    if (!IOService::start(provider))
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
    if (probeChip()) {
        powerCall = thread_call_allocate(powerOnThread, this);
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
    if (powerCall != nullptr) {
        thread_call_cancel_wait(powerCall);
        thread_call_free(powerCall);
        powerCall = nullptr;
    }

    io.free();

    if (interface != nullptr) {
        interface->close(this);
        interface = nullptr;
    }

    IOService::stop(provider);
}

// L'interface doit être fermée ici : tant qu'on la garde ouverte, IOKit ne
// peut pas la terminer (clé débranchée, ré-énumérée au boot, extinction), et
// stop() n'est jamais appelé. Sinon : "busy timeout" et démarrage bloqué ~4 min.
bool RTL8852AU::didTerminate(IOService *provider, IOOptionBits options, bool *defer)
{
    LOG("didTerminate");

    io.detach();

    if (interface != nullptr) {
        interface->close(this);
        interface = nullptr;
    }

    return IOService::didTerminate(provider, options, defer);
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

// Étape 3a : mise sous tension de la partie MAC (pas encore de firmware).
// Si la puce est déjà allumée, on l'éteint puis on la rallume, comme init.c.
void RTL8852AU::powerOn()
{
    RtlPowerResult r = rtlMacPowerOn(io, cutVersion);

    LOG("power on : status %u, état %u -> %u, USB %u, addr 0x%04x",
        r.status, r.stateBefore, r.stateAfter, r.usbMode, r.failedAddr);

    setProperty("RTL Power Status", r.status, 32);
    setProperty("RTL Power State Before", r.stateBefore, 8);
    setProperty("RTL Power State After", r.stateAfter, 8);
    setProperty("RTL USB Mode", r.usbMode, 8);
    setProperty("RTL Power Cycled", r.cycled);
    if (r.cycled) {
        setProperty("RTL Power Off Status", r.offStatus, 32);
        setProperty("RTL Power State Between", r.stateBetween, 8);
    }
    if (r.status != MACSUCCESS)
        setProperty("RTL Power Failed Addr", r.failedAddr, 16);
}

void RTL8852AU::logDescriptors()
{
    IOUSBHostDevice *device = interface->getDevice();
    if (device != nullptr) {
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
