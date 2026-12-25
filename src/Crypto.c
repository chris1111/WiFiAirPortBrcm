#include "Crypto.h"

static u32 rol(u32 v, u32 n) { return v << n | v >> (32 - n); }

struct sha1 { u32 h[5]; u8 block[64]; u32 used; u64 total; };

static void sha1_block(struct sha1 *s)
{
	u32 w[80], a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4], i, f, k, t;

	for (i = 0; i < 16; i++)
		w[i] = (u32)s->block[4 * i] << 24 | (u32)s->block[4 * i + 1] << 16 |
		       (u32)s->block[4 * i + 2] << 8 | s->block[4 * i + 3];
	for (; i < 80; i++)
		w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
	for (i = 0; i < 80; i++) {
		if (i < 20)
			f = (b & c) | (~b & d), k = 0x5A827999;
		else if (i < 40)
			f = b ^ c ^ d, k = 0x6ED9EBA1;
		else if (i < 60)
			f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDC;
		else
			f = b ^ c ^ d, k = 0xCA62C1D6;
		t = rol(a, 5) + f + e + k + w[i];
		e = d, d = c, c = rol(b, 30), b = a, a = t;
	}
	s->h[0] += a, s->h[1] += b, s->h[2] += c, s->h[3] += d, s->h[4] += e;
}

static void sha1_start(struct sha1 *s)
{
	static const u32 first[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };

	osl_memcpy(s->h, first, sizeof(first));
	s->used = 0;
	s->total = 0;
}

static void sha1_add(struct sha1 *s, const u8 *p, u32 len)
{
	s->total += len;
	while (len--) {
		s->block[s->used++] = *p++;
		if (s->used == 64)
			sha1_block(s), s->used = 0;
	}
}

static void sha1_end(struct sha1 *s, u8 out[20])
{
	u64 bits = s->total * 8;
	u32 i;

	s->block[s->used++] = 0x80;
	if (s->used > 56) {
		osl_memset(s->block + s->used, 0, 64 - s->used);
		sha1_block(s), s->used = 0;
	}
	osl_memset(s->block + s->used, 0, 56 - s->used);
	for (i = 0; i < 8; i++)
		s->block[56 + i] = (u8)(bits >> (56 - 8 * i));
	sha1_block(s);
	for (i = 0; i < 20; i++)
		out[i] = (u8)(s->h[i / 4] >> (24 - 8 * (i % 4)));
}

void wab_hmac_sha1(const u8 *key, u32 key_len, const u8 *data, u32 len, u8 out[20])
{
	struct sha1 s;
	u8 pad[64], hashed[20];
	u32 i;

	if (key_len > 64) {
		sha1_start(&s);
		sha1_add(&s, key, key_len);
		sha1_end(&s, hashed);
		key = hashed;
		key_len = 20;
	}
	for (i = 0; i < 64; i++)
		pad[i] = (i < key_len ? key[i] : 0) ^ 0x36;
	sha1_start(&s);
	sha1_add(&s, pad, 64);
	sha1_add(&s, data, len);
	sha1_end(&s, out);
	for (i = 0; i < 64; i++)
		pad[i] ^= 0x36 ^ 0x5C;
	sha1_start(&s);
	sha1_add(&s, pad, 64);
	sha1_add(&s, out, 20);
	sha1_end(&s, out);
}

void wab_prf(const u8 *key, u32 key_len, const char *label, const u8 *data, u32 data_len, u8 *out, u32 size)
{
	u8 text[128], part[20];
	u32 n = (u32)osl_strlen(label), done = 0, k;

	if (n + 2 + data_len > sizeof(text) || size > 80)
		return;
	osl_memcpy(text, label, n);
	text[n++] = 0;
	osl_memcpy(text + n, data, data_len);
	n += data_len;
	for (text[n] = 0; done < size; text[n]++) {
		wab_hmac_sha1(key, key_len, text, n + 1, part);
		k = size - done < 20 ? size - done : 20;
		osl_memcpy(out + done, part, k);
		done += k;
	}
}

/* AES-128, only the direction the unwrap needs. The tables are computed once. */
static u8 box[256], back[256];

static u8 twice(u8 v) { return (u8)(v << 1 ^ (v & 0x80 ? 0x1B : 0)); }

static u8 times(u8 a, u8 b)
{
	u8 r = 0;

	for (; b; b >>= 1, a = twice(a))
		if (b & 1)
			r ^= a;
	return r;
}

static void tables(void)
{
	u8 p = 1, q = 1, x;

	if (box[0])
		return;
	do {		/* p runs through the field, q is its inverse */
		p = p ^ twice(p);
		q ^= q << 1, q ^= q << 2, q ^= q << 4;
		if (q & 0x80)
			q ^= 0x09;
		x = q ^ (u8)(q << 1 | q >> 7) ^ (u8)(q << 2 | q >> 6) ^ (u8)(q << 3 | q >> 5) ^
		    (u8)(q << 4 | q >> 4);
		box[p] = x ^ 0x63;
		back[x ^ 0x63] = p;
	} while (p != 1);
	back[0x63] = 0;
	box[0] = 0x63;
}

static void expand(const u8 key[16], u8 round[176])
{
	u8 c = 1, t[4], x;
	u32 i, k;

	osl_memcpy(round, key, 16);
	for (i = 16; i < 176; i += 4) {
		osl_memcpy(t, round + i - 4, 4);
		if (i % 16 == 0) {
			x = t[0];
			t[0] = box[t[1]] ^ c, t[1] = box[t[2]], t[2] = box[t[3]], t[3] = box[x];
			c = twice(c);
		}
		for (k = 0; k < 4; k++)
			round[i + k] = round[i - 16 + k] ^ t[k];
	}
}

static void decrypt(const u8 round[176], u8 b[16])
{
	u8 t[16];
	u32 r, i;

	for (i = 0; i < 16; i++)
		b[i] ^= round[160 + i];
	for (r = 10; r--; ) {
		for (i = 0; i < 16; i++)	/* rows back, bytes back */
			t[(i + 4 * (i % 4)) % 16] = back[b[i]];
		for (i = 0; i < 16; i++)
			t[i] ^= round[16 * r + i];
		if (!r) {
			osl_memcpy(b, t, 16);
			return;
		}
		for (i = 0; i < 16; i++) {
			u32 c = i & ~3u;

			b[i] = times(t[i], 14) ^ times(t[c + (i + 1) % 4], 11) ^
			       times(t[c + (i + 2) % 4], 13) ^ times(t[c + (i + 3) % 4], 9);
		}
	}
}

bool wab_aes_unwrap(const u8 key[16], const u8 *in, u32 len, u8 *out)
{
	u8 round[176], a[8], b[16], bad = 0;
	u32 n = len / 8, i, j, t;

	if (len < 24 || len % 8)
		return false;
	n--;
	tables();
	expand(key, round);
	osl_memcpy(a, in, 8);
	for (i = 0; i < 8 * n; i++)
		out[i] = in[8 + i];
	for (j = 6; j--; )
		for (i = n; i; i--) {
			t = n * j + i;
			osl_memcpy(b, a, 8);
			b[7] ^= t, b[6] ^= t >> 8, b[5] ^= t >> 16, b[4] ^= t >> 24;
			osl_memcpy(b + 8, out + 8 * (i - 1), 8);
			decrypt(round, b);
			osl_memcpy(a, b, 8);
			osl_memcpy(out + 8 * (i - 1), b + 8, 8);
		}
	for (i = 0; i < 8; i++)
		bad |= a[i] ^ 0xA6;
	osl_memset(round, 0, sizeof(round));
	return !bad;
}

bool wab_same(const u8 *a, const u8 *b, u32 len)
{
	u8 d = 0;

	while (len--)
		d |= *a++ ^ *b++;
	return !d;
}
