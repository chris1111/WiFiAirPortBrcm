/*
 * WiFiAirPortBrcm - see Air.hpp. The part of the driver that is about awdl0.
 */
#include <IOKit/IOLib.h>
#include <libkern/version.h>
#include <sys/kpi_mbuf.h>
#include <sys/random.h>
#include <sys/kern_event.h>
#include <sys/socket.h>
#include <sys/kpi_socket.h>
#include <netinet/in.h>
#include <net/if.h>
#include <net/if_types.h>
#include <net/if_dl.h>
extern "C" {
#include <net/bpf.h>                                        /* says nothing about C++ itself */
}
#include "Driver.hpp"
#include "Client.hpp"
#include "Legacy.hpp"
#include "Air.hpp"

/* as in net/if_ether.h and in the kernels of macOS 14 to 26 */
extern "C" {
errno_t ether_demux(ifnet_t, mbuf_t, char *, protocol_family_t *);
errno_t ether_add_proto(ifnet_t, protocol_family_t, const struct ifnet_demux_desc *, u_int32_t);
errno_t ether_del_proto(ifnet_t, protocol_family_t);
errno_t ether_check_multi(ifnet_t, const struct sockaddr *);
errno_t ether_frameout(ifnet_t, mbuf_t *, const struct sockaddr *, const char *, const char *);
errno_t ifnet_set_eflags(ifnet_t, u_int32_t, u_int32_t);
}

#define WAB_LOG(format, ...) IOLog("WiFiAirPortBrcm: " format "\n", ##__VA_ARGS__)

using namespace wab;

namespace {

enum : UInt32 {
    kMTU = 1484,                                            /* what we send at most */
    kTakeMost = 2290,                                       /* newer devices send 1500, and nothing forbids more */
    kIsAirLink = 0x100000, kAirLinkRestricted = 0x200000,   /* as Apple's driver marks it: not for everybody's sockets */
    kWiFiMedium = 0x80,                                     /* 802.11, automatic */
    kWaitingMost = 256, kGivenMost = 12,
    kRoleAirLink = 6, kRoleAirLinkOldest = 4,               /* the second one on macOS 11 */
    kTimesMost = 6,                                         /* a packet goes out this often at most */
};
/* microseconds: nothing is given to the card this near to the end of a slot, or this near after its start */
enum : UInt32 { kBeforeEnd = 9000, kAfterStart = 1500 };
/* leaving the network takes a moment: it begins this much earlier, as the others may speak at once */
const UInt32 kEarly = 9000;
/* an 802.11n card needs up to 15 ms to come to the other band */
const UInt32 kOtherBand = 8000;
/* microseconds: how long the link keeps its slots after AirDrop, after a packet of some size, and when AirDrop
 * stays open but nobody is around */
const UInt64 kBusy = 2000000, kAfterAirDrop = 30000000, kAfterPacket = 10000000, kNobody = 600000000, kAskedPacket = 60000000;
/* the network is busy above this many packets a second, and for this long after */
const UInt64 kLoadLook = 250000, kLoadStays = 2000000, kLoadRate = 1000;
enum : UInt32 { kRealPacket = 300 };                        /* the small ones only keep a connection alive */

const UInt8 kEverybody[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
const UInt8 kSnap[8] = {0xAA, 0xAA, 0x03, 0x00, 0x17, 0xF2, 0x08, 0x00};
const UInt32 kAirHeader = 24 + 14;                          /* 802.11; Apple's number, 3 4, count, 0; then the type of the packet and the packet */

UInt32 take(const UInt8 *p, UInt32 at) { UInt32 v; memcpy(&v, p + at, 4); return v; }

UInt64 microseconds() {
    uint64_t now, ns;
    clock_get_uptime(&now);
    absolutetime_to_nanoseconds(now, &ns);
    return ns / 1000;
}

void kick(wab_air *a, UInt32 us) {
    IOTimerEventSource *timer = a->timer;
    if (timer && !a->closing) timer->setTimeoutUS(us);
}

/* ---- what the network layer calls ---- */

/* An empty packet in one piece. Left to itself macOS takes two small pieces for 289 to 576 bytes; what is
 * written then goes into the second one, the header is looked for in the first, and the packet is lost. */
mbuf_t airEmpty(size_t size) {
    unsigned int pieces = 1;
    mbuf_t m = nullptr;
    return mbuf_allocpacket(MBUF_DONTWAIT, size, &pieces, &m) ? nullptr : m;
}

errno_t airOutput(ifnet_t net, mbuf_t m) {
    wab_air *a = static_cast<wab_air *>(ifnet_softc(net));
    if (!m) return 0;
    bpf_tap_out(net, DLT_EN10MB, m, nullptr, 0);
    mbuf_setnextpkt(m, nullptr);
    IOSimpleLockLock(a->lock);
    const bool taken = a->up && !a->closing && a->waiting < kWaitingMost;
    if (taken) {
        if (a->last) mbuf_setnextpkt(a->last, m);
        else a->first = m;
        a->last = m;
        a->waiting++;
    }
    const bool only = taken && a->waiting == 1;
    IOSimpleLockUnlock(a->lock);
    if (!taken) { mbuf_freem(m); return ENOBUFS; }
    if (only) kick(a, 100);
    return 0;
}

errno_t airIoctl(ifnet_t net, unsigned long command, void *data) {
    wab_air *a = static_cast<wab_air *>(ifnet_softc(net));
    switch (command & 0xFFFF) {
    case 0x6910: {                                          /* the flags changed */
        const bool up = (ifnet_flags(net) & IFF_UP) != 0;
        ifnet_set_flags(net, up ? IFF_RUNNING : 0, IFF_RUNNING);
        a->up = up;
        kick(a, 100);
        return 0;
    }
    case 0x690C:                                            /* an address: that brings it up */
        ifnet_set_flags(net, IFF_UP | IFF_RUNNING, IFF_UP | IFF_RUNNING);
        a->up = true;
        kick(a, 100);
        return 0;
    case 0x693C: {                                          /* another hardware address */
        const UInt8 *mac = static_cast<UInt8 *>(data) + 18;
        if (static_cast<UInt8 *>(data)[16] < 8 || (mac[0] & 1)) return EINVAL;
        const errno_t error = ifnet_set_lladdr(net, mac, 6);
        if (error) return error;
        IOSimpleLockLock(a->lock);
        memcpy(a->address, mac, 6);
        IOSimpleLockUnlock(a->lock);
        kick(a, 100);
        return 0;
    }
    case 0x6931: case 0x6932:                               /* groups: the card gives all of them */
        return 0;
    case 0x6934: {                                          /* packet size */
        SInt32 size;
        memcpy(&size, static_cast<UInt8 *>(data) + 16, 4);
        return size >= 1280 && size <= (SInt32)kMTU ? ifnet_set_mtu(net, (UInt32)size) : EINVAL;
    }
    case 0x6938: case 0x6948: {                             /* medium; wifip2pd knows Wi-Fi by it */
        UInt8 *d = static_cast<UInt8 *>(data);
        const UInt32 medium = kWiFiMedium, count = take(d, 0x20), status = a->up ? 3 : 1, one = 1, none = 0;
        user_addr_t list = 0;
        memcpy(&list, d + 0x24, ((command >> 16) & 0x1FFF) >= 0x2C ? 8 : 4);
        if (count && list) {
            const errno_t error = copyout(&medium, list, 4);
            if (error) return error;
        }
        memcpy(d + 0x10, &medium, 4);
        memcpy(d + 0x14, &none, 4);
        memcpy(d + 0x18, &status, 4);
        memcpy(d + 0x1C, &medium, 4);
        memcpy(d + 0x20, &one, 4);
        return 0;
    }
    default:
        /* up to macOS 13, as for en1: later ones ask through the user client alone */
        if (olderSystem() && ((UInt32)command == kSetCommand || (UInt32)command == kGetCommand))
            return olderRequest(a->driver, (UInt32)command == kGetCommand, static_cast<Request *>(data), true);
        return EOPNOTSUPP;
    }
}

void airGone(ifnet_t net) { static_cast<wab_air *>(ifnet_softc(net))->gone = true; }

void linkEvent(ifnet_t net, bool on) {
    struct {
        kern_event_msg header;
        UInt32 family, unit;
        char name[16];
    } event = {};
    event.header.total_size = sizeof(event);
    event.header.vendor_code = KEV_VENDOR_APPLE;
    event.header.kev_class = KEV_NETWORK_CLASS;
    event.header.kev_subclass = 2;                          /* data link */
    event.header.event_code = on ? 13 : 12;
    event.family = ifnet_family(net);
    event.unit = ifnet_unit(net);
    strlcpy(event.name, ifnet_name(net), sizeof(event.name));
    ifnet_event(net, &event.header);
}

/* ---- the IPv6 address of awdl0 on macOS 11 ----
 * AirDrop there finds awdl0 by its IPv6 address: without one there is no awdl0 for it. airportd asks for the address
 * at one moment only; when that passes by, nobody does it again, and the kernel tells nobody when it fails. */

struct AddressRequest {                                     /* struct in6_aliasreq of a 64-bit program */
    char name[16];
    sockaddr_in6 address, other, mask;
    UInt32 flags;
    UInt64 expires, preferred;
    UInt32 valid, wanted;
};
static_assert(sizeof(AddressRequest) == 128, "as the kernel takes it");
struct StopRequest { char name[16]; UInt64 rest[34]; };     /* struct in6_ifreq */
static_assert(sizeof(StopRequest) == 0x120, "as the kernel takes it");

struct NeighbourOptions { char name[16]; UInt32 values[5], flags, rest[2]; };       /* struct in6_ondireq */
struct NeighbourChange { char name[16]; UInt32 values[5], flags, rest[8]; };        /* struct in6_ndireq */
static_assert(sizeof(NeighbourOptions) == 0x30 && sizeof(NeighbourChange) == 0x48, "as the kernel takes them");
const unsigned long kGetOptions = 0xC030694C, kSetOptions = 0xC0486957;
const UInt32 kAsksAgain = 1;                                /* ND6_IFF_PERFORMNUD */

const unsigned long kAttachIPv6 = 0xC080696E, kStartLinkLocal = 0xC0806982, kStopLinkLocal = 0xC1206983,
                    kAddAddress = 0x8080691A;

/* fe80::, made of the hardware address: the other devices reckon with exactly this one */
void linkLocal(const UInt8 *mac, UInt8 *ip) {
    bzero(ip, 16);
    ip[0] = 0xFE;
    ip[1] = 0x80;
    ip[8] = mac[0] ^ 2;
    ip[9] = mac[1];
    ip[10] = mac[2];
    ip[11] = 0xFF;
    ip[12] = 0xFE;
    memcpy(ip + 13, mac + 3, 3);
}

/* 0: no address of the link, 1: the right one, 2: one of an earlier hardware address */
int linkLocalKnown(ifnet_t net, const UInt8 *mac) {
    UInt8 right[16];
    linkLocal(mac, right);
    ifaddr_t *list = nullptr;
    int known = 0;
    if (ifnet_get_address_list_family(net, &list, AF_INET6) || !list) return 0;
    for (UInt32 i = 0; list[i]; i++) {
        sockaddr_in6 one = {};
        if (ifaddr_address(list[i], reinterpret_cast<sockaddr *>(&one), sizeof(one))) continue;
        const UInt8 *ip = reinterpret_cast<const UInt8 *>(&one.sin6_addr);
        if (ip[0] != 0xFE || (ip[1] & 0xC0) != 0x80) continue;
        if (!memcmp(ip + 8, right + 8, 8)) { known = 1; break; }
        known = 2;
    }
    ifnet_free_address_list(list);
    return known;
}

/* After some seconds of use the kernel asks a device whether it is still there, and forgets it without an answer.
 * On awdl0 the question never goes out: every connection would break. So it is told not to ask. a->setup is held */
void keepNeighbours(wab_air *a) {
    socket_t socket = nullptr;
    NeighbourOptions now = {};
    strlcpy(now.name, a->name, sizeof(now.name));
    int error = sock_socket(AF_INET6, SOCK_DGRAM, 0, nullptr, nullptr, &socket);
    if (!error) {
        error = sock_ioctl(socket, kGetOptions, &now);
        if (!error && (now.flags & kAsksAgain)) {
            NeighbourChange change = {};
            strlcpy(change.name, a->name, sizeof(change.name));
            change.flags = now.flags & ~kAsksAgain;
            error = sock_ioctl(socket, kSetOptions, &change);
        }
        sock_close(socket);
    }
    a->keepError = error;
    a->keeps = !error;
}

/* a->setup is held: awdl0 stays */
void giveAddress(wab_air *a) {
    UInt8 mac[6];
    IOSimpleLockLock(a->lock);
    memcpy(mac, a->address, 6);
    IOSimpleLockUnlock(a->lock);
    int known = linkLocalKnown(a->net, mac);
    if (known == 1) {
        if (a->addressState < 2) a->addressState = 2;
        return;
    }
    a->addressState = 1;
    a->addressAsked++;
    socket_t socket = nullptr;
    int error = sock_socket(AF_INET6, SOCK_DGRAM, 0, nullptr, nullptr, &socket);
    a->addressErrors[0] = error;
    if (error) return;
    if (known == 2) {
        StopRequest stop = {};
        strlcpy(stop.name, a->name, sizeof(stop.name));
        sock_ioctl(socket, kStopLinkLocal, &stop);
    }
    AddressRequest request = {};
    strlcpy(request.name, a->name, sizeof(request.name));
    error = sock_ioctl(socket, kAttachIPv6, &request);
    a->addressErrors[1] = error == EEXIST ? 0 : error;
    bzero(&request, sizeof(request));
    strlcpy(request.name, a->name, sizeof(request.name));
    a->addressErrors[2] = sock_ioctl(socket, kStartLinkLocal, &request);
    if (linkLocalKnown(a->net, mac) == 1) {
        a->addressState = 3;
    } else {
        /* it says "done" also when it was not: then the address is written as such, and a failure has a number */
        bzero(&request, sizeof(request));
        strlcpy(request.name, a->name, sizeof(request.name));
        request.address.sin6_len = request.mask.sin6_len = sizeof(sockaddr_in6);
        request.address.sin6_family = request.mask.sin6_family = AF_INET6;
        linkLocal(mac, reinterpret_cast<UInt8 *>(&request.address.sin6_addr));
        memset(&request.mask.sin6_addr, 0xFF, 8);
        request.valid = request.wanted = 0xFFFFFFFF;
        a->addressErrors[3] = sock_ioctl(socket, kAddAddress, &request);
        if (linkLocalKnown(a->net, mac) == 1) a->addressState = 4;
    }
    sock_close(socket);
    WAB_LOG("%s: IPv6 address %s (%d %d %d)", a->name, a->addressState > 2 ? "given" : "not given", a->addressErrors[1],
            a->addressErrors[2], a->addressErrors[3]);
}

void addressNow(thread_call_param_t air, thread_call_param_t) {
    wab_air *a = static_cast<wab_air *>(air);
    IOLockLock(a->setup);
    if (!a->closing && a->net && a->nub && a->up && a->on) {
        giveAddress(a);
        if (a->addressState >= 2) keepNeighbours(a);
    }
    IOLockUnlock(a->setup);
    a->addressing = false;                                  /* the last thing: a may go after this */
}

/* nothing starts it any more once a->closing is set and the timer is gone */
void addressEnd(wab_air *a) {
    if (!a->addressCall) return;
    if (thread_call_cancel(a->addressCall)) a->addressing = false;
    while (a->addressing) IOSleep(1);
}

UInt16 checksum(const UInt8 *p, UInt32 n, UInt32 sum) {
    for (UInt32 i = 0; i < n; i++) sum += i & 1 ? p[i] : (UInt32)p[i] << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (UInt16)~sum;
}

}

/* ------------------------------------------------------------------- what wifip2pd finds */

OSDefineMetaClassAndStructors(com_chris1111_WiFiAirPortBrcm_AirLink, IOService)
OSDefineMetaClassAndFinalStructors(IO80211VirtualInterface, com_chris1111_WiFiAirPortBrcm_AirLink)

com_chris1111_WiFiAirPortBrcm_AirLink *com_chris1111_WiFiAirPortBrcm_AirLink::make(IO80211Controller *controller,
                                                                                 const char *name, const UInt8 *mac) {
    com_chris1111_WiFiAirPortBrcm_AirLink *link;
    if (oldestSystem()) link = new IO80211VirtualInterface;
    else link = new com_chris1111_WiFiAirPortBrcm_AirLink;
    if (!link) return nullptr;
    if (!link->init(static_cast<OSDictionary *>(nullptr))) { link->release(); return nullptr; }
    link->controller_ = controller;
    link->setProperty("IOInterfaceName", name);
    link->setProperty("BSD Name", name);
    link->setProperty("IOInterfaceNamePrefix", "awdl");
    link->setProperty("IOInterfaceUnit", (unsigned long long)0, 32);
    link->setProperty("IO80211VirtualInterfaceRole", "AirLink");
    if (OSData *address = OSData::withBytes(mac, 6)) {
        link->setProperty("IOMACAddress", address);
        address->release();
    }
    if (!link->attach(controller)) { link->release(); return nullptr; }
    if (!link->start(controller)) {
        link->detach(controller);
        link->release();
        return nullptr;
    }
    link->registerService();
    return link;
}

IOReturn com_chris1111_WiFiAirPortBrcm_AirLink::newUserClient(task_t task, void *security, UInt32 type,
                                                              OSDictionary *properties, IOUserClient **handler) {
    if (isInactive()) return kIOReturnUnsupported;
    if (oldestSystem())
        return type == com_chris1111_WiFiAirPortBrcm_Events::kDirectType || type == com_chris1111_WiFiAirPortBrcm_Events::kDirectDaemon
                   ? com_chris1111_WiFiAirPortBrcm_Events::open(this, task, security, properties, handler, true)
                   : kIOReturnUnsupported;
    if (type != 0) return kIOReturnUnsupported;
    return IO80211APIUserClient::open(this, task, security, properties, handler);
}

/* -------------------------------------------------------------- making and removing awdl0 */

/* macOS 11, and from macOS 13. macOS 12 was not looked at yet */
bool com_chris1111_WiFiAirPortBrcm::airOffered() const { return airWanted_ && (version_major >= 22 || (oldestSystem() && air_ && air_->found)); }

bool com_chris1111_WiFiAirPortBrcm::airPrepare() {
    air_ = static_cast<wab_air *>(IOMalloc(sizeof(wab_air)));
    if (!air_) return false;
    bzero(air_, sizeof(wab_air));
    air_->driver = this;
    air_->setup = IOLockAlloc();
    air_->lock = IOSimpleLockAlloc();
    if (oldestSystem()) {
        air_->found = static_cast<wab_found *>(IOMalloc(sizeof(wab_found)));
        if (air_->found) wab_found_clear(air_->found);
        air_->addressCall = thread_call_allocate(addressNow, air_);
    }
    return air_->setup && air_->lock;
}

/* called on the thread of the request, outside the work loop: the network layer calls back */
int com_chris1111_WiFiAirPortBrcm::airCreate(const UInt8 *mac, char *name) {
    wab_air *a = air_;
    static const UInt8 none[6] = {};
    if (!airOffered() || !a || !a->timer) return kErrUnsupported;
    if ((mac[0] & 1) || !memcmp(mac, none, 6)) return kErrInvalid;
    IOLockLock(a->setup);
    int error = 0;
    if (a->closing) {
        error = kErrGone;
    } else if (!a->net) {
        ifnet_init_params how = {};
        how.uniqueid = "com.chris1111.WiFiAirPortBrcm.awdl";
        how.uniqueid_len = 34;
        how.name = "awdl";
        how.unit = 0;
        how.family = IFNET_FAMILY_ETHERNET;
        how.type = IFT_ETHER;
        how.output = airOutput;
        how.demux = ether_demux;
        how.add_proto = ether_add_proto;
        how.del_proto = ether_del_proto;
        how.check_multi = ether_check_multi;
        how.framer = ether_frameout;
        how.softc = a;
        how.ioctl = airIoctl;
        how.detach = airGone;
        how.broadcast_addr = kEverybody;
        how.broadcast_len = 6;
        ifnet_t net = nullptr;
        error = ifnet_allocate(&how, &net);
        if (!error) {
            sockaddr_dl address = {};
            address.sdl_len = sizeof(address);
            address.sdl_family = AF_LINK;
            address.sdl_type = IFT_ETHER;
            address.sdl_alen = 6;
            memcpy(LLADDR(&address), mac, 6);
            ifnet_set_addrlen(net, 6);
            ifnet_set_hdrlen(net, 14);
            ifnet_set_mtu(net, kMTU);
            ifnet_set_baudrate(net, 10000000);
            ifnet_set_flags(net, IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST, 0xFFFF);
            ifnet_set_eflags(net, kIsAirLink, kIsAirLink);      /* first this one, the second depends on it */
            ifnet_set_eflags(net, kAirLinkRestricted, kAirLinkRestricted);
            error = ifnet_attach(net, &address);
            if (error) ifnet_release(net);
        }
        if (!error) {
            bpfattach(net, DLT_EN10MB, 14);
            snprintf(a->name, sizeof(a->name), "%s%u", ifnet_name(net), ifnet_unit(net));
            a->net = net;
        }
    } else {
        error = ifnet_set_lladdr(a->net, mac, 6);
    }
    if (!error) {
        IOSimpleLockLock(a->lock);
        memcpy(a->address, mac, 6);
        IOSimpleLockUnlock(a->lock);
        a->asks = 0;
        kick(a, 100);
        if (!a->nub) a->nub = com_chris1111_WiFiAirPortBrcm_AirLink::make(this, a->name, mac);
        if (!a->nub) error = kErrNoMemory;
        else strlcpy(name, a->name, 16);
        if (a->found) kick(a, 200);                         /* now there is something to switch on */
    }
    IOLockUnlock(a->setup);
    WAB_LOG("%s: %s (%d)", a->name[0] ? a->name : "awdl0", error ? "not made" : "ready", error);
    return error;
}

/* the interface itself stays, switched off: the next request takes it again */
int com_chris1111_WiFiAirPortBrcm::airDelete() {
    wab_air *a = air_;
    if (!a) return kErrUnsupported;
    IOLockLock(a->setup);
    a->up = false;
    if (a->net) ifnet_set_flags(a->net, 0, IFF_UP | IFF_RUNNING);
    if (a->nub) a->nub->terminate();
    OSSafeReleaseNULL(a->nub);
    IOLockUnlock(a->setup);
    kick(a, 100);
    return 0;
}

/* the driver ends */
void com_chris1111_WiFiAirPortBrcm::airEnd() {
    wab_air *a = air_;
    if (!a || !a->setup) return;
    /* taken out first: a request still running may want the lock, and ending the clients waits for it */
    IOLockLock(a->setup);
    a->closing = true;
    a->up = false;
    auto nub = a->nub;
    a->nub = nullptr;
    IOLockUnlock(a->setup);
    addressEnd(a);
    if (nub) {
        nub->terminate(kIOServiceRequired | kIOServiceSynchronous);
        nub->release();
    }
    if (a->net && ifnet_detach(a->net) == 0)
        for (int i = 0; i < 500 && !a->gone; i++) IOSleep(10);
    airFlush();
}

void com_chris1111_WiFiAirPortBrcm::airFree() {
    wab_air *a = air_;
    air_ = nullptr;
    if (a && a->addressCall) {
        addressEnd(a);
        thread_call_free(a->addressCall);
        a->addressCall = nullptr;
    }
    if (!a || (a->net && !a->gone)) return;                 /* still known to the network layer: it keeps its memory */
    if (a->net) ifnet_release(a->net);
    if (a->setup) IOLockFree(a->setup);
    if (a->lock) IOSimpleLockFree(a->lock);
    if (a->found) IOFree(a->found, sizeof(wab_found));
    IOFree(a, sizeof(wab_air));
}

void com_chris1111_WiFiAirPortBrcm::airFlush() {
    IOSimpleLockLock(air_->lock);
    mbuf_t m = air_->first;
    air_->first = air_->last = nullptr;
    air_->waiting = 0;
    IOSimpleLockUnlock(air_->lock);
    for (UInt32 i = 0; i < air_->againCount; i++) mbuf_freem(air_->again[i].m);
    air_->againCount = 0;
    while (m) {
        mbuf_t next = mbuf_nextpkt(m);
        mbuf_setnextpkt(m, nullptr);
        mbuf_freem(m);
        m = next;
    }
}

/* ----------------------------------------------------------------------- its requests */

/* the ones about the direct link; everything else is answered as for en1 */
int com_chris1111_WiFiAirPortBrcm::airRequest(bool get, uint32_t type, uint8_t *data, uint32_t length, uint32_t &produced) {
    produced = 0;
    if (!get && type == kReqVirtualDelete) return airDelete();
    if (!gate_) return kErrGone;
    NativeRequest request = {get, type, length, 0, data};
    int result = gate_->runAction(airRequestGated, &request);
    if (!result && request.produced <= length) produced = request.produced;
    return result;
}

IOReturn com_chris1111_WiFiAirPortBrcm::airRequestGated(OSObject *owner, void *request, void *, void *, void *) {
    com_chris1111_WiFiAirPortBrcm *me = static_cast<com_chris1111_WiFiAirPortBrcm *>(owner);
    NativeRequest &r = *static_cast<NativeRequest *>(request);
    const int result = me->airAnswer(r);
    wab_air *a = me->air_;
    for (UInt32 i = 0; i < 40; i++) {
        if (i < a->askedCount && (a->asked[i].type != r.type || a->asked[i].get != r.get)) continue;
        if (i == a->askedCount) {
            a->askedCount++;
            a->asked[i].type = (UInt16)r.type;
            a->asked[i].get = r.get;
        }
        a->asked[i].count++;
        a->asked[i].result = result;
        break;
    }
    return result;
}

int com_chris1111_WiFiAirPortBrcm::airAnswer(NativeRequest &r) {
    wab_air *a = air_;
    if (!r.get) {
        switch (r.type) {
        case kReqAirServiceRequest: {
            int changed = 0;
            const UInt8 before = a->services.airdrop;
            const int result = wab_services_request(&a->services, r.data, r.length, &changed);
            if (a->services.airdrop != before || (changed && a->services.airdrop)) {
                a->asked120 = microseconds();
                if (a->on) kick(a, 100);
            }
            if (changed && a->on) {
                wab_direct_announce(&a->clock);
                kick(a, 100);
            }
            return result;
        }
        /* told to every driver of a direct link; the frames and the times are chosen by Direct.c */
        case kReqAirOperatingMode:
            if (r.length >= 8) memcpy(&a->mode, r.data + 4, 4);
            return 0;
        case kReqAirControl: case kReqAirSocialSlots: case kReqAirTraffic:
        case kReqAirAdvertisers: case kReqAirTransmitPeer: case kReqDirectOptions:
        case kReqRestrictedChannels: case kReqVirtualState: case kReqPresenceDone: case kReqAirHeadset:
        case kReqBattery: case kReqCountry: case kReqPower:
            return 0;
        default:
            return kErrUnsupported;
        }
    }
    switch (r.type) {
    case kReqAirChannels: {
        /* number of entries 5, then {1, channel, flags} from 0x0C */
        if (r.length < 0x0C + 12 * WAB_DIRECT_SLOTS) return kErrInvalid;
        const UInt32 version = 1;
        memcpy(r.data, &version, 4);
        r.data[5] = WAB_DIRECT_SLOTS;
        for (UInt32 i = 0; i < WAB_DIRECT_SLOTS; i++) {
            const UInt8 n = a->on ? a->clock.channels[i].number : 0;
            const UInt32 entry[3] = {1, n, n ? wab_channel_flags(n > 14, 20) : 0};
            memcpy(r.data + 0x0C + 12 * i, entry, 12);
        }
        r.produced = r.length;
        return 0;
    }
    case kReqAirEnabled: {
        /* as long as this is 0, wifip2pd throws away every frame it is handed */
        if (r.length < 12) return kErrInvalid;
        const UInt32 state[3] = {1, 0, a->on ? 1u : 0u};
        memcpy(r.data, state, 12);
        a->untold = false;
        r.produced = 12;
        return 0;
    }
    case kReqAirPreferred: {
        if (r.length < 12) return kErrInvalid;
        const UInt16 channels[4] = {0, (UInt16)(a->on ? a->clock.social : 0), 0, 0};
        const UInt32 version = 1;
        memcpy(r.data, &version, 4);
        memcpy(r.data + 4, channels, 8);
        r.produced = 12;
        return 0;
    }
    case kReqVirtualRole: {
        const UInt32 role[2] = {1, oldestSystem() ? kRoleAirLinkOldest : kRoleAirLink};
        if (r.length >= 4 && r.length < 8) {                /* macOS 13: the number alone */
            memcpy(r.data, &role[1], 4);
            r.produced = 4;
            return 0;
        }
        if (r.length < 8) return kErrInvalid;
        memcpy(r.data, role, 8);
        r.produced = 8;
        return 0;
    }
    case kReqAirOperatingMode: {
        if (!oldestSystem()) return answer(r);
        const UInt32 mode[2] = {1, a->mode};
        if (r.length < 8) return kErrInvalid;
        memcpy(r.data, mode, 8);
        r.produced = 8;
        return 0;
    }
    case kReqCardCapabilities: {
        /* macOS 13 has room for 13 bytes and stays with the older way when it gets none; it is right for en1 */
        if (r.length < 0x0D || r.length >= 0x15) return answer(r);
        UInt8 all[0x15] = {};
        NativeRequest whole = {true, r.type, sizeof(all), 0, all};
        const int error = answer(whole);
        if (error) return error;
        memcpy(r.data, all, r.length);
        r.produced = r.length;
        return 0;
    }
    case kReqSSID: case kReqBSSID: case kReqState: case kReqScanResult: case kReqCurrentNetwork: case kReqAssociateResult:
        return kErrUnsupported;                             /* those are en1's */
    default:
        return answer(r);
    }
}

/* ---------------------------------------------------------------------- on the card */

UInt8 com_chris1111_WiFiAirPortBrcm::airChannels() {
    const bool known = country_[0] != 0;
    return (UInt8)((bands_ & 1 ? WAB_DIRECT_CH_6 : 0) |
                   (bands_ & 2 && mayAsk(44, known) ? WAB_DIRECT_CH_44 : 0) |
                   (bands_ & 2 && mayAsk(149, known) ? WAB_DIRECT_CH_149 : 0));
}

void com_chris1111_WiFiAirPortBrcm::airTell() {
    if (!air_->name[0]) return;
    if (oldestSystem()) {                                   /* one word to those who listen; who wants to know asks */
        olderEvent(this, air_->name, kMsgAirEnabled, true);
        return;
    }
    air_->untold = true;
    IO80211APIUserClient::broadcast(air_->name, kMsgAirEnabled, nullptr, 0);
}

void com_chris1111_WiFiAirPortBrcm::airOn(UInt64 now) {
    wab_air *a = air_;
    UInt32 seed;
    read_random(&seed, sizeof(seed));
    if (!a->counter) a->counter = 1 + (seed & 0x3FF);
    wab_direct_start(&a->clock, a->mac, country_, 149, airChannels(), streams_, a->counter, seed, now);
    a->clock.services = &a->services;
    a->clock.single = older_;
    wab_card_set_second(core_, a->mac, wab_direct_bssid);
    bzero(a->known, sizeof(a->known));
    a->on = true;
    a->tuned = 0;
    a->tries = a->given = 0;
    a->nextRates = a->nextShow = 0;
    a->nextAddress = now + 1000000;                         /* airportd first: it hears the next line */
    a->addressTries = 0;
    a->addressState = 0;
    a->keeps = false;
    bzero(a->taught, sizeof(a->taught));
    linkEvent(a->net, true);
    airTell();
    remember("awdl0 on");
}

void com_chris1111_WiFiAirPortBrcm::airOff() {
    wab_air *a = air_;
    if (!a || !a->on) return;
    airHome();
    a->on = false;
    if (a->found) wab_found_clear(a->found);
    a->counter = a->clock.order.self_counter + 1;
    if (up_) wab_card_set_second(core_, nullptr, nullptr);
    airFlush();
    if (a->net && !a->closing) linkEvent(a->net, false);
    if (!a->closing) airTell();
    remember("awdl0 off");
}

/* everything the card hears, or only what is for us */
void com_chris1111_WiFiAirPortBrcm::airListen(bool on) {
    if (air_->listening == on) return;
    air_->listening = on;
    if (up_) wab_card_set_filter(core_, on ? BCM4360_FILTER_PROMISC : 0);
}

/* gives the card back to the network at once: before a scan, a connection, sleep */
void com_chris1111_WiFiAirPortBrcm::airHome() {
    wab_air *a = air_;
    if (!a) return;
    airListen(false);
    if (!a->tuned && !leaving_) return;
    a->tuned = 0;
    a->tries = 0;
    if (up_ && !scanning_) goHome();
}

/* The slots of the link are taken from the network, a third of its time and more. They are only taken while AirDrop
 * is open, somebody sends us something, or real packets go over the link; without a network they cost nothing. */
bool com_chris1111_WiFiAirPortBrcm::airBusy() const { return air_ && microseconds() < air_->busyUntil; }

bool com_chris1111_WiFiAirPortBrcm::airNeeded(UInt64 now) {
    wab_air *a = air_;
    if (link_->state != WAB_CONNECTED) return true;
    if (now - a->loadAt >= kLoadLook) {
        const UInt64 packets = packetsIn_ + packetsOut_;
        if ((packets - a->loadPackets) * 1000000 >= (now - a->loadAt) * kLoadRate) a->loadedUntil = now + kLoadStays;
        a->loadAt = now;
        a->loadPackets = packets;
    }
    /* A loaded network keeps the card, unless AirDrop is open or somebody is sending us something */
    if (!a->services.airdrop && now < a->loadedUntil) return false;
    if (a->services.airdrop || now < a->askedPacket) {
        bool around = false;
        for (UInt32 i = 0; i < WAB_DIRECT_PEERS; i++) around |= a->clock.peer[i].used != 0;
        if (around || now - a->asked120 < kNobody) a->awakeUntil = now + kAfterAirDrop;
    }
    return now < a->awakeUntil;
}

/* false: not yet, the card still has frames for the channel it is on */
bool com_chris1111_WiFiAirPortBrcm::airMove(UInt8 channel) {
    wab_air *a = air_;
    const bool connected = link_->state == WAB_CONNECTED;
    /* A card with one address cannot hear the network and the link at the same time, not even on the same channel */
    const bool home = !channel || (connected && !older_ && channel == link_->ap.channel);
    if (a->given && a->tries++ < 8) return false;
    if (home) {
        a->tries = 0;
        if (away_ || leaving_) goHome();
        airListen(channel != 0);
        a->tuned = channel;
        return true;
    }
    if (connected && !away_) {
        /* what was given to the card goes out first; the access point then keeps our packets */
        if (!mayLeave()) return false;
        /* the access point knows; the card itself has to stay awake and not call itself asleep */
        wab_card_set_ps(core_, false);
        away_ = true;
    }
    a->tries = 0;
    const UInt64 before = microseconds();
    const int error = wab_card_slot(core_, (UInt16)((channel > 14 ? 0xD000 : 0x1000) | channel));
    const UInt32 took = (UInt32)(microseconds() - before);
    a->moves++;
    if (took > a->slowest) a->slowest = took;
    a->tuned = channel;
    airListen(true);
    if (error) airHome();
    return !error;
}

void com_chris1111_WiFiAirPortBrcm::airTick(OSObject *owner, IOTimerEventSource *) {
    static_cast<com_chris1111_WiFiAirPortBrcm *>(owner)->airWork();
}

void com_chris1111_WiFiAirPortBrcm::airWork() {
    wab_air *a = air_;
    if (!a || a->closing) return;
    UInt64 now = microseconds();
    if (!a->up || !up_ || !core_ || phase_ != kRunning || !powerOn_ || asleep_ || fatal_) {
        airOff();
        /* macOS 11 switches awdl0 on when it hears that the card has power. The card had it long before: it is said again */
        if (a->found && a->nub && !a->up && up_ && powerOn_ && !asleep_ && a->asks < 10) {
            if (a->asks++) announce(kMsgPowerChanged);
            kick(a, 3000000);
        }
        if (a->up) kick(a, 200000);
        return;
    }
    UInt8 address[6];
    IOSimpleLockLock(a->lock);
    memcpy(address, a->address, 6);
    IOSimpleLockUnlock(a->lock);
    if (memcmp(address, a->mac, 6)) {
        airOff();
        memcpy(a->mac, address, 6);
    }
    if (!a->on) airOn(now);
    if (a->addressCall && now >= a->nextAddress && !a->addressing) {
        const bool there = a->addressState >= 2;
        a->addressTries = there ? 0 : a->addressTries + 1;
        a->nextAddress = now + (there || a->addressTries > 10 ? 10000000 : 2000000);
        a->addressing = true;
        thread_call_enter(a->addressCall);
    }
    /* a scan and a connection being made have the card to themselves */
    if (scanning_ || (link_->state != WAB_IDLE && link_->state != WAB_CONNECTED) || (link_->state == WAB_IDLE && wanted_)) {
        if (!scanning_) airHome();
        kick(a, 20000);
        return;
    }
    const bool connected = link_->state == WAB_CONNECTED;
    wab_direct_allow(&a->clock, airChannels());
    if (a->clock.infra_channel != (connected ? link_->ap.channel : 0))
        wab_direct_infra(&a->clock, link_->ap.bssid, connected ? link_->ap.channel : 0);
    wab_direct_rest(&a->clock, !airNeeded(now), now);
    wab_direct_tick(&a->clock, now);
    UInt8 channel = wab_direct_channel(&a->clock, now);
    if (!channel) channel = wab_direct_channel(&a->clock, now + kEarly);
    if (!channel && older_ && connected) {
        const UInt8 next = wab_direct_channel(&a->clock, now + kEarly + kOtherBand);
        if (next && (next > 14) != (link_->ap.channel > 14)) channel = next;
    }
    if (channel != a->tuned && !airMove(channel)) {
        kick(a, fatal_ ? 200000 : 1000);
        return;
    }
    now = microseconds();
    if (channel && wab_direct_channel(&a->clock, now) == channel) {
        if (UInt32 size = wab_direct_output(&a->clock, a->body, sizeof(a->body), now)) airSay(a->body, size);
        airSend(now);
    }
    if (now >= a->nextRates) {
        a->nextRates = now + 50000;
        for (UInt32 i = 0; i < WAB_DIRECT_PEERS; i++)
            if (a->clock.peer[i].used && a->rates[i].count) wab_rates_tick(&a->rates[i], now / 1000);
    }
    if (now >= a->nextShow) {
        a->nextShow = now + 2000000;
        if (a->untold) airTell();                           /* it may not have listened yet */
        if (a->found) wab_found_tick(a->found, now, airFound, this);
        airShow();
    }
    if (fatal_) { finish("hardware error"); return; }
    UInt32 left = wab_direct_left(&a->clock, now) + 50;
    if (!a->tuned && left > kEarly) left -= kEarly;
    const UInt32 most = a->tuned && a->waiting ? 2000 : 5000;
    kick(a, left < most ? left : most);
}

/* one frame of the direct link to everybody */
void com_chris1111_WiFiAirPortBrcm::airSay(const UInt8 *body, UInt32 size) {
    wab_packet *p = static_cast<wab_packet *>(osl_pktget(nullptr, 24 + size));
    if (!p) return;
    UInt8 *f = osl_pktdata(nullptr, p);
    bzero(f, 24);
    f[0] = 0xD0;
    memcpy(f + 4, kEverybody, 6);
    memcpy(f + 10, air_->mac, 6);
    memcpy(f + 16, wab_direct_bssid, 6);
    memcpy(f + 24, body, size);
    airGive(p, 3, -1);
}

/* to: the place of the device in the table, or -1 for everybody */
bool com_chris1111_WiFiAirPortBrcm::airGive(wab_packet *p, UInt8 fifo, int to) {
    wab_air *a = air_;
    bcm4360_txparams how = {};
    how.fifo = fifo;
    if (to >= 0) {
        p->rate = wab_rates_give(&a->rates[to], &how);
        if (p->seq > 2) {                                   /* it did not arrive so far: the surest rate */
            how.nrates = 1;
            how.rates[0] = a->rates[to].rate[0].air;
            how.rates[0].tries = 6;
            p->rate = 0;
        }
    } else {
        how.nrates = 1;
        how.rates[0].rate = 12;                             /* 6 Mb/s, on both bands */
        how.rates[0].nss = 1;
        how.rates[0].tries = 1;
        how.no_ack = 1;
    }
    UInt8 *f = osl_pktdata(nullptr, p);
    f[22] = (UInt8)(a->number << 4);
    f[23] = (UInt8)(a->number >> 4);
    a->number++;
    p->direct = (UInt8)(to + 2);                            /* 0: not one of these */
    if (wab_card_tx(core_, p, &how) < 0) {
        osl_pktfree(nullptr, p, false);
        return false;
    }
    a->given++;
    return true;
}

void com_chris1111_WiFiAirPortBrcm::airSent(wab_packet *p, const bcm4360_txstatus *status) {
    wab_air *a = air_;
    const int to = p->direct - 2;
    p->direct = 0;
    if (!a) return;
    if (a->given) a->given--;
    if (to < 0 || !status) return;
    if (a->rates[to].count) wab_rates_sent(&a->rates[to], p->rate, status);
    if (status->acked) return;
    a->unheard++;
    const UInt8 *f = osl_pktdata(nullptr, p);
    const UInt32 length = osl_pktlen(nullptr, p);
    if (f[0] != 0x08 || length <= kAirHeader || !a->on) return;
    /* The other device did not confirm it: its radio was elsewhere for a moment, or somebody spoke at the
     * same time. The packet goes out once more, first at once, then in the next slots. */
    mbuf_t m = nullptr;
    if (p->seq >= kTimesMost || a->againCount >= kAgainMost || !(m = airEmpty(length - kAirHeader + 12))) {
        a->givenUp++;
        return;
    }
    if (mbuf_copyback(m, 0, 12, f + 4, MBUF_DONTWAIT) ||
        mbuf_copyback(m, 12, length - kAirHeader, f + kAirHeader, MBUF_DONTWAIT)) {
        mbuf_freem(m);
        a->givenUp++;
        return;
    }
    a->again[a->againCount].m = m;
    a->again[a->againCount].times = (UInt8)p->seq;
    a->again[a->againCount].window = a->clock.number;
    a->againCount++;
    kick(a, 500);
}

/* One packet for a device, or for everybody (to: -1), in a frame of this link.
 * times: how often it goes out with this one. False: no room, it has to wait. */
bool com_chris1111_WiFiAirPortBrcm::airFrame(mbuf_t m, UInt32 length, const UInt8 *ethernet, int to, UInt8 times) {
    wab_air *a = air_;
    wab_packet *p = static_cast<wab_packet *>(osl_pktget(nullptr, length - 12 + kAirHeader));
    if (!p) return false;
    UInt8 *f = osl_pktdata(nullptr, p);
    bzero(f, kAirHeader);
    f[0] = 0x08;
    memcpy(f + 4, ethernet, 6);
    memcpy(f + 10, a->mac, 6);
    memcpy(f + 16, wab_direct_bssid, 6);
    memcpy(f + 24, kSnap, 8);
    f[32] = 3, f[33] = 4;
    f[34] = (UInt8)a->sequence, f[35] = (UInt8)(a->sequence >> 8);
    a->sequence++;
    p->seq = times;
    /* the type of the packet, then the packet */
    if (mbuf_copydata(m, 12, length - 12, f + kAirHeader)) {
        osl_pktfree(nullptr, p, false);
        a->dropped++;
    } else if (!airGive(p, 1, to)) {
        a->dropped++;
    } else if (times == 1) {
        if (to >= 0) airNote(false, ethernet, f + kAirHeader + 2, length - 14);
        a->sent++;
        ifnet_stat_increment_out(a->net, 1, length, 0);
    } else {
        a->repeats++;
    }
    return true;
}

/* a device in the table and what belongs to it */
int com_chris1111_WiFiAirPortBrcm::airPeer(const UInt8 *mac) {
    wab_air *a = air_;
    const int i = wab_direct_find(&a->clock, mac);
    if (i < 0 || !memcmp(a->known[i], mac, 6)) return i;
    memcpy(a->known[i], mac, 6);
    a->seen[i] = false;
    wab_network plain = {};
    static const UInt8 speeds[8] = {12, 18, 24, 36, 48, 72, 96, 108};
    memcpy(plain.rates, speeds, 8);
    plain.rate_count = 8;
    plain.high = true;
    wab_rates_start(&a->rates[i], &plain, false, false, 20, 1);
    return i;
}

/* the packets of awdl0, each when who it is for listens */
void com_chris1111_WiFiAirPortBrcm::airSend(UInt64 now) {
    wab_air *a = air_;
    const UInt32 slot = wab_direct_slot(&a->clock, now), left = wab_direct_left(&a->clock, now);
    if (left < kBeforeEnd || left > 65536 - kAfterStart) return;
    /* the ones that did not arrive */
    UInt32 later = 0;
    for (UInt32 i = 0; i < a->againCount; i++) {
        mbuf_t m = a->again[i].m;
        const UInt8 times = a->again[i].times;
        UInt8 ethernet[14];
        bool keep = false;
        int to = -1;
        if (mbuf_copydata(m, 0, 14, ethernet) || (to = airPeer(ethernet)) < 0) {
            a->givenUp++;
        } else {
            wab_direct_busy(&a->clock, ethernet, now);
            keep = a->given >= kGivenMost || (times > 1 && a->again[i].window == a->clock.number) ||
                   !wab_direct_reachable(&a->clock, ethernet, now) ||
                   !airFrame(m, (UInt32)mbuf_pkthdr_len(m), ethernet, to, (UInt8)(times + 1));
        }
        if (keep) a->again[later++] = a->again[i];
        else mbuf_freem(m);
    }
    a->againCount = later;
    /* what cannot go now goes back in its order */
    IOSimpleLockLock(a->lock);
    mbuf_t m = a->first;
    UInt32 count = a->waiting;
    a->first = a->last = nullptr;
    a->waiting = 0;
    IOSimpleLockUnlock(a->lock);

    mbuf_t first = nullptr, last = nullptr;
    UInt32 kept = 0;
    while (m) {
        mbuf_t next = mbuf_nextpkt(m);
        mbuf_setnextpkt(m, nullptr);
        const size_t length = mbuf_pkthdr_len(m);
        UInt8 ethernet[14];
        bool keep = false;
        if (length < 14 || length > 14 + kMTU || mbuf_copydata(m, 0, 14, ethernet)) {
            a->dropped++;
        } else {
            const bool all = ethernet[0] & 1;
            const int to = all ? -1 : airPeer(ethernet);
            if (!all && a->found && airTaught(m, ethernet, (UInt32)length, now)) {
                ;                                           /* nobody waits for it */
            } else if (!all && to < 0) {
                a->dropped++;                               /* nobody of that address around */
            } else if (all && airNeighbour(m, ethernet, (UInt32)length)) {
                ;                                           /* answered here */
            } else {
                if (all && a->found) airAsked(m, (UInt32)length, now);
                if (!all) wab_direct_busy(&a->clock, ethernet, now);
                if (!all && length >= kRealPacket) a->busyUntil = now + kBusy;
                if (!all && length >= kRealPacket && a->awakeUntil < now + kAfterPacket) a->awakeUntil = now + kAfterPacket;
                /* to everybody: in the two slots in which everybody listens */
                keep = a->given >= kGivenMost || (!all && a->againCount >= kAgainMost / 2) ||
                       !(all ? slot == 0 || slot == 10 : wab_direct_reachable(&a->clock, ethernet, now) != 0);
                if (!keep) keep = !airFrame(m, (UInt32)length, ethernet, to, 1);
            }
        }
        if (keep) {
            if (last) mbuf_setnextpkt(last, m);
            else first = m;
            last = m;
            kept++;
        } else {
            mbuf_freem(m);
        }
        m = next;
    }
    (void)count;
    if (!first) return;
    IOSimpleLockLock(a->lock);
    mbuf_setnextpkt(last, a->first);
    if (!a->last) a->last = last;
    a->first = first;
    a->waiting += kept;
    IOSimpleLockUnlock(a->lock);
}

/* An Ethernet packet for awdl0. */
/* The last packets for one device, for check.tool: when, which way, ports, size; no address and no content. */
void com_chris1111_WiFiAirPortBrcm::airNote(bool in, const UInt8 *ethernet, const UInt8 *ip, UInt32 size) {
    wab_air *a = air_;
    if ((ethernet[0] & 1) || ethernet[12] != 0x86 || ethernet[13] != 0xDD || size < 48 || (ip[6] != 6 && ip[6] != 17)) return;
    const UInt32 length = (UInt32)ip[4] << 8 | ip[5];
    wab_air_note &n = a->notes[a->noted++ % kNotes];
    n.when = (UInt32)(microseconds() / 1000);
    n.in = in;
    n.udp = ip[6] == 17;
    n.from = (UInt16)(ip[40] << 8 | ip[41]);
    n.to = (UInt16)(ip[42] << 8 | ip[43]);
    n.size = (UInt16)size;
    n.bad = length + 40 > size;
    if (!n.bad) {
        UInt32 sum = length + ip[6];
        for (UInt32 i = 8; i < 40; i++) sum += i & 1 ? ip[i] : (UInt32)ip[i] << 8;
        n.bad = checksum(ip + 40, length, sum) != 0;
    }
}

void com_chris1111_WiFiAirPortBrcm::airGet(const UInt8 *ethernet, const UInt8 *data, UInt32 size) {
    wab_air *a = air_;
    mbuf_t m = nullptr;
    if (!a->up || a->closing || !a->net) return;
    if (size > a->largest) a->largest = size;
    if (size > kMTU) a->large++;
    airNote(true, ethernet, data, size);
    if (size > kTakeMost || !(m = airEmpty(14 + size))) { a->notTaken++; return; }
    if (mbuf_copyback(m, 0, 14, ethernet, MBUF_DONTWAIT) || mbuf_copyback(m, 14, size, data, MBUF_DONTWAIT)) {
        mbuf_freem(m);
        a->notTaken++;
        return;
    }
    mbuf_pkthdr_setrcvif(m, a->net);
    bpf_tap_in(a->net, DLT_EN10MB, m, nullptr, 0);
    mbuf_pkthdr_setheader(m, mbuf_data(m));
    mbuf_adj(m, 14);
    ifnet_stat_increment_param count = {};
    count.packets_in = 1;
    count.bytes_in = 14 + size;
    if (ifnet_input(a->net, m, &count)) { a->notTaken++; return; }
    a->heard++;
}

/* The address of a device on this link is made from its hardware address, and Apple's devices do not
 * answer the question for it: the answer is known here. True: the question need not go out. */
bool com_chris1111_WiFiAirPortBrcm::airNeighbour(mbuf_t m, const UInt8 *ethernet, UInt32 length) {
    wab_air *a = air_;
    UInt8 q[14 + 40 + 24];
    if (length < sizeof(q) || ethernet[12] != 0x86 || ethernet[13] != 0xDD || mbuf_copydata(m, 0, sizeof(q), q)) return false;
    const UInt8 *ip = q + 14, *ask = ip + 40, *wanted = ask + 8;
    static const UInt8 local[8] = {0xFE, 0x80, 0, 0, 0, 0, 0, 0}, nobody[16] = {};
    if (ip[6] != 58 || ask[0] != 135 || memcmp(wanted, local, 8) || wanted[11] != 0xFF || wanted[12] != 0xFE ||
        !memcmp(ip + 8, nobody, 16))
        return false;
    const UInt8 mac[6] = {(UInt8)(wanted[8] ^ 2), wanted[9], wanted[10], wanted[13], wanted[14], wanted[15]};
    if (wab_direct_find(&a->clock, mac) < 0) return false;

    UInt8 back[14], r[40 + 32] = {};
    memcpy(back, a->mac, 6);
    memcpy(back + 6, mac, 6);
    back[12] = 0x86, back[13] = 0xDD;
    r[0] = 0x60;
    r[5] = 32, r[6] = 58, r[7] = 255;
    memcpy(r + 8, wanted, 16);
    memcpy(r + 24, ip + 8, 16);
    r[40] = 136;
    r[44] = 0x60;                                           /* asked for, replaces what was known */
    memcpy(r + 48, wanted, 16);
    r[64] = 2, r[65] = 1;
    memcpy(r + 66, mac, 6);
    UInt32 sum = 32 + 58;
    for (UInt32 i = 8; i < 40; i++) sum += i & 1 ? r[i] : (UInt32)r[i] << 8;
    const UInt16 check = checksum(r + 40, 32, sum);
    r[42] = (UInt8)(check >> 8), r[43] = (UInt8)check;
    a->answered++;
    airGet(back, r, sizeof(r));
    return true;
}

/* macOS 11 waits for the driver to tell it the hardware address of each device on awdl0: it neither asks for it
 * there nor takes an answer. What it does take is a question of the device itself, which carries that address. */
void com_chris1111_WiFiAirPortBrcm::airTeach(const UInt8 *mac, UInt64 now) {
    wab_air *a = air_;
    const int who = a->addressState >= 2 ? airPeer(mac) : -1;
    if (who < 0) return;
    auto &t = a->taught[who];
    if (!memcmp(t.mac, mac, 6) && now - t.when < (a->keeps ? 10000000u : 1000000u)) return;
    memcpy(t.mac, mac, 6);
    t.when = now;
    UInt8 ethernet[14], q[40 + 32] = {};
    memcpy(ethernet, a->mac, 6);
    memcpy(ethernet + 6, mac, 6);
    ethernet[12] = 0x86, ethernet[13] = 0xDD;
    q[0] = 0x60;
    q[5] = 32, q[6] = 58, q[7] = 255;
    linkLocal(mac, q + 8);
    linkLocal(a->mac, q + 24);
    q[40] = 135;
    linkLocal(a->mac, q + 48);
    q[64] = 1, q[65] = 1;
    memcpy(q + 66, mac, 6);
    UInt32 sum = 32 + 58;
    for (UInt32 i = 8; i < 40; i++) sum += i & 1 ? q[i] : (UInt32)q[i] << 8;
    const UInt16 check = checksum(q + 40, 32, sum);
    q[42] = (UInt8)(check >> 8), q[43] = (UInt8)check;
    a->lessons++;
    airGet(ethernet, q, sizeof(q));
}

/* true: the kernel's answer to that question. The device never asked, it is not sent */
bool com_chris1111_WiFiAirPortBrcm::airTaught(mbuf_t m, const UInt8 *ethernet, UInt32 length, UInt64 now) {
    wab_air *a = air_;
    UInt8 p[14 + 41];
    if (length < sizeof(p) || ethernet[12] != 0x86 || ethernet[13] != 0xDD || mbuf_copydata(m, 0, sizeof(p), p) ||
        p[20] != 58 || p[54] != 136)
        return false;
    for (UInt32 i = 0; i < WAB_DIRECT_PEERS; i++)
        if (a->taught[i].when && !memcmp(a->taught[i].mac, ethernet, 6)) return now - a->taught[i].when < 3000000;
    return false;
}

/* a packet of Bonjour made of what a device announced in its frames */
void com_chris1111_WiFiAirPortBrcm::airFound(void *me, const UInt8 *ethernet, const UInt8 *packet, UInt32 size) {
    static_cast<com_chris1111_WiFiAirPortBrcm *>(me)->airGet(ethernet, packet, size);
}

/* macOS 11 may look for AirDrop, or offer it, in packets of Bonjour alone: the link then stays awake for them */
void com_chris1111_WiFiAirPortBrcm::airAsked(mbuf_t m, UInt32 length, UInt64 now) {
    wab_air *a = air_;
    static const UInt8 name[9] = {8, '_', 'a', 'i', 'r', 'd', 'r', 'o', 'p'};
    UInt8 *p = a->event;
    if (length > sizeof(a->event)) length = sizeof(a->event);
    if (length < 62 + 12 || mbuf_copydata(m, 0, length, p) || p[12] != 0x86 || p[13] != 0xDD || p[20] != 17 ||
        p[56] != (5353 >> 8) || p[57] != (5353 & 255))
        return;
    for (UInt32 i = 62; i + sizeof(name) <= length; i++) {
        if (memcmp(p + i, name, sizeof(name))) continue;
        if (now >= a->askedPacket) a->asked120 = now;
        a->askedPacket = now + kAskedPacket;
        return;
    }
}

/* true: the frame is not one of the network's */
bool com_chris1111_WiFiAirPortBrcm::airTake(const UInt8 *f, UInt32 length, const bcm4360_rxstatus *rx) {
    wab_air *a = air_;
    if (!a || !a->on) return false;
    if (length < 24 + 4) return a->listening;
    if (memcmp(f + 16, wab_direct_bssid, 6)) {
        if (!a->listening) return false;
        if (away_) return true;
        /* on our own channel, taking everything: the network's frames for us go on */
        return !((!memcmp(f + 4, own_, 6) || (f[4] & 1)) && !memcmp(f + 10, link_->ap.bssid, 6));
    }
    if (rx->flags & (BCM4360_RX_FCS_FAIL | BCM4360_RX_DECRYPT_ERR)) return true;
    length -= 4;
    const UInt8 *to = f + 4, *from = f + 10;
    const bool all = to[0] & 1;
    if (!memcmp(from, a->mac, 6) || (!all && memcmp(to, a->mac, 6))) { a->strays++; return true; }
    const UInt64 now = microseconds();
    if (f[0] == 0xD0) {
        const UInt8 *body = f + 24;
        const UInt32 size = length - 24;
        if (wab_direct_input(&a->clock, from, body, size, rx->rssi, now)) {
            if (a->found) airTeach(from, now);              /* before its services: they are used at once */
            if (a->found) wab_found_input(a->found, from, body, size, now, airFound, this);
            else airHand(from, body, size, rx);
        } else if (!all && size >= 9 && body[0] == 3 && body[1] == 0) {
            /* a session for aggregates: not on this link, packets then come one by one */
            UInt8 no[9] = {3, 1, body[2], 37, 0, body[3], body[4], 0, 0};
            airReply(from, no, sizeof(no));
        }
        return true;
    }
    if ((f[0] & 0x0C) != 0x08 || (f[0] & 0x70) || (f[1] & 0x43)) return true;
    const UInt32 head = f[0] & 0x80 ? 26 : 24;
    if (length < head + 16 || memcmp(f + head, kSnap, 8) || (head == 26 && (f[24] & 0x80))) { a->strays++; return true; }
    const int who = airPeer(from);
    if (who >= 0 && !all) {
        const UInt16 seq = (UInt16)(f[22] | f[23] << 8);
        if ((f[1] & 0x08) && a->seen[who] && a->last_seq[who] == seq) { a->repeated++; return true; }
        a->seen[who] = true;
        a->last_seq[who] = seq;
        wab_direct_busy(&a->clock, from, now);
        if (length >= kRealPacket) a->busyUntil = now + kBusy;
        if (length >= kRealPacket && a->awakeUntil < now + kAfterPacket) a->awakeUntil = now + kAfterPacket;
    }
    UInt8 ethernet[14];
    memcpy(ethernet, to, 6);
    memcpy(ethernet + 6, from, 6);
    ethernet[12] = f[head + 14], ethernet[13] = f[head + 15];
    airGet(ethernet, f + head + 16, length - head - 16);
    return true;
}

/* wifip2pd reads the frames of the others itself: their services are in there */
void com_chris1111_WiFiAirPortBrcm::airHand(const UInt8 *from, const UInt8 *body, UInt32 size, const bcm4360_rxstatus *rx) {
    wab_air *a = air_;
    if (size > kAirFrameMost) { a->tooLong++; return; }
    UInt8 *h = a->event;
    const UInt8 channel = a->tuned ? a->tuned : link_->ap.channel;
    const UInt32 place[3] = {1, channel, wab_channel_flags(channel > 14, 20)};
    const SInt32 signal = rx->rssi;
    const UInt32 rate = 6, time = (UInt32)rx->tsf;
    const UInt64 longTime = rx->tsf;
    bzero(h, kAirFrameHead);
    memcpy(h, from, 6);
    memcpy(h + 6, wab_direct_bssid, 6);
    memcpy(h + 0x0C, place, 12);
    memcpy(h + 0x28, &rate, 4);
    memcpy(h + 0x2C, &signal, 4);
    memcpy(h + 0x30, &time, 4);
    memcpy(h + 0x38, &longTime, 8);
    memcpy(h + kAirFrameHead, body, size);
    IO80211APIUserClient::broadcast(a->name, kMsgAirFrame, h, kAirFrameHead + size);
    a->handed++;
}

void com_chris1111_WiFiAirPortBrcm::airReply(const UInt8 *to, const UInt8 *body, UInt32 size) {
    const int who = airPeer(to);
    wab_packet *p = who < 0 || !air_->tuned ? nullptr : static_cast<wab_packet *>(osl_pktget(nullptr, 24 + size));
    if (!p) return;
    UInt8 *f = osl_pktdata(nullptr, p);
    bzero(f, 24);
    f[0] = 0xD0;
    p->seq = 1;
    memcpy(f + 4, to, 6);
    memcpy(f + 10, air_->mac, 6);
    memcpy(f + 16, wab_direct_bssid, 6);
    memcpy(f + 24, body, size);
    airGive(p, 3, who);
}

/* seen with ioreg, for check.tool */
void com_chris1111_WiFiAirPortBrcm::airShow() {
    wab_air *a = air_;
    char text[512];
    UInt32 n = 0, around = 0;
    for (UInt32 i = 0; i < WAB_DIRECT_PEERS; i++) around += a->clock.peer[i].used;
    snprintf(text, sizeof(text), "%s, %u devices around, %s, meeting on %u, frames heard %u, own %u and %u, times taken over %u",
             a->clock.rest ? "resting" : "in use", around, memcmp(a->clock.order.top, a->mac, 6) ? "following" : "leading", a->clock.social, a->clock.received,
             a->clock.sent_sync, a->clock.sent_full, a->clock.followed);
    n = (UInt32)strlen(text);
    n += (UInt32)snprintf(text + n, sizeof(text) - n, ", we listen on");
    for (UInt32 i = 0; i < WAB_DIRECT_SLOTS; i++) n += (UInt32)snprintf(text + n, sizeof(text) - n, " %u", a->clock.channels[i].number);
    setProperty("AirLink", text);
    snprintf(text, sizeof(text), "in %u, out %u, dropped %u, repeated %u, strays %u, neighbours answered %u, waiting %u, "
             "not confirmed %u, sent again %u, given up %u, over 1484 bytes %u, largest %u, not taken %u, moves %u, slowest %u us", a->heard, a->sent, a->dropped,
             a->repeated, a->strays, a->answered, a->waiting + a->againCount, a->unheard, a->repeats, a->givenUp,
             a->large, a->largest, a->notTaken,
             a->moves, a->slowest);
    setProperty("AirLink packets", text);
    snprintf(text, sizeof(text), "%u announced (%u bytes), this computer's name %s, not taken %u, %s, frames given to macOS %u, too long %u",
             a->services.count, a->services.used, a->services.host_len ? "known" : "not known", a->services.refused,
             a->untold ? "macOS has not asked whether the link runs" : "macOS knows that the link runs",
             a->handed, a->tooLong);
    setProperty("AirLink services", text);
    if (a->found) {
        snprintf(text, sizeof(text), "%u records of others now, %u found so far, %u over, %u not understood; asked by a packet: %s; mode %u",
                 a->found->count, a->found->told, a->found->ended, a->found->refused, a->askedPacket ? "yes" : "no", a->mode);
        setProperty("AirLink found", text);
        static const char *const states[] = {"not looked at yet", "none", "there, given by macOS", "there, macOS gave it when we asked",
                                             "there, written by us"};
        snprintf(text, sizeof(text), "%s; asked %u times, last errors %d %d %d %d; devices made known %u times, %s (%d)", states[a->addressState],
                 a->addressAsked, a->addressErrors[0], a->addressErrors[1], a->addressErrors[2], a->addressErrors[3], a->lessons,
                 a->keeps ? "kept" : "not kept", a->keepError);
        setProperty("AirLink address", text);
    }
    text[0] = 0;
    n = 0;
    for (UInt32 i = 0; i < WAB_DIRECT_PEERS && n < sizeof(text) - 120; i++) {
        const wab_direct_peer &q = a->clock.peer[i];
        if (!q.used) continue;
        const bool known = !memcmp(a->known[i], q.mac, 6) && a->rates[i].count;
        int w = snprintf(text + n, sizeof(text) - n, "..%02x:%02x, %d dBm, %u Mb/s, listens on", q.mac[4], q.mac[5], q.rssi,
                         known ? a->rates[i].rate[a->rates[i].best].speed / 10 : 0);
        if (w < 0) break;
        n += (UInt32)w;
        for (UInt32 k = 0; k < WAB_DIRECT_SLOTS && n < sizeof(text) - 8; k++)
            n += (UInt32)snprintf(text + n, sizeof(text) - n, " %u", q.has_channels ? q.channels[k].number : 0);
        n += (UInt32)snprintf(text + n, sizeof(text) - n, "; ");
    }
    setProperty("AirLink devices", text);
    /* oldest first; "bad": a checksum that is not right */
    n = 0;
    a->told[0] = 0;
    const UInt32 last = a->noted, before = last < kNotes ? last : kNotes;
    for (UInt32 i = last - before; i != last && n < sizeof(a->told) - 48; i++) {
        const wab_air_note &e = a->notes[i % kNotes];
        const int w = snprintf(a->told + n, sizeof(a->told) - n, "%u.%03u %s %s %u>%u %u%s; ", e.when / 1000, e.when % 1000,
                               e.in ? "in" : "out", e.udp ? "udp" : "tcp", e.from, e.to, e.size, e.bad ? " bad" : "");
        if (w < 0) break;
        n += (UInt32)w;
    }
    setProperty("AirLink last packets", a->told);
    text[0] = 0;
    n = 0;
    for (UInt32 i = 0; i < a->askedCount && n < sizeof(text) - 40; i++) {
        const int w = snprintf(text + n, sizeof(text) - n, "%s%u x%u =%d; ", a->asked[i].get ? "" : "set ", a->asked[i].type,
                               a->asked[i].count, a->asked[i].result);
        if (w < 0) break;
        n += (UInt32)w;
    }
    setProperty("AirLink requests", text);
}
