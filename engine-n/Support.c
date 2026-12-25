/*
 * WiFiAirPortBrcm - what is under Broadcom's 802.11n code: memory, packets, timers, text, its microcode.
 * All of it comes from the driver's own services (src/Glue.c, src/Driver.cpp), which the first engine uses too.
 */
#include <stdarg.h>
#include "under.h"
#include "brcmu_utils.h"
#include "mac80211_if.h"
#include "Support.h"

/* ---- src/Glue.c and src/Driver.cpp ---- */
void *osl_malloc(void *osh, unsigned int size);
void osl_mfree(void *osh, void *p, unsigned int size);
void osl_delay(unsigned int us);
unsigned long long wab_os_ms(void);
void wab_os_log(const char *text);
void *wab_os_dma_alloc(unsigned int size, unsigned int align, u32 *bus);
void wab_os_dma_free(void *va);
void *osl_pktget(void *osh, unsigned int len);
void osl_pktfree(void *osh, void *p, bool send);
u8 *osl_pktdata(void *osh, void *p);
unsigned int osl_dma_map(void *osh, void *va, unsigned int size, int way, void *p, void *map);
int vsnprintf(char *, size_t, const char *, va_list);
void *bcm4360_plat_timer_init(void *plat, void (*fn)(void *), void *arg, const char *name);
void bcm4360_plat_timer_add(void *plat, void *timer, u32 ms, bool periodic);
bool bcm4360_plat_timer_del(void *plat, void *timer);
void bcm4360_plat_timer_free(void *plat, void *timer);

void *wabn_host;
bool wabn_quiet;
static u32 lines, warnings;

/* ------------------------------------------------------------- memory, time */

void *wabn_alloc(size_t n)
{
	void *p = n < 0x1000000 ? osl_malloc(NULL, n ? (u32)n : 1) : NULL;

	if (p)
		memset(p, 0, n);
	return p;
}

void wabn_free(const void *p) { osl_mfree(NULL, (void *)p, 0); }
void wabn_delay(u32 us) { osl_delay(us); }
void wabn_sleep(u32 ms) { osl_delay(ms * 1000); }
u32 wabn_ms(void) { return (u32)wab_os_ms(); }

/* the rings: one piece, aligned to their size, below 4 GB */
void *wabn_dma_alloc(void *host, u32 size, u64 *bus)
{
	u32 align = 4096, at = 0;
	void *p;

	(void)host;
	while (align < size)
		align <<= 1;
	p = wab_os_dma_alloc(size, align, &at);
	*bus = at;
	return p;
}

void wabn_dma_free(void *host, void *p, u32 size, u64 bus)
{
	(void)host; (void)size; (void)bus;
	wab_os_dma_free(p);
}

/* --------------------------------------------------------------------- text */

static void say(const char *format, va_list list)
{
	char text[200];

	if (wabn_quiet || lines > 150)		/* nothing at interrupt time, and never an endless stream */
		return;
	lines++;
	vsnprintf(text, sizeof(text), format, list);
	wab_os_log(text);
}

void wabn_log(int level, const char *format, ...)
{
	va_list list;

	(void)level;
	va_start(list, format);
	say(format, list);
	va_end(list);
}

#define SAY(name) void name(struct device *d, const char *format, ...) \
	{ va_list list; (void)d; va_start(list, format); say(format, list); va_end(list); }
SAY(__brcms_info)
SAY(__brcms_err)
SAY(__brcms_crit)
/* the same few again and again: the first ones are enough */
void __brcms_warn(struct device *d, const char *format, ...)
{
	va_list list;

	(void)d;
	if (warnings++ >= 5)
		return;
	va_start(list, format);
	say(format, list);
	va_end(list);
}

/* ------------------------------------------------------------------ packets */

/* one description for every packet of the driver that is in the engine's hands */
enum { BUFFERS = 1024 };
static struct sk_buff *buffers, *spare;

bool wabn_packets_start(void)
{
	u32 i;

	lines = warnings = 0;
	spare = NULL;
	buffers = wabn_alloc(BUFFERS * sizeof(*buffers));
	for (i = 0; buffers && i < BUFFERS; i++) {
		buffers[i].next = spare;
		spare = &buffers[i];
	}
	return buffers != NULL;
}

struct sk_buff *wabn_skb_wrap(void *packet, u8 *head, u32 offset, u32 len, u32 room)
{
	struct sk_buff *b = spare;

	if (!b)
		return NULL;
	spare = b->next;
	memset(b, 0, sizeof(*b));
	b->head = head;
	b->data = head + offset;
	b->len = len;
	b->room = room;
	b->owner = packet;
	b->used = true;
	return b;
}

/* takes the description away; the driver's packet stays */
void *wabn_skb_unwrap(struct sk_buff *b)
{
	void *packet = b->owner;

	if (!b->used)
		return NULL;
	b->used = false;
	b->owner = NULL;
	b->prev = NULL;
	b->next = spare;
	spare = b;
	return packet;
}

struct sk_buff *wabn_skb_alloc(u32 size)
{
	void *packet = osl_pktget(NULL, size);
	struct sk_buff *b;
	u8 *d;

	if (!packet)
		return NULL;
	d = osl_pktdata(NULL, packet);
	b = wabn_skb_wrap(packet, d, 0, 0, size);
	if (!b)
		osl_pktfree(NULL, packet, false);
	return b;
}

void wabn_skb_free(struct sk_buff *b)
{
	bool sent;
	void *packet;

	if (!b)
		return;
	sent = b->sent;
	packet = wabn_skb_unwrap(b);
	if (!packet)
		return;
	if (sent)
		wabn_not_sent(packet);
	else
		osl_pktfree(NULL, packet, false);
}

void wabn_packets_stop(void)
{
	u32 i;

	/* frames still waiting for their aggregate to become full */
	for (i = 0; buffers && i < BUFFERS; i++)
		if (buffers[i].used)
			wabn_skb_free(&buffers[i]);
	wabn_free(buffers);
	buffers = spare = NULL;
}

struct sk_buff *brcmu_pkt_buf_get_skb(uint len)
{
	struct sk_buff *b = wabn_skb_alloc(len);

	if (b)
		b->len = len;
	return b;
}

void brcmu_pkt_buf_free_skb(struct sk_buff *b) { wabn_skb_free(b); }

/* 0: not one of the driver's buffers */
u64 wabn_bus_of(const void *data)
{
	u32 at = osl_dma_map(NULL, (void *)data, 1, 0, NULL, NULL);

	return at == 0xFFFFFFFF ? 0 : at;
}

/* ------------------------------------------------------------------- timers */

static void fire(void *arg)
{
	struct brcms_timer *t = arg;

	if (!t->set)
		return;
	if (!t->periodic)
		t->set = false;
	t->fn(t->arg);
}

/* dly_wrk is not used: the driver's timer is kept in front of the structure */
struct timer { void *os; struct brcms_timer t; };
#define TIMER(x) container_of(x, struct timer, t)

struct brcms_timer *brcms_init_timer(struct brcms_info *wl, void (*fn)(void *), void *arg, const char *name)
{
	struct timer *t = wabn_alloc(sizeof(*t));

	if (!t)
		return NULL;
	t->t.wl = wl;
	t->t.fn = fn;
	t->t.arg = arg;
	t->os = bcm4360_plat_timer_init(NULL, fire, &t->t, name);
	if (!t->os) {
		wabn_free(t);
		return NULL;
	}
	return &t->t;
}

void brcms_add_timer(struct brcms_timer *t, uint ms, int periodic)
{
	t->ms = ms;
	t->periodic = periodic != 0;
	t->set = true;
	bcm4360_plat_timer_add(NULL, TIMER(t)->os, ms, t->periodic);
}

/* always at once: nothing runs beside us */
bool brcms_del_timer(struct brcms_timer *t)
{
	t->set = false;
	bcm4360_plat_timer_del(NULL, TIMER(t)->os);
	return true;
}

void brcms_free_timer(struct brcms_timer *t)
{
	if (!t)
		return;
	brcms_del_timer(t);
	bcm4360_plat_timer_free(NULL, TIMER(t)->os);
	wabn_free(TIMER(t));
}

/* ---------------------------------------------------------------- microcode */

/* src/Data.S: Broadcom's directory (three numbers an entry), then Broadcom's file, as they are */
enum { DIRECTORY = 180 };
struct entry { u32 offset, len, idx; };
extern const u8 wab_data_n[], wab_data_n_end[];

int brcms_check_firmwares(struct brcms_info *wl)
{
	const struct entry *e = (const struct entry *)wab_data_n;
	u64 size = (u64)(wab_data_n_end - wab_data_n);
	u32 i;

	(void)wl;
	if (size < DIRECTORY + MIN_FW_SIZE)
		return -ENOENT;
	size -= DIRECTORY;
	for (i = 0; i < DIRECTORY / sizeof(*e); i++)
		if ((u64)e[i].offset + e[i].len > size)
			return -EINVAL;
	return 0;
}

static const u8 *part(u32 idx, u32 *len)
{
	const struct entry *e = (const struct entry *)wab_data_n;
	u32 i;

	for (i = 0; i < DIRECTORY / sizeof(*e); i++)
		if (e[i].idx == idx) {
			*len = e[i].len;
			return wab_data_n + DIRECTORY + e[i].offset;
		}
	wabn_log(1, "part %u of Broadcom's file is missing", idx);
	return NULL;
}

int brcms_ucode_init_buf(struct brcms_info *wl, void **buf, u32 idx)
{
	u32 len;

	(void)wl;
	*buf = (void *)part(idx, &len);
	return *buf ? 0 : -ENODATA;
}

int brcms_ucode_init_uint(struct brcms_info *wl, size_t *value, u32 idx)
{
	u32 len = 0, v;
	const u8 *p = part(idx, &len);

	(void)wl;
	if (!p || len != 4)
		return -ENODATA;
	memcpy(&v, p, 4);
	*value = v;
	return 0;
}

void brcms_ucode_free_buf(void *p) { (void)p; }

/* ------------------------------------------------------------- calculations */

/* sine and cosine by rotation: 18 steps, 16 bits after the point, degrees */
struct cordic_iq cordic_calc_iq(s32 degrees)
{
	static const s32 turn[CORDIC_NUM_ITER] = { 2949120, 1740967, 919879, 466945, 234379, 117304, 58666, 29335,
		14668, 7334, 3667, 1833, 917, 458, 229, 115, 57, 29 };
	struct cordic_iq v = { CORDIC_ANGLE_GEN, 0 };
	s32 want, at = 0, sign = 1, i, x, y;

	degrees = (degrees % 360 + 540) % 360 - 180;
	if (degrees > 90)
		degrees -= 180, sign = -1;
	else if (degrees < -90)
		degrees += 180, sign = -1;
	want = degrees * 65536;
	for (i = 0; i < CORDIC_NUM_ITER; i++) {
		x = v.i >> i, y = v.q >> i;
		if (want > at)
			v.i -= y, v.q += x, at += turn[i];
		else
			v.i += y, v.q -= x, at -= turn[i];
	}
	v.i *= sign;
	v.q *= sign;
	return v;
}
