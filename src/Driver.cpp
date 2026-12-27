/*
 * WiFiAirPortBrcm - see Driver.hpp.
 *
 * The driver takes the card without any other kext. macOS scans, connects and
 * asks for everything the Wi-Fi menu shows through wifiRequest() (Requests.cpp).
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOMapper.h>
#include <IOKit/IOPlatformExpert.h>
#include <pexpert/pexpert.h>
#include <sys/random.h>
#include <sys/kpi_mbuf.h>
#include <net/kpi_interface.h>
#include "Driver.hpp"
#include "Client.hpp"
#include "Legacy.hpp"
#include "Air.hpp"

#define WAB_LOG(format, ...) IOLog("WiFiAirPortBrcm: " format "\n", ##__VA_ARGS__)
#define super IO80211Controller
OSDefineMetaClassAndStructors(com_chris1111_WiFiAirPortBrcm, IO80211Controller)

/* one card at a time */
static com_chris1111_WiFiAirPortBrcm *volatile gDriver;

/* ------------------------------------------------ services for Glue.c and the engine */

struct DmaBlock {
    IOBufferMemoryDescriptor *memory;
    IODMACommand *command;
    void *address;
};
static const UInt32 kDmaBlocks = 96;
/* packets that wait for the card: a long queue only adds delay under load */
static const UInt32 kQueued = 256;
static DmaBlock gBlocks[kDmaBlocks];
static IOSimpleLock *gLock;

extern "C" {

void *wab_os_alloc(unsigned int size) { return IOMalloc(size); }
void wab_os_free(void *p, unsigned int size) { IOFree(p, size); }

u64 wab_os_ms(void) {
    uint64_t now, ns;
    clock_get_uptime(&now);
    absolutetime_to_nanoseconds(now, &ns);
    return ns / 1000000;
}

void wab_os_timer_arm(unsigned int ms) {
    if (gDriver) gDriver->armEngineTimer(ms);
}

/* The card takes 32-bit addresses only: anything else is refused here, never cut. */
void *wab_os_dma_alloc(unsigned int size, unsigned int align, u32 *bus) {
    DmaBlock *b = nullptr;
    for (UInt32 i = 0; i < kDmaBlocks && !b; i++)
        if (!gBlocks[i].memory) b = &gBlocks[i];
    if (!b || !size || !gDriver) return nullptr;

    mach_vm_address_t mask = 0xFFFFFFFFull & ~(mach_vm_address_t)(align - 1);
    b->memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous, size, mask);
    if (!b->memory) return nullptr;
    b->address = b->memory->getBytesNoCopy();

    IOMapper *mapper = IOMapper::copyMapperForDevice(gDriver->pci());
    b->command = IODMACommand::withSpecification(kIODMACommandOutputHost64, 32, 0,
        IODMACommand::kMapped, 0, align, mapper, nullptr);
    OSSafeReleaseNULL(mapper);
    if (b->address && b->command && b->command->setMemoryDescriptor(b->memory) == kIOReturnSuccess) {
        UInt64 offset = 0;
        IODMACommand::Segment64 segment = {};
        UInt32 count = 1;
        if (b->command->gen64IOVMSegments(&offset, &segment, &count) == kIOReturnSuccess && count == 1 &&
            segment.fLength >= size && !(segment.fIOVMAddr & (align - 1)) &&
            segment.fIOVMAddr + size <= 0x100000000ull) {
            bzero(b->address, size);
            *bus = (u32)segment.fIOVMAddr;
            return b->address;
        }
        b->command->clearMemoryDescriptor();
    }
    WAB_LOG("no usable memory for the card (%u bytes)", size);
    OSSafeReleaseNULL(b->command);
    OSSafeReleaseNULL(b->memory);
    b->address = nullptr;
    return nullptr;
}

void wab_os_dma_free(void *va) {
    for (UInt32 i = 0; va && i < kDmaBlocks; i++) {
        DmaBlock *b = &gBlocks[i];
        if (!b->memory || b->address != va) continue;
        b->command->clearMemoryDescriptor();
        OSSafeReleaseNULL(b->command);
        OSSafeReleaseNULL(b->memory);
        b->address = nullptr;
        return;
    }
}

u8 osl_readb(volatile u8 *r) { return *r; }
u16 osl_readw(volatile u16 *r) { return *r; }
u32 osl_readl(volatile u32 *r) { return *r; }
void osl_writeb(u8 v, volatile u8 *r) { *r = v; }
void osl_writew(u16 v, volatile u16 *r) { *r = v; }
void osl_writel(u32 v, volatile u32 *r) { *r = v; }

/* The engine always reads and writes 32 bits. The register at 0x80 moves the
 * main register window: a write to it must have arrived before the next access. */
u32 osl_pci_read_config(void *osh, unsigned int offset, unsigned int) {
    IOPCIDevice *pci = static_cast<IOPCIDevice *>(osh);
    u32 value = 0xFFFFFFFF;
    for (int i = 0; i < 10 && value == 0xFFFFFFFF; i++)
        value = offset < 0x100 ? pci->configRead32((UInt8)offset) : pci->extendedConfigRead32(offset);
    return value;
}

void osl_pci_write_config(void *osh, unsigned int offset, unsigned int size, unsigned int value) {
    IOPCIDevice *pci = static_cast<IOPCIDevice *>(osh);
    for (int i = 0; i < 10; i++) {
        if (offset < 0x100) pci->configWrite32((UInt8)offset, value);
        else pci->extendedConfigWrite32(offset, value);
        if (offset != 0x80 || osl_pci_read_config(osh, offset, size) == value) return;
    }
}

/* for engine-n/: its text, and a few register accesses our own interrupt must not come between */
void wab_os_log(const char *text) {
    UInt32 n = (UInt32)strlen(text);
    while (n && text[n - 1] == '\n') n--;
    IOLog("WiFiAirPortBrcm: %.*s\n", (int)n, text);
}
unsigned long wab_os_lock(void) { return gLock ? (unsigned long)IOSimpleLockLockDisableInterrupt(gLock) : 0; }
void wab_os_unlock(unsigned long state) { if (gLock) IOSimpleLockUnlockEnableInterrupt(gLock, (IOInterruptState)state); }

/* never called from the interrupt filter */
void osl_delay(unsigned int us) {
    if (us >= 1000) IOSleep((us + 999) / 1000);
    else IODelay(us);
}

void bcm4360_plat_fatal(void *plat) { static_cast<com_chris1111_WiFiAirPortBrcm *>(plat)->fatal(); }
void bcm4360_plat_rfkill(void *, bool off) { WAB_LOG("radio switch: %s", off ? "off" : "on"); }
void bcm4360_plat_trace(void *, const char *step) { WAB_LOG("%s", step); }
void bcm4360_plat_note(void *, const char *what, u32 value) { WAB_LOG("%s: 0x%08x", what, value); }
void bcm4360_plat_debug(void *, const char *, u32) {}

void wab_os_tx_done(wab_packet *p, const bcm4360_txstatus *ts) { if (gDriver) gDriver->transmitted(p, ts); }
void wab_os_tx_wake(u8 fifo) { if (gDriver) gDriver->queueHasRoom(fifo); }

void wab_link_os_send(const u8 *frame, u32 len, int entry, bool high) {
    if (gDriver) gDriver->sendFrame(frame, len, entry, high);
}
int wab_link_os_key(bool pairwise, u8 id, const u8 *addr, const u8 key[16]) {
    return gDriver ? gDriver->giveKey(pairwise, id, addr, key) : -1;
}
void wab_link_os_join(wab_link *l) { if (gDriver) gDriver->joinStart(l); }
void wab_link_os_aggregate(const wab_link *l, u16 first, u8 window) { if (gDriver) gDriver->aggregate(l, first, window); }
void wab_link_os_associated(const wab_link *l, u64 tsf, u8 dtim) { if (gDriver) gDriver->associated(l, tsf, dtim); }
void wab_link_os_left(void) { if (gDriver) gDriver->left(); }
void wab_link_os_random(u8 *p, u32 len) { read_random(p, len); }

} /* extern "C" */

/* ------------------------------------------------------------ life of the driver */

bool com_chris1111_WiFiAirPortBrcm::init(OSDictionary *properties) {
    if (!super::init(properties)) return false;
    pci_ = nullptr; map_ = nullptr; loop_ = nullptr; gate_ = nullptr;
    interrupt_ = nullptr; engineTimer_ = phaseTimer_ = linkTimer_ = nullptr;
    bzero(&hw_, sizeof(hw_));
    core_ = nullptr;
    up_ = false;
    interrupts_ = 0;
    fatal_ = asleep_ = opened_ = glue_ = false;
    phase_ = kWaiting;
    bzero(own_, sizeof(own_));
    step_ = probes_ = scans_ = asked_ = answers_ = beacons_ = refused_ = 0;
    scanning_ = scanAsked_ = away_ = wasConnected_ = false;
    powerOn_ = true;
    planCount_ = scanNameLength_ = 0;
    resultAt_ = joinResult_ = apElementsLength_ = 0;
    bzero(wantedBssid_, sizeof(wantedBssid_));
    bzero(linkEvent_, sizeof(linkEvent_));
    linkEvent_[0] = 1;
    list_ = static_cast<wab_list *>(IOMalloc(sizeof(wab_list)));
    link_ = static_cast<wab_link *>(IOMalloc(sizeof(wab_link)));
    if (link_) bzero(link_, sizeof(wab_link));
    interface_ = nullptr; queue_ = nullptr; media_ = nullptr; attachCall_ = nullptr;
    attaching_ = attached_ = enabled_ = wanted_ = stalled_ = full_ = false;
    shown_ = WAB_IDLE;
    nameLength_ = 0;
    bzero(key_, sizeof(key_));
    failures_ = passwordFailures_ = outstanding_ = connections_ = refusedCount_ = 0;
    packetsIn_ = packetsOut_ = packetsDropped_ = nextShow_ = 0;
    groupKeys_ = 0;
    pairKey_ = -1;
    bzero(country_, sizeof(country_));
    streams_ = 1;
    homeAt_ = toldAt_ = roamBy_ = look5At_ = roamNot_ = joinedAt_ = 0;
    told_ = looks5_ = roams_ = 0;
    bzero(lookedAt_, sizeof(lookedAt_));
    spared_ = departures_ = departuresHeard_ = 0;
    backTries_ = 0;
    backAgain_ = false;
    answered_ = heard_ = roaming_ = false;
    bands_ = 3;
    chip_ = 0x4360;
    older_ = false;
    bzero(narrowFor_, sizeof(narrowFor_));
    bzero(noWide_, sizeof(noWide_));
    wideSent_ = wideArrived_ = 0;
    wideLook_ = wideBad_ = 0;
    bzero(heardAt_, sizeof(heardAt_));
    leaving_ = again_ = false;
    waited_ = 0;
    history_ = nullptr;
    counts_ = nullptr;
    nextCount_ = ownLast_ = ownBefore_ = added_ = 0;
    given_ = givenBytes_ = givenBefore_ = bytesBefore_ = looks_ = 0;
    off_ = slept_ = rejoin_ = own_join_ = false;
    homeChannel_ = 0;
    wakeTries_ = 0;
    wokeAt_ = 0;
    airTimer_ = nullptr;
    air_ = nullptr;
    airWanted_ = true;
    UInt32 on = 1;
    if (PE_parse_boot_argn("wabair", &on, sizeof(on))) airWanted_ = on != 0;
    if (!airPrepare()) return false;
    if (!list_ || !link_) return false;
    wab_list_clear(list_);
    return true;
}

/* The boot argument wabrcm=0 leaves the card alone. */
IOService *com_chris1111_WiFiAirPortBrcm::probe(IOService *provider, SInt32 *score) {
    UInt32 on = 1;
    if (PE_parse_boot_argn("wabrcm", &on, sizeof(on)) && !on) return nullptr;
    return super::probe(provider, score);
}

bool com_chris1111_WiFiAirPortBrcm::start(IOService *provider) {
    if (!super::start(provider)) return false;
    if (!OSCompareAndSwapPtr(nullptr, this, (void *volatile *)&gDriver)) {
        super::stop(provider);
        return false;
    }
    pci_ = OSDynamicCast(IOPCIDevice, provider);
    if (pci_) pci_->retain();
    older_ = pci_ && wab_card_older(pci_->configRead16((UInt8)0x02));
    if (older_ && !gLock) gLock = IOSimpleLockAlloc();
    queue_ = getOutputQueue();
    attachCall_ = thread_call_allocate(attachNow, this);
    media_ = OSDictionary::withCapacity(1);
    IONetworkMedium *medium = IONetworkMedium::medium(kIOMediumIEEE80211Auto, 1300000000ull);
    if (medium) {
        if (media_) IONetworkMedium::addMedium(media_, medium);
        medium->release();
    }
    if (!IO80211APIUserClient::prepareList() || !com_chris1111_WiFiAirPortBrcm_Events::prepareList() || !pci_ || (older_ && !gLock) || !queue_ || !attachCall_ || !media_ || !publishMediumDictionary(media_) || !openCard() ||
        !createSources()) {
        releaseAll();
        super::stop(provider);
        return false;
    }

    /* before the card is started, so that the first power messages find nothing to stop;
     * IONetworkController has joined the power tree in its own start */
    static IOPMPowerState states[2] = {
        {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}
    };
    registerPowerDriver(this, states, 2);
    makeUsable();

    /* selected from the start, not only once connected: wifip2pd takes an interface for
     * Wi-Fi by its current medium (SIOCGIFMEDIA), looks once, and without one it keeps
     * airportd, and so the first automatic join, waiting for 60 seconds */
    setCurrentMedium(IONetworkMedium::getMediumWithType(media_, kIOMediumIEEE80211Auto));

    setProperty("Status", "waiting");
    phaseTimer_->setTimeoutMS(3000);
    registerService();
    return true;
}

/* macOS 11 to 13 leave out of System Information what they know (the name and the channel of the network, the country,
 * the version of the driver) unless the vendor is "Apple", which their own driver says for Apple's cards only */
const OSString *com_chris1111_WiFiAirPortBrcm::newVendorString() const {
    return OSString::withCString(wab::olderSystem() ? "Apple" : "Broadcom");
}

/* asked by IONetworkController when the interface is attached: start() has done it already */
IOReturn com_chris1111_WiFiAirPortBrcm::registerWithPolicyMaker(IOService *) { return kIOReturnSuccess; }

bool com_chris1111_WiFiAirPortBrcm::createWorkLoop() {
    if (!loop_) loop_ = IOWorkLoop::workLoop();
    return loop_ != nullptr;
}

bool com_chris1111_WiFiAirPortBrcm::openCard() {
    if (!pci_->open(this)) {
        WAB_LOG("another driver holds the card");
        return false;
    }
    opened_ = true;

    map_ = pci_->mapDeviceMemoryWithRegister(0x10, kIOMapInhibitCache);
    if (!map_ || map_->getLength() < 0x4000) {
        WAB_LOG("the registers of the card cannot be mapped");
        return false;
    }
    UInt8 *bar = reinterpret_cast<UInt8 *>(map_->getVirtualAddress());
    hw_.bar0 = hw_.d11 = bar;
    hw_.wrap = bar + 0x1000;
    hw_.pcie = bar + 0x2000;
    hw_.cc = bar + 0x3000;
    hw_.pdev = pci_;
    return powerCard();
}

/* Full power, memory window and bus master on: at the start and after every sleep. */
bool com_chris1111_WiFiAirPortBrcm::powerCard() {
    UInt8 pm = 0;
    if (pci_->findPCICapability(0x01, &pm) && pm && (pci_->configRead16((UInt8)(pm + 4)) & 3)) {
        pci_->configWrite16((UInt8)(pm + 4), pci_->configRead16((UInt8)(pm + 4)) & ~3);
        IOSleep(10);
    }
    pci_->configWrite16((UInt8)0x04, pci_->configRead16((UInt8)0x04) | 0x0006);
    for (int i = 0; i < 25; i++) {
        if (osl_readl(reinterpret_cast<volatile u32 *>(hw_.cc)) != 0xFFFFFFFF) return true;
        IOSleep(20);
    }
    WAB_LOG("the card does not answer");
    return false;
}

bool com_chris1111_WiFiAirPortBrcm::createSources() {
    gate_ = IOCommandGate::commandGate(this);
    engineTimer_ = IOTimerEventSource::timerEventSource(this, engineTick);
    phaseTimer_ = IOTimerEventSource::timerEventSource(this, phaseTick);
    linkTimer_ = IOTimerEventSource::timerEventSource(this, linkTick);
    airTimer_ = IOTimerEventSource::timerEventSource(this, airTick);

    /* the message interrupt if there is one, else the line */
    int index = -1, type = 0;
    for (int i = 0; pci_->getInterruptType(i, &type) == kIOReturnSuccess; i++) {
        if (type & 0x00010000 /* kIOInterruptTypePCIMessaged */) { index = i; break; }
        if (index < 0) index = i;
    }
    if (index >= 0)
        interrupt_ = IOFilterInterruptEventSource::filterInterruptEventSource(this, interruptAction,
                                                                              interruptFilter, pci_, index);
    if (!gate_ || !engineTimer_ || !phaseTimer_ || !linkTimer_ || !airTimer_ || !interrupt_) {
        WAB_LOG("no interrupt or timer");
        return false;
    }
    if (loop_->addEventSource(airTimer_) != kIOReturnSuccess) return false;
    air_->timer = airTimer_;
    return loop_->addEventSource(gate_) == kIOReturnSuccess &&
           loop_->addEventSource(engineTimer_) == kIOReturnSuccess &&
           loop_->addEventSource(phaseTimer_) == kIOReturnSuccess &&
           loop_->addEventSource(linkTimer_) == kIOReturnSuccess &&
           loop_->addEventSource(interrupt_) == kIOReturnSuccess;
}

void com_chris1111_WiFiAirPortBrcm::stop(IOService *provider) {
    if (gate_) gate_->runAction(sleepGated, (void *)1);
    airEnd();
    if (attachCall_ && thread_call_cancel(attachCall_)) attaching_ = false;
    while (attaching_) IOSleep(1);
    counts_ = nullptr;
    if (interface_) {
        detachInterface(interface_, true);
        OSSafeReleaseNULL(interface_);
    }
    releaseAll();
    super::stop(provider);
}

void com_chris1111_WiFiAirPortBrcm::releaseAll() {
    if (loop_) {
        if (interrupt_) { interrupt_->disable(); loop_->removeEventSource(interrupt_); }
        if (engineTimer_) { engineTimer_->cancelTimeout(); loop_->removeEventSource(engineTimer_); }
        if (phaseTimer_) { phaseTimer_->cancelTimeout(); loop_->removeEventSource(phaseTimer_); }
        if (linkTimer_) { linkTimer_->cancelTimeout(); loop_->removeEventSource(linkTimer_); }
        if (air_) air_->timer = nullptr;
        if (airTimer_) { airTimer_->cancelTimeout(); loop_->removeEventSource(airTimer_); }
        if (gate_) loop_->removeEventSource(gate_);
    }
    OSSafeReleaseNULL(interrupt_);
    OSSafeReleaseNULL(engineTimer_);
    OSSafeReleaseNULL(phaseTimer_);
    OSSafeReleaseNULL(linkTimer_);
    OSSafeReleaseNULL(airTimer_);
    OSSafeReleaseNULL(gate_);
    if (attachCall_) thread_call_free(attachCall_);
    attachCall_ = nullptr;
    OSSafeReleaseNULL(map_);
    if (opened_) pci_->close(this);
    opened_ = false;
    if (gDriver == this && gLock) { IOSimpleLockFree(gLock); gLock = nullptr; }
    OSCompareAndSwapPtr(this, nullptr, (void *volatile *)&gDriver);
}

void com_chris1111_WiFiAirPortBrcm::free() {
    airFree();
    if (list_) IOFree(list_, sizeof(wab_list));
    list_ = nullptr;
    if (link_) { bzero(link_, sizeof(wab_link)); IOFree(link_, sizeof(wab_link)); }
    link_ = nullptr;
    bzero(key_, sizeof(key_));
    OSSafeReleaseNULL(media_);
    OSSafeReleaseNULL(history_);
    OSSafeReleaseNULL(loop_);
    OSSafeReleaseNULL(pci_);
    super::free();
}

/* The card loses its power in sleep, and with it its microcode and every setting. It is stopped
 * completely before and started as after switching the machine on. The start is done here, so that
 * airportd's first questions after waking wait for it instead of finding no card. */
IOReturn com_chris1111_WiFiAirPortBrcm::setPowerState(unsigned long state, IOService *) {
    if (gate_) gate_->runAction(state ? wakeGated : sleepGated);
    return kIOPMAckImplied;
}

void com_chris1111_WiFiAirPortBrcm::systemWillShutdown(IOOptionBits specifier) {
    if (gate_) gate_->runAction(sleepGated, (void *)1);
    super::systemWillShutdown(specifier);
}

/* last: the machine goes off or the driver ends, nothing starts the card again.
 * From here on the card does not write to memory any more. */
IOReturn com_chris1111_WiFiAirPortBrcm::sleepGated(OSObject *owner, void *last, void *, void *, void *) {
    com_chris1111_WiFiAirPortBrcm *me = static_cast<com_chris1111_WiFiAirPortBrcm *>(owner);
    me->asleep_ = true;
    if (last) me->off_ = true;
    /* the first start has not come yet: it waits for the end of sleep by itself */
    if (me->phase_ == kWaiting && !me->slept_) return kIOReturnSuccess;
    if (me->phase_ == kRunning) {
        me->rejoin_ = me->wanted_ && me->wasConnected_;
        me->homeChannel_ = me->link_->ap.channel;
        me->shutdown();
        me->remember("stopped for sleep");
        me->setProperty("Status", last ? "stopped" : "asleep");
    } else if (me->phase_ == kWaiting) {
        /* asleep again between two attempts to start the card */
        me->phaseTimer_->cancelTimeout();
        me->phase_ = kStopped;
    }
    me->slept_ = true;
    return kIOReturnSuccess;
}

IOReturn com_chris1111_WiFiAirPortBrcm::wakeGated(OSObject *owner, void *, void *, void *, void *) {
    com_chris1111_WiFiAirPortBrcm *me = static_cast<com_chris1111_WiFiAirPortBrcm *>(owner);
    if (me->off_) return kIOReturnSuccess;
    me->asleep_ = false;
    if (!me->slept_ || (me->phase_ != kStopped && me->phase_ != kDone)) return kIOReturnSuccess;

    /* The clock of the list stands still in sleep: what was heard before would pass for new. */
    wab_list_clear(me->list_);
    bzero(me->lookedAt_, sizeof(me->lookedAt_));
    me->resultAt_ = 0;
    me->fatal_ = false;
    me->pairKey_ = -1;
    me->groupKeys_ = 0;
    me->failures_ = me->passwordFailures_ = me->refusedCount_ = me->waited_ = me->probes_ = 0;
    me->away_ = me->leaving_ = me->again_ = me->roaming_ = false;
    me->told_ = 0;
    me->wakeTries_ = 0;
    me->wokeAt_ = wab_os_ms();
    me->phase_ = kWaiting;
    me->nextPhase();
    return kIOReturnSuccess;
}

/* --------------------------------------------------------------- interrupt, timers */

bool com_chris1111_WiFiAirPortBrcm::interruptFilter(OSObject *owner, IOFilterInterruptEventSource *) {
    com_chris1111_WiFiAirPortBrcm *me = static_cast<com_chris1111_WiFiAirPortBrcm *>(owner);
    if (!me->up_ || !wab_card_isr(me->core_)) return false;
    me->interrupts_++;
    return true;
}

void com_chris1111_WiFiAirPortBrcm::interruptAction(OSObject *owner, IOInterruptEventSource *, int) {
    static_cast<com_chris1111_WiFiAirPortBrcm *>(owner)->service();
}

void com_chris1111_WiFiAirPortBrcm::engineTick(OSObject *owner, IOTimerEventSource *) {
    com_chris1111_WiFiAirPortBrcm *me = static_cast<com_chris1111_WiFiAirPortBrcm *>(owner);
    if (!me->core_) return;
    wab_timers_run();
    if (me->fatal_) me->finish("hardware error");
}

void com_chris1111_WiFiAirPortBrcm::phaseTick(OSObject *owner, IOTimerEventSource *) {
    static_cast<com_chris1111_WiFiAirPortBrcm *>(owner)->nextPhase();
}

/* The engine leaves the card's interrupts masked until it returns false here. */
void com_chris1111_WiFiAirPortBrcm::service() {
    UInt32 turns = 0;
    while (up_ && !fatal_) {
        bool more = wab_card_dpc(core_, 64);
        received();
        if (backAgain_) {
            backAgain_ = false;
            backTries_++;
            if (up_ && link_->state == WAB_CONNECTED && !away_ && !leaving_) sendNull(false);
        }
        wakeQueue();
        if (!more) break;
        /* the card goes on receiving meanwhile: a rest only when there is no end to it */
        if (++turns % 8 == 0) IOSleep(1);
    }
    if (fatal_) finish("hardware error");
}

/* ------------------------------------------------------------------------- scanning */

/* 20 MHz channels. On 12, 13 and the radar channels (52 to 144) a station may only
 * listen until it hears a network, so nothing is sent there. */
struct Channel { UInt8 number; bool ask; };
static const Channel kChannels[] = {
    {1, true}, {2, true}, {3, true}, {4, true}, {5, true}, {6, true}, {7, true}, {8, true},
    {9, true}, {10, true}, {11, true}, {12, false}, {13, false},
    {36, true}, {40, true}, {44, true}, {48, true},
    {52, false}, {56, false}, {60, false}, {64, false},
    {100, false}, {104, false}, {108, false}, {112, false}, {116, false}, {120, false},
    {124, false}, {128, false}, {132, false}, {136, false}, {140, false}, {144, false},
    {149, true}, {153, true}, {157, true}, {161, true}, {165, true}
};
static const UInt32 kChannelCount = sizeof(kChannels) / sizeof(kChannels[0]);
static const UInt32 kLowChannels = 13;              /* those of the 2.4 GHz band come first */
static const UInt32 kProbes = 2, kProbeMs = 35;     /* asking: two requests, 35 ms after each */
static const UInt32 kListenMs = 110;                /* listening: a little over one beacon interval */

/* the engine's number of a 20 MHz channel */
/* until a country is known the card may not send in the upper band: it listens there */
bool com_chris1111_WiFiAirPortBrcm::visitAsActive(UInt32 index, bool countryKnown) {
    return kChannels[index].ask && (countryKnown || kChannels[index].number <= 11);
}

bool com_chris1111_WiFiAirPortBrcm::mayAsk(UInt8 number, bool countryKnown) {
    for (UInt32 i = 0; i < kChannelCount; i++)
        if (kChannels[i].number == number) return visitAsActive(i, countryKnown);
    return false;
}

static UInt16 chanspec(UInt8 channel) { return (channel > 14 ? 0xD000 : 0x1000) | channel; }

/* every channel at 20 MHz, then the wider ones it is a part of */
bool com_chris1111_WiFiAirPortBrcm::channelAt(UInt32 index, UInt8 &number, UInt32 &flags) {
    if (!(bands_ & 2) && index >= kLowChannels) return false;      /* a card for 2.4 GHz only */
    if (index < kChannelCount) {
        number = kChannels[index].number;
        flags = wab_channel_flags(number > 14, 20);
    } else {
        const UInt32 high = kChannelCount - 13, wide = index - kChannelCount;
        if (wide >= (older_ ? 1u : 2u) * (high - 1)) return false;     /* 165 stands alone */
        number = kChannels[13 + wide % (high - 1)].number;
        flags = wab_channel_flags(true, wide < high - 1 ? 40 : 80);
        UInt8 place = (UInt8)((number - (number >= 149 ? 149 : 36)) / 4);
        if (wide < high - 1 && !(place & 1)) flags |= 0x200;    /* the other half is above */
    }
    flags |= number >= 52 && number <= 144 ? 0x100 : 0x80;
    return true;
}

void com_chris1111_WiFiAirPortBrcm::nextPhase() {
    if (phase_ == kRunning) {
        if (scanning_) scanNext();
        else if (wanted_ && link_->state == WAB_IDLE) {
            if (again_) { again_ = false; tryJoin(); }
            else beginScan(nullptr, 0);
        }
        return;
    }
    if (phase_ != kWaiting) return;
    if (off_) return;
    if (asleep_) { phaseTimer_->setTimeoutMS(3000); return; }
    if (!bringUp()) {
        /* after sleep the card gets a few more chances */
        if (slept_ && ++wakeTries_ < 5) {
            phase_ = kWaiting;
            fatal_ = false;
            phaseTimer_->setTimeoutMS(1000);
        }
        return;
    }
    phase_ = kRunning;
    if (!attached_ && !attaching_) {
        attaching_ = true;
        thread_call_enter(attachCall_);
    }
    linkTimer_->setTimeoutMS(50);
    if (!slept_) { beginScan(nullptr, 0); return; }

    slept_ = false;
    char line[64];
    snprintf(line, sizeof(line), "awake, card started in %llu ms", wab_os_ms() - wokeAt_);
    remember(line);
    WAB_LOG("%s", line);
    if (rejoin_ && powerOn_) {
        /* back to the network of before, first where it was */
        wanted_ = wasConnected_ = own_join_ = true;
        beginScan(&homeChannel_, homeChannel_ ? 1 : 0);
    } else {
        beginScan(nullptr, 0);
    }
    rejoin_ = false;
    char text[128];
    setProperty("Status", statusText(text, sizeof(text)));
}

bool com_chris1111_WiFiAirPortBrcm::bringUp() {
    setProperty("Status", "starting");
    if (!powerCard()) { finish("the card does not answer"); return false; }
    /* the retry timeout of the card has to be off */
    UInt32 value = pci_->configRead32((UInt8)0x40);
    if (value & 0xFF00) pci_->configWrite32((UInt8)0x40, value & ~0xFF00);

    glue_ = true;
    if (!older_ && !wab_data_start()) { finish("Broadcom data missing or damaged"); return false; }
    if (!wab_packets_start()) { finish("no memory for the card"); return false; }

    int error = 0;
    bcm4360_core *core = wab_card_attach(&hw_, pci_, pci_->configRead16((UInt8)0x00), pci_->configRead16((UInt8)0x02),
                                         pci_->configRead16((UInt8)0x2C), pci_->configRead16((UInt8)0x2E), this, &error);
    if (!core) {
        WAB_LOG("attach failed (%d)", error);
        finish("attach failed");
        return false;
    }
    core_ = core;
    bcm4360_core_info info;
    wab_card_get_info(core_, &info);
    char text[32];
    /* the newer numbers of Broadcom are decimal */
    snprintf(text, sizeof(text), info.chip_id > 0x9999 ? "BCM%u rev %u" : "BCM%x rev %u", info.chip_id, info.chip_rev);
    setProperty("Chip", text);
    chip_ = info.chip_id;
    snprintf(text, sizeof(text), "%04x:%04x", info.boardvendor, info.boardtype);
    setProperty("Board", text);
    info.ccode[3] = 0;
    setProperty("Country in the card", info.ccode);
    bands_ = info.bands & 3 ? info.bands & 3 : 3;
    publish("Bands", bands_);
    UInt8 both = info.txchain & info.rxchain;
    streams_ = (UInt8)((both & 1) + ((both >> 1) & 1) + ((both >> 2) & 1));
    if (!streams_) streams_ = 1;
    publish("Antennas", streams_);
    WAB_LOG("attached, board %s", text);

    interrupt_->enable();
    error = wab_card_up(core_, chanspec(kChannels[0].number));
    if (error || fatal_) {
        WAB_LOG("start failed (%d)", error);
        finish("start failed");
        return false;
    }
    /* with the radio switched off the engine stays down without an error */
    if (wab_card_rfkill_poll(core_)) {
        finish("the radio is switched off by the machine");
        return false;
    }
    up_ = true;
    wab_card_intrson(core_);
    wab_card_set_macaddr(core_, info.etheraddr);
    memcpy(own_, info.etheraddr, sizeof(own_));
    /* the limits found before sleep are set again; they take effect with a change of the channel */
    if (country_[0]) {
        if (wab_card_set_country(core_, country_)) {
            bzero(country_, sizeof(country_));
        } else {
            wab_card_set_chanspec(core_, chanspec(1));
            wab_card_set_chanspec(core_, chanspec(6));
        }
    }
    WAB_LOG("started");
    return true;
}

/* every one of these channels was listened to in the last half minute */
bool com_chris1111_WiFiAirPortBrcm::heardLately(const UInt8 *channels, UInt32 count) const {
    static_assert(sizeof(lookedAt_) / sizeof(lookedAt_[0]) >= kChannelCount, "one for each channel");
    UInt64 now = wab_os_ms();
    for (UInt32 i = 0; i < (bands_ & 2 ? kChannelCount : kLowChannels); i++) {
        bool in = !count;
        for (UInt32 k = 0; k < count && !in; k++) in = channels[k] == kChannels[i].number;
        if (in && (!lookedAt_[i] || now - lookedAt_[i] > 30000)) return false;
    }
    return true;
}

/* channels: numbers of the table above, or none for all of them */
bool com_chris1111_WiFiAirPortBrcm::beginScan(const UInt8 *channels, UInt32 count) {
    if (!up_ || !powerOn_ || scanning_) return false;
    planCount_ = 0;
    for (UInt32 i = 0; i < (bands_ & 2 ? kChannelCount : kLowChannels); i++) {
        bool in = !count;
        for (UInt32 k = 0; k < count && !in; k++) in = channels[k] == kChannels[i].number;
        if (in) plan_[planCount_++] = (UInt8)i;
    }
    if (!planCount_) return false;
    airHome();
    if (wanted_ && !scanNameLength_) {          /* a hidden network has to be called by its name */
        scanNameLength_ = nameLength_;
        memcpy(scanName_, name_, nameLength_);
    }
    scanning_ = true;
    step_ = probes_ = 0;
    refused_ = 0;
    wab_list_next(list_, wab_os_ms(), 60000);
    wab_card_set_filter(core_, BCM4360_FILTER_BEACONS | BCM4360_FILTER_PROBE_RESP);
    wab_card_set_scanning(core_, true);
    phaseTimer_->setTimeoutMS(1);
    return true;
}

/* While connected the card visits one channel at a time and is back on the channel
 * of the access point in between, which keeps our packets meanwhile. */
void com_chris1111_WiFiAirPortBrcm::scanNext() {
    if (!up_) return;
    bool connected = link_->state == WAB_CONNECTED;
    if (link_->state != WAB_IDLE && !connected) { endScan(); return; }
    if (probes_) {
        sendProbe();
    } else if (away_) {
        goHome();
        phaseTimer_->setTimeoutMS(downloading() ? 150 : 70);
    } else {
        if (step_ >= planCount_) { endScan(); return; }
        const Channel &next = kChannels[plan_[step_]];
        lookedAt_[plan_[step_]] = wab_os_ms();
        if (connected && next.number != link_->ap.channel) {
            /* what was given to the card goes out before it leaves the channel */
            if (!mayLeave()) { phaseTimer_->setTimeoutMS(1); return; }
            away_ = true;
            leaving_ = false;
        }
        if ((!connected || away_) && wab_card_set_chanspec(core_, chanspec(next.number))) {
            refused_++;
            step_++;
            phaseTimer_->setTimeoutMS(1);
        } else if (visitAsActive(plan_[step_], country_[0] != 0)) {
            probes_ = connected ? 1 : kProbes;
            sendProbe();
        } else {
            step_++;
            phaseTimer_->setTimeoutMS(kListenMs);
        }
    }
    if (fatal_) finish("hardware error");
}

/* Called every millisecond until it says yes. The access point has to know that the card leaves, or it goes on
 * sending: those frames are lost, and it takes the connection for a bad one and slows down. So its confirmation
 * is waited for, and then the moment it needs for what was already on its way out. */
bool com_chris1111_WiFiAirPortBrcm::mayLeave() {
    const UInt64 now = wab_os_ms();
    leaving_ = true;
    if (!told_ && outstanding_ && waited_++ < 25) return false;
    if (!told_ || (told_ < 3 && ((answered_ && !heard_) || (!answered_ && now - toldAt_ >= 8)))) {
        told_++;
        toldAt_ = now;
        answered_ = heard_ = false;
        sendNull(true);
        return false;
    }
    if (now - toldAt_ < (answered_ ? 3 : 8)) return false;
    departures_++;
    departuresHeard_ += answered_ && heard_;
    told_ = 0;
    waited_ = 0;
    leaving_ = false;
    return true;
}

/* the access point is told on its own channel */
void com_chris1111_WiFiAirPortBrcm::leaveNetwork() {
    airHome();
    wab_link_stop(link_);
}

void com_chris1111_WiFiAirPortBrcm::goHome() {
    leaving_ = false;
    waited_ = 0;
    if (!away_) {
        if (told_ && link_->state == WAB_CONNECTED) sendNull(false);    /* it did not leave after all */
        told_ = 0;
        wakeQueue();
        return;
    }
    told_ = 0;
    away_ = false;
    homeAt_ = wab_os_ms();
    if (link_->state != WAB_CONNECTED) { wab_card_slot_end(core_); return; }
    wab_card_set_chanspec(core_, wab_link_chanspec(link_));
    backTries_ = 0;
    sendNull(false);
    wakeQueue();
}

/* tells the access point whether to keep our packets */
void com_chris1111_WiFiAirPortBrcm::sendNull(bool sleeping) {
    UInt8 f[24] = {};
    f[0] = 0x48;
    f[1] = sleeping ? 0x11 : 0x01;
    memcpy(f + 4, link_->ap.bssid, 6);
    memcpy(f + 10, own_, 6);
    memcpy(f + 16, link_->ap.bssid, 6);
    sendFrame(f, sizeof(f), -1, link_->ap.high);
}

void com_chris1111_WiFiAirPortBrcm::sendProbe() {
    UInt8 channel = kChannels[plan_[step_]].number;
    bool high = channel > 14;
    /* the last request of a channel carries the name asked for: hidden networks answer to it only */
    bool named = scanNameLength_ && probes_ == 1;
    if (void *packet = osl_pktget(nullptr, WAB_PROBE_MAX)) {
        osl_pktsetlen(nullptr, packet, wab_probe_request(osl_pktdata(nullptr, packet), own_, channel, high,
                                                         scanName_, named ? scanNameLength_ : 0));
        bcm4360_txparams how = {};
        how.fifo = 3;                       /* the queue of management frames */
        how.nrates = 1;
        how.rates[0].rate = high ? 12 : 2;  /* 6 or 1 Mb/s */
        how.rates[0].nss = 1;
        how.rates[0].tries = 1;
        how.no_ack = 1;                     /* to everybody: nobody confirms it */
        how.seq_by_hw = 1;
        if (wab_card_tx(core_, packet, &how) < 0) osl_pktfree(nullptr, packet, false);
        else asked_++;
    }
    if (!--probes_) step_++;
    phaseTimer_->setTimeoutMS(kProbeMs);
}

/* also the way to give a scan up: airportd gets what was heard until now */
void com_chris1111_WiFiAirPortBrcm::endScan() {
    if (!scanning_) return;
    phaseTimer_->cancelTimeout();
    probes_ = 0;
    goHome();
    wab_card_set_scanning(core_, false);
    wab_card_set_filter(core_, 0);
    scanning_ = false;
    scanNameLength_ = 0;
    scans_++;
    wab_list_sort(list_);
    resultAt_ = 0;
    UInt32 high = 0;
    for (UInt32 i = 0; i < list_->count; i++) high += list_->entry[i].high;
    publish("Networks 2.4 GHz", list_->count - high);
    publish("Networks 5 GHz", high);
    if (scanAsked_) {
        scanAsked_ = false;
        UInt32 status = 0;
        announce(wab::kMsgScanDone, &status, sizeof(status));
    }
    if (link_->state == WAB_IDLE) applyCountry();
    publishCounters();
    if (wanted_ && link_->state == WAB_IDLE) tryJoin();
    /* what this look or one of macOS found is used soon, not in the middle of its answer */
    else if (look5At_ && better()) look5At_ = wab_os_ms() + 500;
}

/* The country stored in Apple's cards ("X2") lets them only listen in the 5 GHz band.
 * The access points say in which country they are: its limits are then used. */
void com_chris1111_WiFiAirPortBrcm::applyCountry() {
    char heard[3];
    UInt32 votes = wab_list_country(list_, heard);
    if (!votes || (country_[0] == heard[0] && country_[1] == heard[1]) || (country_[0] && votes < 3)) return;
    if (wab_card_set_country(core_, heard)) {
        WAB_LOG("no limits known for the country %s", heard);
        return;
    }
    memcpy(country_, heard, sizeof(country_));
    setProperty("Country in use", country_);
    WAB_LOG("country %s", country_);
    if (wab::olderSystem()) announce(wab::kMsgCountryChanged);
    /* the limits take effect with the next change of the channel */
    wab_card_set_chanspec(core_, chanspec(1));
    wab_card_set_chanspec(core_, chanspec(6));
}

/* the last events of the connection, with the seconds since the system started */
void com_chris1111_WiFiAirPortBrcm::remember(const char *what) {
    char text[160];
    UInt64 now = wab_os_ms();
    snprintf(text, sizeof(text), "%llu.%03llu s: %s", now / 1000, now % 1000, what);
    OSArray *next = OSArray::withCapacity(16);
    OSString *line = OSString::withCString(text);
    if (next && line) {
        UInt32 count = history_ ? history_->getCount() : 0;
        for (UInt32 i = count > 15 ? count - 15 : 0; i < count; i++) next->setObject(history_->getObject(i));
        next->setObject(line);
        OSSafeReleaseNULL(history_);
        history_ = next;
        next = nullptr;
        setProperty("Connection history", history_);
    }
    OSSafeReleaseNULL(next);
    OSSafeReleaseNULL(line);
}

void com_chris1111_WiFiAirPortBrcm::publishCounters() {
    publish("Scans", scans_);
    publish("Channels refused", refused_);
    publish("Interrupts", interrupts_);
    publish("Beacons and answers", beacons_);
    publish("Requests given to the card", asked_);
    publish("Requests sent by the card", wab_tx_sent);
    publish("Requests lost", wab_tx_lost);
    publish("Answers addressed to this card", answers_);
    publish("Packets in use", wab_packets_used());
    publish("Connections", connections_);
    publish("Network packets in", packetsIn_);
    publish("Network packets out", packetsOut_);
    publish("Scans spared", spared_);
    publish("Channel left", departures_);
    publish("Channel left, network told", departuresHeard_);
    publish("Frames that never came", wab_link_missed(link_));
    publish("Frames with several packets", link_->dropped_joined);
    publish("Network packets dropped", packetsDropped_);
    publish("Aggregates sent", link_->aggregates);
    publish("Frames received in aggregates", link_->received_agg);
    publish("Frames refused: repeated", link_->dropped_replay);
    publish("Frames refused: not encrypted", link_->dropped_plain);
    publish("Data received at old rates", heardAt_[0]);
    publish("Data received at 20 MHz", heardAt_[1]);
    publish("Data received at 40 or 80 MHz", heardAt_[2]);
    publish("Frames refused: not decrypted", link_->dropped_crypto);
    char text[128];
    setProperty("Status", statusText(text, sizeof(text)));
}

void com_chris1111_WiFiAirPortBrcm::received() {
    bool given = false;
    while (wab_packet *p = wab_rx_take()) {
        const UInt8 *d = osl_pktdata(nullptr, p);
        UInt32 length = osl_pktlen(nullptr, p);
        if (airTake(d, length, &p->rx)) {
            osl_pktfree(nullptr, p, false);
            continue;
        }
        if (link_->state == WAB_CONNECTED && length >= 24 && (d[0] & 0x0C) == 8 && !(d[4] & 1))
            heardAt_[!p->rx.enc ? 0 : p->rx.bw ? 2 : 1]++;
        /* on a wide channel the card names its middle: ours is one of its parts */
        if ((p->rx.chanspec & 0x3800) != 0x1000)
            p->rx.chanspec = chanspec(link_->ap.channel ? link_->ap.channel : (UInt8)p->rx.chanspec);
        if ((scanning_ || link_->state != WAB_IDLE) && wab_list_frame(list_, d, length, &p->rx, wab_os_ms())) {
            beacons_++;
            if (d[0] == 0x50 && !memcmp(d + 4, own_, 6)) answers_++;
        }
        p->next = nullptr;
        if (link_->state == WAB_IDLE) {
            osl_pktfree(nullptr, p, false);
            continue;
        }
        given = true;
        deliver(wab_link_order(link_, p, wab_os_ms()));
    }
    if (given && interface_) interface_->flushInputQueue();
    if (link_->state != shown_) linkChanged();
}

/* frames in their order: into the connection, and what is in them to the system */
void com_chris1111_WiFiAirPortBrcm::deliver(wab_packet *chain) {
    while (wab_packet *p = chain) {
        chain = p->next;
        p->next = nullptr;
        UInt8 *packet;
        UInt32 size;
        if (link_->state != WAB_IDLE &&
            wab_link_frame(link_, osl_pktdata(nullptr, p), osl_pktlen(nullptr, p), &p->rx, wab_os_ms(), &packet, &size) &&
            enabled_ && interface_) {
            mbuf_t m = size >= 14 && size <= 1518 ? allocatePacket(size) : nullptr;
            if (m && mbuf_copyback(m, 0, size, packet, MBUF_DONTWAIT) == 0) {
                interface_->inputPacket(m, size, IONetworkInterface::kInputOptionQueuePacket);
                packetsIn_++;
                if (counts_) counts_->inputPackets++;
                given_++;
                givenBytes_ += size;
            } else {
                if (m) freePacket(m);
                packetsDropped_++;
            }
        }
        osl_pktfree(nullptr, p, false);
    }
}

/* ---------------------------------------------------------------------- connection */

const char *com_chris1111_WiFiAirPortBrcm::statusText(char *text, UInt32 size) {
    switch (link_->state) {
    case WAB_CONNECTED:
        snprintf(text, size, "connected, 802.11%s, channel %u, %u MHz, %d dBm, sending at %u Mb/s, receiving at %u Mb/s",
                 link_->vht ? "ac" : link_->ht ? "n" : link_->ap.high ? "a" : "g", link_->ap.channel, link_->width,
                 link_->ap.signal, link_->rates.rate[link_->rates.best].speed / 10, link_->heard_speed / 10);
        break;
    case WAB_IDLE:
        if (link_->end == WAB_END_NONE || link_->end == WAB_END_ASKED)
            snprintf(text, size, "%s", !powerOn_ ? "switched off in the menu" : wanted_ ? "looking for the network" :
                     list_->count ? "not connected" : "not connected, nothing heard");
        else
            snprintf(text, size, "%s%s (code %u)", wab_link_end_text(link_->end), wanted_ ? ", trying again" : "",
                     link_->code);
        break;
    default:
        snprintf(text, size, "connecting");
    }
    return text;
}

static const SInt32 kGood5 = -68;                   /* dBm: from here on 5 GHz is the faster band by far */
static const UInt8 kUpper[] = {36, 40, 44, 48, 149, 153, 157, 161, 165};

/* The best access point of the network asked for, among those heard in the last minute. The upper band wins when
 * it is well received, even over the one macOS names: at that moment it has often heard the lower band only.
 * Those that did not work this time are left out. */
void com_chris1111_WiFiAirPortBrcm::tryJoin() {
    if (!wanted_ || !up_ || link_->state != WAB_IDLE) return;
    static const UInt8 any[6] = {};
    bool chosen = memcmp(wantedBssid_, any, 6) != 0;
    const wab_network *best = nullptr;
    SInt32 bestValue = -1000;
    UInt64 now = wab_os_ms();
    for (UInt32 i = 0; i < list_->count; i++) {
        const wab_network *n = &list_->entry[i];
        if (n->ssid_len != nameLength_ || memcmp(n->ssid, name_, nameLength_) || now - n->heard > 60000) continue;
        SInt32 value = n->signal ? n->signal : -95;
        if (n->high) value += value >= kGood5 ? 60 : 10;
        if (n->high && !country_[0]) value -= 200;      /* the card may not send there yet */
        if (chosen && !memcmp(wantedBssid_, n->bssid, 6)) value += n->high ? 300 : 12;
        bool failed = false;
        for (UInt32 k = 0; k < refusedCount_; k++) failed |= !memcmp(refusedBy_[k].bssid, n->bssid, 6);
        if (!failed && value > bestValue) { bestValue = value; best = n; }
    }
    if (!best) {
        /* not there, or none left to try */
        if (refusedCount_ || ++failures_ >= 2) {
            wanted_ = wasConnected_ && failures_ < 6;
            joinResult(link_->end == WAB_END_UNSUPPORTED ? wab::kJoinDenied : wab::kJoinTimeout);
            refusedCount_ = 0;
        }
        /* after sleep only the old channel was looked at: the others follow at once */
        const bool soon = !wasConnected_ || (own_join_ && failures_ == 1);
        if (wanted_ && !scanning_) phaseTimer_->setTimeoutMS(soon ? 1 : 3000);
        return;
    }
    apElementsLength_ = list_->ie_len[best->slot];
    memcpy(apElements_, list_->ie[best->slot], apElementsLength_);
    wab_link_start(link_, best, own_, key_, streams_, now);
    linkChanged();
}

/* the same network in the upper band, well received, while the connection is in the lower one */
const wab_network *com_chris1111_WiFiAirPortBrcm::better() const {
    if (link_->state != WAB_CONNECTED || link_->ap.high || !(bands_ & 2) || !wanted_) return nullptr;
    const wab_network *best = nullptr;
    if (wab_os_ms() < roamNot_) return nullptr;
    for (UInt32 i = 0; i < list_->count; i++) {
        const wab_network *n = &list_->entry[i];
        /* heard since this connection began: the one it was lost to may be gone */
        if (n->high && n->signal && n->signal >= kGood5 && n->heard > joinedAt_ && n->ssid_len == nameLength_ &&
            !memcmp(n->ssid, name_, nameLength_) && !n->security == !link_->ap.security &&
            (!best || n->signal > best->signal))
            best = n;
    }
    return best;
}

/* The driver of a card looks for the better access point, macOS leaves that to it. After a connection in the
 * lower band: soon, then more and more rarely. */
void com_chris1111_WiFiAirPortBrcm::lookForBetter(UInt64 now) {
    if (!look5At_ || now < look5At_ || scanning_) return;
    if (link_->state != WAB_CONNECTED || link_->ap.high) return;
    if (airBusy()) { look5At_ = now + 2000; return; }
    if (better()) { roam(); return; }
    static const UInt16 later[] = {15, 60, 300, 900};
    look5At_ = now + later[looks5_ < 3 ? looks5_ : 3] * 1000ull;
    if (looks5_ < 255) looks5_++;
    beginScan(kUpper, sizeof(kUpper));
}

void com_chris1111_WiFiAirPortBrcm::roam() {
    UInt64 now = wab_os_ms();
    static const UInt16 later[] = {30, 300, 1800};
    look5At_ = roamNot_ = now + later[roams_ < 2 ? roams_++ : 2] * 1000ull;     /* if it does not work */
    remember("the network is there in the 5 GHz band, too: changing over");
    changeOver(now);
}

/* a new connection to the same network without the link going down for macOS */
void com_chris1111_WiFiAirPortBrcm::changeOver(UInt64 now) {
    roaming_ = true;
    roamBy_ = now + 4000;
    refusedCount_ = 0;
    leaveNetwork();
    if (link_->state != shown_) linkChanged();
    link_->end = WAB_END_NONE;
    applyCountry();
    tryJoin();
}

/* The connection is made with frames of 20 MHz, so it can come about where those of 40 MHz do not pass, one
 * way or the other. Then the same access point again at 20 MHz. */
void com_chris1111_WiFiAirPortBrcm::watchWidth(UInt64 now) {
    if (!older_ || link_->state != WAB_CONNECTED || link_->width != 40 || roaming_ || scanning_) return;
    bool bad = heardAt_[0] >= 200 && !heardAt_[1] && !heardAt_[2];
    if (wideSent_ >= 60 && now - wideLook_ >= 1000) {
        /* Three seconds in a row: the choice of the rate had its time to find a slower one that works.
         * And the access point is still there. */
        const bool none = wideArrived_ * 10 < wideSent_ && now - link_->last_beacon < 1000;
        wideBad_ = none ? wideBad_ + 1 : 0;
        bad |= wideBad_ >= 3;
        wideLook_ = now;
        wideSent_ = wideArrived_ = 0;
    }
    if (!bad) return;
    remember("40 MHz does not work here: again at 20 MHz");
    memcpy(noWide_, link_->ap.bssid, 6);
    changeOver(now);
}

/* the change did not work in time, or something else came: macOS learns that the link is down */
void com_chris1111_WiFiAirPortBrcm::roamOver() {
    if (!roaming_) return;
    roaming_ = false;
    if (link_->state != WAB_CONNECTED) linkDown();
}

void com_chris1111_WiFiAirPortBrcm::linkDown() {
    queue_->flush();
    setLinkStatus(kIONetworkLinkValid);
    bzero(linkEvent_, sizeof(linkEvent_));
    linkEvent_[0] = 1;                  /* down */
    announce(wab::kMsgSSIDChanged);
    announceBSSID();
    announce(wab::kMsgLinkChanged, linkEvent_, sizeof(linkEvent_));
    WAB_LOG("connection ended: %s", wab_link_end_text(link_->end));
}

void com_chris1111_WiFiAirPortBrcm::joinResult(UInt32 result) {
    if (joinResult_ != wab::kJoinPending) return;
    joinResult_ = result;
    if (result != wab::kJoined) joinEvent();
}

/* macOS 11 to 13 wait for this one before they ask how it went */
void com_chris1111_WiFiAirPortBrcm::joinEvent() {
    if (!wab::olderSystem()) return;
    announce(wab::kMsgJoinDone);
    if (joinResult_ == wab::kJoined && link_->state == WAB_CONNECTED && !link_->open) announce(wab::kMsgKeysDone);
}

static const UInt32 kSettleMs = 100;

void com_chris1111_WiFiAirPortBrcm::linkTick(OSObject *owner, IOTimerEventSource *source) {
    com_chris1111_WiFiAirPortBrcm *me = static_cast<com_chris1111_WiFiAirPortBrcm *>(owner);
    if (!me->up_) return;
    UInt64 now = wab_os_ms();
    /* what it sends is for the channel of the access point: a moment later the card is back there */
    if (!me->away_ || me->link_->state != WAB_CONNECTED) wab_link_tick(me->link_, now);
    /* The card was on another channel: what is missing comes when it is back. Given up now, those frames
     * would be thrown away as too old when they arrive, and a download falls back to its start speed. */
    if (me->away_ || me->leaving_) me->homeAt_ = now;
    if (wab_packet *late = now - me->homeAt_ < kSettleMs ? nullptr : wab_link_late(me->link_, now)) {
        me->deliver(late);
        if (me->interface_) me->interface_->flushInputQueue();
    }
    if (me->link_->state != me->shown_) me->linkChanged();
    if (me->roaming_ && now >= me->roamBy_) me->roamOver();
    me->lookForBetter(now);
    me->watchWidth(now);
    if (now >= me->nextShow_) {
        me->nextShow_ = now + 2000;
        me->publishCounters();
    }
    if (now >= me->nextCount_) {
        me->nextCount_ = now + 1000;
        me->countReceived();
    }
    if (me->fatal_) { me->finish("hardware error"); return; }
    source->setTimeoutMS(wab_link_holds(me->link_) ? 10 : 50);
}

/* The network layer of macOS 26 leaves out the received packets of an interface like ours: it takes
 * them for counted elsewhere. Every second its counter is read, without what was added here. When it
 * stood still since before the packets of the last-but-one second were given, those are added; what
 * the system counts by itself is never counted twice. */
void com_chris1111_WiFiAirPortBrcm::countReceived() {
    ifnet_t net = interface_ ? interface_->getIfnet() : nullptr;
    ifnet_stats_param seen = {};
    if (!net || ifnet_stat(net, &seen)) return;
    UInt64 own = seen.packets_in - added_;
    if (looks_ >= 2 && own == ownBefore_ && givenBefore_ &&
        ifnet_stat_increment_in(net, givenBefore_, bytesBefore_, 0) == 0)
        added_ += givenBefore_;
    if (looks_ < 2) looks_++;
    ownBefore_ = ownLast_;
    ownLast_ = own;
    givenBefore_ = given_;
    bytesBefore_ = givenBytes_;
    given_ = givenBytes_ = 0;
}

void com_chris1111_WiFiAirPortBrcm::announce(UInt32 message, const void *data, UInt32 length) {
    if (!interface_) return;
    char name[16];
    ifnet_t net = interface_->getIfnet();
    if (!net) return;
    bzero(name, sizeof(name));
    snprintf(name, sizeof(name), "%s%u", ifnet_name(net), ifnet_unit(net));
    IO80211APIUserClient::broadcast(name, message, static_cast<const uint8_t *>(data), length);
    if (wab::olderSystem()) {
        wab::olderProperties(this, interface_, message);
        wab::olderEvent(this, name, message);
    }
}

/* the state of the connection changed: macOS and the next step follow it */
void com_chris1111_WiFiAirPortBrcm::linkChanged() {
    wab_state was = shown_;
    shown_ = link_->state;
    IONetworkMedium *medium = IONetworkMedium::getMediumWithType(media_, kIOMediumIEEE80211Auto);
    if (shown_ == WAB_CONNECTED && was != WAB_CONNECTED) {
        connections_++;
        failures_ = passwordFailures_ = refusedCount_ = 0;
        wasConnected_ = true;
        joinResult(wab::kJoined);
        if (joinResult_ == wab::kJoined) joinEvent();
        setCurrentMedium(medium);
        if (enabled_) { queue_->setCapacity(kQueued); queue_->start(); }
        bzero(linkEvent_, sizeof(linkEvent_));
        SInt32 signal = link_->ap.signal;
        memcpy(linkEvent_ + 4, &signal, 4);
        if (!roaming_) announce(wab::kMsgSSIDChanged);
        announceBSSID();
        if (!roaming_) announce(wab::kMsgLinkChanged, linkEvent_, sizeof(linkEvent_));
        joinedAt_ = wab_os_ms();
        wideSent_ = wideArrived_ = 0;
        wideLook_ = joinedAt_, wideBad_ = 0;
        bzero(heardAt_, sizeof(heardAt_));
        if (link_->ap.high || !(bands_ & 2)) look5At_ = roamNot_ = looks5_ = roams_ = 0;
        else if (!roaming_) looks5_ = roams_ = 0, roamNot_ = 0, look5At_ = joinedAt_ + 3000;
        roaming_ = false;
        setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium,
                      link_->rates.rate[link_->rates.count - 1].speed * 100000ull);
        char line[80];
        snprintf(line, sizeof(line), "connected, 802.11%s, channel %u, %u MHz",
                 link_->vht ? "ac" : link_->ht ? "n" : link_->ap.high ? "a" : "g", link_->ap.channel, link_->width);
        remember(line);
        WAB_LOG("%s", line);
    } else if (was == WAB_CONNECTED) {
        away_ = leaving_ = false;
        told_ = 0;
        airHome();
        queue_->stop();
        stalled_ = false;
        if (!roaming_) linkDown();
    }
    if (shown_ == WAB_IDLE && link_->end != WAB_END_NONE) {
        char line[112];
        snprintf(line, sizeof(line), "channel %u, %s: %s (code %u)", link_->ap.channel,
                 was == WAB_CONNECTED ? "connection ended" : "not connected", wab_link_end_text(link_->end), link_->code);
        remember(line);
    }
    bool narrower = false;
    if (shown_ == WAB_IDLE && older_ && link_->width == 40 &&
        (was == WAB_CONNECTED ? link_->end == WAB_END_LOST && wab_os_ms() - joinedAt_ < 30000 :
         link_->end == WAB_END_NO_ANSWER || link_->end == WAB_END_KEYS))
        memcpy(narrowFor_, link_->ap.bssid, 6), narrower = true;         /* the next time at 20 MHz */
    if (shown_ == WAB_IDLE && up_ && phase_ == kRunning && wanted_) {
        if (was == WAB_CONNECTED) {
            /* lost: it is called again at once, and looked for if it does not answer */
            again_ = true;
            if (!scanning_) phaseTimer_->setTimeoutMS(100);
        } else if (link_->end == WAB_END_PASSWORD && !(wasConnected_ && ++passwordFailures_ < 5)) {
            /* one that worked before is not wrong: something was lost on the air */
            wanted_ = false;
            joinResult(wab::kJoinPassword);
        } else if (link_->end != WAB_END_ASKED && link_->end != WAB_END_NONE) {
            /* the next access point of the same network, if there is one */
            if (!narrower && refusedCount_ < 8) memcpy(refusedBy_[refusedCount_++].bssid, link_->ap.bssid, 6);
            tryJoin();
        }
    }
    char text[128];
    setProperty("Status", statusText(text, sizeof(text)));
}

/* address, channel {1, number, flags}, reason */
void com_chris1111_WiFiAirPortBrcm::announceBSSID() {
    UInt8 event[24] = {};
    if (link_->state == WAB_CONNECTED) {
        UInt32 channel[3] = {1, link_->ap.channel, wab_channel_flags(link_->ap.high, link_->width)};
        memcpy(event, link_->ap.bssid, 6);
        memcpy(event + 8, channel, sizeof(channel));
    }
    announce(wab::kMsgBSSIDChanged, event, sizeof(event));
}

void com_chris1111_WiFiAirPortBrcm::sendFrame(const UInt8 *frame, UInt32 length, int entry, bool high) {
    if (!up_) return;
    /* the sign of life for the access point: it hears us as soon as the card is back on its channel */
    if ((away_ || leaving_) && frame[0] == 0x48 && !(frame[1] & 0x10)) return;
    wab_packet *p = static_cast<wab_packet *>(osl_pktget(nullptr, length));
    if (!p) return;
    memcpy(osl_pktdata(nullptr, p), frame, length);
    bcm4360_txparams how = {};
    how.fifo = 3;
    how.nrates = 1;
    how.rates[0].rate = high ? 12 : 2;
    how.rates[0].nss = 1;
    how.rates[0].tries = 4;
    how.seq_by_hw = (frame[0] & 0x0C) != 0x04;      /* control frames have no number */
    if ((frame[0] & 0x0C) == 0x04) how.rates[0].rate = 48;
    how.hw_key = entry < 0 ? 0 : (UInt8)(entry + 1);
    p->tells = frame[0] != 0x48 ? 0 : frame[1] & 0x10 ? 1 : 2;
    if (wab_card_tx(core_, p, &how) < 0) osl_pktfree(nullptr, p, false);
}

int com_chris1111_WiFiAirPortBrcm::giveKey(bool pairwise, UInt8 id, const UInt8 *address, const UInt8 *key) {
    if (!up_) return -1;
    int entry = wab_card_set_key(core_, BCM4360_CIPHER_CCMP, id, pairwise ? address : nullptr, key, 16,
                                     nullptr, 0);
    if (entry < 0) {
        WAB_LOG("the card did not take a key (%d)", entry);
        return entry;
    }
    if (pairwise) pairKey_ = entry;
    else groupKeys_ |= 1 << entry;
    wab_card_key_state(core_, true, groupKeys_ != 0);
    return entry;
}

void com_chris1111_WiFiAirPortBrcm::joinStart(wab_link *l) {
    int error;
    airHome();
    if (older_) {
        l->plain = true;
        l->vht = false;                     /* announced, the access point would talk 802.11ac to a card that cannot hear it */
        if (l->width > 20) l->width = memcmp(narrowFor_, l->ap.bssid, 6) && memcmp(noWide_, l->ap.bssid, 6) ? 40 : 20;     /* 40: the widest of 802.11n */
        bzero(narrowFor_, sizeof(narrowFor_));  /* for one connection: it may have been silent for another reason */
        l->ap.ht[0] &= ~0x60;               /* the short interval is received, not sent */
    }
    while ((error = wab_card_join_start(core_, wab_link_chanspec(l), l->ap.bssid, wab_link_basic(&l->ap), false)) &&
           l->width > 20)
        l->width /= 2;
    if (error) WAB_LOG("channel %u not possible (%d)", l->ap.channel, error);
}

/* frames in one aggregate: by the antennas as Broadcom's driver does, and what fits the access point */
void com_chris1111_WiFiAirPortBrcm::aggregate(const wab_link *l, UInt16 first, UInt8 window) {
    if (!core_ || !up_) return;
    if (!window) { wab_card_ampdu_tx_stop(core_, 0, 0); return; }
    UInt32 most = l->streams >= 3 ? 64 : l->streams == 2 ? 48 : 32;
    UInt32 power = l->vht ? (UInt32)(l->ap.vht[2] >> 7 | (l->ap.vht[3] & 3) << 1) : l->ap.ht[2] & 3u;
    UInt32 fits = ((8192u << power) - 1) / 1568;
    if (most > fits) most = fits;
    if (!most) most = 1;
    wab_card_ampdu_tx_start(core_, 0, 0, first, (UInt8)most, (l->ap.ht[2] >> 2) & 7);
    wab_card_ampdu_tx_operational(core_, 0, 0, window);
}

void com_chris1111_WiFiAirPortBrcm::associated(const wab_link *l, UInt64 tsf, UInt8 dtim) {
    /* who may speak when: background, best effort, video, voice in the card's order */
    static const struct { UInt16 low, high; UInt8 wait; UInt16 turn; } usual[4] = {
        {15, 1023, 7, 0}, {15, 1023, 3, 0}, {7, 15, 2, 94}, {3, 7, 2, 47}};
    static const UInt8 queueOf[4] = {1, 0, 2, 3};
    for (UInt8 i = 0; i < 4; i++) wab_card_set_edca(core_, i, usual[i].low, usual[i].high, usual[i].wait, usual[i].turn);
    for (UInt8 i = 0; l->qos && i < 4; i++) {
        const UInt8 *q = l->ap.wmm + 4 * i;
        if ((q[0] & 15) < 2) continue;
        wab_card_set_edca(core_, queueOf[(q[0] >> 5) & 3], (UInt16)((1 << (q[1] & 15)) - 1),
                              (UInt16)((1 << (q[1] >> 4)) - 1), q[0] & 15, (UInt16)(q[2] | q[3] << 8));
    }
    bcm4360_bss bss = {};
    memcpy(bss.bssid, l->ap.bssid, 6);
    bss.associated = 1;
    bss.aid = l->aid;
    bss.beacon_int = l->ap.interval;
    bss.dtim_period = dtim;
    bss.short_slot = l->ap.high || (l->ap.capability & 0x0400);
    bss.short_preamble = (l->ap.capability & 0x0020) != 0;
    bss.tsf = tsf;
    bss.basic_rates = wab_link_basic(&l->ap);
    wab_card_set_bss(core_, &bss);
}

void com_chris1111_WiFiAirPortBrcm::left() {
    if (!core_ || !up_) return;
    if (pairKey_ >= 0) wab_card_del_key(core_, (UInt8)pairKey_);
    for (int i = 0; i < 4; i++)
        if (groupKeys_ & 1 << i) wab_card_del_key(core_, (UInt8)i);
    pairKey_ = -1;
    groupKeys_ = 0;
    wab_card_key_state(core_, false, false);
    bcm4360_bss bss = {};
    wab_card_set_bss(core_, &bss);
}

/* ------------------------------------------------------------- network interface */

IOOutputQueue *com_chris1111_WiFiAirPortBrcm::createOutputQueue() {
    return IOGatedOutputQueue::withTarget(this, getWorkLoop(), kQueued);
}

IONetworkInterface *com_chris1111_WiFiAirPortBrcm::createInterface() {
    IO80211Interface *interface = new IO80211Interface;
    if (interface && !interface->init(this)) {
        interface->release();
        interface = nullptr;
    }
    return interface;
}

bool com_chris1111_WiFiAirPortBrcm::configureInterface(IONetworkInterface *interface) {
    if (!super::configureInterface(interface)) return false;
    IONetworkData *data = interface->getParameter(kIONetworkStatsKey);
    counts_ = data ? (IONetworkStats *)data->getBuffer() : nullptr;
    return true;
}

IOReturn com_chris1111_WiFiAirPortBrcm::getHardwareAddress(IOEthernetAddress *address) {
    memcpy(address->bytes, own_, 6);
    return kIOReturnSuccess;
}

/* outside the work loop: attaching waits for other threads that need it */
void com_chris1111_WiFiAirPortBrcm::attachNow(thread_call_param_t owner, thread_call_param_t) {
    com_chris1111_WiFiAirPortBrcm *me = static_cast<com_chris1111_WiFiAirPortBrcm *>(owner);
    IONetworkInterface *interface = nullptr;
    const bool older = wab::olderSystem();
    if (!me->attachInterface(&interface, !older)) {
        WAB_LOG("no network interface");
        me->attaching_ = false;
        return;
    }
    if (older) {
        wab::olderProperties(me, interface, 0);             /* there before anybody sees the interface */
        interface->registerService();
    }
    me->interface_ = OSDynamicCast(IOEthernetInterface, interface);
    me->setLinkStatus(kIONetworkLinkValid);
    me->attached_ = true;
    me->attaching_ = false;
}

IOReturn com_chris1111_WiFiAirPortBrcm::enable(IONetworkInterface *) {
    return gate_ ? gate_->runAction(enableGated, (void *)1) : kIOReturnNotReady;
}

IOReturn com_chris1111_WiFiAirPortBrcm::disable(IONetworkInterface *) {
    return gate_ ? gate_->runAction(enableGated, nullptr) : kIOReturnSuccess;
}

IOReturn com_chris1111_WiFiAirPortBrcm::enableGated(OSObject *owner, void *on, void *, void *, void *) {
    com_chris1111_WiFiAirPortBrcm *me = static_cast<com_chris1111_WiFiAirPortBrcm *>(owner);
    me->enabled_ = on != nullptr;
    if (!me->queue_) return kIOReturnSuccess;
    if (!on) {
        me->queue_->stop();
        me->queue_->setCapacity(0);
        me->queue_->flush();
        me->stalled_ = false;
    } else if (me->link_->state == WAB_CONNECTED) {
        me->queue_->setCapacity(kQueued);
        me->queue_->start();
    }
    return kIOReturnSuccess;
}

static const UInt32 kInFlight = 192;     /* packets given to the card at one time */

UInt32 com_chris1111_WiFiAirPortBrcm::outputPacket(mbuf_t m, void *) {
    size_t length = mbuf_pkthdr_len(m);
    UInt8 ethernet[14];
    if (!up_ || link_->state != WAB_CONNECTED || length < 14 || length > 1518 ||
        mbuf_copydata(m, 0, 14, ethernet)) {
        freePacket(m);
        packetsDropped_++;
        return kIOReturnOutputDropped;
    }
    if (full_ || away_ || leaving_ || outstanding_ >= kInFlight) {
        stalled_ = true;
        return kIOReturnOutputStall;
    }
    wab_packet *p = static_cast<wab_packet *>(osl_pktget(nullptr, (UInt32)length + WAB_DATA_HEADER));
    if (!p) {
        if (outstanding_) { stalled_ = true; return kIOReturnOutputStall; }
        freePacket(m);
        packetsDropped_++;
        return kIOReturnOutputDropped;
    }
    UInt8 *d = osl_pktdata(nullptr, p);
    UInt32 header = wab_link_header(link_, ethernet, d);
    p->counted = link_->qos;
    p->seq = (UInt16)((link_->next_seq - 1) & 0xFFF);
    if (mbuf_copydata(m, 14, length - 14, d + header)) {
        wab_link_not_sent(link_, p);
        osl_pktfree(nullptr, p, false);
        freePacket(m);
        packetsDropped_++;
        return kIOReturnOutputDropped;
    }
    osl_pktsetlen(nullptr, p, header + (UInt32)length - 14);
    bcm4360_txparams how = {};
    how.fifo = 1;
    wab_link_params(link_, p, &how);
    how.hw_key = link_->open ? 0 : (UInt8)(link_->entry + 1);
    p->data = true;
    outstanding_++;
    int result = wab_card_tx(core_, p, &how);
    freePacket(m);
    if (result < 0) {
        outstanding_--;
        wab_link_not_sent(link_, p);
        osl_pktfree(nullptr, p, false);
        packetsDropped_++;
        return kIOReturnOutputDropped;
    }
    if (result > 0) full_ = true;
    packetsOut_++;
    if (counts_) counts_->outputPackets++;
    return kIOReturnOutputSuccess;
}

void com_chris1111_WiFiAirPortBrcm::transmitted(wab_packet *p, const bcm4360_txstatus *status) {
    if (p->direct) { airSent(p, status); return; }
    if (p->tells) {
        const bool leaves = p->tells == 1, arrived = status && status->acked;
        p->tells = 0;
        if (leaves && told_) {
            answered_ = true;
            heard_ = arrived;
            toldAt_ = wab_os_ms();
        } else if (!leaves) {
            /* until it knows that the card is back it keeps our packets: said again, by service() */
            backAgain_ = !arrived && status && backTries_ < 8;
        }
        return;
    }
    if (!p->data) return;
    p->data = false;
    if (outstanding_) outstanding_--;
    if (older_ && status && link_->state == WAB_CONNECTED && link_->width == 40) {
        wideSent_++;
        wideArrived_ += status->acked != 0;
    }
    if (up_ && link_->state == WAB_CONNECTED) wab_link_sent(link_, p, status);
}

void com_chris1111_WiFiAirPortBrcm::queueHasRoom(UInt8 fifo) {
    if (fifo == 1) full_ = false;
}

void com_chris1111_WiFiAirPortBrcm::wakeQueue() {
    if (!stalled_ || full_ || away_ || leaving_ || outstanding_ > kInFlight / 2) return;
    stalled_ = false;
    queue_->service(IOBasicOutputQueue::kServiceAsync);
}

void com_chris1111_WiFiAirPortBrcm::coreDown() {
    bool was = up_;
    up_ = false;
    if (core_ && was) wab_card_intrsoff(core_);
    if (interrupt_) interrupt_->disable();   /* waits for a running filter */
    if (core_) wab_card_down(core_);     /* does nothing if the card is not up */
    /* from here on the card cannot reach the memory given back below */
    pci_->configWrite16((UInt8)0x04, pci_->configRead16((UInt8)0x04) & ~0x0004);
}

/* The driver cannot go on: the reason is published, the card switched off. */
void com_chris1111_WiFiAirPortBrcm::finish(const char *status) {
    if (phase_ == kDone || phase_ == kStopped) return;
    publishCounters();
    WAB_LOG("%s", status);
    shutdown();
    setProperty("Status", status);
    phase_ = kDone;
}

void com_chris1111_WiFiAirPortBrcm::shutdown() {
    if (phase_ == kDone || phase_ == kStopped) return;
    if (phase_ == kWaiting && !glue_) return;    /* nothing was started yet */
    phase_ = kStopped;
    phaseTimer_->cancelTimeout();
    linkTimer_->cancelTimeout();
    wanted_ = scanning_ = scanAsked_ = false;
    airOff();
    if (up_ && !fatal_ && link_->state != WAB_IDLE) {
        leaveNetwork();       /* tells the access point */
        IOSleep(20);
    }
    link_->state = WAB_IDLE;
    wab_link_forget(link_);
    if (shown_ != WAB_IDLE) linkChanged();
    roamOver();
    coreDown();
    if (core_) {
        bcm4360_core *core = core_;
        core_ = nullptr;
        wab_card_detach(core);
    }
    wab_timers_stop();
    engineTimer_->cancelTimeout();
    while (wab_packet *p = wab_rx_take()) osl_pktfree(nullptr, p, false);
    if (glue_) {
        wab_packets_stop();
        wab_data_stop();
    }
    glue_ = false;
    outstanding_ = 0;
    full_ = stalled_ = false;
}
