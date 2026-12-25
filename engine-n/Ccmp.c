/* WiFiAirPortBrcm - see Ccmp.h. IEEE 802.11 section 12.5.3 (CCM with a tag of 8 bytes), FIPS 197. */
#include "under.h"
#include "Ccmp.h"

/* one step of AES for a byte of the first row: substitution and mixing; the other rows are the same, turned */
static u32 mix[256];
static u8 box[256];

static void tables(void)
{
	u32 p = 1, q = 1, x, i;

	if (box[0])
		return;
	do {		/* p runs through the field, q through the inverses */
		p = (p ^ p << 1 ^ (p & 0x80 ? 0x11B : 0)) & 0xFF;
		q ^= q << 1, q ^= q << 2, q ^= q << 4, q &= 0xFF;
		if (q & 0x80)
			q ^= 0x09;
		x = q ^ q << 1 ^ q << 2 ^ q << 3 ^ q << 4;
		box[p] = (u8)(x ^ x >> 8 ^ 0x63);
	} while (p != 1);
	for (i = 1; i <= 256; i++) {
		u32 v = i & 0xFF, s, d;

		if (!v)			/* last: it says the tables are ready */
			box[0] = 0x63;
		s = box[v];
		d = (s << 1 ^ (s & 0x80 ? 0x11B : 0)) & 0xFF;
		mix[v] = d | s << 8 | s << 16 | (s ^ d) << 24;
	}
}

static u32 load(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
static void store(u8 *p, u32 v) { memcpy(p, &v, 4); }
static u32 turn(u32 v, u32 n) { return v << n | v >> (32 - n); }

void wabn_aes_key(struct wabn_aes *k, const u8 key[16])
{
	u32 i, t, c = 1;

	tables();
	memcpy(k->round, key, 16);
	for (i = 4; i < 44; i++) {
		t = k->round[i - 1];
		if (!(i & 3)) {
			t = turn(t, 24);
			t = box[t & 0xFF] | box[t >> 8 & 0xFF] << 8 | box[t >> 16 & 0xFF] << 16 | (u32)box[t >> 24] << 24;
			t ^= c;
			c = c << 1 ^ (c & 0x80 ? 0x11B : 0);
		}
		k->round[i] = k->round[i - 4] ^ t;
	}
}

void wabn_aes_block(const struct wabn_aes *k, const u8 in[16], u8 out[16])
{
	const u32 *r = k->round;
	u32 a = load(in) ^ r[0], b = load(in + 4) ^ r[1], c = load(in + 8) ^ r[2], d = load(in + 12) ^ r[3], i, w, x, y, z;

#define STEP(p, q, s, t) (mix[p & 0xFF] ^ turn(mix[q >> 8 & 0xFF], 8) ^ turn(mix[s >> 16 & 0xFF], 16) ^ turn(mix[t >> 24], 24))
#define LAST(p, q, s, t) (box[p & 0xFF] | box[q >> 8 & 0xFF] << 8 | box[s >> 16 & 0xFF] << 16 | (u32)box[t >> 24] << 24)
	for (i = 1; i < 10; i++) {
		r += 4;
		w = STEP(a, b, c, d) ^ r[0];
		x = STEP(b, c, d, a) ^ r[1];
		y = STEP(c, d, a, b) ^ r[2];
		z = STEP(d, a, b, c) ^ r[3];
		a = w, b = x, c = y, d = z;
	}
	store(out, LAST(a, b, c, d) ^ r[4]);
	store(out + 4, LAST(b, c, d, a) ^ r[5]);
	store(out + 8, LAST(c, d, a, b) ^ r[6]);
	store(out + 12, LAST(d, a, b, c) ^ r[7]);
}

static void add(u8 *t, const u8 *p, u32 n) { u32 i; for (i = 0; i < n; i++) t[i] ^= p[i]; }

/* the parts of the header that do not change on the way, and the number of the packet */
static u32 begin(const u8 *f, u32 len, u8 nonce[16], u8 more[32], u32 *more_len)
{
	u32 at = 24, n, qos = 0;
	bool four = (f[1] & 3) == 3, has_qos = (f[0] & 0x8C) == 0x88;
	const u8 *h;

	if (four)
		at += 6;
	if (has_qos)
		qos = f[at] & 15, at += 2;
	if (has_qos && (f[1] & 0x80))
		at += 4;
	if (len < at + 8 || len > 4000)
		return 0;
	h = f + at;
	memset(more, 0, 32);
	more[2] = (f[0] & 0x0C) == 0x08 ? f[0] & 0x8F : f[0];
	more[3] = (f[1] & (has_qos ? 0x47 : 0xC7)) | 0x40;
	memcpy(more + 4, f + 4, 18);
	more[22] = f[22] & 0x0F;
	n = 24;
	if (four)
		memcpy(more + n, f + 24, 6), n += 6;
	if (has_qos)
		more[n] = (u8)qos, n += 2;
	more[1] = (u8)(n - 2);
	*more_len = n;
	nonce[1] = (u8)qos;
	memcpy(nonce + 2, f + 10, 6);
	nonce[8] = h[7], nonce[9] = h[6], nonce[10] = h[5], nonce[11] = h[4], nonce[12] = h[1], nonce[13] = h[0];
	return at + 8;
}

static bool run(const struct wabn_aes *k, u8 *f, u32 len, bool open)
{
	u8 count[16], tag[16], stream[16], more[32], bad = 0;
	u32 more_len, at = begin(f, len, count, more, &more_len), size, i, n;
	u8 *p;

	if (!at)
		return false;
	size = len - at;
	p = f + at;
	memcpy(tag, count, 16);
	tag[0] = 0x59;				/* with more data, a tag of 8, a length of 2 */
	tag[14] = (u8)(size >> 8), tag[15] = (u8)size;
	wabn_aes_block(k, tag, tag);
	for (i = 0; i < more_len; i += 16) {
		add(tag, more + i, more_len - i < 16 ? more_len - i : 16);
		wabn_aes_block(k, tag, tag);
	}
	count[0] = 1;
	for (i = 0; i < size; i += 16) {
		n = i / 16 + 1;
		count[14] = (u8)(n >> 8), count[15] = (u8)n;
		n = size - i < 16 ? size - i : 16;
		wabn_aes_block(k, count, stream);
		if (!open)
			add(tag, p + i, n);
		add(p + i, stream, n);
		if (open)
			add(tag, p + i, n);
		wabn_aes_block(k, tag, tag);
	}
	count[14] = count[15] = 0;
	wabn_aes_block(k, count, stream);
	add(tag, stream, 8);
	if (!open) {
		memcpy(p + size, tag, 8);
		return true;
	}
	for (i = 0; i < 8; i++)
		bad |= p[size + i] ^ tag[i];
	return !bad;
}

bool wabn_ccmp_seal(const struct wabn_aes *k, u8 *f, u32 len) { return run(k, f, len, false); }
bool wabn_ccmp_open(const struct wabn_aes *k, u8 *f, u32 len) { return run(k, f, len, true); }
