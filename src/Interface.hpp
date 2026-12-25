/*
 * WiFiAirPortBrcm - the two classes macOS knows a Wi-Fi card by. The names are
 * Apple's (airportd and SystemConfiguration look for them), the code is ours.
 */
#pragma once
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>

class IO80211Controller : public IOEthernetController {
    OSDeclareAbstractStructors(IO80211Controller)
public:
    /* one request of airportd; an errno value. A set reads `data`, a get fills it (at most
     * `length` bytes, zeroed) and says in `produced` how many bytes count. */
    virtual int wifiRequest(bool get, uint32_t type, uint8_t *data, uint32_t length, uint32_t &produced) = 0;

    /* the same for awdl0 */
    virtual int airRequest(bool get, uint32_t type, uint8_t *data, uint32_t length, uint32_t &produced) = 0;

    /* Newer SDKs name these two, macOS 11 does not have them yet: with a body of their own the kext loads on both */
    virtual mbuf_t allocatePacketNoWait(UInt32 size);
    virtual IOReturn setHardwareAssists(UInt32 assists, UInt32 mask);
};

class IO80211Interface : public IOEthernetInterface {
    OSDeclareDefaultStructors(IO80211Interface)
public:
    bool init(IONetworkController *controller) override;
    IOReturn attachToDataLinkLayer(IOOptionBits options, void *parameter) override;
    IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties,
                           IOUserClient **handler) override;
    SInt32 performCommand(IONetworkController *controller, unsigned long command, void *argument0, void *argument1) override;
};
