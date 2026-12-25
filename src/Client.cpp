//
//  Client.cpp - WiFiAirPortBrcm
//
#include "Client.hpp"
#include "Interface.hpp"
#include "Air.hpp"
#include <kern/clock.h>

OSDefineMetaClassAndFinalStructors(IO80211APIUserClient, IOUserClient)

// Names from newer IOKit headers
#ifndef kIOUserClientEntitlementsKey
#define kIOUserClientEntitlementsKey "IOUserClientEntitlements"
#endif
#ifndef kIOUserClientDefaultLockingKey
#define kIOUserClientDefaultLockingKey "IOUserClientDefaultLocking"
#endif
#ifndef kIOUserClientDefaultLockingSetPropertiesKey
#define kIOUserClientDefaultLockingSetPropertiesKey "IOUserClientDefaultLockingSetProperties"
#endif
#ifndef kIOUserClientDefaultLockingSingleThreadExternalMethodKey
#define kIOUserClientDefaultLockingSingleThreadExternalMethodKey "IOUserClientDefaultLockingSingleThreadExternalMethod"
#endif

using namespace wab;

namespace {

enum Selector : uint32_t {
    kRunCommand = 0, kUseUserClient, kSubscribe, kOpenRing, kCloseRing, kUseRing, kRunLargeCommand,
    kDriverKitDriver, kMapUserBuffer, kSelectorCount,
};

constexpr uint32_t kBlockBytes = blockSize(kInlineLarge);
constexpr const char *kEntitlement = "com.apple.wlan.authentication";

IOLock *listLock;
IO80211APIUserClient *firstClient;

bool entitled(task_t task) {
    auto value = IOUserClient::copyClientEntitlement(task, kEntitlement);
    const bool result = value == kOSBooleanTrue;
    OSSafeReleaseNULL(value);
    return result;
}

}

bool IO80211APIUserClient::prepareList() {
    if (!listLock)
        listLock = IOLockAlloc();
    return listLock != nullptr;
}

IOReturn IO80211APIUserClient::open(IOService *interface, task_t task, void *security, OSDictionary *properties,
                                    IOUserClient **handler) {
    *handler = nullptr;
    auto client = new IO80211APIUserClient;
    if (!client)
        return kIOReturnNoMemory;
    if (!client->initWithTask(task, security, 0, properties)) {
        client->release();
        return kIOReturnBadArgument;
    }
    if (!client->attach(interface)) {
        client->release();
        return kIOReturnError;
    }
    if (!client->start(interface)) {
        client->detach(interface);
        client->release();
        return kIOReturnError;
    }
    *handler = client;
    return kIOReturnSuccess;
}

bool IO80211APIUserClient::initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties) {
    if (!entitled(task) || !IOUserClient::initWithTask(task, security, type, properties))
        return false;
    task_ = task;
    requestLock_ = IOLockAlloc();
    eventLock_ = IOLockAlloc();
    block_ = static_cast<uint8_t *>(IOMalloc(kBlockBytes));
    if (!requestLock_ || !eventLock_ || !block_)
        return false;
    // Locking is done here; the entitlement was checked above
    setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);
    setProperty(kIOUserClientDefaultLockingSetPropertiesKey, kOSBooleanTrue);
    setProperty(kIOUserClientDefaultLockingSingleThreadExternalMethodKey, kOSBooleanFalse);
    setProperty(kIOUserClientEntitlementsKey, kEntitlement);
    return true;
}

bool IO80211APIUserClient::start(IOService *provider) {
    if ((!OSDynamicCast(IO80211Interface, provider) && !OSDynamicCast(com_chris1111_WiFiAirPortBrcm_AirLink, provider)) ||
        !IOUserClient::start(provider))
        return false;
    interface_ = provider;
    link();
    return true;
}

void IO80211APIUserClient::link() {
    IOLockLock(listLock);
    next_ = firstClient;
    firstClient = this;
    linked_ = true;
    IOLockUnlock(listLock);
}

void IO80211APIUserClient::unlink() {
    IOLockLock(listLock);
    if (linked_) {
        auto position = &firstClient;
        while (*position && *position != this)
            position = &(*position)->next_;
        if (*position)
            *position = next_;
        linked_ = false;
    }
    IOLockUnlock(listLock);
}

IOReturn IO80211APIUserClient::clientClose() {
    unlink();
    closeRing();
    if (!isInactive())
        terminate();
    return kIOReturnSuccess;
}

void IO80211APIUserClient::stop(IOService *provider) {
    unlink();
    closeRing();
    IOLockLock(requestLock_);
    interface_ = nullptr;
    IOLockUnlock(requestLock_);
    IOUserClient::stop(provider);
}

void IO80211APIUserClient::free() {
    OSSafeReleaseNULL(ringMemory_);
    OSSafeReleaseNULL(stateMemory_);
    if (block_)
        IOFree(block_, kBlockBytes);
    if (requestLock_)
        IOLockFree(requestLock_);
    if (eventLock_)
        IOLockFree(eventLock_);
    IOUserClient::free();
}

IOReturn IO80211APIUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,
                                              IOExternalMethodDispatch *, OSObject *, void *) {
    switch (selector) {
        case kRunCommand:
            return runBlock(arguments, kInlineSmall);
        case kRunLargeCommand:
            return runBlock(arguments, kInlineLarge);
        case kUseUserClient:
        case kUseRing:
        case kDriverKitDriver:
            if (arguments->structureOutputSize != 1 || !arguments->structureOutput)
                return kIOReturnBadArgument;
            *static_cast<uint8_t *>(arguments->structureOutput) = selector == kDriverKitDriver ? 0 : 1;
            return kIOReturnSuccess;
        case kSubscribe:
            return subscribe(arguments);
        case kOpenRing:
            return openRing();
        case kCloseRing:
            closeRing();
            return kIOReturnSuccess;
        case kMapUserBuffer:
            return kIOReturnUnsupported;
        default:
            return kIOReturnBadArgument;
    }
}

// Requests

IOReturn IO80211APIUserClient::runBlock(IOExternalMethodArguments *arguments, uint32_t inlineSize) {
    const uint32_t size = blockSize(inlineSize);
    const uint32_t requestAt = kBlockHeader + inlineSize;
    if (arguments->scalarInputCount || arguments->scalarOutputCount)
        return kIOReturnBadArgument;

    IOLockLock(requestLock_);
    IOReturn result = kIOReturnBadArgument;
    uint32_t produced = 0;
    do {
        if (!interface_ || interface_->isInactive()) {
            result = kErrGone;
            break;
        }
        // Work on a private copy: the caller cannot change it afterwards
        if (auto input = arguments->structureInputDescriptor) {
            if (input->getLength() < size || input->prepare(kIODirectionOut) != kIOReturnSuccess)
                break;
            const auto copied = input->readBytes(0, block_, size);
            input->complete(kIODirectionOut);
            if (copied != size)
                break;
        } else {
            if (!arguments->structureInput || arguments->structureInputSize < size)
                break;
            memcpy(block_, arguments->structureInput, size);
        }

        uint32_t command, dataLength;
        memcpy(&command, block_, 4);
        memcpy(&dataLength, block_ + 4, 4);
        Request request;
        memcpy(&request, block_ + requestAt, sizeof(request));
        request.interface[sizeof(request.interface) - 1] = 0;
        command |= kSizeBit;
        const bool get = command == kGetCommand;
        if (!get && command != kSetCommand)
            break;

        const bool described = arguments->structureOutputDescriptor != nullptr;
        const uint64_t room = described ? arguments->structureOutputDescriptor->getLength()
                                        : (arguments->structureOutput ? arguments->structureOutputSize : 0);
        uint32_t length = dataLength;
        if (get) {
            if (!room || room > inlineSize) {
                result = kErrInvalid;
                break;
            }
            length = static_cast<uint32_t>(room);
        } else if (length > inlineSize) {
            result = kErrInvalid;
            break;
        }

        // Choosing events concerns this client only
        if (!get && request.type == kReqEventFilter) {
            result = setFilter(length, request, block_ + kBlockHeader);
        } else {
            auto air = OSDynamicCast(com_chris1111_WiFiAirPortBrcm_AirLink, interface_);
            auto controller = air ? air->controller()
                                  : OSDynamicCast(IO80211Controller, OSDynamicCast(IO80211Interface, interface_)->getController());
            if (get)
                bzero(block_ + kBlockHeader, length);
            if (!controller)
                result = kErrGone;
            else if (air)
                result = controller->airRequest(get, request.type, block_ + kBlockHeader, length, produced);
            else
                result = controller->wifiRequest(get, request.type, block_ + kBlockHeader, length, produced);
        }
        // Few sets give something back: the name of a new interface
        if (result != kIOReturnSuccess)
            produced = 0;
        if (produced > room)
            produced = static_cast<uint32_t>(room);
        if (produced) {
            if (described) {
                auto output = arguments->structureOutputDescriptor;
                if (output->prepare(kIODirectionIn) != kIOReturnSuccess) {
                    result = kIOReturnVMError;
                    break;
                }
                if (output->writeBytes(0, block_ + kBlockHeader, produced) != produced)
                    result = kIOReturnVMError;
                output->complete(kIODirectionIn);
            } else {
                memcpy(arguments->structureOutput, block_ + kBlockHeader, produced);
            }
        }
    } while (false);

    // Keys and passwords must not stay in memory
    bzero(block_, size);
    if (arguments->structureOutputDescriptor)
        arguments->structureOutputDescriptorSize = produced;
    else
        arguments->structureOutputSize = produced;
    IOLockUnlock(requestLock_);
    return result;
}

// Events

int IO80211APIUserClient::setFilter(uint32_t length, const Request &request, const uint8_t *data) {
    if (request.length != sizeof(filter_) || length < sizeof(filter_))
        return kErrInvalid;
    IOLockLock(eventLock_);
    memcpy(&filter_, data, sizeof(filter_));
    IOLockUnlock(eventLock_);
    return 0;
}

IOReturn IO80211APIUserClient::subscribe(IOExternalMethodArguments *arguments) {
    if (!arguments->asyncWakePort || !arguments->asyncReference)
        return kIOReturnBadArgument;
    IOLockLock(eventLock_);
    if (subscribed_)
        releaseAsyncReference64(notify_);
    bcopy(arguments->asyncReference, notify_, sizeof(notify_));
    subscribed_ = true;
    IOLockUnlock(eventLock_);
    return kIOReturnSuccess;
}

IOReturn IO80211APIUserClient::openRing() {
    IOLockLock(eventLock_);
    IOReturn result = kIOReturnSuccess;
    if (!ringMemory_) {
        const IOOptionBits options = kIODirectionInOut | kIOMemoryKernelUserShared;
        auto ring = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, options, kRingBytes, PAGE_SIZE);
        auto state = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, options, PAGE_SIZE, PAGE_SIZE);
        if (ring && state) {
            bzero(state->getBytesNoCopy(), PAGE_SIZE);
            state->setLength(sizeof(RingState));
            ringMemory_ = ring;
            stateMemory_ = state;
            ring_.attach(static_cast<uint8_t *>(ring->getBytesNoCopy()), kRingBytes,
                         static_cast<RingState *>(state->getBytesNoCopy()));
        } else {
            OSSafeReleaseNULL(ring);
            OSSafeReleaseNULL(state);
            result = kIOReturnNoMemory;
        }
    }
    IOLockUnlock(eventLock_);
    return result;
}

void IO80211APIUserClient::closeRing() {
    IOLockLock(eventLock_);
    if (subscribed_)
        releaseAsyncReference64(notify_);
    subscribed_ = false;
    OSSafeReleaseNULL(ringMemory_);
    OSSafeReleaseNULL(stateMemory_);
    IOLockUnlock(eventLock_);
}

IOReturn IO80211APIUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) {
    IOLockLock(eventLock_);
    IOMemoryDescriptor *selected = type == 1 ? ringMemory_ : type == 2 ? stateMemory_ : nullptr;
    if (selected)
        selected->retain();
    IOLockUnlock(eventLock_);
    if (!selected)
        return kIOReturnNotReady;
    *memory = selected;
    return kIOReturnSuccess;
}

void IO80211APIUserClient::post(const char *interface, uint32_t message, const uint8_t *data, uint32_t length) {
    IOLockLock(eventLock_);
    if (subscribed_ && ringMemory_ && filter_.accepts(message)) {
        clock_sec_t seconds = 0;
        clock_usec_t microseconds = 0;
        clock_get_calendar_microtime(&seconds, &microseconds);
        ring_.write(interface, message, data, length, seconds, microseconds);
        // Also wakes a reader that let the ring fill up
        sendAsyncResult64(notify_, kIOReturnSuccess, nullptr, 0);
    }
    IOLockUnlock(eventLock_);
}

void IO80211APIUserClient::broadcast(const char *interface, uint32_t message, const uint8_t *data, uint32_t length) {
    if (!listLock)
        return;
    IOLockLock(listLock);
    for (auto client = firstClient; client; client = client->next_)
        client->post(interface, message, data, length);
    IOLockUnlock(listLock);
}
