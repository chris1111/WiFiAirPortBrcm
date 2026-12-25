/*
 * WiFiAirPortBrcm - macOS 11 to 13. airportd of these systems sends its requests through
 * the socket of the interface (an ioctl). Here they are turned into the requests the driver
 * already answers. The events go out as events of the kernel, or through a client of their own
 * as long as somebody has opened it.
 */
#pragma once
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLocks.h>
#include "Interface.hpp"
#include "Protocol.hpp"

namespace wab {
/* true on macOS 11, 12 and 13 */
bool olderSystem();
/* true on macOS 11: awdl0 has other numbers there, and the driver tells what the others announce */
bool oldestSystem();
/* one ioctl of the interface; an errno value. `block` is the kernel's copy of the Request; direct: it is awdl0 */
int olderRequest(IO80211Controller *controller, bool get, Request *block, bool direct = false);
/* one event of the interface `name` (16 bytes, padded with zeros) */
/* what macOS 11 to 13 read in the registry instead of asking for it: `message` says what changed, 0 is the start */
void olderProperties(IO80211Controller *controller, IOService *interface, uint32_t message);
void olderEvent(IO80211Controller *controller, const char *name, uint32_t message, bool direct = false);
}

/* the client for the events: the caller lends a few buffers and gives each one back once read */
class com_chris1111_WiFiAirPortBrcm_Events final : public IOUserClient {
    OSDeclareFinalStructors(com_chris1111_WiFiAirPortBrcm_Events)
public:
    static const UInt32 kType = 2;
    static const UInt32 kDirectType = 4, kDirectDaemon = 1;     /* on awdl0: the events; the one who looks after it */
    static bool prepareList();
    static IOReturn open(IOService *interface, task_t task, void *security, OSDictionary *properties,
                         IOUserClient **handler, bool direct = false);
    static bool broadcast(uint32_t message, bool direct);    /* false: nobody listens */

    bool initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn clientClose() override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,
                            IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) override;

private:
    static const UInt32 kBuffers = 10, kWaiting = 64;
    bool post(uint32_t message);
    void send(uint32_t message, uint32_t buffer);
    void leave();

    IOLock *lock_;
    OSAsyncReference64 notify_;
    bool listening_, linked_, direct_;                  /* direct: it asks about awdl0 */
    UInt32 buffers_;                    /* lent by the caller */
    bool taken_[kBuffers];
    UInt32 waiting_[kWaiting], first_, count_;
    com_chris1111_WiFiAirPortBrcm_Events *next_;
};
