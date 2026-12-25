/*
 * WiFiAirPortBrcm - see Services.h. Plain C, no memory asked for, no lock: called from the work loop.
 */
#include "Services.h"

enum { SEARCH = 1, ANNOUNCE = 2 };		/* the two kinds of record */
enum { T_PTR = 12, T_TXT = 16, T_SRV = 33 };	/* DNS types */
enum { B_RECORD = 2, B_SUMMARY = 6, B_HOST = 16 };
enum { INVALID = 22, NO_ROOM = 12, BLOCK = 3 };

static u16 get16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
static void put16(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void put32(u8 *p, u32 v) { put16(p, (u16)v); put16(p + 2, (u16)(v >> 16)); }

/* forwards: also right when `to` lies before `from` in the same memory */
static void copy(u8 *to, const u8 *from, u32 n) { while (n--) *to++ = *from++; }
static void clear(void *p, u32 n) { u8 *b = p; while (n--) *b++ = 0; }

static int same(const u8 *a, const u8 *b, u32 n)
{
	while (n--)
		if (*a++ != *b++)
			return 0;
	return 1;
}

/* The ends of names that two bytes stand for. In a frame: C0 and the place below, from 1. */
struct ending { const char *text; u8 len; };
#define E(text) { text, sizeof(text) - 1 }
static const struct ending endings[] = {
	E("\010_airplay\004_tcp\005local"), E("\010_airplay\004_udp\005local"), E("\010_airplay"),
	E("\005_raop\004_tcp\005local"), E("\005_raop\004_udp\005local"), E("\005_raop"),
	E("\010_airdrop\004_tcp\005local"), E("\010_airdrop\004_udp\005local"), E("\010_airdrop"),
	E("\004_tcp\005local"), E("\004_udp\005local"), E("\005local"),
	E("\003ip6\004arpa"), E("\003ip4\004arpa"),
};
#define ENDINGS ((u32)(sizeof endings / sizeof *endings))

/* a name as macOS gives it, written out; the length with the 0 at its end, or 0.
 * In the value of a record C0 27 stands for the name of the record, `key`. */
static u32 whole(const u8 *in, u32 len, const u8 *key, u32 key_len, u8 *out, u32 max)
{
	u32 i = 0, n = 0, l;

	while (i < len && in[i]) {
		if (in[i] >= 0xC0) {
			const u8 *text = key;
			u32 k;

			if (len - i < 2 || in[i] != 0xC0)
				return 0;
			switch (in[i + 1]) {
			case 0x0C: k = 9; break;
			case 0x1C: k = 10; break;
			case 0x11: k = 11; break;
			case 0x27: k = ENDINGS; break;
			default: return 0;
			}
			l = key ? key_len - 1 : 0;
			if (k < ENDINGS) {
				text = (const u8 *)endings[k].text;
				l = endings[k].len;
			}
			if (n + l + 1 > max)
				return 0;
			copy(out + n, text, l);
			n += l;
			break;
		}
		l = in[i] + 1u;
		if (in[i] > 63 || l > len - i || n + l + 1 > max)
			return 0;
		copy(out + n, in + i, l);
		n += l;
		i += l;
	}
	if (n >= max)
		return 0;
	out[n++] = 0;
	return n;
}

u32 wab_services_name(const u8 *in, u32 len, const u8 *key, u32 key_len, u8 *out, u32 max)
{
	u32 i = 0, n = 0, l;

	while (i < len && in[i]) {
		const u8 *text = in + i;

		l = in[i] + 1u;
		if (in[i] >= 0xC0) {
			if (in[i] != 0xC0 || len - i < 2)
				return 0;
			if (in[i + 1] ? in[i + 1] > ENDINGS : !key)
				return 0;
			text = in[i + 1] ? (const u8 *)endings[in[i + 1] - 1].text : key;
			l = in[i + 1] ? endings[in[i + 1] - 1].len : key_len - 1;
		} else if (in[i] > 63 || l > len - i)
			return 0;
		if (n + l + 1 > max)
			return 0;
		copy(out + n, text, l);
		n += l;
		if (in[i] >= 0xC0)
			break;
		i += l;
	}
	if (n >= max)
		return 0;
	out[n++] = 0;
	return n;
}

/* a whole name as it goes into a frame; `key`: the name of the record, for its value */
static u32 brief(const u8 *in, u32 len, const u8 *key, u32 key_len, u8 *out)
{
	u32 i = 0, n = 0, k, l;

	while (i < len && in[i]) {
		if (key && len - i == key_len && same(in + i, key, key_len)) {
			out[n++] = 0xC0;
			out[n++] = 0;
			break;
		}
		for (k = 0; k < ENDINGS; k++)
			if (endings[k].len <= len - i && same(in + i, (const u8 *)endings[k].text, endings[k].len))
				break;
		if (k < ENDINGS) {
			out[n++] = 0xC0;
			out[n++] = (u8)(k + 1);
			i += endings[k].len;
			continue;
		}
		l = in[i] + 1u;
		copy(out + n, in + i, l);
		n += l;
		i += l;
	}
	return n;
}

static u8 hash(const u8 *p, u32 n)
{
	u8 h = 0;
	u32 i;

	while (n--) {
		h ^= *p++;
		for (i = 0; i < 8; i++)
			h = (u8)(h & 0x80 ? h << 1 ^ 7 : h << 1);
	}
	return h;
}

/* A record in the list: its hash, then the block: 2, length, length of the name and its type, the
 * name, the type, length of the value, 0, the value. */
static u32 size(const u8 *r) { return 1 + BLOCK + get16(r + 2); }
static u32 named(const u8 *r) { return get16(r + 4) - 1u; }
static u8 type(const u8 *r) { return r[6 + named(r)]; }

/* The two names of AirDrop. macOS registers them when its window opens or an iPhone wants to send, and
 * takes them away at the end; the other services stay all the time. */
static u8 of_airdrop(const u8 *p, u32 n)
{
	u8 found = 0;
	u32 i;

	for (i = 0; i < n; i++) {
		if (n - i >= 9 && same(p + i, (const u8 *)"\010_airdrop", 9))
			found |= 1;
		if (n - i >= 8 && same(p + i, (const u8 *)"\007_asquic", 8))
			found |= 2;
		if (n - i == 2 && p[i] == 0xC0 && p[i + 1] >= 7 && p[i + 1] <= 9)	/* endings[] */
			found |= 1;
	}
	return found;
}

static void count(struct wab_services *s)
{
	u32 at;

	clear(s->bytes, sizeof s->bytes);
	s->map = s->count = 0;
	s->airdrop = s->wanted;
	for (at = 0; at < s->used; at += size(s->list + at), s->count++) {
		u8 h = s->list[at];

		s->bytes[h >> 3] |= (u8)(1 << (h & 7));
		s->map |= 1u << (h >> 3);
		s->airdrop |= of_airdrop(s->list + at + 6, named(s->list + at));
	}
	if (s->next >= s->count)
		s->next = 0;
}

static void cut(struct wab_services *s, u32 at)
{
	u32 n = size(s->list + at);

	copy(s->list + at, s->list + at + n, s->used - at - n);
	s->used -= n;
}

void wab_services_clear(struct wab_services *s)
{
	u16 turn = (u16)(s->turn + 1);

	clear(s, sizeof *s);
	s->turn = turn;
}

int wab_services_request(struct wab_services *s, const u8 *r, u32 length, int *changed)
{
	const u8 *b, *key, *value;
	u32 len, key_len, value_len, name_len, n, m, at;
	u8 kind, rr, *w = s->record;
	int away, found = 0;

	/* 1, no address, byte 10: 1 = to be taken away, length at 16, one record at 20 */
	*changed = 0;
	if (length < 20 || length != 20u + get16(r + 16) || r[4] | r[5] | r[6] | r[7] | r[8] | r[9])
		return INVALID;
	away = r[10] != 0;
	len = length - 20;
	if (!len) {
		if (away) {
			*changed = s->count || s->host_len;
			wab_services_clear(s);
		}
		return 0;
	}
	b = r + 20;
	if (len < 4 || len < (u32)BLOCK + get16(b + 1))
		return INVALID;
	len = BLOCK + get16(b + 1);
	kind = b[0];
	if (kind == SEARCH) {			/* the others announce without being asked */
		u8 what = of_airdrop(b + BLOCK, len - BLOCK);

		s->wanted = away ? (u8)(s->wanted & ~what) : (u8)(s->wanted | what);
		count(s);
		return 0;
	}
	if (kind != ANNOUNCE || len < 9)
		return INVALID;
	key_len = get16(b + 3);
	key = b + 5;
	if (key_len < 3 || key_len + 9 > len || key_len > WAB_SERVICES_NAME)
		return INVALID;
	value = key + key_len + 4;
	value_len = get16(key + key_len);
	if (value_len > len - key_len - 9 || value_len >= WAB_SERVICES_NAME || get16(key + key_len + 2))
		return INVALID;
	rr = key[key_len - 2];			/* the name ends with its type and a version */
	name_len = whole(key, key_len - 2, 0, 0, s->name, sizeof s->name);
	if (name_len < 2)
		return INVALID;

	n = brief(s->name, name_len, 0, 0, w + 6);
	w[0] = hash(s->name, name_len);
	w[1] = B_RECORD;
	put16(w + 4, (u16)(n + 1));
	w[6 + n] = rr;
	m = 6 + n + 1 + 4;			/* where the value begins */
	if ((rr == T_PTR && value_len) || (rr == T_SRV && value_len > 6)) {
		u32 fixed = rr == T_SRV ? 6 : 0;
		u32 whole_len = whole(value + fixed, value_len - fixed, s->name, name_len, s->value, sizeof s->value);

		if (!whole_len || m + fixed + whole_len > sizeof s->record)
			return INVALID;
		copy(w + m, value, fixed);
		value_len = fixed + brief(s->value, whole_len, s->name, name_len, w + m + fixed);
	} else {
		if (m + value_len > sizeof s->record)
			return INVALID;
		copy(w + m, value, value_len);
	}
	put16(w + m - 4, (u16)value_len);
	put16(w + m - 2, 0);
	put16(w + 2, (u16)(m + value_len - 1 - BLOCK));

	/* the name of this computer has its own place */
	if (rr == T_PTR && name_len >= 10 && same(s->name + name_len - 10, (const u8 *)"\003ip6\004arpa", 10)) {
		n = away ? 0 : value_len;
		if (n > sizeof s->host)
			return INVALID;
		*changed = n != s->host_len || !same(s->host, w + m, n);
		copy(s->host, w + m, n);
		s->host_len = n;
		if (*changed)
			s->turn++;
		return 0;
	}

	for (at = 0; at < s->used;) {
		const u8 *o = s->list + at;
		int name = type(o) == rr && named(o) == n && same(o + 6, w + 6, n);
		int all = name && size(o) == size(w) && same(o, w, size(w));

		if (!away && all) {
			found = 1;
			at += size(o);
		/* a name may lead to several services, but has one address and one text */
		} else if (all || (name && (rr != T_PTR || (away && !value_len)))) {
			cut(s, at);
			*changed = 1;
		} else
			at += size(o);
	}
	if (!away && !found) {
		if (size(w) > sizeof s->list - s->used) {
			s->refused++;
			count(s);
			return NO_ROOM;
		}
		copy(s->list + s->used, w, size(w));
		s->used += size(w);
		*changed = 1;
	}
	if (*changed)
		s->turn++;
	count(s);
	return 0;
}

u32 wab_services_host(const struct wab_services *s, u8 *p, u32 max)
{
	if (!s->host_len || BLOCK + 1 + s->host_len > max)
		return 0;
	p[0] = B_HOST;
	put16(p + 1, (u16)(1 + s->host_len));
	p[3] = 3;
	copy(p + 4, s->host, s->host_len);
	return BLOCK + 1 + s->host_len;
}

u32 wab_services_summary(const struct wab_services *s, u8 *p, u32 max)
{
	u32 i, n = 0;

	if (max < BLOCK + 9 + 32)
		return 0;
	p[0] = B_SUMMARY;
	p[3] = p[4] = p[5] = 0;
	put16(p + 6, s->turn);
	put32(p + 8, s->map);
	for (i = 0; i < 32; i++)
		if (s->map >> i & 1)
			p[12 + n++] = s->bytes[i];
	put16(p + 1, (u16)(9 + n));
	return BLOCK + 9 + n;
}

/* what the names are first, then where, then the details; or in turn when there are too many */
u32 wab_services_records(struct wab_services *s, u8 *p, u32 max, int *all)
{
	static const u8 order[4] = { T_PTR, T_SRV, T_TXT, 0 };
	u32 at, i, k, n = 0, room = s->used - s->count;

	*all = room <= max;
	if (*all) {
		for (k = 0; k < 4; k++)
			for (at = 0; at < s->used; at += size(s->list + at)) {
				const u8 *r = s->list + at;
				u8 t = type(r);

				if (order[k] ? t != order[k] : t == T_PTR || t == T_SRV || t == T_TXT)
					continue;
				copy(p + n, r + 1, size(r) - 1);
				n += size(r) - 1;
			}
		return n;
	}
	for (at = i = 0; i < s->next; i++)
		at += size(s->list + at);
	for (i = 0, k = s->next; i < s->count; i++) {
		const u8 *r = s->list + at;
		u32 one = size(r) - 1;

		if (one <= max - n) {
			copy(p + n, r + 1, one);
			n += one;
		} else if (one <= max)
			break;			/* the next frame begins with it */
		at += size(r);
		if (++k >= s->count)
			k = at = 0;
	}
	s->next = k;
	return n;
}
