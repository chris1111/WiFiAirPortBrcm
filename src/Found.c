/*
 * WiFiAirPortBrcm - see Found.h.
 */
#include "Found.h"

enum { HEAD = 16, BLOCK = 3, B_RECORD = 2, T_PTR = 12, T_ADDRESS = 28, T_SRV = 33 };
enum { IP = 40, UDP = 8, DNS = 12 };
#define SECOND	1000000ull
#define AGAIN	(25 * SECOND)		/* a record that stays is told again: macOS keeps it LIFE seconds */
#define OVER	(20 * SECOND)
#define LIFE	120

static u32 get16(const u8 *p) { return p[0] | (u32)p[1] << 8; }
static void big16(u8 *p, u32 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }

static void copy(u8 *to, const u8 *from, u32 n) { while (n--) *to++ = *from++; }
static void clear(void *p, u32 n) { u8 *b = p; while (n--) *b++ = 0; }

static int same(const u8 *a, const u8 *b, u32 n)
{
	while (n--)
		if (*a++ != *b++)
			return 0;
	return 1;
}

static u32 checksum(const u8 *p, u32 n, u32 sum)
{
	u32 i;

	for (i = 0; i < n; i++)
		sum += i & 1 ? p[i] : (u32)p[i] << 8;
	while (sum >> 16)
		sum = (sum & 0xFFFF) + (sum >> 16);
	return sum;
}

/* One record as a packet. In the block: length of the name and its type, the name, the type, length of the
 * value, 0, the value. 0 when it is not one we understand */
static u32 write(struct wab_found *f, const u8 *mac, const u8 *b, u32 len, u32 life)
{
	u8 *p = f->packet, *d = p + IP + UDP, *w = d + DNS;
	const u8 *value;
	u32 named, name_len, value_len, fixed, n, sum, reverse, i;
	u8 type;

	if (len < 7)
		return 0;
	named = get16(b);
	if (named < 2 || named > len - 6 || get16(b + 2 + named) != len - 6 - named)
		return 0;
	type = b[1 + named];
	name_len = wab_services_name(b + 2, named - 1, 0, 0, f->name, WAB_SERVICES_NAME);
	if (name_len < 2 || name_len > 256)
		return 0;
	value = b + 6 + named;
	value_len = len - 6 - named;
	fixed = type == T_SRV ? 6 : 0;
	if (type == T_PTR || type == T_SRV) {
		if (value_len <= fixed)
			return 0;
		n = wab_services_name(value + fixed, value_len - fixed, f->name, name_len, f->value + fixed, WAB_SERVICES_NAME);
		if (n < 2 || n > 256)
			return 0;
		copy(f->value, value, fixed);
		value = f->value;
		value_len = fixed + n;
	}
	if (value_len > WAB_FOUND_RECORD)
		return 0;

	clear(p, IP + UDP + DNS);
	d[2] = 0x84;					/* an answer, by the one who knows */
	d[7] = 1;
	copy(w, f->name, name_len);
	w += name_len;
	reverse = name_len > 10 && same(w - 10, (const u8 *)"\003ip6\004arpa", 10);
	w[0] = 0, w[1] = type;
	w[2] = type != T_PTR || reverse ? 0x80 : 0;	/* there is only one of it: it replaces the last one */
	w[3] = 1;
	big16(w + 4, 0), big16(w + 6, life);
	big16(w + 8, value_len);
	w += 10;
	copy(w, value, value_len);
	w += value_len;

	/* the address on this link is made from the hardware address */
	p[8] = 0xFE, p[9] = 0x80;
	p[16] = mac[0] ^ 2, p[17] = mac[1], p[18] = mac[2], p[19] = 0xFF;
	p[20] = 0xFE, p[21] = mac[3], p[22] = mac[4], p[23] = mac[5];
	p[24] = 0xFF, p[25] = 2, p[39] = 0xFB;
	if (type == T_SRV) {				/* where it is: the address of the device goes with it */
		d[11] = 1;
		big16(w, 0xC000 | (u32)(w - value_len + 6 - d));
		w[2] = 0, w[3] = T_ADDRESS;
		w[4] = 0x80, w[5] = 1;
		big16(w + 6, 0), big16(w + 8, life);
		big16(w + 10, 16);
		copy(w + 12, p + 8, 16);
		w += 28;
	}

	n = (u32)(w - p) - IP;
	p[0] = 0x60;
	big16(p + 4, n);
	p[6] = 17, p[7] = 255;
	big16(p + 40, 5353), big16(p + 42, 5353);
	big16(p + 44, n);
	sum = n + 17;
	for (i = 8; i < IP; i += 2)
		sum += (u32)p[i] << 8 | p[i + 1];
	sum = 0xFFFF & ~checksum(p + IP, n, sum);
	big16(p + 46, sum ? sum : 0xFFFF);
	return IP + n;
}

static int tell(struct wab_found *f, const u8 *mac, const u8 *b, u32 len, u32 life, wab_found_give give, void *who)
{
	u8 ethernet[14] = { 0x33, 0x33, 0, 0, 0, 0xFB };
	u32 size = write(f, mac, b, len, life);

	if (!size)
		return 0;
	copy(ethernet + 6, mac, 6);
	ethernet[12] = 0x86, ethernet[13] = 0xDD;
	give(who, ethernet, f->packet, size);
	return 1;
}

void wab_found_clear(struct wab_found *f) { clear(f, sizeof *f); }

static void take(struct wab_found *f, const u8 *mac, const u8 *b, u32 len, u64 now, wab_found_give give, void *who)
{
	struct wab_found_record *r = 0, *q;
	u32 i;

	if (len > WAB_FOUND_RECORD) {
		f->refused++;
		return;
	}
	for (i = 0; i < WAB_FOUND_RECORDS; i++) {
		q = &f->record[i];
		if (q->used && q->len == len && same(q->mac, mac, 6) && same(q->data, b, len)) {
			q->heard = now;
			if (now - q->told >= AGAIN) {
				q->told = now;
				tell(f, mac, b, len, LIFE, give, who);
			}
			return;
		}
		/* else a free place, else that of the one silent for the longest time */
		if (!r || (r->used && (!q->used || q->heard < r->heard)))
			r = q;
	}
	if (!tell(f, mac, b, len, LIFE, give, who)) {
		f->refused++;
		return;
	}
	if (!r->used)
		f->count++;
	f->told++;
	r->used = 1;
	copy(r->mac, mac, 6);
	copy(r->data, b, len);
	r->len = (u16)len;
	r->heard = r->told = now;
}

void wab_found_input(struct wab_found *f, const u8 *mac, const u8 *body, u32 len, u64 now, wab_found_give give, void *who)
{
	u32 at = HEAD, n;

	while (at < len && len - at >= BLOCK) {
		n = get16(body + at + 1);
		if (n > len - at - BLOCK)
			return;
		if (body[at] == B_RECORD)
			take(f, mac, body + at + BLOCK, n, now, give, who);
		at += BLOCK + n;
	}
}

void wab_found_tick(struct wab_found *f, u64 now, wab_found_give give, void *who)
{
	u32 i;

	for (i = 0; f->count && i < WAB_FOUND_RECORDS; i++) {
		struct wab_found_record *r = &f->record[i];

		if (!r->used || now - r->heard < OVER)
			continue;
		r->used = 0;
		f->count--;
		f->ended++;
		tell(f, r->mac, r->data, r->len, 0, give, who);
	}
}
