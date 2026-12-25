//
//  Protocol.hpp - WiFiAirPortBrcm
//  Numbers and layouts airportd (macOS 26) uses to talk to a Wi-Fi driver.
//
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace wab {

// airportd -> kernel commands
constexpr uint32_t kSetCommand  = 0x802869c8;
constexpr uint32_t kGetCommand  = 0xc02869c9;
constexpr uint32_t kSizeBit     = 0x00080000;   // clear in the older command numbers

// One request
struct Request {
    char     interface[16];
    uint32_t type;
    uint32_t value;
    uint32_t length;
    uint32_t reserved;
    uint64_t data;            // address valid in the calling process
};
static_assert(sizeof(Request) == 0x28, "Request layout");

// Request block sent by airportd: header, inline data, Request
constexpr uint32_t kBlockHeader      = 8;
constexpr uint32_t kInlineSmall      = 0x3c00;
constexpr uint32_t kInlineLarge      = 0x3c000;
constexpr uint32_t blockSize(uint32_t inlineSize) { return kBlockHeader + inlineSize + sizeof(Request); }
static_assert(blockSize(kInlineSmall) == 0x3c30, "small block");
static_assert(blockSize(kInlineLarge) == 0x3c030, "large block");

// Request numbers
enum : uint32_t {
    kReqSSID = 1, kReqAuthType = 2, kReqCipherKey = 3, kReqChannel = 4, kReqPowerSave = 5, kReqRate = 8, kReqBSSID = 9,
    kReqScanStart = 10, kReqScanResult = 11, kReqCardCapabilities = 12, kReqState = 13, kReqPhyMode = 14,
    kReqOpMode = 15, kReqRSSI = 16, kReqNoise = 17, kReqGuardInterval = 55, kReqMCS = 57, kReqMCSVHT = 195,
    kReqPower = 19, kReqAssociate = 20, kReqAssociateResult = 21,
    kReqDisassociate = 22, kReqSupportedChannels = 27, kReqLocale = 28, kReqDeauth = 29, kReqRateSet = 32,
    kReqDriverVersion = 43, kReqHardwareVersion = 44, kReqRSNElement = 46, kReqAssociationStatus = 50,
    kReqCountry = 51, kReqRadioInfo = 54, kReqMCSIndexSet = 66, kReqWoWEnabled = 70, kReqCacheAge = 82, kReqScanMultiple = 86, kReqVirtualRole = 96,
    kReqClearPMKCache = 89, kReqClearScanCache = 90, kReqCurrentNetwork = 103, kReqLinkEvent = 156, kReqVHTIndexSet = 181, kReqChannelsInfo = 207, kReqAllChannels = 254, kReqStreams = 353, kReqSystemFeatures = 469,
    kReqInfraReady = 512, kReqEventFilter = 564,
    kReqVirtualCreate = 94, kReqVirtualDelete = 95, kReqVirtualParent = 97,
    // awdl0
    kReqAirEnabled = 117, kReqAirPreferred = 244,
    kReqAirServiceRequest = 120, kReqAirChannels = 129, kReqAirControl = 162, kReqAirSocialSlots = 163,
    kReqAirTraffic = 164, kReqAirOperatingMode = 217, kReqAirAdvertisers = 229, kReqDirectOptions = 389,
    kReqPresenceDone = 415, kReqAirTransmitPeer = 417, kReqRestrictedChannels = 419, kReqVirtualState = 503,
    kReqAirHeadset = 558, kReqBattery = 566,
    kReqResultNumber = 0x10000,               // ours: the network with the number in the first word
};

// Event numbers
enum : uint32_t {
    kMsgPowerChanged = 1, kMsgSSIDChanged = 2, kMsgBSSIDChanged = 3, kMsgLinkChanged = 4, kMsgScanDone = 10,
    kMsgAirEnabled = 46,                      // awdl0 runs or stops: wifip2pd asks kReqAirEnabled again
    kMsgAirFrame = 48,                        // a frame heard on awdl0, with the services of its sender
    kMsgJoinDone = 9, kMsgCountryChanged = 11, kMsgKeysDone = 20,              // macOS 11 to 13
};

// Answers to kReqAssociateResult
enum : uint32_t {
    kJoinPending = 0, kJoined = 1, kJoinFailed = 2, kJoinDenied = 5, kJoinTimeout = 9, kJoinBadKey = 21, kJoinPassword = 22,
};

// Errors returned to airportd are plain errno values, as the native client does
constexpr int kErrInvalid = 22, kErrNoMemory = 12, kErrBusy = 16, kErrUnsupported = 102, kErrGone = 6, kErrNotAllowed = 1,
              kErrNothing = 5;

// Event ring shared with airportd. Entries are only aligned to 4 bytes.
#pragma pack(push, 4)
struct RingEntry {
    uint32_t state;           // kEntryBusy, then kEntryReady
    uint16_t zero;
    uint16_t sequence;
    uint64_t seconds;
    uint64_t microseconds;
    uint16_t length;
    uint16_t padding;
    uint32_t message;
    char     interface[16];
};
#pragma pack(pop)
static_assert(sizeof(RingEntry) == 0x30, "RingEntry layout");
static_assert(offsetof(RingEntry, message) == 0x1c, "RingEntry message");

constexpr uint32_t kEntryBusy = 0x52, kEntryReady = 0x57, kEntryPad = 0x50;
constexpr uint32_t kRingBytes = 0x4000, kMaxEventData = 0x1000;

// Events a client asked for (kReqEventFilter): one bit per event, or everything
struct EventFilter {
    uint8_t everything;
    uint8_t events[31];

    bool accepts(uint32_t message) const {
        if (everything)
            return true;
        const uint32_t bit = message - 1;                 // event 0 becomes out of range
        return bit < sizeof(events) * 8 && ((events[bit >> 3] >> (bit & 7)) & 1);
    }
};
static_assert(sizeof(EventFilter) == 0x20, "EventFilter layout");

struct RingState { uint32_t read; uint32_t write; uint32_t unused; };
static_assert(sizeof(RingState) == 12, "RingState layout");

}
