/*
 * WiFiAirPortBrcm - awdl0, the direct link between Apple devices (AirDrop): the network
 * interface, what wifip2pd finds it by, and its work on the card. Direct.c knows the frames
 * and the times.
 */
#pragma once
#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>
#include <kern/thread_call.h>
#include <net/kpi_interface.h>
#include "Interface.hpp"
#include "Direct.h"
#include "Rates.h"
#include "Found.h"

class com_chris1111_WiFiAirPortBrcm;

/* wifip2pd takes any service with an IOInterfaceName for Wi-Fi, looks at its role, and opens it as it opens en1 */
class com_chris1111_WiFiAirPortBrcm_AirLink : public IOService {
    OSDeclareDefaultStructors(com_chris1111_WiFiAirPortBrcm_AirLink)
public:
    static com_chris1111_WiFiAirPortBrcm_AirLink *make(IO80211Controller *controller, const char *name, const UInt8 *mac);
    IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties,
                           IOUserClient **handler) override;
    IO80211Controller *controller() const { return controller_; }
private:
    IO80211Controller *controller_;             /* our provider: it stays as long as this is attached */
};

/* macOS 11 looks for awdl0 by this name of Apple's */
class IO80211VirtualInterface final : public com_chris1111_WiFiAirPortBrcm_AirLink {
    OSDeclareFinalStructors(IO80211VirtualInterface)
};

/* A frame of the link as macOS takes it: 72 bytes about it, then its body. */
enum : UInt32 { kAirFrameHead = 0x48, kAirFrameMost = 2304 };

enum : UInt32 { kAgainMost = 32, kNotes = 60 };

struct wab_air_note { UInt32 when; UInt16 from, to, size; bool in, udp, bad; };

struct wab_air {
    /* any thread */
    IO80211Controller *driver;
    IOLock *setup;                              /* making and removing the interface */
    IOSimpleLock *lock;                         /* the packets to send */
    IOTimerEventSource *volatile timer;
    ifnet_t net;
    com_chris1111_WiFiAirPortBrcm_AirLink *nub;
    char name[16];
    volatile bool up, closing, gone;
    mbuf_t first, last;
    UInt32 waiting;
    UInt8 address[6];                           /* the one asked for last; the card takes it at its next turn */

    /* the work loop */
    UInt8 mac[6];
    bool untold;                                /* wifip2pd does not know yet whether the clock runs */
    bool on, listening;                         /* the clock runs; the card takes every frame */
    UInt8 tuned;                                /* the channel the card was brought to; 0: that of the network */
    UInt32 tries, given;                        /* looks before a move; frames the card still has */
    wab_direct clock;
    UInt32 counter;                             /* of the clock; it only ever grows */
    UInt8 known[WAB_DIRECT_PEERS][6];           /* who the three below belong to */
    wab_rates rates[WAB_DIRECT_PEERS];
    UInt16 last_seq[WAB_DIRECT_PEERS];
    bool seen[WAB_DIRECT_PEERS];
    UInt16 number, sequence;
    /* packets nobody confirmed: they go out again before the others */
    struct { mbuf_t m; UInt8 times; UInt16 window; } again[kAgainMost];
    UInt32 againCount, unheard, repeats, givenUp, large, largest, notTaken;
    wab_air_note notes[kNotes];                 /* the last packets, for check.tool */
    UInt32 noted;
    char told[2560];
    UInt64 nextRates, nextShow;
    UInt64 busyUntil;                          /* real packets went over the link a moment ago */
    UInt64 loadAt, loadPackets, loadedUntil;   /* how busy the network is */
    UInt64 awakeUntil, asked120;                /* the link has the card until then; the last change of AirDrop's services */
    wab_found *found;                           /* macOS 11 alone: what the others announce */
    UInt32 asks;                                /* macOS 11: how often it was reminded to switch awdl0 on */
    thread_call_t addressCall;                  /* macOS 11: sees to the IPv6 address of awdl0, away from the work loop */
    volatile bool addressing;                   /* that call waits or runs */
    UInt64 nextAddress;
    UInt32 addressTries;                        /* since the last time there was one */
    /* what came of it: 0 not looked at, 1 none, 2 macOS had given it, 3 it came by our asking, 4 we wrote it; the last errors */
    volatile UInt8 addressState;
    volatile int addressErrors[4];
    volatile UInt32 addressAsked;
    /* macOS 11: the hardware addresses of the others, which it asks nobody for */
    struct { UInt8 mac[6]; UInt64 when; } taught[WAB_DIRECT_PEERS];
    UInt32 lessons;
    volatile bool keeps;                        /* it keeps what it learned */
    volatile int keepError;
    UInt32 mode;                                /* macOS 11: the mode it set, given back as it is */
    UInt64 askedPacket;                         /* macOS asked for AirDrop by a packet, until then */
    wab_services services;                      /* what macOS announces here */
    UInt8 body[WAB_DIRECT_FRAME_MAX];           /* the frame being written */
    UInt8 event[kAirFrameHead + kAirFrameMost]; /* the frame being handed to wifip2pd */
    UInt32 moves, slowest, sent, heard, dropped, strays, repeated, answered, handed, tooLong;
    struct { UInt16 type; bool get; UInt16 count; int result; } asked[40];
    UInt32 askedCount;
};
