/*
 * WiFiAirPortBrcm - the rate of what we send, chosen from what arrived:
 * 802.11a/b/g, n and ac. Plain C, no IOKit.
 */
#ifndef WAB_RATES_H
#define WAB_RATES_H
#include "Networks.h"
#ifdef __cplusplus
extern "C" {
#endif

#define WAB_RATE_MAX	32

struct wab_rate {
	struct bcm4360_txrate air;
	u16 speed;		/* 100 kb/s */
	u16 share;		/* of the frames that arrive, 0..1000 */
	bool known;		/* share was measured */
	u16 tried, arrived;	/* since the last look */
	u8 rest, pause;		/* looks to wait before it is tried again; the next wait */
	u32 turn;		/* when it was tried last */
};

struct wab_rates {
	struct wab_rate rate[WAB_RATE_MAX];
	u8 count, best, second, safe;
	u8 trial, trial_left;	/* the rate on trial, and for how many frames more */
	u32 looks, since;	/* frames since the last look */
	u64 next;
};

/* what we may use to this access point. width: MHz in use; streams: ours; 0 = no n / no ac */
void wab_rates_start(struct wab_rates *r, const struct wab_network *ap, bool ht, bool vht, u8 width, u8 streams);
/* fills the rates of one frame; returns the place of the first one */
u8 wab_rates_give(struct wab_rates *r, struct bcm4360_txparams *p);
/* what became of a frame whose first rate was `first` */
void wab_rates_sent(struct wab_rates *r, u8 first, const struct bcm4360_txstatus *ts);
/* every 50 ms or so */
void wab_rates_tick(struct wab_rates *r, u64 now);
/* 100 kb/s */
u32 wab_rate_speed(u8 enc, u8 rate, u8 nss, u8 bw, bool sgi);

#ifdef __cplusplus
}
#endif
#endif
