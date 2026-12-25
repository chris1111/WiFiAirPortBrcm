//
//  Client.hpp - WiFiAirPortBrcm
//  The user client macOS 26 looks for. The class name is part of airportd's entitlements.
//
#pragma once
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include "Protocol.hpp"
#include "EventRing.hpp"

class IO80211APIUserClient final : public IOUserClient {
    OSDeclareFinalStructors(IO80211APIUserClient)
public:
    static IOReturn open(IOService *interface, task_t task, void *security, OSDictionary *properties,
                         IOUserClient **handler);

    // Sends one event to every client
    static void broadcast(const char *interface, uint32_t message, const uint8_t *data, uint32_t length);
    static bool prepareList();

    bool initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn clientClose() override;
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,
                            IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) override;

private:
    IOReturn runBlock(IOExternalMethodArguments *arguments, uint32_t inlineSize);
    IOReturn subscribe(IOExternalMethodArguments *arguments);
    int setFilter(uint32_t length, const wab::Request &request, const uint8_t *data);
    IOReturn openRing();
    void closeRing();
    void post(const char *interface, uint32_t message, const uint8_t *data, uint32_t length);
    void link();
    void unlink();

    task_t task_ {nullptr};
    IOService *interface_ {nullptr};

    IOLock *requestLock_ {nullptr};
    uint8_t *block_ {nullptr};                        // private copy of the caller's block

    IOLock *eventLock_ {nullptr};
    IOBufferMemoryDescriptor *ringMemory_ {nullptr};
    IOBufferMemoryDescriptor *stateMemory_ {nullptr};
    wab::EventRing ring_;
    OSAsyncReference64 notify_ {};
    bool subscribed_ {false};
    wab::EventFilter filter_ {1, {}};                 // everything until the client chooses

    IO80211APIUserClient *next_ {nullptr};
    bool linked_ {false};
};
