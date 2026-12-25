/*
 * WiFiAirPortBrcm - see Direct.h. Plain C, no IOKit, no memory asked for, no lock:
 * the driver calls everything here from its own work loop.
 */
#include "Direct.h"

const u8 wab_direct_bssid[6] = { 0x00, 0x25, 0x00, 0xFF, 0x94, 0x73 };

enum {
	HEAD = 16,			/* before the first block of a frame */
	SYNC = 0, FULL = 3,		/* the two kinds of frame */
	WINDOW_TU = 16,			/* one window */
	SLOT_WINDOWS = 4,		/* a channel holds for four of them */
	SLOT_US = WINDOW_TU * SLOT_WINDOWS * 1024,
	GONE_MS = 3000,			/* no longer able to give the time */
	FORGET_MS = 10000,
	TURN_MS = 1000,
	SETTLED_MS = 3000,		/* channels that stand still this long are those of a device that will not come to ours */
	STALE_MS = 6000,		/* a counter that stands still belongs to a device that left */
	SEARCH_ALONE_MS = 3000, SEARCH_MS = 10000,
	ALONE_TU = 48,			/* nobody around: more often, to be heard in a short visit */
	SYNC_TU = 110, FULL_TU = 128,
	EDGE_US = 3000,			/* nothing is sent this near to a change of channel */
	LONG_US = 1500,			/* a full frame may take this much longer on the air */
	BUSY_MS = 2000,
	METRIC = 65,			/* the default of macOS */
	OWN_VERSION = 0x52, OWN_KIND = 1,
};

enum {					/* the blocks of a frame */
	B_SYNC = 4, B_SERVICE = 6, B_RATES = 7, B_DATA = 12, B_CHANNELS = 18, B_TREE = 20,
	B_VERSION = 21, B_ORDER = 24,
};

static u16 get16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
static u32 get32(const u8 *p) { return get16(p) | (u32)get16(p + 2) << 16; }
static void put16(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void put32(u8 *p, u32 v) { put16(p, (u16)v); put16(p + 2, (u16)(v >> 16)); }
static u64 ms(u32 v) { return (u64)v * 1000; }
/* a frame may carry a time a little ahead of the clock read next */
static u64 since(u64 then, u64 now) { return now > then ? now - then : 0; }
static u64 tu(u32 v) { return (u64)v * WAB_DIRECT_TU; }

static void copy(u8 *to, const u8 *from, u32 n) { while (n--) *to++ = *from++; }
static void clear(void *p, u32 n) { u8 *b = p; while (n--) *b++ = 0; }

static int compare(const u8 *a, const u8 *b)
{
	u32 i;

	for (i = 0; i < 6; i++)
		if (a[i] != b[i])
			return a[i] < b[i] ? -1 : 1;
	return 0;
}

static struct wab_direct_channel on(u8 number)
{
	struct wab_direct_channel c;

	c.number = number;
	c.op_class = number == 0 ? 0 : number <= 14 ? 81 : number <= 48 ? 115 :
		     number <= 64 ? 118 : number <= 144 ? 121 : 124;
	return c;
}

static int may_use(u8 allowed, u8 number)
{
	if (!number)
		return 0;
	if (number <= 11)
		return allowed & WAB_DIRECT_CH_6;
	if (number >= 36 && number <= 48)
		return allowed & WAB_DIRECT_CH_44;
	return number >= 149 && number <= 165 && (allowed & WAB_DIRECT_CH_149);
}

/* The device to meet: the nearest one that goes by our time. An iPhone on a network uses more than one
 * meeting channel (44 in one slot, 149 in the next): it is met where it is, slot by slot. The one that
 * gives the time stays where it is until the other one's channels stand still, so that two devices
 * never go on changing places. */
static void meet(struct wab_direct *d, u64 now)
{
	int leads = !compare(d->order.top, d->mac), best = -1;
	u32 i;

	for (i = 0; i < WAB_DIRECT_PEERS; i++) {
		const struct wab_direct_peer *p = &d->peer[i];

		if (!p->used || !p->has_channels || !p->has_time || !p->has_order ||
		    since(p->heard, now) > ms(GONE_MS) || compare(p->order.top, d->order.top))
			continue;
		if (best < 0 || p->rssi > d->peer[best].rssi)
			best = (int)i;
	}
	if (best >= 0 && leads && since(d->peer[best].settled, now) < ms(SETTLED_MS))
		return;
	for (i = 0; i < WAB_DIRECT_SLOTS; i++)
		d->meeting[i] = best < 0 ? 0 : d->peer[best].channels[i].number;
}

/* where to be in each slot: the usual ones, or those of the device packets are exchanged with */
static void plan(struct wab_direct *d, u64 now)
{
	static const u8 listening[WAB_DIRECT_SLOTS] = { 1, 1, 1, 0, 0, 0, 0, 0, 2, 1, 1, 0, 0, 0, 0, 0 };
	int with = now < d->with_until ? wab_direct_find(d, d->with) : -1;
	u32 i;

	if (d->rest) {
		/* where the network is, when the others can meet there; else one slot, and not each time */
		u8 home = d->infra_channel;
		int there = !d->single && (home == 6 || home == 44 || home == 149) && may_use(d->allowed, home);

		for (i = 0; i < WAB_DIRECT_SLOTS; i++)
			d->channels[i] = on(there ? (listening[i] ? home : 0) :
					    i == 0 && may_use(d->allowed, d->social) ? d->social : 0);
		return;
	}
	meet(d, now);
	for (i = 0; i < WAB_DIRECT_SLOTS; i++) {
		u8 n = listening[i] == 1 ? d->social : listening[i] == 2 ? 6 : 0;

		if (with >= 0 && d->peer[with].has_channels) {
			u8 its = d->peer[with].channels[i].number;

			/* the network keeps a few slots, or it would send the card away */
			if (may_use(d->allowed, its) && !(d->infra_channel && (i == 6 || i == 7 || i == 14 || i == 15)))
				n = its;
		} else if (listening[i] && may_use(d->allowed, d->meeting[i])) {
			n = d->meeting[i];
		}
		if (!may_use(d->allowed, n))
			n = 0;
		d->channels[i] = on(n);
	}
}

/* ---- time ---- */

static u32 slot_of(u16 number) { return (number / SLOT_WINDOWS) % WAB_DIRECT_SLOTS; }

/* brings (start, number) to the slot that holds at `now`; start is that of a slot, not of a window */
static void advance(u64 *start, u16 *number, u64 now)
{
	u64 n;

	if (now < *start)
		return;
	n = (now - *start) / SLOT_US;
	*start += n * SLOT_US;
	*number = (u16)(*number + (u16)(n * SLOT_WINDOWS));
}

static const struct wab_direct_channel *channel_at(const struct wab_direct_channel *c, u64 start,
						   u16 number, u64 now)
{
	advance(&start, &number, now);
	return &c[slot_of(number)];
}

/* ---- who gives the time ---- */

static void own_order(struct wab_direct *d)
{
	copy(d->order.top, d->mac, 6);
	copy(d->order.parent, d->mac, 6);
	d->order.counter = d->order.self_counter;
	d->order.distance = 0;
	d->order.metric = d->order.self_metric;
}

static int may_lead(const struct wab_direct *d, const struct wab_direct_peer *p, u64 now)
{
	return p->used && p->has_order && p->has_time && since(p->heard, now) <= ms(GONE_MS) &&
	       since(p->turned, now) <= ms(STALE_MS) &&
	       p->order.group == d->order.group && p->order.distance < 10 &&
	       compare(p->order.top, d->mac) && compare(p->order.parent, d->mac);
}

/* 1 when the time of `a` is worth more than that of `b` */
static int better(const struct wab_direct_order *a, const struct wab_direct_order *b)
{
	int same = compare(a->top, b->top);

	if (!same) {
		if (a->counter != b->counter)
			return a->counter > b->counter;
		return a->distance < b->distance;
	}
	if (a->metric != b->metric)
		return a->metric > b->metric;
	return same > 0;
}

static void elect(struct wab_direct *d, u64 now)
{
	struct wab_direct_peer *best = 0;
	struct wab_direct_order self;
	u32 i;

	for (i = 0; i < WAB_DIRECT_PEERS; i++) {
		struct wab_direct_peer *p = &d->peer[i];

		if (may_lead(d, p, now) && (!best || better(&p->order, &best->order)))
			best = p;
	}
	self = d->order;
	copy(self.top, d->mac, 6);
	self.metric = d->order.self_metric;
	if (!best || better(&self, &best->order)) {
		if (compare(d->order.top, d->mac))
			d->turned = now;
		own_order(d);
		return;
	}
	copy(d->order.top, best->order.top, 6);
	copy(d->order.parent, best->mac, 6);
	d->order.counter = best->order.counter;
	d->order.distance = best->order.distance + 1;
	d->order.metric = best->order.metric;
	/* everybody around it meets on the channel of its first slot */
	if (best->has_channels && may_use(d->allowed, best->channels[0].number) &&
	    (best->channels[0].number == 44 || best->channels[0].number == 149 || best->channels[0].number == 6))
		d->social = best->channels[0].number;
	/* its time is ours from here on */
	if (d->start != best->start || d->number != best->number) {
		d->start = best->start;
		d->number = best->number;
		advance(&d->start, &d->number, now);
		d->followed++;
	}
}

/* ---- frames in ---- */

static int read_channels(struct wab_direct_channel *c, const u8 *p, u32 n)
{
	u32 i, count, wide;

	if (n < 6)
		return 0;
	count = p[0] + 1u;
	/* one byte for a channel, or two: 1 = flags and number, 3 = number and class */
	wide = p[1] == 1 || p[1] == 3 ? 2 : p[1] == 0 ? 1 : 0;
	if (count != WAB_DIRECT_SLOTS || !wide || n < 6 + count * wide)
		return 0;
	for (i = 0; i < count; i++) {
		const u8 *q = p + 6 + i * wide;

		c[i] = p[1] == 3 ? on(q[0]) : on(p[1] == 1 ? q[1] : q[0]);
		if (p[1] == 3 && q[0])
			c[i].op_class = q[1];
	}
	return 1;
}

static struct wab_direct_peer *place(struct wab_direct *d, const u8 *mac)
{
	int known = wab_direct_find(d, mac);
	struct wab_direct_peer *p = known < 0 ? 0 : &d->peer[known], *old = 0;
	u32 i;

	for (i = 0; !p && i < WAB_DIRECT_PEERS; i++) {
		struct wab_direct_peer *q = &d->peer[i];

		if (!q->used) {
			old = q;
			break;
		}
		if (!old || q->heard < old->heard)
			old = q;
	}
	if (p)
		return p;
	clear(old, sizeof *old);
	copy(old->mac, mac, 6);
	old->used = 1;
	return old;
}

int wab_direct_input(struct wab_direct *d, const u8 *from, const u8 *f, u32 len, int rssi, u64 now)
{
	const u8 *b, *end = f + len;
	const u8 *time = 0, *order = 0, *channels = 0, *version = 0;
	u32 n, channels_len = 0, late, down;
	struct wab_direct_peer *p;

	/* vendor action, Apple's number, type 8, version 1.x, the two kinds we know */
	if (len < HEAD || f[0] != 127 || f[1] != 0x00 || f[2] != 0x17 || f[3] != 0xF2 || f[4] != 8 ||
	    f[5] >> 4 != 1 || (f[6] != SYNC && f[6] != FULL))
		return 0;
	if ((from[0] & 1) || !compare(from, d->mac))
		return 0;
	for (b = f + HEAD; b < end; b += 3 + n) {
		if (end - b < 3)
			goto bad;
		n = get16(b + 1);
		if (n > (u32)(end - b) - 3)
			goto bad;
		if (b[0] == B_SYNC && n >= 33)
			time = b + 3;
		else if (b[0] == B_ORDER && n >= 40)
			order = b + 3;
		else if (b[0] == B_CHANNELS) {
			channels = b + 3;
			channels_len = n;
		} else if (b[0] == B_VERSION && n >= 2)
			version = b + 3;
	}
	if (time && (get16(time + 5) != WINDOW_TU || time[0x1B] != SLOT_WINDOWS))
		time = 0;		/* not a rhythm we know: heard, never followed */

	p = place(d, from);
	p->heard = now;
	p->rssi = (s8)rssi;
	d->received++;
	if (f[6] == FULL)
		p->indicated = now;
	if (version) {
		p->version = version[0];
		p->kind = version[1];
	}
	if (channels) {
		struct wab_direct_channel before[WAB_DIRECT_SLOTS];

		copy((u8 *)before, (const u8 *)p->channels, sizeof before);
		if (read_channels(p->channels, channels, channels_len)) {
			for (n = 0; n < WAB_DIRECT_SLOTS && before[n].number == p->channels[n].number; n++)
				;
			if (!p->has_channels || n < WAB_DIRECT_SLOTS)
				p->settled = now;
			p->has_channels = 1;
		}
	}
	if (order) {
		if (!p->has_order || compare(p->order.top, order) || get32(order + 12) > p->order.counter ||
		    since(p->turned, now) > ms(STALE_MS) + ms(GONE_MS))
			p->turned = now;
		copy(p->order.top, order, 6);
		copy(p->order.parent, order + 6, 6);
		p->order.counter = get32(order + 12);
		p->order.distance = get32(order + 16);
		p->order.metric = get32(order + 20);
		p->order.self_metric = get32(order + 24);
		p->order.group = get32(order + 28);
		p->order.self_counter = get32(order + 36);
		p->has_order = 1;
	}
	if (time) {
		/* what is left of the slot was written at one moment, sent at another */
		late = get32(f + 8) - get32(f + 12);
		down = get16(time + 1) * WAB_DIRECT_TU;
		if (late < SLOT_US && down <= SLOT_US && late <= down) {
			u64 next = now + down - late;

			p->number = (u16)(get16(time + 0x1D) & ~(SLOT_WINDOWS - 1));
			p->start = next >= SLOT_US ? next - SLOT_US : 0;
			p->has_time = 1;
		}
	}
	elect(d, now);
	return 1;
bad:
	d->refused++;
	return 0;
}

/* ---- frames out ---- */

struct out { u8 *p; u32 n, max; int full; };

static u8 *block(struct out *o, u8 type, u32 len)
{
	u8 *b = o->p + o->n;

	if (o->full || o->n + 3 + len > o->max) {
		o->full = 1;
		return 0;
	}
	clear(b, 3 + len);
	b[0] = type;
	put16(b + 1, (u16)len);
	o->n += 3 + len;
	return b + 3;
}

static void write_channels(const struct wab_direct *d, u8 *p)
{
	u32 i;

	p[0] = WAB_DIRECT_SLOTS - 1;
	p[1] = 3;
	p[3] = SLOT_WINDOWS - 1;
	put16(p + 4, 0xFFFF);
	for (i = 0; i < WAB_DIRECT_SLOTS; i++) {
		p[6 + 2 * i] = d->channels[i].number;
		p[7 + 2 * i] = d->channels[i].op_class;
	}
}

static void write_time(const struct wab_direct *d, u8 *p, u64 now)
{
	u32 into = (u32)(since(d->start, now) / WAB_DIRECT_TU), window = into / WINDOW_TU;
	u32 next = (slot_of(d->number) + 1) % WAB_DIRECT_SLOTS;

	p[0] = d->channels[next].number;
	put16(p + 1, (u16)(WINDOW_TU * SLOT_WINDOWS - into));
	p[3] = d->channels[slot_of(d->number)].number;
	put16(p + 5, WINDOW_TU);
	put16(p + 7, SYNC_TU);
	put16(p + 9, 0x1800);
	put16(p + 11, WINDOW_TU);
	put16(p + 13, WINDOW_TU);
	put16(p + 15, (u16)(WINDOW_TU - into % WINDOW_TU));
	p[17] = p[18] = p[19] = p[20] = SLOT_WINDOWS - 1;
	copy(p + 21, d->order.parent, 6);
	p[27] = SLOT_WINDOWS;
	put16(p + 29, (u16)(d->number + window));
	write_channels(d, p + 33);
}

static void write_order(const struct wab_direct *d, u8 *p)
{
	copy(p, d->order.top, 6);
	copy(p + 6, d->order.parent, 6);
	put32(p + 12, d->order.counter);
	put32(p + 16, d->order.distance);
	put32(p + 20, d->order.metric);
	put32(p + 24, d->order.self_metric);
	put32(p + 28, d->order.group);
	put32(p + 36, d->order.self_counter);
}

static void write_data(const struct wab_direct *d, u8 *p)
{
	put16(p, 0x9B03);
	p[2] = (u8)d->country[0];
	p[3] = (u8)d->country[1];
	put16(p + 5, d->allowed);	/* the meeting channels it can use, in the same order */
	copy(p + 7, d->infra_bssid, 6);
	put16(p + 13, d->infra_channel);
	copy(p + 15, d->mac, 6);
	put16(p + 21, 4);
	put16(p + 27, 1);
	put32(p + 31, d->order.counter);
	put32(p + 43, d->sent_full);
}

u32 wab_direct_output(struct wab_direct *d, u8 *f, u32 max, u64 now)
{
	struct out o = { f, HEAD, max, 0 };
	u32 i, others;
	u8 kind, *p;
	int full;

	wab_direct_tick(d, now);
	full = now >= d->next_full;
	if (now < d->start || max < HEAD || (!full && now < d->next_sync) ||
	    !wab_direct_channel(d, now) || wab_direct_left(d, now) < (full ? EDGE_US + LONG_US : EDGE_US) ||
	    now - d->start < EDGE_US)
		return 0;
	kind = full ? FULL : SYNC;
	clear(f, HEAD);
	f[0] = 127;
	f[2] = 0x17;
	f[3] = 0xF2;
	f[4] = 8;
	f[5] = 0x10;
	f[6] = kind;
	put32(f + 8, (u32)now);
	/* the blocks count in whole units: this is the moment at which they are exact */
	put32(f + 12, (u32)(now - since(d->start, now) % WAB_DIRECT_TU));
	if ((p = block(&o, B_SYNC, 33 + 6 + 2 * WAB_DIRECT_SLOTS + 2)))
		write_time(d, p, now);
	if ((p = block(&o, B_CHANNELS, 6 + 2 * WAB_DIRECT_SLOTS + 3)))
		write_channels(d, p);
	if ((p = block(&o, B_ORDER, 40)))
		write_order(d, p);
	if (full) {
		if (d->streams && (p = block(&o, B_RATES, 28))) {
			/* as in a beacon, for 20 MHz: short interval, aggregates of 64 kB */
			p[2] = 0x2C, p[3] = 0x00, p[4] = 0x17;
			p[5] = 0xFF;
			p[6] = d->streams > 1 ? 0xFF : 0;
			p[7] = d->streams > 2 ? 0xFF : 0;
		}
		if ((p = block(&o, B_DATA, 47)))
			write_data(d, p);
	}
	if ((p = block(&o, B_TREE, d->order.distance ? 12 : 6))) {
		copy(p, d->order.top, 6);
		if (d->order.distance)
			copy(p + 6, d->order.parent, 6);
	}
	if ((p = block(&o, B_VERSION, 2))) {
		p[0] = OWN_VERSION;
		p[1] = OWN_KIND;
	}
	if (full && d->services && !o.full) {
		struct wab_services *s = d->services;
		u32 summary;
		int all;

		o.n += wab_services_host(s, f + o.n, max - o.n);
		summary = o.n;
		o.n += wab_services_summary(s, f + o.n, max - o.n);
		if (o.n > summary) {
			o.n += wab_services_records(s, f + o.n, max - o.n, &all);
			if (!all)
				f[summary + 3] |= 0x20;		/* the rest is in the next ones */
		}
	} else if (full)
		block(&o, B_SERVICE, 9);
	if (o.full)
		return 0;
	for (i = 0, others = 0; i < WAB_DIRECT_PEERS; i++)
		others += d->peer[i].used;
	d->next_sync = now + tu(others ? SYNC_TU : ALONE_TU);
	if (full) {
		d->next_full = now + tu(FULL_TU);
		d->sent_full++;
	} else
		d->sent_sync++;
	return o.n;
}

/* ---- the course of things ---- */

void wab_direct_start(struct wab_direct *d, const u8 *mac, const char *country, u8 social,
		      u8 allowed, u8 streams, u32 counter, u32 seed, u64 now)
{
	clear(d, sizeof *d);
	copy(d->mac, mac, 6);
	d->country[0] = country && country[0] ? country[0] : 'X';
	d->country[1] = country && country[0] && country[1] ? country[1] : '0';
	d->allowed = allowed;
	d->streams = streams;
	d->social = may_use(allowed, social) ? social : 6;
	plan(d, now);
	d->order.self_metric = METRIC;
	d->order.self_counter = counter;
	own_order(d);
	d->start = now;
	d->number = (u16)(seed >> 16 & ~(SLOT_WINDOWS - 1));
	d->turned = now;
	d->search = now;
	d->search_end = now + SLOT_US * (WAB_DIRECT_SLOTS + 1);
}

void wab_direct_allow(struct wab_direct *d, u8 allowed) { d->allowed = allowed; }

void wab_direct_busy(struct wab_direct *d, const u8 *mac, u64 now)
{
	copy(d->with, mac, 6);
	d->with_until = now + ms(BUSY_MS);
}

void wab_direct_infra(struct wab_direct *d, const u8 *bssid, u8 channel)
{
	clear(d->infra_bssid, 6);
	if (channel && bssid)
		copy(d->infra_bssid, bssid, 6);
	d->infra_channel = channel;
}

void wab_direct_announce(struct wab_direct *d) { d->next_full = 0; }

void wab_direct_rest(struct wab_direct *d, int rest, u64 now)
{
	if (d->rest == rest)
		return;
	d->rest = rest;
	if (!rest) {
		d->search = now;
		d->search_end = now + SLOT_US * (WAB_DIRECT_SLOTS + 1);
		d->next_sync = d->next_full = 0;
	}
	plan(d, now);
}

u64 wab_direct_tick(struct wab_direct *d, u64 now)
{
	u32 i, others = 0;

	advance(&d->start, &d->number, now);
	for (i = 0; i < WAB_DIRECT_PEERS; i++) {
		struct wab_direct_peer *p = &d->peer[i];

		if (!p->used)
			continue;
		if (since(p->heard, now) > ms(FORGET_MS))
			p->used = 0;
		else if (p->has_time)
			advance(&p->start, &p->number, now);
		if (p->used)
			others++;
	}
	if (now >= d->search_end && !d->rest) {
		/* the next one, a little different on each device */
		d->search = d->search_end + ms((others ? SEARCH_MS : d->infra_channel ? 0 : SEARCH_ALONE_MS) + d->mac[5] * 3u);
		d->round++;
		if (!others) {
			/* nobody yet: the next meeting channel */
			static const u8 next[3] = { 149, 44, 6 };
			u32 k;

			for (k = 0; k < 3; k++)
				if (may_use(d->allowed, next[(d->round + k) % 3])) {
					d->social = next[(d->round + k) % 3];
					break;
				}
		}
		d->search_end = d->search + SLOT_US * (WAB_DIRECT_SLOTS + 1);
	}
	if (since(d->turned, now) >= ms(TURN_MS)) {
		d->turned = now;
		if (!compare(d->order.top, d->mac))
			d->order.counter = ++d->order.self_counter;
		elect(d, now);
	}
	plan(d, now);
	return d->start + SLOT_US;
}

u32 wab_direct_slot(const struct wab_direct *d, u64 now)
{
	u64 start = d->start;
	u16 number = d->number;

	advance(&start, &number, now);
	return slot_of(number);
}

int wab_direct_find(const struct wab_direct *d, const u8 *mac)
{
	int i;

	for (i = 0; i < WAB_DIRECT_PEERS; i++)
		if (d->peer[i].used && !compare(d->peer[i].mac, mac))
			return i;
	return -1;
}

/* A device that was heard but goes by another time, though ours is the better one, has not heard
 * us: the first slots of its own time are spent with it until it does. */
static u8 visit(const struct wab_direct *d, u64 now)
{
	u32 i;

	for (i = 0; i < WAB_DIRECT_PEERS; i++) {
		const struct wab_direct_peer *p = &d->peer[i];
		u64 start = p->start;
		u16 number = p->number;
		u32 slot;

		if (!p->used || !p->has_time || !p->has_channels || !p->has_order ||
		    !compare(p->order.top, d->order.top) || since(p->heard, now) > ms(FORGET_MS))
			continue;
		advance(&start, &number, now);
		slot = slot_of(number);
		if ((slot < 3 || slot == 8 || slot == 10) && may_use(d->allowed, p->channels[slot].number))
			return p->channels[slot].number;
	}
	return 0;
}

u8 wab_direct_channel(const struct wab_direct *d, u64 now)
{
	u32 slot = wab_direct_slot(d, now);
	u8 number;

	if (d->rest) {
		u64 start = d->start;
		u16 window = d->number;

		advance(&start, &window, now);
		number = d->channels[slot].number;
		return (number == d->infra_channel && !d->single) || !(window / (SLOT_WINDOWS * WAB_DIRECT_SLOTS) & 3) ? number : 0;
	}
	number = visit(d, now);
	if (number)
		return number;
	number = d->channels[slot].number;

	if (number || now < d->search || now >= d->search_end || !may_use(d->allowed, d->social))
		return number;
	/* With a network a search takes every second free slot: a device meets for three slots in
	 * a row, so one of them is always hit, and the network never waits longer than usual. */
	if (d->infra_channel && (slot & 1))
		return 0;
	return d->social;
}

u32 wab_direct_left(const struct wab_direct *d, u64 now)
{
	u64 start = d->start;
	u16 number = d->number;

	advance(&start, &number, now);
	return now < start ? SLOT_US : (u32)(start + SLOT_US - now);
}

int wab_direct_reachable(const struct wab_direct *d, const u8 *mac, u64 now)
{
	int at = wab_direct_find(d, mac);
	const struct wab_direct_peer *p = at < 0 ? 0 : &d->peer[at];
	u8 own = wab_direct_channel(d, now);

	return p && p->has_time && p->has_channels && own &&
	       channel_at(p->channels, p->start, p->number, now)->number == own;
}
