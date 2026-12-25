/*
 * WiFiAirPortBrcm - see Order.h
 */
#include "Order.h"

enum { WAIT_MS = 60 };

struct chain { struct wab_packet *head, *tail; };

static void add(struct chain *c, struct wab_packet *p)
{
	p->next = NULL;
	if (c->tail)
		c->tail->next = p;
	else
		c->head = p;
	c->tail = p;
}

/* gives out what stands at the head and moves on by one */
static void step(struct wab_order *o, struct chain *c)
{
	u32 at = o->head % WAB_WINDOW;

	if (o->slot[at]) {
		add(c, o->slot[at]);
		o->slot[at] = NULL;
		o->held--;
	} else {
		o->missed++;
	}
	o->head = (o->head + 1) & 0xFFF;
}

static void ready(struct wab_order *o, struct chain *c)
{
	while (o->held && o->slot[o->head % WAB_WINDOW])
		step(o, c);
}

void wab_order_start(struct wab_order *o, u16 first, u8 size)
{
	wab_order_stop(o);
	o->on = true;
	o->head = first & 0xFFF;
	o->size = size && size <= WAB_WINDOW ? size : WAB_WINDOW;
}

void wab_order_stop(struct wab_order *o)
{
	u32 i;

	for (i = 0; i < WAB_WINDOW && o->held; i++)
		if (o->slot[i]) {
			osl_pktfree(NULL, o->slot[i], false);
			o->slot[i] = NULL;
			o->held--;
		}
	o->held = 0;
	o->on = false;
}

struct wab_packet *wab_order_take(struct wab_order *o, struct wab_packet *p, u16 seq, u64 now)
{
	struct chain c = { NULL, NULL };
	u32 ahead = (seq - o->head) & 0xFFF, at;

	if (ahead >= 2048) {			/* given out before, or given up */
		osl_pktfree(NULL, p, false);
		return NULL;
	}
	if (ahead >= o->size) {			/* the window moves on */
		u32 go = ahead - o->size + 1;

		while (go && o->held)
			step(o, &c), go--;
		o->missed += go;
		o->head = (o->head + go) & 0xFFF;
	}
	at = seq % WAB_WINDOW;
	if (o->slot[at]) {
		osl_pktfree(NULL, p, false);	/* sent twice */
	} else {
		o->slot[at] = p;
		o->since[at] = now;
		o->held++;
	}
	ready(o, &c);
	return c.head;
}

struct wab_packet *wab_order_skip(struct wab_order *o, u16 first)
{
	struct chain c = { NULL, NULL };
	u32 go = (first - o->head) & 0xFFF;

	if (go >= 2048)				/* an old one */
		return NULL;
	while (go && o->held)
		step(o, &c), go--;
	o->missed += go;
	o->head = (o->head + go) & 0xFFF;
	ready(o, &c);
	return c.head;
}

struct wab_packet *wab_order_late(struct wab_order *o, u64 now)
{
	struct chain c = { NULL, NULL };
	u32 k;

	while (o->held) {
		for (k = 0; k < o->size && !o->slot[(o->head + k) % WAB_WINDOW]; k++)
			;
		if (k == o->size || now < o->since[(o->head + k) % WAB_WINDOW] + WAIT_MS)
			break;
		while (k--)
			step(o, &c);
		ready(o, &c);
	}
	return c.head;
}
