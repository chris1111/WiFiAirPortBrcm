/*
 * WiFiAirPortBrcm - Apple's direct link between devices (awdl0), the part that is only frames and time: which
 * devices are around, which one gives the time, when to be on which channel, and the frames
 * that say so. Nothing here touches the card: the driver gives frames and the time in, and
 * takes frames and the channel out.
 */
#ifndef WAB_DIRECT_H
#define WAB_DIRECT_H

#include "Glue.h"
#include "Services.h"
#ifdef __cplusplus
extern "C" {
#endif

#define WAB_DIRECT_PEERS	16
#define WAB_DIRECT_SLOTS	16
#define WAB_DIRECT_FRAME_MAX	1200
#define WAB_DIRECT_TU		1024u	/* microseconds */

/* a channel as the frames write it: its number and its operating class; 0 = not listening */
struct wab_direct_channel {
	u8 number, op_class;
};

/* the values that decide which device gives the time */
struct wab_direct_order {
	u8 top[6];		/* the device that gives the time */
	u8 parent[6];		/* the one it is heard from */
	u32 counter, distance, metric, self_metric, group, self_counter;
};

struct wab_direct_peer {
	int used, has_order, has_time, has_channels;
	u8 mac[6];
	s8 rssi;
	u8 version, kind;
	u64 heard;		/* the last frame */
	u64 indicated;		/* the last full one (service and data information) */
	u64 turned;		/* when the counter it reports last moved on */
	u64 settled;		/* when its channels last changed */
	u64 start;		/* when its window number `number` began, on our clock */
	u16 number;
	struct wab_direct_order order;
	struct wab_direct_channel channels[WAB_DIRECT_SLOTS];
};

struct wab_direct {
	u8 mac[6];
	char country[2];
	struct wab_direct_order order;
	u64 start;		/* when window number `number` began */
	u16 number;
	u64 turned;		/* when the counter last moved */
	u64 next_sync, next_full;
	/* a whole sequence spent on the social channel: two devices whose windows never
	 * meet would otherwise not hear each other */
	u64 search, search_end;
	u8 social;
	struct wab_direct_channel channels[WAB_DIRECT_SLOTS];
	u8 meeting[WAB_DIRECT_SLOTS];	/* where the nearest device is met, slot by slot; 0 = as usual */
	struct wab_direct_peer peer[WAB_DIRECT_PEERS];
	u8 infra_bssid[6];
	u8 infra_channel;
	u8 allowed;		/* WAB_DIRECT_CH_*: where the card may send */
	u8 streams;		/* antennas; 0: 802.11n is not offered */
	u32 round;		/* searches done */
	int rest;		/* AirDrop is not in use: the network has the card */
	int single;		/* the card hears the network or the link, never both: also on the same channel */
	u8 with[6];		/* the device packets are exchanged with */
	u64 with_until;
	u32 sent_sync, sent_full, received, refused, followed;
	struct wab_services *services;	/* what the full frames announce, or 0 */
};

/* the channels where the devices meet */
#define WAB_DIRECT_CH_6		1
#define WAB_DIRECT_CH_44	2
#define WAB_DIRECT_CH_149	4

/* `social`: 6, 44 or 149, where the search begins; `counter`: never lower than the last time,
 * the others take a lower one for an old frame */
void wab_direct_start(struct wab_direct *d, const u8 *mac, const char *country, u8 social,
		      u8 allowed, u8 streams, u32 counter, u32 seed, u64 now);
void wab_direct_allow(struct wab_direct *d, u8 allowed);
/* packets go to or come from `mac`: its channels are followed for a while */
void wab_direct_busy(struct wab_direct *d, const u8 *mac, u64 now);
void wab_direct_infra(struct wab_direct *d, const u8 *bssid, u8 channel);
/* 1: nobody uses the link, so the card stays with the network; 0: as usual, beginning with a search */
void wab_direct_rest(struct wab_direct *d, int rest, u64 now);
/* what is announced changed: a full frame as soon as possible */
void wab_direct_announce(struct wab_direct *d);

/* the body of an action frame from `from`; `now`: when it ended on the air. 1 if it is one of ours */
int wab_direct_input(struct wab_direct *d, const u8 *from, const u8 *body, u32 len, int rssi, u64 now);

/* moves the windows on, forgets who left, elects; returns when to call again */
u64 wab_direct_tick(struct wab_direct *d, u64 now);

/* the body of the frame due now, or 0; it goes to ff:ff:ff:ff:ff:ff with BSSID wab_direct_bssid */
u32 wab_direct_output(struct wab_direct *d, u8 *body, u32 max, u64 now);

/* the channel to be on now, 0 = none (the network may have the card) */
u8 wab_direct_channel(const struct wab_direct *d, u64 now);
/* how long the channel above still holds, in microseconds */
u32 wab_direct_left(const struct wab_direct *d, u64 now);
/* the slot in work, 0 to 15 */
u32 wab_direct_slot(const struct wab_direct *d, u64 now);
/* the place of a device in d->peer, or -1 */
int wab_direct_find(const struct wab_direct *d, const u8 *mac);
/* 1 when `mac` listens now on our channel */
int wab_direct_reachable(const struct wab_direct *d, const u8 *mac, u64 now);

extern const u8 wab_direct_bssid[6];

#ifdef __cplusplus
}
#endif
#endif
