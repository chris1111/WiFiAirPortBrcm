/*
 * WiFiAirPortBrcm - the macOS driver of the card. It owns the PCI device, the
 * register window, the memory shared with the card, the interrupt and the
 * timers, and runs the card engine (engine/) on one work loop.
 */
#pragma once
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "Interface.hpp"
#include "Protocol.hpp"
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <kern/thread_call.h>
#include "Link.h"
#include "Card.h"

struct wab_air;

class com_chris1111_WiFiAirPortBrcm : public IO80211Controller {
    OSDeclareDefaultStructors(com_chris1111_WiFiAirPortBrcm)
public:
    bool init(OSDictionary *properties) override;
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    int wifiRequest(bool get, uint32_t type, uint8_t *data, uint32_t length, uint32_t &produced) override;
    int airRequest(bool get, uint32_t type, uint8_t *data, uint32_t length, uint32_t &produced) override;
    IONetworkInterface *createInterface() override;
    IOReturn registerWithPolicyMaker(IOService *policyMaker) override;
    IOReturn setPowerState(unsigned long state, IOService *device) override;
    void systemWillShutdown(IOOptionBits specifier) override;

    /* the network interface */
    bool createWorkLoop() override;
    IOWorkLoop *getWorkLoop() const override { return loop_; }
    IOOutputQueue *createOutputQueue() override;
    bool configureInterface(IONetworkInterface *interface) override;
    IOReturn getHardwareAddress(IOEthernetAddress *address) override;
    IOReturn enable(IONetworkInterface *interface) override;
    IOReturn disable(IONetworkInterface *interface) override;
    UInt32 outputPacket(mbuf_t packet, void *) override;
    IOReturn setPromiscuousMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastList(IOEthernetAddress *, UInt32) override { return kIOReturnSuccess; }
    const OSString *newVendorString() const override;
    const OSString *newModelString() const override { return OSString::withCString("Broadcom Wi-Fi (WiFiAirPortBrcm)"); }

    /* used by the wab_os_* and osl_* functions */
    IOPCIDevice *pci() const { return pci_; }
    void armEngineTimer(UInt32 ms) { if (engineTimer_) engineTimer_->setTimeoutMS(ms); }
    void fatal() { fatal_ = true; }
    void sendFrame(const UInt8 *frame, UInt32 length, int entry, bool high);
    int giveKey(bool pairwise, UInt8 id, const UInt8 *address, const UInt8 *key);
    void joinStart(wab_link *l);
    void aggregate(const wab_link *l, UInt16 first, UInt8 window);
    void associated(const wab_link *l, UInt64 tsf, UInt8 dtim);
    void left();
    void transmitted(wab_packet *p, const bcm4360_txstatus *status);
    void queueHasRoom(UInt8 fifo);

private:
    enum Phase { kWaiting, kRunning, kDone, kStopped };

    static bool interruptFilter(OSObject *owner, IOFilterInterruptEventSource *source);
    static void interruptAction(OSObject *owner, IOInterruptEventSource *source, int count);
    static void engineTick(OSObject *owner, IOTimerEventSource *source);
    static void phaseTick(OSObject *owner, IOTimerEventSource *source);
    static IOReturn sleepGated(OSObject *owner, void *last, void *, void *, void *);
    static IOReturn wakeGated(OSObject *owner, void *, void *, void *, void *);
    static IOReturn enableGated(OSObject *owner, void *on, void *, void *, void *);
    static IOReturn requestGated(OSObject *owner, void *request, void *, void *, void *);
    static void linkTick(OSObject *owner, IOTimerEventSource *source);
    static void attachNow(thread_call_param_t owner, thread_call_param_t);

    struct NativeRequest { bool get; UInt32 type, length, produced; UInt8 *data; };
    bool channelAt(UInt32 index, UInt8 &number, UInt32 &flags);
    int answer(NativeRequest &r);
    int startScan(const UInt8 *data, UInt32 length);
    int associate(const UInt8 *data, UInt32 length);
    int power(bool on);
    void announce(UInt32 message, const void *data = nullptr, UInt32 length = 0);
    void joinResult(UInt32 result);
    void joinEvent();
    void announceBSSID();
    void tryJoin();
    void applyCountry();
    void remember(const char *what);
    void deliver(wab_packet *chain);
    void countReceived();
    static bool visitAsActive(UInt32 index, bool countryKnown);
    static bool mayAsk(UInt8 number, bool countryKnown);
    void linkChanged();
    void wakeQueue();
    const char *statusText(char *text, UInt32 size);

    bool openCard();
    bool powerCard();
    bool createSources();
    void service();
    void nextPhase();
    bool bringUp();
    bool beginScan(const UInt8 *channels, UInt32 count);
    void scanNext();
    void endScan();
    void sendProbe();
    void leaveNetwork();
    void goHome();
    void sendNull(bool sleeping);
    void publishCounters();
    void received();
    void coreDown();
    void finish(const char *status);
    void shutdown();
    void releaseAll();

    /* awdl0 (Air.cpp) */
    bool airOffered() const;
    bool airPrepare();
    int airCreate(const UInt8 *mac, char *name);
    int airDelete();
    void airEnd();
    void airFree();
    void airFlush();
    int airAnswer(NativeRequest &r);
    static IOReturn airRequestGated(OSObject *owner, void *request, void *, void *, void *);
    static void airTick(OSObject *owner, IOTimerEventSource *source);
    void airWork();
    UInt8 airChannels();
    void airOn(UInt64 now);
    void airOff();
    void airListen(bool on);
    bool airNeeded(UInt64 now);
    bool airBusy() const;
    void airHome();
    bool airMove(UInt8 channel);
    void airSay(const UInt8 *body, UInt32 size);
    void airReply(const UInt8 *to, const UInt8 *body, UInt32 size);
    void airTell();
    void airHand(const UInt8 *from, const UInt8 *body, UInt32 size, const bcm4360_rxstatus *rx);
    bool airGive(wab_packet *p, UInt8 fifo, int to);
    void airSent(wab_packet *p, const bcm4360_txstatus *status);
    int airPeer(const UInt8 *mac);
    void airSend(UInt64 now);
    bool airFrame(mbuf_t m, UInt32 length, const UInt8 *ethernet, int to, UInt8 times);
    void airNote(bool in, const UInt8 *ethernet, const UInt8 *ip, UInt32 size);
    void airGet(const UInt8 *ethernet, const UInt8 *data, UInt32 size);
    bool airNeighbour(mbuf_t m, const UInt8 *ethernet, UInt32 length);
    void airTeach(const UInt8 *mac, UInt64 now);
    bool airTaught(mbuf_t m, const UInt8 *ethernet, UInt32 length, UInt64 now);
    bool airTake(const UInt8 *frame, UInt32 length, const bcm4360_rxstatus *rx);
    void airShow();
    static void airFound(void *me, const UInt8 *ethernet, const UInt8 *packet, UInt32 size);
    void airAsked(mbuf_t m, UInt32 length, UInt64 now);

    void publish(const char *key, UInt64 value) { setProperty(key, value, 32); }

    IOPCIDevice *pci_;
    IOMemoryMap *map_;
    IOWorkLoop *loop_;
    IOCommandGate *gate_;
    IOFilterInterruptEventSource *interrupt_;
    IOTimerEventSource *engineTimer_, *phaseTimer_, *linkTimer_;
    bcm4360_hw hw_;
    bcm4360_core *core_;
    volatile bool up_;
    volatile UInt32 interrupts_;
    bool fatal_, asleep_, opened_, glue_;
    Phase phase_;

    /* scanning */
    wab_list *list_;
    UInt8 own_[6];
    UInt32 step_, probes_;          /* the channel in work, requests already sent on it */
    bool scanning_;
    UInt8 plan_[64], planCount_;     /* channels of this scan */
    UInt8 scanName_[32], scanNameLength_;
    bool scanAsked_, away_;          /* airportd waits for the end; not on the channel of the connection */
    UInt32 resultAt_;                /* next network for SCAN_RESULT */
    UInt32 scans_, asked_, answers_, beacons_, refused_;

    /* the connection */
    wab_link *link_;
    IOEthernetInterface *interface_;
    IOOutputQueue *queue_;
    OSDictionary *media_;
    thread_call_t attachCall_;
    volatile bool attaching_, attached_;
    bool enabled_, wanted_, stalled_, full_, powerOn_, wasConnected_;
    UInt32 joinResult_;
    UInt8 wantedBssid_[6];
    UInt8 linkEvent_[32], apElements_[WAB_IE_MAX];
    UInt32 apElementsLength_;
    wab_state shown_;
    UInt8 name_[32], nameLength_, key_[32];
    UInt32 failures_, passwordFailures_, outstanding_, connections_;
    UInt64 packetsIn_, packetsOut_, packetsDropped_;
    struct Refused { UInt8 bssid[6]; } refusedBy_[8];
    UInt32 refusedCount_;
    int groupKeys_, pairKey_;
    UInt64 nextShow_;
    UInt64 homeAt_;                  /* when the card was last away from the channel of the network */
    UInt64 nextCount_;               /* countReceived(): what the system counted itself, one and two looks ago */
    UInt64 ownLast_, ownBefore_, added_;
    UInt32 given_, givenBytes_, givenBefore_, bytesBefore_, looks_;
    char country_[3];                /* the limits in force come from here; empty: those of the card */
    UInt8 streams_;                  /* antennas */
    UInt16 chip_;
    UInt8 narrowFor_[6];                /* an access point that did not work with an 802.11n card at 40 MHz */
    UInt8 noWide_[6];                   /* the one whose 40 MHz were tried and given up */
    UInt32 wideSent_, wideArrived_;     /* at 40 MHz, since the last look */
    UInt64 wideLook_;
    UInt8 wideBad_;
    UInt32 heardAt_[3];                 /* data frames since the connection began: a/g, 20 MHz, wider */
    bool older_;                        /* an 802.11n card: engine-n/ */
    UInt8 bands_;                    /* 1: 2.4 GHz, 2: 5 GHz */
    bool leaving_, again_;           /* about to visit another channel; the lost network is called at once */
    UInt32 waited_;
    UInt8 told_;                     /* how often the access point was told that the card leaves, 0: not yet */
    bool answered_, heard_;          /* what became of that frame is known; it arrived */
    UInt64 toldAt_;
    UInt64 lookedAt_[48];            /* when each channel of the table was listened to */
    UInt32 spared_;                  /* scans answered with what was heard a moment ago */
    bool downloading() const { return link_->state == WAB_CONNECTED && givenBefore_ > 300; }   /* packets in a second */
    bool heardLately(const UInt8 *channels, UInt32 count) const;
    UInt32 departures_, departuresHeard_;
    UInt8 backTries_;                /* "the card is back" did not arrive: said again */
    bool backAgain_;
    bool roaming_;                   /* from one access point of the network to a better one: macOS keeps the link */
    UInt8 roams_;
    UInt8 looks5_;                   /* how often a better one was looked for */
    UInt64 roamBy_, look5At_, roamNot_, joinedAt_;   /* roamNot_: no new try before */
    bool mayLeave();
    void linkDown();
    void roamOver();
    void changeOver(UInt64 now);
    void watchWidth(UInt64 now);
    const wab_network *better() const;
    void lookForBetter(UInt64 now);
    void roam();
    OSArray *history_;
    IONetworkStats *counts_;         /* macOS's own counters; they belong to the interface */

    /* sleep */
    bool off_, slept_;               /* the machine goes off; the card was stopped for sleep */
    bool rejoin_, own_join_;         /* connected before sleep; this connection is our doing, not airportd's */
    UInt8 homeChannel_;              /* where the access point was */
    UInt32 wakeTries_;
    UInt64 wokeAt_;

    wab_air *air_;
    IOTimerEventSource *airTimer_;
    bool airWanted_;                 /* boot argument wabair=0: no awdl0 */
};
