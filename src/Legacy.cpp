/*
 * WiFiAirPortBrcm - see Legacy.hpp.
 */
#include "Legacy.hpp"
#include "Networks.h"
#include <libkern/version.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/kern_event.h>

/* in com.apple.kpi.unsupported from macOS 11 to 26; the public headers leave it out */
extern "C" int kev_post_msg(struct kev_msg *event);

using namespace wab;

OSDefineMetaClassAndFinalStructors(com_chris1111_WiFiAirPortBrcm_Events, IOUserClient)

static IOLock *listLock;

bool wab::olderSystem() { return version_major < 23; }
bool wab::oldestSystem() { return version_major == 20; }

static void put(uint8_t *p, uint32_t at, uint32_t value) { memcpy(p + at, &value, 4); }
static uint32_t take(const uint8_t *p, uint32_t at) { uint32_t v; memcpy(&v, p + at, 4); return v; }
static uint32_t half(const uint8_t *p, uint32_t at) { uint16_t v; memcpy(&v, p + at, 2); return v; }

/* Room for every request below; the scan of several names is the longest one */
static const uint32_t kRoom = 0x2000;
static const uint32_t kScan = 0x888, kScanChannels = 0x48, kScanMultiple = 0x214;
static const uint32_t kOldAssociate = 0x218, kOldResult = 0x98, kOldElements = 0x8C;
/* macOS 12 and 13: the elements of a network are inside its block, 1024 bytes of them */
static const uint32_t kInlineElements = 0x400, kInlineResult = kOldElements + kInlineElements;

/* these answer with the number in the request itself, without data */
static bool isNumber(uint32_t type) {
    switch (type) {
    case kReqPowerSave: case kReqRate: case kReqState: case kReqOpMode: case kReqAssociateResult: case kReqLocale:
    case kReqAssociationStatus: case kReqGuardInterval: case kReqMCS: case kReqWoWEnabled:
        return true;
    default:
        return false;
    }
}

/* several names: one is looked for by its name, more of them by listening to everybody.
 * names 0x08 and 0x0C (0x28 each), kind 0x200, times 0x204 to 0x20C, channels 0x210 and 0x214 */
static int fromMultiple(const uint8_t *d, uint32_t length, uint8_t *scan) {
    if (length < kScanMultiple) return kErrInvalid;
    uint32_t names = take(d, 8), channels = take(d, 0x210), kept = 0;
    if (names > 10 || channels > 400) return kErrInvalid;
    put(scan, 0, 1);
    put(scan, 4, 3);                                        /* infrastructure and others */
    if (names == 1) {
        uint32_t size = take(d, 0x0C + 4);
        if (size > 32) return kErrInvalid;
        put(scan, 0x10, size);
        memcpy(scan + 0x14, d + 0x0C + 8, size);
    }
    put(scan, 0x34, take(d, 0x200));
    put(scan, 0x38, take(d, 0x204));
    put(scan, 0x3C, take(d, 0x208));
    put(scan, 0x40, take(d, 0x20C));
    for (; kept < channels && kScanMultiple + 12 * (kept + 1) <= length && kScanChannels + 12 * (kept + 1) <= kScan; kept++)
        memcpy(scan + kScanChannels + 12 * kept, d + kScanMultiple + 12 * kept, 12);
    put(scan, 0x44, kept);
    return 0;
}

/* The older block starts with three short numbers where the newer one has words: all behind them is 4 bytes further on */
static int fromAssociate(const uint8_t *d, uint8_t *join) {
    put(join, 0, 1);
    put(join, 4, half(d, 4));
    put(join, 8, half(d, 6));
    put(join, 0x0C, half(d, 8));
    memcpy(join + 0x10, d + 0x0C, kOldAssociate - 0x0C);
    if (take(join, 0x44) == 0x0A) put(join, 0x44, 6);       /* the key of the network, under its other number */
    return 0;
}

/* Several programs read the list at the same time, each one from its start to its end */
static struct Reader { int pid; uint32_t next, used; } readers[8];
static uint32_t readerClock;

static uint32_t readerPlace(int pid, bool fromStart) {
    if (!listLock) return 0;
    IOLockLock(listLock);
    Reader *mine = &readers[0];
    for (Reader &r : readers) {
        if (r.used && r.pid == pid) { mine = &r; break; }
        if (r.used < mine->used) mine = &r;                 /* else the one that is silent for the longest time */
    }
    if (!mine->used || mine->pid != pid || fromStart) mine->next = 0;
    mine->pid = pid;
    mine->used = ++readerClock;
    const uint32_t place = fromStart ? 0 : mine->next++;
    IOLockUnlock(listLock);
    return place;
}

/* Who answers: the driver for en1, or its other part for awdl0 */
struct Way {
    IO80211Controller *controller;
    bool direct;
    int ask(bool wantsAnswer, uint32_t type, uint8_t *data, uint32_t length, uint32_t &produced) const {
        return direct ? controller->airRequest(wantsAnswer, type, data, length, produced)
                      : controller->wifiRequest(wantsAnswer, type, data, length, produced);
    }
};

static int set(const Way &controller, const Request *r, uint8_t *data, uint8_t *other) {
    uint32_t type = r->type, length = r->length, none = 0;
    if (length > kRoom) {
        if (type != kReqScanMultiple && type != kReqScanStart) return kErrInvalid;
        length = kRoom;
    }
    if (length && !r->data) return kErrInvalid;
    if (length)
        if (int error = copyin(r->data, data, length)) return error;
    if (type == kReqScanStart || type == kReqScanMultiple) readerPlace(proc_selfpid(), true);
    if (controller.direct && oldestSystem() && type == kReqAirServiceRequest) {
        /* macOS 11: the record is somewhere else, its length at 0x10 and its address at 0x18. Newer: it follows at 0x14 */
        if (length != 0x20) return kErrInvalid;
        uint64_t place;
        const uint32_t size = half(data, 0x10);
        memcpy(&place, data + 0x18, 8);
        if (size > kRoom - 0x14 || (size && !place)) return kErrInvalid;
        bzero(data + 0x12, 0x0E);
        if (size)
            if (int error = copyin(place, data + 0x14, size)) return error;
        return controller.ask(false, type, data, 0x14 + size, none);
    }
    switch (type) {
    case kReqScanMultiple:
        if (int error = fromMultiple(data, length, other)) return error;
        return controller.ask(false, kReqScanStart, other, kScan, none);
    case kReqAssociate:                                     /* 0x218 bytes on macOS 11, 0x224 on 13: only its end is longer */
        if (length < kOldAssociate) return kErrInvalid;
        if (int error = fromAssociate(data, other)) return error;
        return controller.ask(false, kReqAssociate, other, kOldAssociate + 4, none);
    case kReqVirtualCreate:                                 /* the name of the new interface is given back in the same block */
        if (int error = controller.ask(false, type, data, length, none)) return error;
        return none && none <= length ? copyout(data, r->data, none) : 0;
    default:
        return controller.ask(false, type, data, length, none);
    }
}

/* The elements that fit in `room` bytes: whole ones only */
static uint32_t wholeElements(const uint8_t *elements, uint32_t size, uint32_t room) {
    uint32_t at = 0;
    while (at + 2 <= size && at + 2 + elements[at + 1] <= size && at + 2 + elements[at + 1] <= room) at += 2 + elements[at + 1];
    return at;
}

/* macOS 11: the elements of the access point go to a place of their own, its address is at 0x90.
 * macOS 12 and 13: they follow at 0x8C. The caller writes at 0x8A how many bytes it has for them */
static int getResult(const Way &controller, Request *r, uint8_t *data) {
    uint8_t mine[kOldResult];
    uint32_t produced = 0;
    const bool inside = r->length == kInlineResult;
    if ((!inside && r->length != kOldResult) || !r->data) return kErrInvalid;
    if (int error = copyin(r->data, mine, sizeof(mine))) return error;
    uint64_t place;
    memcpy(&place, mine + 0x90, 8);
    put(data, 0, readerPlace(proc_selfpid(), false));
    if (int error = controller.ask(true, kReqResultNumber, data, kRoom, produced)) {
        readerPlace(proc_selfpid(), true);                  /* the end: the next time from the start */
        return error;
    }
    uint32_t room = half(mine, 0x8A), size = half(data, 0x8A);
    if (inside && room > kInlineElements) room = kInlineElements;
    uint16_t copied = (uint16_t)(inside ? wholeElements(data + kOldElements, size, room) : place ? (size < room ? size : room) : 0);
    if (copied && !inside)
        if (int error = copyout(data + kOldElements, place, copied)) return error;
    memcpy(mine, data, 0x8A);
    uint8_t noise[0x34] = {};
    if (!controller.ask(true, kReqNoise, noise, sizeof(noise), produced)) memcpy(mine + 0x12, noise + 12, 2);
    memcpy(mine + 0x8A, &copied, 2);
    if (inside) {
        memcpy(data, mine, kOldElements);
        bzero(data + kOldElements + copied, kInlineElements - copied);
        return copyout(data, r->data, kInlineResult);
    }
    return copyout(mine, r->data, sizeof(mine));
}

static int get(const Way &controller, Request *r, uint8_t *data) {
    uint32_t produced = 0;
    switch (r->type) {
    case kReqScanResult:
        if (r->length >= WAB_SCAN_RESULT) break;            /* the newer layout, all in one piece */
        return getResult(controller, r, data);
    case kReqVirtualRole:
        if (controller.direct) {
            if (r->length) break;
            if (int error = controller.ask(true, kReqVirtualRole, data, 4, produced)) return error;
            r->value = take(data, 0);                       /* asked without place for it: in the request itself */
            return 0;
        }
        return kErrGone;                                    /* en1 is no virtual interface */
    case kReqVirtualParent: {                               /* the name of en1, for awdl0 */
        if (!controller.direct) return kErrGone;
        if (!r->length || !r->data) return kErrInvalid;
        OSObject *known = controller.controller->copyProperty("Interface");
        OSString *name = OSDynamicCast(OSString, known);
        const uint32_t size = name ? name->getLength() : 0;
        int error = !size ? kErrGone : size > r->length ? kErrInvalid : copyout(name->getCStringNoCopy(), r->data, size);
        if (!error) r->length = size;
        OSSafeReleaseNULL(known);
        return error;
    }
    case kReqStreams: {
        int error = controller.ask(true, kReqRadioInfo, data, 16, produced);
        if (!error) r->value = take(data, 4);
        return error;
    }
    case kReqVHTIndexSet: {                                 /* two bits a stream: 2 is MCS 0 to 9, 3 is none */
        if (!r->length || !r->data) return kErrInvalid;
        uint8_t set[8] = {1};
        if (int error = controller.ask(true, kReqRadioInfo, data, 16, produced)) return error;
        uint32_t streams = take(data, 4), map = 0xFFFF;
        for (uint32_t i = 0; i < streams && i < 8; i++) map &= ~(1u << (2 * i));
        put(set, 4, map);
        const uint32_t size = r->length < sizeof(set) ? r->length : (uint32_t)sizeof(set);
        r->length = size;
        return copyout(set, r->data, size);
    }
    case kReqCurrentNetwork: case kReqChannelsInfo:         /* another layout there, and it does without them */
        return kErrUnsupported;
    case kReqAllChannels: {                                 /* the same table under a second number */
        Request same = *r;
        same.type = kReqSupportedChannels;
        int error = get(controller, &same, data);
        r->length = same.length;
        return error;
    }
    default:
        break;
    }
    if (isNumber(r->type)) {
        int error = controller.ask(true, r->type, data, 16, produced);
        if (error) return error;
        uint32_t at = r->type == kReqState ? 4 : 0;
        r->value = take(data, at);
        return 0;
    }
    if (!r->length || !r->data) return kErrInvalid;
    uint32_t wanted = r->length < kRoom ? r->length : kRoom;
    if (int error = controller.ask(true, r->type, data, kRoom, produced)) return error;
    if (r->type == kReqSupportedChannels) {                 /* never more than there is place for */
        uint32_t most = wanted < 20 ? 0 : (wanted - 8) / 12;
        if (take(data, 4) > most) put(data, 4, most);
    }
    /* the length asked for stays valid: what is not filled is zero */
    const bool open = r->type == kReqSSID || r->type == kReqDriverVersion || r->type == kReqHardwareVersion;
    if (open && produced > wanted) return kErrInvalid;
    uint32_t size = open ? produced : wanted;
    if (size)
        if (int error = copyout(data, r->data, size)) return error;
    r->length = size;
    return 0;
}

/* What macOS asked and got, one entry a kind of request: "g27" was answered, "s86:22" ended with 22.
 * Written again only when an entry is new or its end is another one. */
static struct Asked { uint16_t type; uint8_t get, error; } asked[96];
static uint32_t askedCount;

static void note(IO80211Controller *controller, bool wantsAnswer, uint32_t type, int error) {
    if (!listLock || type > 0xFFFF) return;
    char text[96 * 11 + 1];
    uint32_t i = 0, at = 0;
    IOLockLock(listLock);
    while (i < askedCount && (asked[i].type != type || asked[i].get != wantsAnswer)) i++;
    const bool changed = i < askedCount ? asked[i].error != (uint8_t)error : i < 96;
    if (changed) {
        asked[i] = {(uint16_t)type, wantsAnswer, (uint8_t)error};
        if (i == askedCount) askedCount++;
        text[0] = 0;
        for (i = 0; i < askedCount && at < sizeof(text) - 12; i++) {
            const Asked &a = asked[i];
            at += a.error ? snprintf(text + at, sizeof(text) - at, "%c%u:%u ", a.get ? 'g' : 's', a.type, a.error)
                          : snprintf(text + at, sizeof(text) - at, "%c%u ", a.get ? 'g' : 's', a.type);
        }
    }
    IOLockUnlock(listLock);
    if (changed) controller->setProperty("Requests", text);
}

/* the daemons of macOS that look after Wi-Fi; not all of them run as the administrator */
static bool isDaemon() {
    OSObject *value = IOUserClient::copyClientEntitlement(current_task(), "com.apple.wlan.authentication");
    const bool yes = value == kOSBooleanTrue;
    OSSafeReleaseNULL(value);
    return yes;
}

int wab::olderRequest(IO80211Controller *controller, bool wantsAnswer, Request *block, bool direct) {
    if (!controller || !block) return kErrInvalid;
    /* only the system changes something; anybody may ask, and look for networks */
    const bool harmless = wantsAnswer || block->type == kReqScanStart || block->type == kReqScanMultiple;
    if (!harmless && IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess &&
        !isDaemon())
        return kErrNotAllowed;
    uint8_t *memory = static_cast<uint8_t *>(IOMalloc(2 * kRoom));
    if (!memory) return kErrNoMemory;
    bzero(memory, 2 * kRoom);
    const Way way = {controller, direct};
    int error = wantsAnswer ? get(way, block, memory) : set(way, block, memory, memory + kRoom);
    bzero(memory, 2 * kRoom);                               /* keys do not stay in memory */
    IOFree(memory, 2 * kRoom);
    if (!direct) note(controller, wantsAnswer, block->type, error);    /* awdl0 has its own list */
    return error;
}

/* The events */

static com_chris1111_WiFiAirPortBrcm_Events *firstClient;

bool com_chris1111_WiFiAirPortBrcm_Events::prepareList() {
    if (!listLock) listLock = IOLockAlloc();
    return listLock != nullptr;
}

IOReturn com_chris1111_WiFiAirPortBrcm_Events::open(IOService *interface, task_t task, void *security,
                                                    OSDictionary *properties, IOUserClient **handler, bool direct) {
    *handler = nullptr;
    auto client = new com_chris1111_WiFiAirPortBrcm_Events;
    if (!client) return kIOReturnNoMemory;
    client->direct_ = direct;
    if (!client->initWithTask(task, security, kType, properties)) {
        client->release();
        return kIOReturnNotPrivileged;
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

bool com_chris1111_WiFiAirPortBrcm_Events::initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties) {
    static const char *const known[] = {"com.apple.wifi_infra.event_monitor", "com.apple.wifi_awdl.event_monitor",
                                        "com.apple.wifip2p.daemon_monitor"};
    bool allowed = clientHasPrivilege(security, kIOClientPrivilegeAdministrator) == kIOReturnSuccess;
    for (uint32_t i = direct_ ? 1 : 0; !allowed && i < (direct_ ? 3 : 1); i++) {
        auto value = IOUserClient::copyClientEntitlement(task, known[i]);
        allowed = value == kOSBooleanTrue;
        OSSafeReleaseNULL(value);
    }
    if (!allowed || !IOUserClient::initWithTask(task, security, type, properties)) return false;
    lock_ = IOLockAlloc();
    return lock_ != nullptr;
}

bool com_chris1111_WiFiAirPortBrcm_Events::start(IOService *provider) {
    if (!listLock || !IOUserClient::start(provider)) return false;
    IOLockLock(listLock);
    next_ = firstClient;
    firstClient = this;
    linked_ = true;
    IOLockUnlock(listLock);
    return true;
}

void com_chris1111_WiFiAirPortBrcm_Events::leave() {
    IOLockLock(listLock);
    if (linked_) {
        auto place = &firstClient;
        while (*place && *place != this) place = &(*place)->next_;
        if (*place) *place = next_;
        linked_ = false;
    }
    IOLockUnlock(listLock);
    IOLockLock(lock_);
    if (listening_) releaseAsyncReference64(notify_);
    listening_ = false;
    count_ = 0;
    IOLockUnlock(lock_);
}

IOReturn com_chris1111_WiFiAirPortBrcm_Events::clientClose() {
    leave();
    if (!isInactive()) terminate();
    return kIOReturnSuccess;
}

void com_chris1111_WiFiAirPortBrcm_Events::stop(IOService *provider) {
    leave();
    IOUserClient::stop(provider);
}

void com_chris1111_WiFiAirPortBrcm_Events::free() {
    if (lock_) IOLockFree(lock_);
    lock_ = nullptr;
    IOUserClient::free();
}

/* 0: start, {address of the buffers, number of them}; 1: buffer n was read */
IOReturn com_chris1111_WiFiAirPortBrcm_Events::externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,
                                                              IOExternalMethodDispatch *, OSObject *, void *) {
    const uint8_t *input = static_cast<const uint8_t *>(arguments->structureInput);
    IOReturn result = kIOReturnSuccess;
    if (selector == 0) {
        if (!input || arguments->structureInputSize < 12 || !arguments->asyncWakePort || !arguments->asyncReference ||
            arguments->asyncReferenceCount < kIOAsyncCalloutCount)
            return kIOReturnBadArgument;
        uint32_t buffers = take(input, 8);
        if (!buffers || buffers > kBuffers) return kIOReturnBadArgument;
        IOLockLock(lock_);
        if (listening_) releaseAsyncReference64(notify_);
        bzero(notify_, sizeof(notify_));
        uint32_t words = arguments->asyncReferenceCount < kOSAsyncRef64Count ? arguments->asyncReferenceCount : kOSAsyncRef64Count;
        memcpy(notify_, arguments->asyncReference, words * sizeof(notify_[0]));
        buffers_ = buffers;
        bzero(taken_, sizeof(taken_));
        first_ = count_ = 0;
        listening_ = true;
        IOLockUnlock(lock_);
        return kIOReturnSuccess;
    }
    if (selector != 1 || !input || arguments->structureInputSize < 4) return kIOReturnBadArgument;
    uint32_t buffer = take(input, 0);
    IOLockLock(lock_);
    if (!listening_ || buffer >= buffers_) {
        result = kIOReturnBadArgument;
    } else {
        taken_[buffer] = false;
        if (count_) {
            uint32_t message = waiting_[first_];
            first_ = (first_ + 1) % kWaiting;
            count_--;
            send(message, buffer);
        }
    }
    IOLockUnlock(lock_);
    return result;
}

/* {event, bytes in the buffer, buffer}. Every event is a hint to ask: none carries data */
void com_chris1111_WiFiAirPortBrcm_Events::send(uint32_t message, uint32_t buffer) {
    io_user_reference_t what[3] = {message, 0, buffer};
    taken_[buffer] = sendAsyncResult64(notify_, kIOReturnSuccess, what, 3) == kIOReturnSuccess;
}

bool com_chris1111_WiFiAirPortBrcm_Events::post(uint32_t message) {
    IOLockLock(lock_);
    const bool heard = listening_;
    if (listening_) {
        uint32_t buffer = 0;
        while (buffer < buffers_ && taken_[buffer]) buffer++;
        if (buffer < buffers_) {
            send(message, buffer);
        } else {
            if (count_ == kWaiting) {                       /* nobody reads: the oldest is given up */
                first_ = (first_ + 1) % kWaiting;
                count_--;
            }
            waiting_[(first_ + count_++) % kWaiting] = message;
        }
    }
    IOLockUnlock(lock_);
    return heard;
}

bool com_chris1111_WiFiAirPortBrcm_Events::broadcast(uint32_t message, bool direct) {
    bool heard = false;
    if (!listLock) return false;
    IOLockLock(listLock);
    for (auto client = firstClient; client; client = client->next_)
        if (client->direct_ == direct) heard |= client->post(message);
    IOLockUnlock(listLock);
    return heard;
}

/* An event of the kernel: Apple, Wi-Fi, 1, the number; the name of the interface in 16 bytes, then no data */
void wab::olderEvent(IO80211Controller *controller, const char *name, uint32_t message, bool direct) {
    static uint32_t toClient, toKernel;
    int error = 0;
    if (com_chris1111_WiFiAirPortBrcm_Events::broadcast(message, direct)) {
        toClient++;
    } else {
        char interface[16] = {};
        struct kev_msg event;
        bzero(&event, sizeof(event));
        memcpy(interface, name, sizeof(interface));
        event.vendor_code = KEV_VENDOR_APPLE;
        event.kev_class = KEV_IEEE80211_CLASS;
        event.kev_subclass = 1;
        event.event_code = message;
        event.dv[0].data_length = sizeof(interface);
        event.dv[0].data_ptr = interface;
        error = kev_post_msg(&event);
        toKernel++;
    }
    char text[80];
    snprintf(text, sizeof(text), "%u by the kernel, %u to a client, last %u, error %d", toKernel, toClient, message, error);
    controller->setProperty("Events", text);
}

static void publishText(IO80211Controller *controller, IOService *interface, uint32_t request, const char *key) {
    uint8_t text[64] = {};
    uint32_t produced = 0;
    if (controller->wifiRequest(true, request, text, sizeof(text) - 1, produced)) interface->removeProperty(key);
    else interface->setProperty(key, reinterpret_cast<const char *>(text));
}

static void publishChannel(IO80211Controller *controller, IOService *interface, bool connected) {
    uint8_t d[16] = {};
    uint32_t produced = 0;
    interface->removeProperty("IO80211ExtensionChannel");
    if (!connected || controller->wifiRequest(true, kReqChannel, d, sizeof(d), produced)) {
        interface->removeProperty("IO80211Channel");
        interface->removeProperty("IO80211Band");
        interface->removeProperty("IO80211ChannelFrequency");
        interface->removeProperty("IO80211ChannelBandwidth");
        return;
    }
    const uint32_t channel = take(d, 8), flags = take(d, 12);
    const bool high = channel > 14;
    interface->setProperty("IO80211Channel", (unsigned long long)channel, 32);
    interface->setProperty("IO80211Band", high ? "5 GHz" : "2.4 GHz");
    interface->setProperty("IO80211ChannelFrequency",
                           (unsigned long long)(high ? 5000 + 5 * channel : channel == 14 ? 2484 : 2407 + 5 * channel), 32);
    interface->setProperty("IO80211ChannelBandwidth", flags & 0x400 ? 80ull : flags & 4 ? 40ull : 20ull, 32);
}

void wab::olderProperties(IO80211Controller *controller, IOService *interface, uint32_t message) {
    static const char *const places[] = {"FCC", "ETSI", "Japan", "Korea", "APAC", "RoW", "Indonesia"};
    uint8_t d[8] = {};
    uint32_t produced = 0;
    switch (message) {
    case 0:
        publishText(controller, interface, kReqHardwareVersion, "IO80211HardwareVersion");
        publishText(controller, interface, kReqDriverVersion, "IO80211DriverVersion");
        [[fallthrough]];
    case kMsgCountryChanged:
        if (!controller->wifiRequest(true, kReqLocale, d, sizeof(d), produced) && take(d, 0) >= 1 && take(d, 0) <= 7)
            interface->setProperty("IO80211Locale", places[take(d, 0) - 1]);
        publishText(controller, interface, kReqCountry, "IO80211CountryCode");
        break;
    case kMsgSSIDChanged:
        publishText(controller, interface, kReqSSID, "IO80211SSID");
        break;
    case kMsgBSSIDChanged: {
        const bool connected = !controller->wifiRequest(true, kReqBSSID, d, 6, produced);
        if (connected) interface->setProperty("IO80211BSSID", d, 6);
        else interface->removeProperty("IO80211BSSID");
        if (!connected) interface->setProperty("IO80211RSNDone", false);
        publishChannel(controller, interface, connected);
        break;
    }
    case kMsgKeysDone:
        interface->setProperty("IO80211RSNDone", true);
        break;
    default:
        return;
    }
    if (message) interface->registerService();              /* whoever watches the interface looks again */
}
