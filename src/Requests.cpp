/*
 * WiFiAirPortBrcm - the answers to airportd. What the card or this driver does not
 * know is refused (kErrUnsupported), never invented.
 */
#include "Driver.hpp"
#include "Client.hpp"
#include "Legacy.hpp"

// build.tool passes the number of Info.plist
#ifndef WAB_VERSION
#define WAB_VERSION "dev"
#endif

using namespace wab;

static void put(UInt8 *p, UInt32 at, UInt32 value) { memcpy(p + at, &value, 4); }
static UInt32 take(const UInt8 *p, UInt32 at) { UInt32 v; memcpy(&v, p + at, 4); return v; }

int com_chris1111_WiFiAirPortBrcm::wifiRequest(bool get, uint32_t type, uint8_t *data, uint32_t length,
                                               uint32_t &produced) {
    NativeRequest request = {get, type, length, 0, data};
    produced = 0;
    if (!gate_) return kErrGone;
    /* a second interface: its address 4, its role 0x0C; the name it got is given back in 0x10 */
    if (!get && type == kReqVirtualCreate) {
        if (length < 0x20) return kErrInvalid;
        if (take(data, 0x0C) != (oldestSystem() ? 4 : 6)) return kErrUnsupported;          /* only awdl0 */
        UInt8 mac[6];
        char name[16] = {};
        memcpy(mac, data + 4, 6);
        const int error = airCreate(mac, name);
        if (error) return error;
        memcpy(data + 0x10, name, 16);
        produced = 0x20;
        return 0;
    }
    if (!get && type == kReqVirtualDelete) return airDelete();
    int result = gate_->runAction(requestGated, &request);
    if (!result && request.produced <= length) produced = request.produced;
    return result;
}

IOReturn com_chris1111_WiFiAirPortBrcm::requestGated(OSObject *owner, void *request, void *, void *, void *) {
    return static_cast<com_chris1111_WiFiAirPortBrcm *>(owner)->answer(*static_cast<NativeRequest *>(request));
}

int com_chris1111_WiFiAirPortBrcm::answer(NativeRequest &r) {
    if (!up_ || phase_ != kRunning) return kErrGone;
    UInt8 *d = r.data;
    const bool connected = link_->state == WAB_CONNECTED;
    const wab_network &ap = link_->ap;

    if (!r.get) {
        switch (r.type) {
        case kReqScanStart:
            return startScan(d, r.length);
        case kReqAssociate:
            return associate(d, r.length);
        case kReqDisassociate:
        case kReqDeauth:
            wanted_ = wasConnected_ = own_join_ = false;
            leaveNetwork();
            if (link_->state != shown_) linkChanged();
            roamOver();
            return 0;
        case kReqPower:
            return r.length >= 12 ? power(take(d, 8) != 0) : kErrInvalid;
        case kReqCountry:           /* follows the access points, and the limits of the card stay as they are */
        case kReqAuthType: case kReqCipherKey: case kReqRSNElement:     /* all in kReqAssociate */
        case kReqInfraReady: case kReqSystemFeatures:                   /* told, nothing to do */
        case kReqPowerSave: case kReqCacheAge: case kReqClearPMKCache: case kReqClearScanCache:
            return 0;
        default:
            return kErrUnsupported;
        }
    }

    auto room = [&r](UInt32 size) { return r.length >= size; };
    auto value = [&](UInt32 v) { if (!room(4)) return kErrInvalid; put(d, 0, v); r.produced = 4; return 0; };

    switch (r.type) {
    case kReqSSID:
        if (!connected) return kErrGone;
        if (!room(ap.ssid_len)) return kErrInvalid;
        memcpy(d, ap.ssid, ap.ssid_len);
        r.produced = ap.ssid_len;
        return 0;
    case kReqBSSID:
        if (!connected) return kErrGone;
        if (!room(6)) return kErrInvalid;
        memcpy(d, ap.bssid, 6);
        r.produced = 6;
        return 0;
    case kReqAuthType:
        if (!connected) return kErrGone;
        if (!room(12)) return kErrInvalid;
        put(d, 0, 1), put(d, 4, 1), put(d, 8, link_->open ? 0 : 8);     /* open system; WPA2 with password */
        r.produced = r.length < 16 ? 12 : 16;
        return 0;
    case kReqChannel: {
        if (!room(16)) return kErrInvalid;
        UInt8 channel = connected ? ap.channel : 1;
        put(d, 0, 1), put(d, 4, 1), put(d, 8, channel), put(d, 12, wab_channel_flags(channel > 14, connected ? link_->width : 20));
        r.produced = 16;
        return 0;
    }
    case kReqPowerSave:
    case kReqWoWEnabled:
        return value(0);
    case kReqRate:
        return connected ? value(link_->rates.rate[link_->rates.best].speed / 10) : kErrGone;
    case kReqScanResult:
        if (!room(WAB_SCAN_RESULT)) return kErrInvalid;
        if (resultAt_ >= list_->count) { resultAt_ = 0; return kErrNothing; }
        {
            const wab_network &n = list_->entry[resultAt_++];
            wab_scan_result(d, &n, list_->ie[n.slot], list_->ie_len[n.slot], wab_os_ms());
        }
        r.produced = WAB_SCAN_RESULT;
        return 0;
    case kReqResultNumber: {
        if (!room(WAB_SCAN_RESULT)) return kErrInvalid;
        const UInt32 number = take(d, 0);
        if (number >= list_->count) return kErrNothing;
        const wab_network &n = list_->entry[number];
        bzero(d, WAB_SCAN_RESULT);
        wab_scan_result(d, &n, list_->ie[n.slot], list_->ie_len[n.slot], wab_os_ms());
        r.produced = WAB_SCAN_RESULT;
        return 0;
    }
    case kReqCurrentNetwork: {
        if (!connected) return kErrGone;
        if (!room(WAB_SCAN_RESULT)) return kErrInvalid;
        wab_network n = ap;
        n.heard = link_->last_beacon;
        wab_scan_result(d, &n, apElements_, apElementsLength_, wab_os_ms());
        r.produced = WAB_SCAN_RESULT;
        return 0;
    }
    case kReqCardCapabilities: {
        /* AES, AES-CCM, short slot, short preamble, WPA2, WMM, short interval at 40 and 20 MHz; the end of a scan is announced;
         * one scan request for several names */
        static const UInt8 bits[] = {2, 3, 9, 10, 14, 17, 18, 19, 46, 73};
        if (!room(0x15)) return kErrInvalid;
        for (UInt8 bit : bits) d[bit / 8] |= 1 << (bit % 8);
        if (airOffered()) d[4] |= 1;                                     /* the direct link, AirDrop */
        r.produced = 0x15;
        return 0;
    }
    case kReqState:
        if (!room(8)) return kErrInvalid;
        put(d, 0, 1);
        put(d, 4, connected ? 4 : link_->state >= WAB_ASSOC ? 3 : link_->state == WAB_AUTH ? 2 : scanning_ ? 1 : 0);
        r.produced = 8;
        return 0;
    case kReqPhyMode:
        if (!room(12)) return kErrInvalid;
        put(d, 0, 1), put(d, 4, 1 | 2 | 4 | 8 | 0x10 | (older_ ? 0 : 0x80));  /* automatic, a, b, g, n, ac */
        put(d, 8, !connected ? 0 : link_->vht ? 0x80 : link_->ht ? 0x10 : ap.high ? 2 : 8);
        r.produced = 12;
        return 0;
    case kReqOpMode:
        return value(1);                                                /* station */
    case kReqRSSI: {
        if (!connected) return kErrGone;
        if (!room(0x34)) return kErrInvalid;
        UInt32 signal = (UInt32)(SInt32)ap.signal;
        put(d, 0, 1), put(d, 4, 1), put(d, 8, 1);                       /* one value, in dBm */
        put(d, 12, signal), put(d, 28, signal), put(d, 32, signal), put(d, 48, signal);
        r.produced = 0x34;
        return 0;
    }
    case kReqNoise: {
        if (!connected) return kErrGone;
        if (!room(0x34)) return kErrInvalid;
        UInt32 noise = (UInt32)(SInt32)wab_card_noise(core_);
        if (!noise) return kErrGone;                                    /* not measured yet */
        put(d, 0, 1), put(d, 4, 1), put(d, 8, 1);                       /* as for the signal */
        put(d, 12, noise), put(d, 28, noise), put(d, 32, noise), put(d, 48, noise);
        r.produced = 0x34;
        return 0;
    }
    case kReqMCS:
        if (!connected || !link_->ht) return kErrGone;
        return value(link_->rates.rate[link_->rates.best].air.rate);
    case kReqMCSVHT: {
        if (!connected || !link_->vht) return kErrGone;
        if (!room(0x14)) return kErrInvalid;
        const bcm4360_txrate &air = link_->rates.rate[link_->rates.best].air;
        put(d, 0, 1), put(d, 4, air.rate), put(d, 8, air.nss), put(d, 12, 20u << air.bw);
        put(d, 16, air.flags & BCM4360_TX_SGI ? 400 : 800);             /* ns between symbols */
        r.produced = 0x14;
        return 0;
    }
    case kReqGuardInterval:
        if (!connected) return kErrGone;
        return value(link_->rates.rate[link_->rates.best].air.flags & BCM4360_TX_SGI ? 400 : 800);
    case kReqPower:
        if (!room(0x18)) return kErrInvalid;
        put(d, 0, 1), put(d, 4, 1), put(d, 8, powerOn_);
        r.produced = 0x18;
        return 0;
    case kReqAssociateResult:
        return value(joinResult_);
    case kReqAssociationStatus:
        return value(connected ? 0 : link_->code);
    case kReqSupportedChannels: {
        UInt32 count = 0;
        UInt8 number;
        UInt32 flags;
        while (channelAt(count, number, flags)) {
            UInt32 at = 8 + 12 * count;
            if (!room(at + 12)) return kErrInvalid;
            put(d, at, 1), put(d, at + 4, number);
            put(d, at + 8, flags);
            count++;
        }
        put(d, 0, 1), put(d, 4, count);
        r.produced = r.length;
        return 0;
    }
    case kReqChannelsInfo: {
        /* as Apple's driver lists them: every width on its own. Number of entries 0x0C, then tables of 400:
         * the card's number 0x0E, channel 0x32E, indoors only 0x4BE, radar 0x64E, listen only 0x7DE,
         * 40 MHz 0x96E, 80 MHz 0xAFE, Broadcom's bits 0x12D0 (usable 1 and 2, 5 GHz 4, radar 8, listen only 0x20) */
        if (!room(0x2720)) return kErrInvalid;
        bzero(d, 0x2720);
        put(d, 0, 1);
        UInt32 count = 0;
        UInt8 number;
        UInt32 flags;
        while (count < 400 && channelAt(count, number, flags)) {
            const UInt32 width = flags & 0x400 ? 80 : flags & 4 ? 40 : 20;
            const bool radar = number >= 52 && number <= 144, quiet = !mayAsk(number, country_[0] != 0);
            const UInt16 spec = wab_channel_spec(number, width);
            memcpy(d + 0x0E + 2 * count, &spec, 2);
            d[0x32E + count] = number;
            d[0x64E + count] = radar;
            d[0x7DE + count] = quiet;
            d[0x96E + count] = width == 40;
            d[0xAFE + count] = width == 80;
            put(d, 0x12D0 + 4 * count, 3 | (number > 14 ? 4 : 0) | (radar ? 8 : 0) | (quiet ? 0x20 : 0));
            count++;
        }
        d[0x0C] = (UInt8)count, d[0x0D] = (UInt8)(count >> 8);
        r.produced = 0x2720;
        return 0;
    }
    case kReqLocale:
        /* North America, or the rest of the world */
        return value(country_[0] && (!strcmp(country_, "CA") || !strcmp(country_, "US")) ? 1 : 6);
    case kReqRateSet: {
        static const UInt8 rates[] = {1, 2, 5, 6, 9, 11, 12, 18, 24, 36, 48, 54};
        if (!room(0xBC)) return kErrInvalid;
        put(d, 0, 1), put(d, 4, sizeof(rates));
        for (UInt32 i = 0; i < sizeof(rates); i++) put(d, 8 + 12 * i, 1), put(d, 12 + 12 * i, rates[i]);
        r.produced = 0xBC;
        return 0;
    }
    case kReqDriverVersion:
    case kReqHardwareVersion: {
        const char *text = r.type == kReqDriverVersion ? "WiFiAirPortBrcm " WAB_VERSION : chip_ == 0x4352 ? "Broadcom BCM4352" : chip_ == 0x4313 ? "Broadcom BCM4313" :
                           chip_ == 43225 ? "Broadcom BCM43225" : older_ ? "Broadcom BCM43224" : "Broadcom BCM4360";
        UInt32 size = (UInt32)strlen(text) + 1;
        if (!room(size)) return kErrInvalid;
        memcpy(d, text, size);
        r.produced = size;
        return 0;
    }
    case kReqCountry:
        if (!room(3)) return kErrInvalid;
        memcpy(d, country_[0] ? country_ : "X2", 2);
        r.produced = 3;
        return 0;
    case kReqRadioInfo:
        if (!room(8)) return kErrInvalid;
        put(d, 0, 1), put(d, 4, streams_);
        r.produced = 8;
        return 0;
    case kReqMCSIndexSet:                                               /* eight a stream */
        if (!room(16)) return kErrInvalid;
        put(d, 0, 1);
        for (UInt8 i = 0; i < streams_ && i < 3; i++) d[4 + i] = 0xFF;
        r.produced = 16;
        return 0;
    case kReqLinkEvent:
        if (!room(sizeof(linkEvent_))) return kErrInvalid;
        memcpy(d, linkEvent_, sizeof(linkEvent_));
        r.produced = sizeof(linkEvent_);
        return 0;
    default:
        return kErrUnsupported;
    }
}

/* name length 0x10, name 0x14, number of channels 0x44, channels {1, number, flags} from 0x48 */
int com_chris1111_WiFiAirPortBrcm::startScan(const UInt8 *d, UInt32 length) {
    if (!powerOn_) return kErrGone;
    if (length < 0x48) return kErrInvalid;
    if (link_->state != WAB_IDLE && link_->state != WAB_CONNECTED) return kErrBusy;
    UInt32 name = take(d, 0x10), count = take(d, 0x44);
    if (name > 32 || count > 400 || count > (length - 0x48) / 12) return kErrInvalid;
    if (olderSystem() && take(d, 0x34) == 3 && list_->count && !scanning_) {
        /* macOS 11 to 13: what is known already is enough */
        resultAt_ = 0;
        announce(kMsgScanDone);
        return 0;
    }
    if (scanning_) {                /* the one in work ends for both */
        scanAsked_ = true;
        return 0;
    }
    UInt8 channels[64];
    UInt32 n = 0;
    for (UInt32 i = 0; i < count && n < sizeof(channels); i++) {
        UInt32 number = take(d, 0x48 + 12 * i + 4), flags = take(d, 0x48 + 12 * i + 8);
        if (!number || number > 165 || (flags && !(flags & 0x18))) continue;    /* 0x18: 2.4 or 5 GHz */
        bool there = false;                                         /* named once for every width */
        for (UInt32 k = 0; k < n; k++) there |= channels[k] == number;
        if (!there) channels[n++] = (UInt8)number;
    }
    if (!name && (n || !count) && downloading() && heardLately(channels, n)) {
        /* Each channel takes the card away from the network. Some programs of macOS ask every other second:
         * in the middle of a download they get what was heard a moment ago. */
        spared_++;
        resultAt_ = 0;
        UInt32 status = 0;
        announce(kMsgScanDone, &status, sizeof(status));
        return 0;
    }
    scanNameLength_ = (UInt8)name;
    memcpy(scanName_, d + 0x14, name);
    scanAsked_ = true;
    if (count && !n) n = 0, count = 1;
    if ((count && !n) || !beginScan(channels, n)) {
        /* nothing there that this card can hear: an empty scan ends at once */
        scanAsked_ = false;
        scanNameLength_ = 0;
        UInt32 status = 0;
        announce(kMsgScanDone, &status, sizeof(status));
    }
    return 0;
}

/* mode 0x04, security 0x08 and 0x0C, name length 0x10, name 0x14, access point 0x34,
 * key: length 0x40, kind 0x44, bytes 0x4C; the WPA2 key: length 0x1D8, bytes 0x1DC */
int com_chris1111_WiFiAirPortBrcm::associate(const UInt8 *d, UInt32 length) {
    if (!powerOn_) return kErrGone;
    if (length < 0x1FC) return kErrInvalid;
    UInt32 name = take(d, 0x10);
    if (!name || name > 32) return kErrInvalid;

    /* after sleep the driver goes back to its network by itself; airportd asking for that same network
     * meanwhile gets this connection instead of a second start */
    static const UInt8 any[6] = {};
    const UInt8 *key = take(d, 0x1D8) == 32 ? d + 0x1DC : take(d, 0x40) == 32 && take(d, 0x44) == 6 ? d + 0x4C : nullptr;
    if (own_join_ && wanted_ && link_->state != WAB_IDLE && wab_os_ms() - wokeAt_ < 30000 &&
        name == nameLength_ && !memcmp(name_, d + 0x14, name) && (key ? !memcmp(key_, key, 32) : link_->open) &&
        (!memcmp(d + 0x34, any, 6) || !memcmp(d + 0x34, link_->ap.bssid, 6))) {
        joinResult_ = link_->state == WAB_CONNECTED ? kJoined : kJoinPending;
        if (link_->state == WAB_CONNECTED) {
            joinEvent();
            announce(kMsgSSIDChanged);
            announceBSSID();
            announce(kMsgLinkChanged, linkEvent_, sizeof(linkEvent_));
        }
        return 0;
    }
    own_join_ = false;

    wanted_ = false;
    if (scanning_) endScan();
    leaveNetwork();
    if (link_->state != shown_) linkChanged();
    roamOver();
    link_->end = WAB_END_NONE;
    link_->code = 0;
    failures_ = passwordFailures_ = refusedCount_ = 0;
    wasConnected_ = false;
    joinResult_ = kJoinPending;

    nameLength_ = (UInt8)name;
    memcpy(name_, d + 0x14, name);
    memcpy(wantedBssid_, d + 0x34, 6);
    const bool have = key != nullptr;                               /* kind 6: the key itself */
    if (have) memcpy(key_, key, 32);
    else bzero(key_, sizeof(key_));
    if (!have && (take(d, 0x0C) & 8)) {
        joinResult_ = kJoinBadKey;
        joinEvent();
        return 0;
    }
    wanted_ = true;
    tryJoin();
    return 0;
}

int com_chris1111_WiFiAirPortBrcm::power(bool on) {
    if (on == powerOn_) return 0;
    if (!on) {
        wanted_ = wasConnected_ = false;
        if (scanning_) endScan();
        leaveNetwork();
        if (link_->state != shown_) linkChanged();
        roamOver();
    }
    powerOn_ = on;
    char text[128];
    setProperty("Status", statusText(text, sizeof(text)));
    announce(kMsgPowerChanged);
    return 0;
}
