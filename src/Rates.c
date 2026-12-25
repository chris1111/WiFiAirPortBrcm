/*
 * WiFiAirPortBrcm - see Rates.h. For every rate the share of the frames that
 * arrived is kept; the rate that carries most is used. Now and then a few
 * frames go out at a faster one to learn whether it works by now.
 */
#include "Rates.h"

#define SET osl_memset

enum { LOOK_MS = 100, TRIAL_FRAMES = 16 };

/* bits per symbol of one stream at 20 MHz, by MCS */
static const u16 bits20[10] = { 26, 52, 78, 104, 156, 208, 234, 260, 312, 0 };
static const u16 bits40[10] = { 54, 108, 162, 216, 324, 432, 486, 540, 648, 720 };
static const u16 bits80[10] = { 117, 234, 351, 468, 702, 936, 1053, 1170, 1404, 1560 };

u32 wab_rate_speed(u8 enc, u8 rate, u8 nss, u8 bw, bool sgi)
{
	const u16 *bits = bw == 2 ? bits80 : bw == 1 ? bits40 : bits20;
	u32 v;

	if (!enc)
		return rate * 5u;
	if (enc == 1)
		nss = rate / 8 + 1, rate &= 7;
	if (rate > 9 || !nss)
		return 0;
	/* a symbol lasts 4 us, 3.6 with the short interval */
	v = bits[rate] * (u32)nss * 100;
	return sgi ? v / 36 : v / 40;
}

static void add(struct wab_rates *r, u8 enc, u8 rate, u8 nss, u8 bw, bool sgi)
{
	struct wab_rate *e;

	if (r->count >= WAB_RATE_MAX)
		return;
	e = &r->rate[r->count];
	SET(e, 0, sizeof(*e));
	e->air.enc = enc;
	e->air.rate = rate;
	e->air.nss = nss;
	e->air.bw = bw;
	e->air.flags = sgi ? BCM4360_TX_SGI : 0;
	e->speed = (u16)wab_rate_speed(enc, rate, nss, bw, sgi);
	if (e->speed)
		r->count++;
}

static bool offers(const struct wab_network *ap, u8 rate)
{
	u32 i;

	for (i = 0; i < ap->rate_count; i++)
		if ((ap->rates[i] & 0x7F) == rate)
			return true;
	return false;
}

void wab_rates_start(struct wab_rates *r, const struct wab_network *ap, bool ht, bool vht, u8 width, u8 streams)
{
	static const u8 ofdm[8] = { 12, 18, 24, 36, 48, 72, 96, 108 }, cck[4] = { 2, 4, 11, 22 };
	u8 bw = width == 80 ? 2 : width == 40 ? 1 : 0, s, m;
	u32 i;

	SET(r, 0, sizeof(*r));
	if (!streams)
		streams = 1;
	if (streams > 3)
		streams = 3;
	if (vht) {
		u16 map = (u16)(ap->vht[4] | ap->vht[5] << 8);
		bool sgi = bw == 2 ? ap->vht[0] & 0x20 : ap->ht[0] & (bw ? 0x40 : 0x20);

		for (s = 1; s <= streams; s++) {
			u8 top = (map >> (2 * (s - 1))) & 3;

			if (top == 3)
				break;
			for (m = 0; m <= 7 + top; m++) {
				if (m == 9 && !bw)		/* does not exist, or only for three streams */
					continue;
				if (m == 6 && s == 3 && bw == 2)
					continue;
				add(r, 2, m, s, bw, sgi);
			}
		}
	}
	if (!r->count && ht) {
		bool sgi = ap->ht[0] & (bw ? 0x40 : 0x20);

		for (s = 0; s < streams; s++)
			for (m = 0; m < 8; m++)
				if (ap->ht[3 + s] & 1 << m)
					add(r, 1, s * 8 + m, s + 1, bw, sgi);
	}
	if (!r->count) {
		for (i = 0; i < 8; i++)
			if (offers(ap, ofdm[i]))
				add(r, 0, ofdm[i], 1, 0, false);
		for (i = 0; i < 4 && !r->count && !ap->high; i++)
			if (offers(ap, cck[i]))
				add(r, 0, cck[i], 1, 0, false);
		if (!r->count)
			add(r, 0, ap->high ? 12 : 2, 1, 0, false);
	}
	/* a careful beginning: one stream, a middle rate */
	r->best = r->count > 8 ? 3 : r->count / 2;
	r->second = r->best ? r->best - 1 : 0;
	r->safe = 0;
}

static void slot(struct bcm4360_txparams *p, const struct wab_rate *e, u8 tries)
{
	struct bcm4360_txrate *t = &p->rates[p->nrates++];

	*t = e->air;
	t->tries = tries;
}

u8 wab_rates_give(struct wab_rates *r, struct bcm4360_txparams *p)
{
	u8 first = r->best, order[3], i, last;

	r->since++;
	p->nrates = 0;
	order[0] = r->second, order[1] = r->safe, order[2] = 0;
	if (r->trial_left) {
		r->trial_left--;
		first = r->trial;
		order[0] = r->best;
	}
	slot(p, &r->rate[first], 2);
	for (i = 0, last = first; i < 3; i++) {
		/* only ever slower ones */
		if (order[i] == last || r->rate[order[i]].speed > r->rate[last].speed)
			continue;
		last = order[i];
		slot(p, &r->rate[last], 2);
	}
	return first;
}

void wab_rates_sent(struct wab_rates *r, u8 first, const struct bcm4360_txstatus *ts)
{
	struct wab_rate *e;
	u32 tried = 1, arrived = ts->acked;

	if (first >= r->count)
		return;
	e = &r->rate[first];
	if (ts->ampdu) {
		if (!ts->ampdu_len)		/* told by the first frame of the aggregate */
			return;
		tried = ts->ampdu_len;
		arrived = ts->ampdu_ack_len < tried ? ts->ampdu_ack_len : tried;
		if (ts->rate_idx)		/* part of it needed the slower rate */
			arrived /= 2;
	} else if (ts->rate_idx) {
		tried = 2, arrived = 0;
	} else if (ts->tries > 1) {
		tried = ts->tries;
	}
	if (e->tried < 30000) {
		e->tried += (u16)tried;
		e->arrived += (u16)arrived;
	}
}

static u32 worth(const struct wab_rate *e)
{
	if (!e->known || e->share < 100)
		return 0;
	return (u32)e->speed * (e->share > 950 ? 950 : e->share);
}

void wab_rates_tick(struct wab_rates *r, u64 now)
{
	u32 i, top = 0, next = 0, sure = 0, best_turn = 0xFFFFFFFF;
	bool any = false, active = r->since != 0;
	int candidate = -1;
	u32 fell = 0, k;

	if (now < r->next)
		return;
	r->next = now + LOOK_MS;
	r->since = 0;
	if (!active || !r->count)
		return;
	r->looks++;
	for (i = 0; i < r->count; i++) {
		struct wab_rate *e = &r->rate[i];

		if (e->tried) {
			u32 share = e->arrived * 1000u / e->tried;

			if (!e->known)
				e->share = (u16)share;
			else if (share < e->share / 2u)	/* fast down, slowly up */
				e->share = (u16)((e->share + 3u * share) / 4);
			else
				e->share = (u16)((e->share * 2u + share) / 3);
			e->known = true;
			fell |= share < 300 ? 1u << i : 0;
			e->tried = e->arrived = 0;
			if (share < 300 && i != r->best) {	/* does not work: leave it in peace, longer each time */
				e->pause = e->pause ? (e->pause < 60 ? e->pause * 2 : 120) : 4;
				e->rest = e->pause;
			} else if (share > 600) {
				e->pause = 0;
			}
		} else if (e->rest) {
			e->rest--;
		}
	}
	/* what was learned about the faster ones in better times counts no more */
	for (i = 0; i < r->count; i++)
		for (k = 0; (fell & 1u << i) && k < r->count; k++) {
			const struct wab_rate *e = &r->rate[i];
			struct wab_rate *h = &r->rate[k];

			if (k != i && h->air.enc == e->air.enc && h->speed > e->speed && h->air.nss >= e->air.nss &&
			    h->share > e->share && (e->air.enc != 2 || h->air.rate >= e->air.rate))
				h->share = e->share;
		}
	for (i = 0; i < r->count; i++)
		any |= worth(&r->rate[i]) != 0;
	if (any) {
		u8 best = r->best, second = 0, safe = 0;

		for (i = 0; i < r->count; i++)
			if (worth(&r->rate[i]) > top)
				top = worth(&r->rate[i]), best = (u8)i;
		for (i = 0; i < r->count; i++) {
			const struct wab_rate *e = &r->rate[i];

			if (i != best && e->speed < r->rate[best].speed && worth(e) > next)
				next = worth(e), second = (u8)i;
			if (e->known && e->share >= 850 && e->speed < r->rate[best].speed && e->speed > sure)
				sure = e->speed, safe = (u8)i;
		}
		r->best = best;
		r->second = second;
		r->safe = safe;
	} else if (r->rate[r->best].known) {		/* nothing arrives: one step down */
		for (i = 0, next = 0; i < r->count; i++)
			if (r->rate[i].speed < r->rate[r->best].speed && r->rate[i].speed > next)
				next = r->rate[i].speed, candidate = (int)i;
		if (candidate >= 0)
			r->best = (u8)candidate;
		r->second = r->safe = 0;
		r->trial_left = 0;
		return;
	}
	/* every second look: the next faster rate not tried for the longest time */
	r->trial_left = 0;
	if (r->looks & 1)
		return;
	for (i = 0; i < r->count; i++) {
		const struct wab_rate *e = &r->rate[i];

		if (i == r->best || e->rest || e->speed <= r->rate[r->best].speed)
			continue;
		if (e->turn < best_turn || (e->turn == best_turn && e->speed < r->rate[candidate].speed))
			best_turn = e->turn, candidate = (int)i;
	}
	if (candidate >= 0) {
		r->trial = (u8)candidate;
		r->trial_left = TRIAL_FRAMES;
		r->rate[candidate].turn = r->looks;
	}
}
