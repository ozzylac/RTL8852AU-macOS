//
//  RTL8852AU.cpp
//  RTL8852AU-macOS
//
//  Étape 1 : s'attacher à l'interface 0 de la clé et afficher ses
//  descripteurs USB dans les logs. Aucun accès à la puce pour l'instant.
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#include "RTL8852AU.hpp"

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

    logDescriptors();

    registerService();
    return true;
}

void RTL8852AU::stop(IOService *provider)
{
    LOG("stop");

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

    if (interface != nullptr) {
        interface->close(this);
        interface = nullptr;
    }

    return IOService::didTerminate(provider, options, defer);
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
