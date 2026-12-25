/*
 * WiFiAirPortBrcm - see Interface.hpp. airportd takes an interface for Wi-Fi when
 * its subfamily is Wi-Fi, finds its driver by IOInterfaceName, and wants the role
 * "Infrastructure".
 */
#include "Interface.hpp"
#include "Client.hpp"
#include "Legacy.hpp"
#include <net/kpi_interface.h>

OSDefineMetaClassAndAbstractStructors(IO80211Controller, IOEthernetController)
OSDefineMetaClassAndStructors(IO80211Interface, IOEthernetInterface)

static const uint32_t kWiFiSubfamily = 3;       /* IFNET_SUBFAMILY_WIFI */
/* IONetworkInterface::setInterfaceSubType, which the public headers leave out */
extern "C" bool wabSetSubType(IONetworkInterface *, uint32_t) asm("__ZN18IONetworkInterface19setInterfaceSubTypeEj");

bool IO80211Interface::init(IONetworkController *controller) {
    if (!IOEthernetInterface::init(controller)) return false;
    wabSetSubType(this, kWiFiSubfamily);
    setProperty("IO80211InterfaceRole", "Infrastructure");
    return true;
}

IOReturn IO80211Interface::attachToDataLinkLayer(IOOptionBits options, void *parameter) {
    IOReturn result = IOEthernetInterface::attachToDataLinkLayer(options, parameter);
    if (result == kIOReturnSuccess && getIfnet()) {
        char name[16];
        snprintf(name, sizeof(name), "%s%u", ifnet_name(getIfnet()), ifnet_unit(getIfnet()));
        setProperty("IOInterfaceName", name);
        if (IONetworkController *controller = getController()) controller->setProperty("Interface", name);
    }
    return result;
}

IOReturn IO80211Interface::newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties,
                                         IOUserClient **handler) {
    if (type == 0) return IO80211APIUserClient::open(this, task, security, properties, handler);
    if (type == com_chris1111_WiFiAirPortBrcm_Events::kType && wab::olderSystem())
        return com_chris1111_WiFiAirPortBrcm_Events::open(this, task, security, properties, handler);
    return IOService::newUserClient(task, security, type, properties, handler);
}

/* macOS 11 to 13 ask through the socket of the interface; newer systems use the client above */
SInt32 IO80211Interface::performCommand(IONetworkController *controller, unsigned long command, void *argument0,
                                        void *argument1) {
    const uint32_t request = (uint32_t)command;
    if (wab::olderSystem() && (request == wab::kSetCommand || request == wab::kGetCommand))
        return wab::olderRequest(OSDynamicCast(IO80211Controller, controller), request == wab::kGetCommand,
                                 static_cast<wab::Request *>(argument1));
    return IOEthernetInterface::performCommand(controller, command, argument0, argument1);
}

mbuf_t IO80211Controller::allocatePacketNoWait(UInt32 size) { return allocatePacket(size); }

IOReturn IO80211Controller::setHardwareAssists(UInt32, UInt32) { return kIOReturnUnsupported; }
