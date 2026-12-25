/*
 * WiFiAirPortBrcm - frames of an aggregate that had to be repeated arrive late:
 * this puts them back in order. Plain C, no IOKit.
 */
#ifndef WAB_ORDER_H
#define WAB_ORDER_H
#include "Glue.h"
#ifdef __cplusplus
extern "C" {
#endif

#define WAB_WINDOW	64
#define WAB_TIDS	8

struct wab_order {
	bool on;
	u8 size, held;
	u16 head;			/* the sequence number waited for */
	struct wab_packet *slot[WAB_WINDOW];
	u32 missed;			/* given up: they never came */
	u64 since[WAB_WINDOW];
};

void wab_order_start(struct wab_order *o, u16 first, u8 size);
/* also gives back the frames still held */
void wab_order_stop(struct wab_order *o);
/* takes one frame; what can be used now, in order, as a chain */
struct wab_packet *wab_order_take(struct wab_order *o, struct wab_packet *p, u16 seq, u64 now);
/* the sender gave up everything before `first` */
struct wab_packet *wab_order_skip(struct wab_order *o, u16 first);
/* the frames nobody should wait longer for */
struct wab_packet *wab_order_late(struct wab_order *o, u64 now);

#ifdef __cplusplus
}
#endif
#endif
