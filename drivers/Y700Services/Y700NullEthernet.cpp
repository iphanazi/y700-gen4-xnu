// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700NullEthernet: a built-in en0 with no hardware behind it, ported from
// onepluspad-2pro-macos@403128f:drivers/common/network/PianoNullEthernet/PianoNullEthernet.cpp
// (itself derived from macOS-DroidVM@0855e2a overlay/kext/DroidVMEthernet.cpp).
//
// Provides a built-in Ethernet interface with a fixed locally administered MAC
// (first byte has bit 0x02 set; fallback 02:59:37:30:30:01 "Y700", or a valid
// non-placeholder /chosen/mac-address-wifi0), link up, every packet dropped.
// Boot-arg toggle: y700-svc-enet=0 disables (default 1).
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <pexpert/pexpert.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-anon-enum-enum-conversion"
#define __PRIVATE_SPI__
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IONetworkMedium.h>
#include <IOKit/network/IOOutputQueue.h>
#pragma clang diagnostic pop

namespace {
constexpr UInt64 kLinkSpeed = 1000 * 1000000ULL;
constexpr uint8_t kErhaiFallbackMac[6] = {0x02, 0x50, 0x49, 0x41, 0x4e, 0x01};
bool sStoodDown = false;

bool isErhaiFallback(const uint8_t *bytes)
{
    for (unsigned i = 0; i < 6; ++i) {
        if (bytes[i] != kErhaiFallbackMac[i])
            return false;
    }
    return true;
}
}

class Y700NullEthernet : public IOEthernetController {
    OSDeclareDefaultStructors(Y700NullEthernet)

    IOEthernetInterface *fInterface = nullptr;
    // Locally administered unicast MAC (bit 0x02 set, multicast bit 0x01 clear): "Y700"
    IOEthernetAddress fAddress = {{0x02, 0x59, 0x37, 0x30, 0x30, 0x01}};
    bool fOwnAddress = false;
    UInt64 fTxDrops = 0;

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn getHardwareAddress(IOEthernetAddress *address) override { *address = fAddress; return kIOReturnSuccess; }
    IOReturn enable(IONetworkInterface *) override { return kIOReturnSuccess; }
    IOReturn disable(IONetworkInterface *) override { return kIOReturnSuccess; }
    UInt32 getFeatures() const override { return kIONetworkFeatureNoBSDWait; }
    UInt32 outputPacket(mbuf_t packet, void *) override { ++fTxDrops; freePacket(packet); return kIOReturnOutputDropped; }
    IOReturn setPromiscuousMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastList(IOEthernetAddress *, UInt32) override { return kIOReturnSuccess; }
    using IOEthernetController::callPlatformFunction;
    IOReturn callPlatformFunction(const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2, void *param3,
                                  void *param4) override;
};

OSDefineMetaClassAndStructors(Y700NullEthernet, IOEthernetController)

static bool chosenAddress(IOEthernetAddress *address)
{
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *data = chosen ? OSDynamicCast(OSData, chosen->getProperty("mac-address-wifi0")) : nullptr;
    const uint8_t *bytes = data && data->getLength() == sizeof(address->bytes)
                               ? static_cast<const uint8_t *>(data->getBytesNoCopy())
                               : nullptr;
    const bool valid = bytes && !(bytes[0] & 1) &&
                       (bytes[0] | bytes[1] | bytes[2] | bytes[3] | bytes[4] | bytes[5]) &&
                       !isErhaiFallback(bytes);
    for (unsigned i = 0; valid && i < sizeof(address->bytes); ++i)
        address->bytes[i] = bytes[i];
    OSSafeReleaseNULL(chosen);
    return valid;
}

bool Y700NullEthernet::start(IOService *provider)
{
    uint32_t enabled = 1;
    PE_parse_boot_argn("y700-svc-enet", &enabled, sizeof(enabled));
    if (!enabled) {
        IOLog("Y700Services: en0 disabled by boot-arg (y700-svc-enet=0)\n");
        return false;
    }
    if (sStoodDown) {
        IOLog("Y700Services: en0 not started again (stood down)\n");
        return false;
    }
    if (!IOEthernetController::start(provider))
        return false;
    fOwnAddress = chosenAddress(&fAddress);
    OSDictionary *media = OSDictionary::withCapacity(1);
    IONetworkMedium *medium = IONetworkMedium::medium(
        IOMediumType(kIOMediumEthernetAuto) | IOMediumType(kIOMediumOptionFullDuplex), kLinkSpeed);
    if (!media || !medium || !IONetworkMedium::addMedium(media, medium) || !publishMediumDictionary(media)) {
        OSSafeReleaseNULL(media);
        OSSafeReleaseNULL(medium);
        IOLog("Y700Services: en0 cannot publish medium dictionary\n");
        return false;
    }
    media->release();
    setSelectedMedium(medium);
    setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, kLinkSpeed);
    medium->release();
    if (!attachInterface(reinterpret_cast<IONetworkInterface **>(&fInterface), false)) {
        IOLog("Y700Services: en0 cannot attach interface\n");
        return false;
    }
    fInterface->setProperty(kIOBuiltin, true);
    fInterface->registerService(kIOServiceSynchronous);
    publishResource("Y700NullEthernet");
    publishResource("PianoNullEthernet");
    const uint8_t *m = fAddress.bytes;
    if (fOwnAddress)
        IOLog("Y700Services: en0 started (built-in, no hardware: packets dropped), MAC from /chosen/mac-address-wifi0; TimeSync released\n");
    else
        IOLog("Y700Services: en0 started (built-in, no hardware: packets dropped), MAC %02x:%02x:%02x:%02x:%02x:%02x; TimeSync released\n",
              m[0], m[1], m[2], m[3], m[4], m[5]);
    return true;
}

IOReturn Y700NullEthernet::callPlatformFunction(const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2,
                                                void *param3, void *param4)
{
    if (functionName && (functionName->isEqualTo("Y700NullEthernetStandDown") || functionName->isEqualTo("PianoNullEthernetStandDown"))) {
        if (!fInterface)
            return kIOReturnSuccess;
        sStoodDown = true;
        IOLog("Y700Services: en0 standing down; detaching interface synchronously\n");
        detachInterface(fInterface, true);
        OSSafeReleaseNULL(fInterface);
        IOLog("Y700Services: en0 detached (%llu packet(s) dropped)\n", fTxDrops);
        return kIOReturnSuccess;
    }
    return IOEthernetController::callPlatformFunction(functionName, waitForFunction, param1, param2, param3, param4);
}

void Y700NullEthernet::stop(IOService *provider)
{
    if (fInterface) {
        detachInterface(fInterface);
        OSSafeReleaseNULL(fInterface);
    }
    IOEthernetController::stop(provider);
}
