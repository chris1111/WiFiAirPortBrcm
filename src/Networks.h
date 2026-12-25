/*
 * WiFiAirPortBrcm - the list of networks heard: reads beacons and probe
 * answers, writes probe requests. Plain C, no IOKit, no allocation.
 */
#ifndef WAB_NETWORKS_H
#define WAB_NETWORKS_H

#include "Glue.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WAB_NETWORKS		192
#define WAB_RSN_MAX		96

/* security, one bit per method offered */
#define WAB_SEC_WEP		0x01
#define WAB_SEC_WPA		0x02	/* WPA, password */
#define WAB_SEC_WPA2		0x04	/* WPA2, password */
#define WAB_SEC_WPA3		0x08	/* WPA3, password (SAE) */
#define WAB_SEC_ENTERPRISE	0x10	/* 802.1X */
#define WAB_SEC_OWE		0x20	/* encrypted, no password */
#define WAB_SEC_OTHER		0x40

struct wab_network {
	u8 bssid[6];
	u8 ssid[32];
	u8 ssid_len;		/* 0: hidden */
	u8 channel;
	u8 width;		/* MHz: 20, 40, 80, 160 */
	bool high;		/* 5 GHz */
	s8 signal;		/* dBm, the best of the last scan that heard it; 0: unknown */
	u8 security;		/* WAB_SEC_*, 0: open */
	u16 capability;
	u16 interval;		/* of the beacons, TU */
	u32 scan;		/* number of the last scan that heard it */
	u64 heard;		/* ms since the system started */
	u8 slot;		/* its place in wab_list.ie */
	u8 rates[16];		/* 500 kb/s units, bit 7: basic */
	u8 rate_count;
	u8 rsn_len;		/* the whole RSN element as sent; 0: none, or too long */
	u8 rsn[WAB_RSN_MAX];
	/* 802.11n and ac, as the access point sends them */
	bool has_ht, has_vht, has_wmm;
	u8 second;		/* the other half of a 40 MHz channel: 0 none, 1 above, 3 below */
	u8 ht[26], vht[12];	/* its capabilities */
	u8 wmm[16];		/* its queue parameters: best effort, background, video, voice */
	u8 country[2];		/* [0] = 0: not said */
};

#define WAB_IE_MAX		1100
struct wab_list {
	struct wab_network entry[WAB_NETWORKS];
	u32 count, scan;
	u16 ie_len[WAB_NETWORKS];
	u8 ie[WAB_NETWORKS][WAB_IE_MAX];	/* the elements as they were received */
};

void wab_list_clear(struct wab_list *l);
/* a new scan begins; networks not heard for keep_ms are forgotten */
void wab_list_next(struct wab_list *l, u64 now, u32 keep_ms);
/* one received frame with its checksum; true if it was a beacon or a probe answer */
bool wab_list_frame(struct wab_list *l, const u8 *frame, u32 len, const struct bcm4360_rxstatus *rs, u64 now);
/* the country most access points name; how many do */
u32 wab_list_country(const struct wab_list *l, char out[3]);
/* strongest first */
void wab_list_sort(struct wab_list *l);
/* one line of text about a network (always valid UTF-8) */
void wab_network_text(const struct wab_network *n, char *text, u32 size);

/* a probe request without checksum, to every network (name_len 0) or to one name; the bytes written */
#define WAB_PROBE_MAX		140
u32 wab_probe_request(u8 *frame, const u8 *own, u8 channel, bool high, const u8 *name, u8 name_len);

/* one network as macOS takes it (requests SCAN_RESULT and CURRENT_NETWORK) */
#define WAB_SCAN_RESULT		0x8E0
void wab_scan_result(u8 out[WAB_SCAN_RESULT], const struct wab_network *n, const u8 *ie, u32 ie_len, u64 now);
/* the channel flags of macOS */
u32 wab_channel_flags(bool high, u8 width);
/* the card's number of the 20, 40 or 80 MHz channel a channel is a part of */
u16 wab_channel_spec(u8 channel, u32 width);

#ifdef __cplusplus
}
#endif
#endif
