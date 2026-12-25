/*
 * WiFiAirPortBrcm - see Networks.h. Everything in a received frame is
 * unchecked data from the air: no length is believed before it is compared.
 */
#include "Networks.h"

#define COPY osl_memcpy
#define SET osl_memset

enum { FC_PROBE_ANSWER = 0x50, FC_BEACON = 0x80 };
enum { IE_SSID = 0, IE_RATES = 1, IE_DS = 3, IE_COUNTRY = 7, IE_RATES2 = 50, IE_HT_CAPS = 45, IE_VHT_CAPS = 191, IE_HT = 61, IE_RSN = 48, IE_VHT = 192, IE_VENDOR = 221 };

static u16 le16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }

void wab_list_clear(struct wab_list *l) { SET(l, 0, sizeof(*l)); }

void wab_list_next(struct wab_list *l, u64 now, u32 keep_ms)
{
	u32 i, n = 0;

	l->scan++;
	for (i = 0; i < l->count; i++)
		if (now - l->entry[i].heard <= keep_ms) {
			if (n != i)
				l->entry[n] = l->entry[i];
			n++;
		}
	l->count = n;
}

/* the key management list of an RSN or WPA element, `p` after the version */
static u8 key_methods(const u8 *p, u32 len, bool rsn)
{
	static const u8 rsn_oui[3] = { 0x00, 0x0F, 0xAC }, wpa_oui[3] = { 0x00, 0x50, 0xF2 };
	u8 sec = 0;
	u32 n;

	/* without a list the standard's default is 802.1X */
	if (len < 6)
		return WAB_SEC_ENTERPRISE;
	p += 4, len -= 4;		/* group cipher */
	n = le16(p);
	p += 2, len -= 2;
	if (n > len / 4)
		return WAB_SEC_OTHER;
	p += 4 * n, len -= 4 * n;	/* pairwise ciphers */
	if (len < 2)
		return WAB_SEC_ENTERPRISE;
	n = le16(p);
	p += 2, len -= 2;
	if (n > len / 4)
		return WAB_SEC_OTHER;
	for (; n; n--, p += 4) {
		if (osl_memcmp(p, rsn ? rsn_oui : wpa_oui, 3)) {
			sec |= WAB_SEC_OTHER;
			continue;
		}
		switch (p[3]) {
		case 1: case 3: case 5: case 11: case 12: case 13:
			sec |= WAB_SEC_ENTERPRISE;
			break;
		case 2: case 4: case 6:
			sec |= rsn ? WAB_SEC_WPA2 : WAB_SEC_WPA;
			break;
		case 8: case 9: case 24: case 25:
			sec |= WAB_SEC_WPA3;
			break;
		case 18:
			sec |= WAB_SEC_OWE;
			break;
		default:
			sec |= WAB_SEC_OTHER;
		}
	}
	return sec;
}

static struct wab_network *place(struct wab_list *l, const u8 *bssid)
{
	struct wab_network *n, *old;
	u8 taken[WAB_NETWORKS];
	u32 i, slot;

	for (i = 0; i < l->count; i++)
		if (!osl_memcmp(l->entry[i].bssid, bssid, 6))
			return &l->entry[i];
	if (l->count < WAB_NETWORKS) {
		SET(taken, 0, sizeof(taken));
		for (i = 0; i < l->count; i++)
			taken[l->entry[i].slot] = 1;
		for (slot = 0; taken[slot]; slot++)
			;
		n = &l->entry[l->count++];
	} else {
		/* full: the one not heard for the longest time, then the weakest */
		old = &l->entry[0];
		for (i = 1; i < l->count; i++) {
			n = &l->entry[i];
			if (n->scan < old->scan || (n->scan == old->scan && n->signal < old->signal))
				old = n;
		}
		n = old;
		slot = n->slot;
	}
	SET(n, 0, sizeof(*n));
	n->slot = (u8)slot;
	l->ie_len[slot] = 0;
	COPY(n->bssid, bssid, 6);
	return n;
}

bool wab_list_frame(struct wab_list *l, const u8 *f, u32 len, const struct bcm4360_rxstatus *rs, u64 now)
{
	struct wab_network *n, seen;
	const u8 *p, *end;
	bool name = false, fresh;
	u8 ht_second = 0, vht_width = 0, vht_seg0 = 0, vht_seg1 = 0;
	u32 i;

	/* header 24, fixed part 12, checksum 4 */
	if (len < 40 || (f[0] != FC_BEACON && f[0] != FC_PROBE_ANSWER) || (rs->flags & BCM4360_RX_FCS_FAIL))
		return false;
	if (f[16] & 1)			/* no network has a group address */
		return false;
	SET(&seen, 0, sizeof(seen));
	seen.high = (rs->chanspec & 0xC000) != 0;
	seen.channel = (u8)rs->chanspec;
	seen.interval = le16(f + 32);
	seen.capability = le16(f + 34);
	seen.width = 20;

	end = f + len - 4;
	for (p = f + 36; end - p >= 2 && p[1] <= end - p - 2; p += 2 + p[1]) {
		const u8 *d = p + 2;
		u8 size = p[1];

		switch (p[0]) {
		case IE_SSID:
			if (name || size > 32)
				break;
			name = true;
			for (i = 0; i < size && !d[i]; i++)
				;
			if (i < size) {	/* all zero: hidden */
				COPY(seen.ssid, d, size);
				seen.ssid_len = size;
			}
			break;
		case IE_RATES:
		case IE_RATES2:
			for (i = 0; i < size && seen.rate_count < sizeof(seen.rates); i++)
				seen.rates[seen.rate_count++] = d[i];
			break;
		case IE_COUNTRY:
			if (size >= 3 && d[0] >= 'A' && d[0] <= 'Z' && d[1] >= 'A' && d[1] <= 'Z' && !seen.country[0])
				seen.country[0] = d[0], seen.country[1] = d[1];
			break;
		case IE_DS:
			if (size >= 1 && !seen.high && d[0] >= 1 && d[0] <= 14)
				seen.channel = d[0];
			break;
		case IE_HT:
			if (size >= 2) {
				if (d[0])
					seen.channel = d[0];
				if (d[1] & 4)
					ht_second = d[1] & 3;
			}
			break;
		case IE_VHT:
			if (size >= 3)
				vht_width = d[0], vht_seg0 = d[1], vht_seg1 = d[2];
			break;
		case IE_RSN:
			if (size < 2)
				break;
			seen.security |= key_methods(d + 2, size - 2u, true);
			if (size + 2u <= WAB_RSN_MAX && !seen.rsn_len) {
				COPY(seen.rsn, p, size + 2u);
				seen.rsn_len = size + 2;
			}
			break;
		case IE_HT_CAPS:
			if (size == 26)
				COPY(seen.ht, d, 26), seen.has_ht = true;
			break;
		case IE_VHT_CAPS:
			if (size == 12)
				COPY(seen.vht, d, 12), seen.has_vht = true;
			break;
		case IE_VENDOR:
			if (size >= 24 && d[0] == 0x00 && d[1] == 0x50 && d[2] == 0xF2 && d[3] == 2 && d[4] == 1)
				COPY(seen.wmm, d + 8, 16), seen.has_wmm = true;
			if (size >= 6 && d[0] == 0x00 && d[1] == 0x50 && d[2] == 0xF2 && d[3] == 0x01)
				seen.security |= key_methods(d + 6, size - 6u, false);
			break;
		}
	}
	if (ht_second == 1 || ht_second == 3)
		seen.width = 40, seen.second = ht_second;
	if (vht_width == 1) {
		u32 gap = vht_seg0 > vht_seg1 ? vht_seg0 - vht_seg1 : vht_seg1 - vht_seg0;

		seen.width = vht_seg1 && gap == 8 ? 160 : 80;
	} else if (vht_width == 2 || vht_width == 3) {
		seen.width = 160;
	}
	if (!seen.security && (seen.capability & 0x0010))
		seen.security = WAB_SEC_WEP;

	n = place(l, f + 16);
	fresh = n->scan != l->scan || !n->signal;
	seen.scan = l->scan;
	seen.signal = fresh || (rs->rssi && rs->rssi > n->signal) ? rs->rssi : n->signal;
	COPY(seen.bssid, f + 16, 6);
	if (!seen.ssid_len && n->ssid_len) {	/* a name learned from an answer stays */
		COPY(seen.ssid, n->ssid, 32);
		seen.ssid_len = n->ssid_len;
	}
	seen.heard = now;
	seen.slot = n->slot;
	*n = seen;
	/* whole elements only */
	for (i = 36; i + 2 <= len - 4 && i + 2 + f[i + 1] <= len - 4 && i + 2 + f[i + 1] - 36 <= WAB_IE_MAX; i += 2u + f[i + 1])
		;
	COPY(l->ie[n->slot], f + 36, i - 36);
	l->ie_len[n->slot] = (u16)(i - 36);
	return true;
}

u32 wab_list_country(const struct wab_list *l, char out[3])
{
	u32 i, k, votes, best = 0;

	out[0] = out[1] = out[2] = 0;
	for (i = 0; i < l->count; i++) {
		const u8 *c = l->entry[i].country;

		for (k = 0, votes = 0; c[0] && k < l->count; k++)
			votes += l->entry[k].country[0] == c[0] && l->entry[k].country[1] == c[1];
		if (votes > best)
			best = votes, out[0] = (char)c[0], out[1] = (char)c[1];
	}
	return best;
}

void wab_list_sort(struct wab_list *l)
{
	u32 i, j;

	for (i = 1; i < l->count; i++) {
		struct wab_network n = l->entry[i];
		s32 key = n.signal ? n.signal : -128;

		for (j = i; j && (l->entry[j - 1].signal ? l->entry[j - 1].signal : -128) < key; j--)
			l->entry[j] = l->entry[j - 1];
		l->entry[j] = n;
	}
}

/* the length of the UTF-8 character at s, 0 if it is not one */
static u32 utf8(const u8 *s, u32 left)
{
	u32 n, i, c;

	if (s[0] >= 0x20 && s[0] < 0x7F)
		return s[0] == '"' ? 0 : 1;
	if (s[0] >= 0xC2 && s[0] <= 0xDF)
		n = 2, c = s[0] & 0x1F;
	else if ((s[0] & 0xF0) == 0xE0)
		n = 3, c = s[0] & 0x0F;
	else if (s[0] >= 0xF0 && s[0] <= 0xF4)
		n = 4, c = s[0] & 0x07;
	else
		return 0;
	if (n > left)
		return 0;
	for (i = 1; i < n; i++) {
		if ((s[i] & 0xC0) != 0x80)
			return 0;
		c = c << 6 | (s[i] & 0x3F);
	}
	if (c < 0xA0 || (n == 3 && c < 0x800) || (n == 4 && c < 0x10000) || c > 0x10FFFF ||
	    (c >= 0xD800 && c <= 0xDFFF))
		return 0;
	return n;
}

static const char *security_name(u8 s)
{
	if (!s)
		return "Open";
	if (s & WAB_SEC_ENTERPRISE)
		return "Enterprise";
	if ((s & WAB_SEC_WPA3) && (s & WAB_SEC_WPA2))
		return "WPA2/WPA3";
	if (s & WAB_SEC_WPA3)
		return "WPA3";
	if ((s & WAB_SEC_WPA2) && (s & WAB_SEC_WPA))
		return "WPA/WPA2";
	if (s & WAB_SEC_WPA2)
		return "WPA2";
	if (s & WAB_SEC_WPA)
		return "WPA";
	if (s & WAB_SEC_OWE)
		return "OWE";
	return s & WAB_SEC_WEP ? "WEP" : "Other";
}

void wab_network_text(const struct wab_network *n, char *text, u32 size)
{
	u32 used, i, k;
	int r = osl_snprintf(text, size, "%d dBm | ch %u | %u MHz | %s | ", n->signal, n->channel, n->width,
			     security_name(n->security));

	if (!size || r < 0 || (u32)r >= size)
		return;
	used = (u32)r;
	if (!n->ssid_len) {
		osl_snprintf(text + used, size - used, "(hidden)");
		return;
	}
	for (i = 0; i < n->ssid_len; i += k ? k : 1) {
		k = utf8(n->ssid + i, n->ssid_len - i);
		if (used + (k ? k : 1) >= size)
			break;
		if (k)
			COPY(text + used, n->ssid + i, k);
		else
			text[used] = '?';
		used += k ? k : 1;
	}
	text[used] = 0;
}

u32 wab_probe_request(u8 *f, const u8 *own, u8 channel, bool high, const u8 *name, u8 name_len)
{
	/* 500 kb/s units, bit 7: basic rate */
	static const u8 low1[8] = { 0x82, 0x84, 0x8B, 0x96, 0x0C, 0x12, 0x18, 0x24 };
	static const u8 low2[4] = { 0x30, 0x48, 0x60, 0x6C };
	static const u8 up[8] = { 0x8C, 0x12, 0x98, 0x24, 0xB0, 0x48, 0x60, 0x6C };
	u32 n = 24;

	SET(f, 0, WAB_PROBE_MAX);
	f[0] = 0x40;
	SET(f + 4, 0xFF, 6);
	COPY(f + 10, own, 6);
	SET(f + 16, 0xFF, 6);
	if (name_len > 32)
		name_len = 0;
	n++;
	f[n++] = name_len;		/* no name: every network answers */
	COPY(f + n, name, name_len);
	n += name_len;
	f[n++] = 1;
	f[n++] = 8;
	COPY(f + n, high ? up : low1, 8);
	n += 8;
	if (!high) {
		f[n++] = 50;
		f[n++] = 4;
		COPY(f + n, low2, 4);
		n += 4;
		f[n++] = IE_DS;
		f[n++] = 1;
		f[n++] = channel;
	}
	return n;
}

/* ---------------------------------------------------- the formats of macOS */

static void put16(u8 *p, u32 v) { p[0] = (u8)v, p[1] = (u8)(v >> 8); }
static void put32(u8 *p, u32 v) { put16(p, v), put16(p + 2, v >> 16); }

/* 0x02, 0x04, 0x400, 0x800: 20, 40, 80, 160 MHz; 0x08, 0x10: 2.4 and 5 GHz */
u32 wab_channel_flags(bool high, u8 width)
{
	return (high ? 0x10u : 0x08u) | (width == 160 ? 0x800u : width == 80 ? 0x400u : width == 40 ? 0x04u : 0x02u);
}

u16 wab_channel_spec(u8 channel, u32 width)
{
	u16 band = channel > 14 ? 0xC000 : 0;
	u8 first = channel < 149 ? 36 : 149, place = (u8)((channel - first) / 4);

	if (width == 80 && band)
		return band | 0x2000 | (u16)((place & 3) << 8) | (u16)(first + 4 * (place & ~3) + 6);
	if (width == 40 && band)
		return band | 0x1800 | (u16)((place & 1) << 8) | (u16)(first + 4 * (place & ~1) + 2);
	return band | 0x1000 | channel;
}

void wab_scan_result(u8 out[WAB_SCAN_RESULT], const struct wab_network *n, const u8 *ie, u32 ie_len, u64 now)
{
	u64 age = now > n->heard ? now - n->heard : 0, seen = n->heard * 1000000ull;
	u32 i, k = 0;

	SET(out, 0, WAB_SCAN_RESULT);
	put32(out, 1);
	put32(out + 4, 1);
	put32(out + 8, n->channel);
	put32(out + 0x0C, wab_channel_flags(n->high, n->width));
	put16(out + 0x16, (u32)(s32)(n->signal ? n->signal : -95));
	put16(out + 0x18, n->interval);
	put16(out + 0x1A, n->capability);
	COPY(out + 0x1C, n->bssid, 6);
	for (i = 0; i < n->rate_count && k < 15; i++)
		put32(out + 0x24 + 4 * k++, (n->rates[i] & 0x7Fu) / 2);
	out[0x22] = (u8)k;
	out[0x60] = n->ssid_len;
	COPY(out + 0x61, n->ssid, n->ssid_len);
	put32(out + 0x84, age > 0x7FFFFFFF ? 0x7FFFFFFF : (u32)age);
	if (ie_len > WAB_IE_MAX)
		ie_len = 0;
	put16(out + 0x8A, ie_len);
	COPY(out + 0x8C, ie, ie_len);
	for (i = 0; i < 8; i++)
		out[0x8D0 + i] = (u8)(seen >> (8 * i));
}
