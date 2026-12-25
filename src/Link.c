/*
 * WiFiAirPortBrcm - see Link.h. The frames come from the air: every length is
 * compared before use, and a key frame is believed only after its MIC.
 */
#include "Link.h"
#include "Crypto.h"

#define COPY osl_memcpy
#define SET osl_memset

enum { ANSWER_MS = 250, ANSWER_TRIES = 5, KEYS_MS = 6000, BEACON_MS = 10000, NULL_MS = 20000 };
enum {
	KEY_VERSION = 0x0007, KEY_PAIRWISE = 0x0008, KEY_ACK = 0x0080, KEY_MIC = 0x0100,
	KEY_SECURE = 0x0200, KEY_ERROR = 0x0400, KEY_REQUEST = 0x0800, KEY_ENCRYPTED = 0x1000
};
enum { EAPOL_BYTES = 99, MIC_AT = 81 };

static const u8 snap[6] = { 0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00 };
/* RSN: CCMP for everything, password */
static const u8 our_rsn[22] = { 48, 20, 1, 0, 0, 15, 0xAC, 4, 1, 0, 0, 15, 0xAC, 4, 1, 0, 0, 15, 0xAC, 2, 0, 0 };
static const u8 rates_low[12] = { 2, 4, 11, 22, 12, 18, 24, 36, 48, 72, 96, 108 };
static const u8 rates_ofdm[8] = { 12, 18, 24, 36, 48, 72, 96, 108 };

static u16 le16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
static u16 be16(const u8 *p) { return (u16)(p[0] << 8 | p[1]); }
static bool same6(const u8 *a, const u8 *b) { return !osl_memcmp(a, b, 6); }

/* ------------------------------------------------------------- rates */

static bool offers(const struct wab_network *ap, u8 rate)
{
	u32 i;

	for (i = 0; i < ap->rate_count; i++)
		if ((ap->rates[i] & 0x7F) == rate)
			return true;
	return false;
}

/* bit i: the i-th rate of the engine's own table of the band */
u16 wab_link_basic(const struct wab_network *ap)
{
	static const u8 low[12] = { 2, 4, 11, 12, 18, 22, 24, 36, 48, 72, 96, 108 };
	const u8 *t = ap->high ? rates_ofdm : low;
	u32 n = ap->high ? 8 : 12, i, k;
	u16 mask = 0;

	for (i = 0; i < n; i++)
		for (k = 0; k < ap->rate_count; k++)
			if (ap->rates[k] == (t[i] | 0x80))
				mask |= 1u << i;
	return mask;
}

u16 wab_link_chanspec(const struct wab_link *l)
{
	u8 ch = l->ap.channel;
	u16 band = l->ap.high ? 0xC000 : 0;

	if (l->width == 80) {
		u8 low = ch < 149 ? (u8)(36 + ((ch - 36) & ~15)) : 149;

		return band | 0x2000 | (u16)((ch - low) / 4) << 8 | (low + 6);
	}
	if (l->width == 40)
		return band | 0x1800 | (l->ap.second == 3 ? 0x100 : 0) | (l->ap.second == 3 ? ch - 2 : ch + 2);
	return band | 0x1000 | ch;
}

/* n and ac, and the widest channel both sides can use. 2.4 GHz stays at 20 MHz: 40 would take most of the band */
static void capabilities(struct wab_link *l, u8 streams)
{
	const struct wab_network *ap = &l->ap;

	l->streams = streams ? streams : 1;
	l->qos = ap->has_wmm;
	l->ht = l->qos && ap->has_ht && ap->ht[3];
	l->vht = l->ht && ap->high && ap->has_vht && (ap->vht[4] & 3) != 3;
	l->width = 20;
	if (!l->ht || !ap->high || !ap->second || !(ap->ht[0] & 2))
		return;
	if (l->vht && ap->width >= 80 && ap->channel >= 36 && ap->channel <= 161)
		l->width = 80;
	else
		l->width = 40;
}

/* ------------------------------------------------------------ states */

const char *wab_link_end_text(enum wab_end end)
{
	switch (end) {
	case WAB_END_ASKED: return "disconnected on request";
	case WAB_END_NO_ANSWER: return "the access point did not answer";
	case WAB_END_REFUSED: return "the access point refused";
	case WAB_END_PASSWORD: return "password not accepted";
	case WAB_END_KEYS: return "key exchange failed";
	case WAB_END_SENT_AWAY: return "the access point ended the connection";
	case WAB_END_LOST: return "the access point is not heard any more";
	case WAB_END_UNSUPPORTED: return "security of this network not supported yet";
	default: return "";
	}
}

static void header(const struct wab_link *l, u8 *f, u8 kind)
{
	SET(f, 0, 24);
	f[0] = kind;
	COPY(f + 4, l->ap.bssid, 6);
	COPY(f + 10, l->own, 6);
	COPY(f + 16, l->ap.bssid, 6);
}

static void leave(struct wab_link *l, enum wab_end end, u16 code)
{
	if (l->state == WAB_IDLE)
		return;
	l->state = WAB_IDLE;
	l->end = end;
	l->code = code;
	SET(l->keys, 0, sizeof(l->keys));
	SET(l->next, 0, sizeof(l->next));
	SET(l->group, 0, sizeof(l->group));
	SET(l->pmk, 0, sizeof(l->pmk));
	l->keyed = l->next_ready = false;
	l->group_known = 0;
	if (l->send_agg)
		wab_link_os_aggregate(l, 0, 0);
	l->send_agg = false;
	wab_link_forget(l);
	wab_link_os_left();
}

static void send_auth(struct wab_link *l)
{
	u8 f[30];

	header(l, f, 0xB0);
	SET(f + 24, 0, 6);
	f[26] = 1;			/* open system, first message */
	wab_link_os_send(f, sizeof(f), -1, l->ap.high);
}

static void send_assoc(struct wab_link *l)
{
	u8 f[256];
	const u8 *t = l->ap.high ? rates_ofdm : rates_low;
	u32 n = 24, i, k, count = 0;
	u8 mine[12];

	header(l, f, 0x00);
	f[n++] = l->open ? 0x01 : 0x11;	/* infrastructure, privacy */
	f[n++] = 0x00;
	if (!l->ap.high) {
		f[24] |= l->ap.capability & 0x20;	/* short preamble */
		f[25] |= (l->ap.capability >> 8) & 0x04;	/* short slot */
	}
	f[n++] = 10;			/* listen interval */
	f[n++] = 0;
	f[n++] = 0;
	f[n++] = l->ap.ssid_len;
	COPY(f + n, l->ap.ssid, l->ap.ssid_len);
	n += l->ap.ssid_len;
	for (i = 0; i < (l->ap.high ? 8u : 12u); i++) {
		u8 r = t[i];

		if (!offers(&l->ap, r))
			continue;
		for (k = 0; k < l->ap.rate_count; k++)
			if (l->ap.rates[k] == (r | 0x80))
				r |= 0x80;
		mine[count++] = r;
	}
	f[n++] = 1;
	f[n++] = count < 8 ? count : 8;
	COPY(f + n, mine, count < 8 ? count : 8);
	n += count < 8 ? count : 8;
	if (count > 8) {
		f[n++] = 50;
		f[n++] = count - 8;
		COPY(f + n, mine + 8, count - 8);
		n += count - 8;
	}
	if (!l->open) {
		COPY(f + n, our_rsn, sizeof(our_rsn));
		n += sizeof(our_rsn);
	}
	if (l->ht) {
		/* short interval, no power save of the antennas, space-time code received; 40 MHz in the upper band */
		u16 caps = 0x012C;

		if (l->plain)
			caps &= ~0x0100;
		if (l->width >= 40)
			caps |= 0x0042;
		SET(f + n, 0, 28);
		f[n] = 45, f[n + 1] = 26;
		f[n + 2] = (u8)caps, f[n + 3] = caps >> 8;
		f[n + 4] = 0x1B;	/* aggregates up to 64 KB, 8 us between frames */
		for (i = 0; i < l->streams && i < 3; i++)
			f[n + 5 + i] = 0xFF;
		f[n + 5 + 12] = 1;
		n += 28;
	}
	if (l->vht) {
		u16 map = 0xFFFF;

		for (i = 0; i < l->streams && i < 3; i++)
			map = (u16)((map & ~(3u << (2 * i))) | 2u << (2 * i));
		SET(f + n, 0, 14);
		f[n] = 191, f[n + 1] = 12;
		f[n + 2] = 0x20, f[n + 3] = 0x01, f[n + 4] = 0x80, f[n + 5] = 0x01;	/* and 64 KB */
		f[n + 6] = f[n + 10] = (u8)map;
		f[n + 7] = f[n + 11] = map >> 8;
		n += 14;
	}
	if (l->qos) {
		static const u8 wmm[9] = { 221, 7, 0x00, 0x50, 0xF2, 2, 0, 1, 0 };

		COPY(f + n, wmm, sizeof(wmm));
		n += sizeof(wmm);
	}
	wab_link_os_send(f, n, -1, l->ap.high);
}

/* CCMP for the group and for us, password: what this driver does */
static bool supported(const struct wab_network *ap)
{
	static const u8 ccmp[4] = { 0, 15, 0xAC, 4 };
	const u8 *p = ap->rsn + 4;
	u32 len, n, i, caps;
	bool found = false;

	if (!(ap->security & WAB_SEC_WPA2) || ap->rsn_len < 22 || !ap->ssid_len)
		return false;
	len = ap->rsn_len - 4u;
	if (osl_memcmp(p, ccmp, 4))
		return false;
	n = le16(p + 4);
	p += 6, len -= 6;
	if (!n || n > len / 4)
		return false;
	for (i = 0; i < n; i++)
		found |= !osl_memcmp(p + 4 * i, ccmp, 4);
	p += 4 * n, len -= 4 * n;
	if (!found || len < 2)
		return false;
	n = le16(p);
	p += 2, len -= 2;
	if (n > len / 4)
		return false;
	p += 4 * n, len -= 4 * n;
	caps = len >= 2 ? le16(p) : 0;
	return !(caps & 0x40);		/* protected management frames required */
}

bool wab_link_start(struct wab_link *l, const struct wab_network *ap, const u8 *own, const u8 *pmk, u8 streams,
		    u64 now)
{
	if (l->state != WAB_IDLE)
		wab_link_stop(l);
	wab_link_forget(l);
	SET(l, 0, sizeof(*l));
	l->ap = *ap;
	COPY(l->own, own, 6);
	l->entry = -1;
	l->open = !ap->security && ap->ssid_len;
	if (!l->open && !supported(ap)) {
		l->end = WAB_END_UNSUPPORTED;
		return false;
	}
	COPY(l->pmk, pmk, 32);
	capabilities(l, streams);
	l->state = WAB_AUTH;
	l->last_beacon = l->last_null = now;
	wab_link_os_join(l);
	wab_rates_start(&l->rates, &l->ap, l->ht, l->vht, l->width, l->streams);
	l->tries = 1;
	l->due = now + ANSWER_MS;
	send_auth(l);
	return true;
}

void wab_link_stop(struct wab_link *l)
{
	u8 f[26];

	if (l->state == WAB_IDLE)
		return;
	header(l, f, 0xC0);
	f[24] = 3;			/* leaving */
	f[25] = 0;
	wab_link_os_send(f, sizeof(f), -1, l->ap.high);
	leave(l, WAB_END_ASKED, 0);
}

/* ------------------------------------------------------- aggregates */

/* asks to send aggregates: 64 frames, each confirmed on its own, one packet a frame */
static void ask_aggregate(struct wab_link *l)
{
	u8 f[33];
	u16 what = 0x0002 | WAB_WINDOW << 6;

	header(l, f, 0xD0);
	l->agg_token = l->agg_token % 200 + 1;
	f[24] = 3, f[25] = 0, f[26] = l->agg_token;
	f[27] = (u8)what, f[28] = what >> 8;
	f[29] = f[30] = 0;
	f[31] = (u8)(l->next_seq << 4), f[32] = (u8)(l->next_seq >> 4);
	wab_link_os_send(f, sizeof(f), -1, l->ap.high);
}

static void action(struct wab_link *l, const u8 *b, u32 n, u64 now)
{
	u16 what, status;
	u8 tid;

	if (n < 6 || b[0] != 3 || !l->ht || l->state < WAB_KEYS)
		return;
	if (b[1] == 0 && n >= 9) {			/* the access point wants to send aggregates */
		u8 f[33];
		u8 size;

		what = le16(b + 3);
		tid = (what >> 2) & 15;
		size = (what >> 6) >= WAB_WINDOW || !(what >> 6) ? WAB_WINDOW : (u8)(what >> 6);
		header(l, f, 0xD0);
		f[24] = 3, f[25] = 1, f[26] = b[2];
		/* taken, or declined: a delayed confirmation, a queue that does not exist */
		status = (what & 2) && tid < WAB_TIDS ? 0 : 37;
		f[27] = (u8)status, f[28] = 0;
		what = (u16)((what & 0x3E) | size << 6);	/* no packets joined inside a frame */
		f[29] = (u8)what, f[30] = what >> 8;
		f[31] = f[32] = 0;
		if (!status)
			wab_order_start(&l->order[tid], le16(b + 7) >> 4, size);
		wab_link_os_send(f, sizeof(f), -1, l->ap.high);
	} else if (b[1] == 1 && n >= 9) {		/* its answer to our question */
		what = le16(b + 5);
		if (b[2] != l->agg_token || ((what >> 2) & 15) || l->send_agg || l->state != WAB_CONNECTED)
			return;
		if (le16(b + 3) || !(what & 2)) {
			l->agg_due = now + 30000;
			return;
		}
		l->agg_window = (what >> 6) >= WAB_WINDOW || !(what >> 6) ? WAB_WINDOW : (u8)(what >> 6);
		l->send_agg = true;
		l->part_left = 0;
		wab_link_os_aggregate(l, l->next_seq, l->agg_window);
	} else if (b[1] == 2) {				/* the end of one */
		what = le16(b + 2);
		tid = what >> 12;
		if (what & 0x0800) {			/* of those it sends */
			if (tid < WAB_TIDS)
				wab_order_stop(&l->order[tid]);
		} else if (!tid && l->send_agg) {
			l->send_agg = false;
			l->agg_tries = 0;
			l->agg_due = now + 1000;
			wab_link_os_aggregate(l, 0, 0);
		}
	}
}

/* after a hole that will not be filled: the access point need not wait for it */
static void move_window(struct wab_link *l, u16 next)
{
	u8 f[20];

	SET(f, 0, sizeof(f));
	f[0] = 0x84;
	COPY(f + 4, l->ap.bssid, 6);
	COPY(f + 10, l->own, 6);
	f[16] = 0x04;
	f[18] = (u8)(next << 4), f[19] = (u8)(next >> 4);
	wab_link_os_send(f, sizeof(f), -1, l->ap.high);
}

void wab_link_params(struct wab_link *l, struct wab_packet *p, struct bcm4360_txparams *how)
{
	p->rate = wab_rates_give(&l->rates, how);
	p->counted = l->qos;
	p->seq = (u16)((l->next_seq - 1) & 0xFFF);
	how->seq_by_hw = !l->qos;
	how->ampdu = l->send_agg;
}

void wab_link_not_sent(struct wab_link *l, struct wab_packet *p)
{
	if (p->counted)
		l->next_seq = p->seq;
}

void wab_link_sent(struct wab_link *l, struct wab_packet *p, const struct bcm4360_txstatus *ts)
{
	if (l->state != WAB_CONNECTED)
		return;
	if (!ts) {
		if (l->send_agg && p->counted)
			move_window(l, (p->seq + 1) & 0xFFF);
		return;
	}
	wab_rates_sent(&l->rates, p->rate, ts);
	if (!l->send_agg || !p->counted)
		return;
	if (!ts->ampdu) {
		if (!ts->acked)
			move_window(l, (p->seq + 1) & 0xFFF);
		return;
	}
	if (ts->ampdu_len) {
		l->part_left = ts->ampdu_len;
		l->part_lost = false;
		l->aggregates++;
	}
	if (!l->part_left)
		return;
	l->part_lost |= !ts->acked;
	if (!--l->part_left && l->part_lost)
		move_window(l, (p->seq + 1) & 0xFFF);
}

void wab_link_forget(struct wab_link *l)
{
	u32 i;

	for (i = 0; i < WAB_TIDS; i++)
		wab_order_stop(&l->order[i]);
}

struct wab_packet *wab_link_order(struct wab_link *l, struct wab_packet *p, u64 now)
{
	const u8 *f = p->head + p->offset;
	struct wab_order *o;

	/* the access point gave up some frames of an aggregate: nobody has to wait for them */
	if (l->state >= WAB_KEYS && p->len >= 24 && f[0] == 0x84 && same6(f + 4, l->own) &&
	    same6(f + 10, l->ap.bssid) && !(p->rx.flags & BCM4360_RX_FCS_FAIL)) {
		struct wab_packet *out = NULL;

		o = &l->order[(f[17] >> 4) & 7];
		if (o->on && (f[16] & 0x06) == 0x04 && !(f[17] & 0x80))
			out = wab_order_skip(o, le16(f + 18) >> 4);
		osl_pktfree(NULL, p, false);
		return out;
	}
	/* data for us, from our access point, with a queue number, not empty */
	if (l->state < WAB_KEYS || p->len < 30 || (f[0] & 0xCF) != 0x88 || (f[4] & 1) || !same6(f + 4, l->own) ||
	    !same6(f + 10, l->ap.bssid) || (f[1] & 3) != 2)
		return p;
	if (p->rx.flags & BCM4360_RX_AMPDU)
		l->received_agg++;
	o = &l->order[f[24] & 7];
	if ((f[24] & 8) || !o->on)
		return p;
	if (p->rx.flags & (BCM4360_RX_FCS_FAIL | BCM4360_RX_DECRYPT_ERR)) {
		if (p->rx.flags & BCM4360_RX_DECRYPT_ERR)
			l->dropped_crypto++;
		osl_pktfree(NULL, p, false);
		return NULL;
	}
	return wab_order_take(o, p, le16(f + 22) >> 4, now);
}

struct wab_packet *wab_link_late(struct wab_link *l, u64 now)
{
	struct wab_packet *head = NULL, **end = &head;
	u32 i;

	for (i = 0; i < WAB_TIDS; i++) {
		if (!l->order[i].on || !l->order[i].held)
			continue;
		*end = wab_order_late(&l->order[i], now);
		while (*end)
			end = &(*end)->next;
	}
	return head;
}

bool wab_link_holds(const struct wab_link *l)
{
	u32 i, held = 0;

	for (i = 0; i < WAB_TIDS; i++)
		held += l->order[i].held;
	return held != 0;
}

u32 wab_link_missed(const struct wab_link *l)
{
	u32 i, n = 0;

	for (i = 0; i < WAB_TIDS; i++)
		n += l->order[i].missed;
	return n;
}

void wab_link_tick(struct wab_link *l, u64 now)
{
	if (l->state == WAB_IDLE)
		return;
	if (l->state >= WAB_KEYS && now > l->last_beacon + BEACON_MS) {
		leave(l, WAB_END_LOST, 0);
		return;
	}
	if (l->state == WAB_CONNECTED) {
		wab_rates_tick(&l->rates, now);
		if (l->ht && !l->send_agg && l->agg_tries < 4 && now >= l->agg_due) {
			l->agg_tries++;
			l->agg_due = now + 1000;
			ask_aggregate(l);
		}
		if (now > l->last_beacon + 2000 && now >= l->last_null + 500) {
			/* the access point has gone quiet: ask it directly */
			u8 f[WAB_PROBE_MAX];
			u32 n = wab_probe_request(f, l->own, l->ap.channel, l->ap.high, l->ap.ssid, l->ap.ssid_len);

			l->last_null = now;
			COPY(f + 4, l->ap.bssid, 6);
			COPY(f + 16, l->ap.bssid, 6);
			wab_link_os_send(f, n, -1, l->ap.high);
		} else if (now >= l->last_null + NULL_MS) {	/* a sign of life */
			u8 f[24];

			l->last_null = now;
			header(l, f, 0x48);
			f[1] = 0x01;
			wab_link_os_send(f, sizeof(f), -1, l->ap.high);
		}
		return;
	}
	if (now < l->due)
		return;
	if (l->state == WAB_KEYS) {
		leave(l, l->answered ? WAB_END_PASSWORD : WAB_END_KEYS, 0);
		return;
	}
	if (l->tries++ >= ANSWER_TRIES) {
		leave(l, WAB_END_NO_ANSWER, 0);
		return;
	}
	l->due = now + ANSWER_MS;
	if (l->state == WAB_AUTH)
		send_auth(l);
	else
		send_assoc(l);
}

/* ------------------------------------------------------ data headers */

static void ccmp_header(struct wab_link *l, u8 *p)
{
	u64 pn = ++l->sent_pn;

	p[0] = pn, p[1] = pn >> 8, p[2] = 0, p[3] = 0x20;
	p[4] = pn >> 16, p[5] = pn >> 24, p[6] = pn >> 32, p[7] = pn >> 40;
}

u32 wab_link_header(struct wab_link *l, const u8 *eth, u8 f[WAB_DATA_HEADER])
{
	u32 n = 24;

	if (l->state != WAB_CONNECTED)
		return 0;
	header(l, f, l->qos ? 0x88 : 0x08);
	f[1] = 0x41;			/* to the access point, encrypted */
	COPY(f + 16, eth, 6);
	if (l->qos) {
		f[22] = (u8)(l->next_seq << 4), f[23] = (u8)(l->next_seq >> 4);
		l->next_seq = (l->next_seq + 1) & 0xFFF;
		f[24] = f[25] = 0;
		n = 26;
	}
	if (l->open) {
		f[1] = 0x01;
	} else {
		ccmp_header(l, f + n);
		n += 8;
	}
	if (be16(eth + 12) >= 0x600) {
		COPY(f + n, snap, 6);
		f[n + 6] = eth[12], f[n + 7] = eth[13];
		n += 8;
	}
	return n;
}

/* ------------------------------------------------------ key exchange */

static void send_key_frame(struct wab_link *l, const u8 *keys, u16 info, const u8 *replay, const u8 *nonce,
			   const u8 *data, u32 data_len, bool encrypt)
{
	u8 f[WAB_DATA_HEADER + EAPOL_BYTES + 40], mic[20], *e;
	u32 n = 24, len = EAPOL_BYTES + data_len;

	header(l, f, l->qos ? 0x88 : 0x08);
	f[1] = encrypt ? 0x41 : 0x01;
	if (l->qos) {
		f[24] = WAB_KEY_TID, f[25] = 0;
		n = 26;
	}
	if (encrypt) {
		ccmp_header(l, f + n);
		n += 8;
	}
	COPY(f + n, snap, 6);
	f[n + 6] = 0x88, f[n + 7] = 0x8E;
	n += 8;
	e = f + n;
	SET(e, 0, EAPOL_BYTES);
	e[0] = 1, e[1] = 3;
	e[2] = (len - 4) >> 8, e[3] = len - 4;
	e[4] = 2;
	e[5] = info >> 8, e[6] = info;
	COPY(e + 9, replay, 8);
	if (nonce)
		COPY(e + 17, nonce, 32);
	e[97] = data_len >> 8, e[98] = data_len;
	if (data_len)
		COPY(e + EAPOL_BYTES, data, data_len);
	wab_hmac_sha1(keys, 16, e, len, mic);
	COPY(e + MIC_AT, mic, 16);
	wab_link_os_send(f, n + len, encrypt ? l->entry : -1, l->ap.high);
}

static bool mic_ok(struct wab_link *l, const u8 *keys, const u8 *e, u32 len)
{
	u8 mic[20];

	if (len > sizeof(l->work))
		return false;
	COPY(l->work, e, len);
	SET(l->work + MIC_AT, 0, 16);
	wab_hmac_sha1(keys, 16, l->work, len, mic);
	return wab_same(mic, e + MIC_AT, 16);
}

static bool newer(const struct wab_link *l, const u8 *replay)
{
	return !l->replay_seen || osl_memcmp(replay, l->replay, 8) > 0;
}

/* the decrypted key data: the group key, and our access point's RSN element as it was sent in the clear */
static bool key_data(struct wab_link *l, const u8 *keys, const u8 *e, u32 len, bool first)
{
	u32 n = be16(e + 97), i;
	u8 *d = l->work;
	bool rsn = false, group = false;
	u8 id = 0, key[16];
	u64 pn = 0;

	if (EAPOL_BYTES + n > len || n < 24 || n > sizeof(l->work) || !wab_aes_unwrap(keys + 16, e + EAPOL_BYTES, n, d))
		return false;
	n -= 8;
	for (i = 0; n - i >= 2 && d[i]; i += 2u + d[i + 1]) {
		u32 size = d[i + 1];
		const u8 *p = d + i + 2;

		if (size > n - i - 2)
			break;
		if (d[i] == 48 && !rsn) {
			rsn = size + 2 == l->ap.rsn_len && !osl_memcmp(d + i, l->ap.rsn, size + 2);
			if (!rsn)
				return false;
		} else if (d[i] == 0xDD && size == 22 && p[0] == 0 && p[1] == 15 && p[2] == 0xAC && p[3] == 1) {
			id = p[4] & 3;
			COPY(key, p + 6, 16);
			group = true;
		}
	}
	SET(d, 0, n);
	if (!group || (first && !rsn))
		return false;
	/* a key already in use is never given again: its packet numbers would start over */
	if (!(l->group_known & 1 << id) || !wab_same(l->group[id], key, 16)) {
		if (wab_link_os_key(false, id, NULL, key) < 0)
			return false;
		COPY(l->group[id], key, 16);
		l->group_known |= 1 << id;
		for (i = 0; i < 6; i++)
			pn |= (u64)e[65 + i] << (8 * i);
		for (i = 0; i < 17; i++)
			l->group_pn[id][i] = pn;
	}
	SET(key, 0, 16);
	return true;
}

static void key_frame(struct wab_link *l, const u8 *e, u32 len, bool encrypted)
{
	u16 info;
	u32 i;

	if (len < EAPOL_BYTES || e[1] != 3 || be16(e + 2) + 4u > len)
		return;
	len = be16(e + 2) + 4u;
	if (len < EAPOL_BYTES || e[4] != 2 || EAPOL_BYTES + (u32)be16(e + 97) > len)
		return;
	info = be16(e + 5);
	if ((info & KEY_VERSION) != 2 || !(info & KEY_ACK) || (info & (KEY_ERROR | KEY_REQUEST)) || !newer(l, e + 9))
		return;

	if ((info & KEY_PAIRWISE) && !(info & KEY_MIC)) {	/* message 1 */
		u8 d[76];
		bool lower;

		if (!l->next_ready || osl_memcmp(l->anonce, e + 17, 32)) {
			COPY(l->anonce, e + 17, 32);
			wab_link_os_random(l->snonce, 32);
		}
		lower = osl_memcmp(l->ap.bssid, l->own, 6) < 0;
		COPY(d, lower ? l->ap.bssid : l->own, 6);
		COPY(d + 6, lower ? l->own : l->ap.bssid, 6);
		lower = osl_memcmp(l->anonce, l->snonce, 32) < 0;
		COPY(d + 12, lower ? l->anonce : l->snonce, 32);
		COPY(d + 44, lower ? l->snonce : l->anonce, 32);
		wab_prf(l->pmk, 32, "Pairwise key expansion", d, sizeof(d), l->next, sizeof(l->next));
		l->next_ready = true;
		l->answered = true;
		send_key_frame(l, l->next, 2 | KEY_PAIRWISE | KEY_MIC, e + 9, l->snonce, our_rsn, sizeof(our_rsn),
			       encrypted);
		return;
	}
	if (!(info & KEY_MIC) || !(info & KEY_ENCRYPTED))
		return;

	if (info & KEY_PAIRWISE) {				/* message 3 */
		bool fresh;

		if (!l->next_ready || osl_memcmp(l->anonce, e + 17, 32) || !mic_ok(l, l->next, e, len))
			return;
		COPY(l->replay, e + 9, 8);
		l->replay_seen = true;
		fresh = !l->keyed || !wab_same(l->keys + 32, l->next + 32, 16);
		if (!key_data(l, l->next, e, len, true)) {
			leave(l, WAB_END_KEYS, 0);
			return;
		}
		send_key_frame(l, l->next, 2 | KEY_PAIRWISE | KEY_MIC | KEY_SECURE, e + 9, NULL, NULL, 0, encrypted);
		if (fresh) {
			i = l->keyed;
			l->entry = wab_link_os_key(true, 0, l->ap.bssid, l->next + 32);
			if (l->entry < 0) {
				leave(l, WAB_END_KEYS, 0);
				return;
			}
			COPY(l->keys, l->next, sizeof(l->keys));
			l->sent_pn = 0;
			SET(l->seen_pn, 0, sizeof(l->seen_pn));
			l->keyed = true;
			l->protected_seen = false;
			l->rekeys += i;
		}
		l->state = WAB_CONNECTED;
		return;
	}

	/* a new group key */
	if (l->state != WAB_CONNECTED || !mic_ok(l, l->keys, e, len))
		return;
	COPY(l->replay, e + 9, 8);
	l->replay_seen = true;
	if (key_data(l, l->keys, e, len, false)) {
		send_key_frame(l, l->keys, 2 | KEY_MIC | KEY_SECURE, e + 9, NULL, NULL, 0, encrypted);
		l->rekeys++;
	}
}

/* ----------------------------------------------------------- receive */

static void management(struct wab_link *l, const u8 *f, u32 len, s8 signal, u64 now)
{
	const u8 *b = f + 24;
	u32 n = len - 24, i;

	switch (f[0]) {
	case 0x80:					/* beacon */
		l->last_beacon = now;
		if (signal)
			l->ap.signal = signal;
		if (l->beacon_given || l->state < WAB_KEYS || n < 12)
			return;
		for (i = 12; n - i >= 2 && b[i + 1] <= n - i - 2; i += 2u + b[i + 1])
			if (b[i] == 5 && b[i + 1] >= 4) {
				u64 tsf = 0;
				u32 k;

				for (k = 0; k < 8; k++)
					tsf |= (u64)b[k] << (8 * k);
				l->beacon_given = true;
				wab_link_os_associated(l, tsf, b[i + 3]);
				return;
			}
		return;
	case 0xB0:					/* authentication */
		if (l->state != WAB_AUTH || n < 6 || le16(b) || le16(b + 2) != 2)
			return;
		if (le16(b + 4)) {
			leave(l, WAB_END_REFUSED, le16(b + 4));
			return;
		}
		l->state = WAB_ASSOC;
		l->tries = 1;
		l->due = now + ANSWER_MS;
		send_assoc(l);
		return;
	case 0x10:					/* association */
		if (l->state != WAB_ASSOC || n < 6)
			return;
		if (le16(b + 2)) {
			leave(l, WAB_END_REFUSED, le16(b + 2));
			return;
		}
		l->aid = le16(b + 4) & 0x3FFF;
		{
			bool ht = false, vht = false;

			for (i = 6; n - i >= 2 && b[i + 1] <= n - i - 2; i += 2u + b[i + 1])
				ht |= b[i] == 45, vht |= b[i] == 191;
			if ((l->ht && !ht) || (l->vht && !vht)) {	/* it does not want them */
				l->ht = l->ht && ht;
				l->vht = l->vht && vht && l->ht;
				wab_rates_start(&l->rates, &l->ap, l->ht, l->vht,
						!l->ht ? 20 : !l->vht && l->width == 80 ? 40 : l->width, l->streams);
			}
		}
		l->state = WAB_KEYS;
		l->last_beacon = now;
		l->due = now + KEYS_MS;
		wab_link_os_associated(l, 0, 0);
		if (l->open)
			l->state = WAB_CONNECTED;
		return;
	case 0xD0:
		action(l, b, n, now);
		return;
	case 0xA0: case 0xC0:				/* disassociated, deauthenticated */
		if (n < 2)
			return;
		if (l->state == WAB_KEYS && l->answered)
			leave(l, WAB_END_PASSWORD, le16(b));
		else
			leave(l, WAB_END_SENT_AWAY, le16(b));
	}
}

bool wab_link_frame(struct wab_link *l, u8 *f, u32 len, const struct bcm4360_rxstatus *rs, u64 now,
		    u8 **eth, u32 *eth_len)
{
	u32 at = 24, counter = 16;
	bool group, protected, dup;
	u16 seq;
	u8 *p;

	if (l->state == WAB_IDLE || len < 28 || (f[0] & 3) || (rs->flags & BCM4360_RX_FCS_FAIL))
		return false;
	len -= 4;
	group = f[4] & 1;
	if ((!group && !same6(f + 4, l->own)) || !same6(f + 10, l->ap.bssid))
		return false;
	if (!group) {
		u32 q = (f[0] & 0x8C) == 0x88 && len >= 26 ? f[24] & 15 : 16;

		seq = le16(f + 22);
		dup = (f[1] & 0x08) && (l->last_seq_known & 1u << q) && seq == l->last_seq[q];
		l->last_seq[q] = seq;
		l->last_seq_known |= 1u << q;
		if (dup)
			return false;
	}
	if (!group && l->state >= WAB_KEYS)
		l->last_beacon = now;
	if ((f[0] & 0x0C) == 0x00) {
		if (!(f[1] & 0x40) && same6(f + 16, l->ap.bssid))
			management(l, f, len, rs->rssi, now);
		return false;
	}
	if ((f[0] & 0x0C) != 0x08 || (f[0] & 0x40) || l->state < WAB_KEYS)
		return false;
	/* from the access point, in one piece */
	if ((f[1] & 0x03) != 0x02 || (f[1] & 0x04) || (f[22] & 0x0F))
		return false;
	if (f[0] & 0x80) {
		if (len < 26)
			return false;
		if (f[24] & 0x80) {
			l->dropped_joined++;
			return false;
		}
		counter = f[24] & 0x0F;
		at = f[1] & 0x80 ? 30 : 26;
	}
	protected = f[1] & 0x40;
	if (protected) {
		u64 pn, *seen;
		u8 id;

		if (len < at + 16 || !l->keyed)
			return false;
		id = f[at + 3] >> 6;
		if (!(rs->flags & BCM4360_RX_DECRYPTED) || (rs->flags & BCM4360_RX_DECRYPT_ERR) ||
		    !(f[at + 3] & 0x20) || (group ? rs->key != id || !(l->group_known & 1 << id)
						  : (int)rs->key != l->entry)) {
			l->dropped_crypto++;
			return false;
		}
		p = f + at;
		pn = p[0] | (u64)p[1] << 8 | (u64)p[4] << 16 | (u64)p[5] << 24 | (u64)p[6] << 32 | (u64)p[7] << 40;
		seen = group ? &l->group_pn[id][counter] : &l->seen_pn[counter];
		if (pn <= *seen) {
			l->dropped_replay++;
			return false;
		}
		*seen = pn;
		if (!group)
			l->protected_seen = true;
		at += 8;
		len -= 8;
	}
	if (len < at + 8 || osl_memcmp(f + at, snap, 6)) {
		/* old length-type packets keep their LLC header */
		if (!(protected || l->open) || len < at + 3 || len - at > 1500)
			return false;
		COPY(l->work, f + 4, 6);
		COPY(l->work + 6, f + 16, 6);
		at -= 14;
		*eth_len = len - at;
		f[at + 12] = (*eth_len - 14) >> 8, f[at + 13] = *eth_len - 14;
	} else {
		if (f[at + 6] == 0x88 && f[at + 7] == 0x8E) {
			if (!group && !l->open && (protected || !l->protected_seen))
				key_frame(l, f + at + 8, len - at - 8, protected);
			return false;
		}
		if (!(protected || l->open) || l->state != WAB_CONNECTED) {
			l->dropped_plain++;
			return false;
		}
		COPY(l->work, f + 4, 6);
		COPY(l->work + 6, f + 16, 6);
		at -= 6;			/* the type stays where it is */
		*eth_len = len - at;
	}
	if (l->state != WAB_CONNECTED || same6(l->work + 6, l->own))	/* our own broadcast, sent on */
		return false;
	COPY(f + at, l->work, 12);
	*eth = f + at;
	if (!group)
		l->heard_speed = wab_rate_speed(rs->enc, rs->rate, rs->nss, rs->bw, rs->flags & BCM4360_RX_SGI);
	return true;
}
