/*
 * WiFiAirPortBrcm - packets, timers, text functions and Broadcom's data for
 * the card engine. See Glue.h.
 */
#include <stdarg.h>
#include "Glue.h"

int vsnprintf(char *, size_t, const char *, va_list);

/* ------------------------------------------------------------- memory */

/* The size is kept in front of the block: macOS wants the exact size back. */
void *osl_malloc(void *osh, unsigned int size)
{
	u32 *p;

	(void)osh;
	if (size > 0x1000000)
		return NULL;
	p = wab_os_alloc(size + 16);
	if (!p)
		return NULL;
	p[0] = size + 16;
	return (u8 *)p + 16;
}

void osl_mfree(void *osh, void *addr, unsigned int size)
{
	(void)osh; (void)size;
	if (addr)
		wab_os_free((u8 *)addr - 16, *(u32 *)((u8 *)addr - 16));
}

void *osl_memset(void *d, int c, size_t n) { return __builtin_memset(d, c, n); }
void *osl_memcpy(void *d, const void *s, size_t n) { return __builtin_memcpy(d, s, n); }

int osl_memcmp(const void *a, const void *b, size_t n)
{
	const u8 *x = a, *y = b;

	for (; n; n--, x++, y++)
		if (*x != *y)
			return *x - *y;
	return 0;
}

int osl_strcmp(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return (u8)*a - (u8)*b;
}

int osl_strncmp(const char *a, const char *b, unsigned int n)
{
	for (; n; n--, a++, b++)
		if (*a != *b || !*a)
			return (u8)*a - (u8)*b;
	return 0;
}

int osl_strlen(const char *s)
{
	int n = 0;

	while (s[n])
		n++;
	return n;
}

char *osl_strncpy(char *d, const char *s, unsigned int n)
{
	unsigned int i = 0;

	for (; i < n && s[i]; i++)
		d[i] = s[i];
	for (; i < n; i++)
		d[i] = 0;
	return d;
}

int osl_snprintf(char *buf, size_t n, const char *fmt, ...)
{
	va_list ap;
	int r;

	va_start(ap, fmt);
	r = vsnprintf(buf, n, fmt, ap);
	va_end(ap);
	return r;
}

unsigned int osl_sysuptime(void) { return (unsigned int)wab_os_ms(); }

/* no board file: the values of the card itself are used */
void *osl_os_open_image(char *name) { (void)name; return NULL; }
int osl_os_get_image_block(char *buf, int len, void *image) { (void)buf; (void)len; (void)image; return 0; }
void osl_os_close_image(void *image) { (void)image; }

/* ------------------------------------------------------------ packets */

#define SLOTS (WAB_BLOCKS * WAB_BLOCK_SLOTS)
static u8 *blocks[WAB_BLOCKS];
static struct wab_packet *packets, *freelist, *rxhead, *rxtail;
static u32 used;

bool wab_packets_start(void)
{
	u32 b, i, bus;

	packets = osl_malloc(NULL, SLOTS * sizeof(*packets));
	if (!packets)
		return false;
	osl_memset(packets, 0, SLOTS * sizeof(*packets));
	freelist = rxhead = rxtail = NULL;
	used = 0;
	wab_tx_sent = wab_tx_lost = 0;
	for (b = 0; b < WAB_BLOCKS; b++) {
		blocks[b] = wab_os_dma_alloc(WAB_BLOCK_SLOTS * WAB_SLOT, WAB_SLOT, &bus);
		if (!blocks[b]) {
			wab_packets_stop();
			return false;
		}
		for (i = 0; i < WAB_BLOCK_SLOTS; i++) {
			struct wab_packet *p = &packets[b * WAB_BLOCK_SLOTS + i];

			p->head = blocks[b] + i * WAB_SLOT;
			p->bus = bus + i * WAB_SLOT;
			p->free_next = freelist;
			freelist = p;
		}
	}
	return true;
}

void wab_packets_stop(void)
{
	u32 b;

	for (b = 0; b < WAB_BLOCKS; b++) {
		if (blocks[b])
			wab_os_dma_free(blocks[b]);
		blocks[b] = NULL;
	}
	osl_mfree(NULL, packets, 0);
	packets = freelist = rxhead = rxtail = NULL;
	used = 0;
}

u32 wab_packets_used(void) { return used; }

void *osl_pktget(void *osh, unsigned int len)
{
	struct wab_packet *p = freelist;

	(void)osh;
	if (!p || len > WAB_SLOT - WAB_HEADROOM)
		return NULL;
	freelist = p->free_next;
	p->free_next = p->next = NULL;
	p->offset = WAB_HEADROOM;
	p->len = len;
	p->used = true;
	p->data = false;
	p->tells = 0;
	p->direct = 0;
	used++;
	return p;
}

void osl_pktfree(void *osh, void *pkt, bool send)
{
	struct wab_packet *p = pkt, *next;

	(void)osh; (void)send;
	for (; p; p = next) {
		next = p->next;
		if (!p->used)	/* never give one slot out twice */
			return;
		p->used = false;
		p->next = NULL;
		p->free_next = freelist;
		freelist = p;
		used--;
	}
}

u8 *osl_pktdata(void *osh, void *pkt)
{
	struct wab_packet *p = pkt;

	(void)osh;
	return p->head + p->offset;
}

unsigned int osl_pktlen(void *osh, void *pkt) { (void)osh; return ((struct wab_packet *)pkt)->len; }
void *osl_pktnext(void *osh, void *pkt) { (void)osh; return ((struct wab_packet *)pkt)->next; }
void osl_pktsetnext(void *pkt, void *next) { ((struct wab_packet *)pkt)->next = next; }

void osl_pktsetlen(void *osh, void *pkt, unsigned int len)
{
	struct wab_packet *p = pkt;

	(void)osh;
	p->len = min(len, WAB_SLOT - p->offset);
}

u8 *osl_pktpull(void *osh, void *pkt, int bytes)
{
	struct wab_packet *p = pkt;

	(void)osh;
	if (bytes < 0 || (u32)bytes > p->len)
		return NULL;
	p->offset += bytes;
	p->len -= bytes;
	return p->head + p->offset;
}

u8 *osl_pktpush(void *osh, void *pkt, int bytes)
{
	struct wab_packet *p = pkt;

	(void)osh;
	if (bytes < 0 || (u32)bytes > p->offset)
		return NULL;
	p->offset -= bytes;
	p->len += bytes;
	return p->head + p->offset;
}

/* The slots stay mapped: the card's address of a buffer follows from its place. */
unsigned int osl_dma_map(void *osh, void *va, unsigned int size, int direction, void *pkt, void *dmah)
{
	u32 b;

	(void)osh; (void)direction; (void)pkt; (void)dmah;
	for (b = 0; b < WAB_BLOCKS; b++) {
		u8 *start = blocks[b];
		u64 off;

		if (!start || (u8 *)va < start || (u8 *)va >= start + WAB_BLOCK_SLOTS * WAB_SLOT)
			continue;
		off = (u64)((u8 *)va - start);
		if (off % WAB_SLOT + size > WAB_SLOT)
			break;
		return packets[b * WAB_BLOCK_SLOTS].bus + (u32)off;
	}
	return BCM4360_DMA_MAP_FAILED;
}

void osl_dma_unmap(void *osh, unsigned int pa, unsigned int size, int direction)
{
	(void)osh; (void)pa; (void)size; (void)direction;
}

/* the descriptor rings */
void *osl_dma_alloc_consistent(void *osh, unsigned int size, u16 align_bits, unsigned int *alloced,
			       unsigned long *pap)
{
	u32 bus = 0;
	void *va;

	(void)osh;
	if (align_bits > 20)
		return NULL;
	va = wab_os_dma_alloc(size, max(4096u, 1u << align_bits), &bus);
	if (!va)
		return NULL;
	*alloced = size;
	*pap = bus;
	return va;
}

void osl_dma_free_consistent(void *osh, void *va, unsigned int size, unsigned long pa)
{
	(void)osh; (void)size; (void)pa;
	wab_os_dma_free(va);
}

/* a received frame, handed over by the engine */
void bcm4360_plat_rx(void *plat, void *pkt, const struct bcm4360_rxstatus *rs)
{
	struct wab_packet *p = pkt;

	(void)plat;
	p->rx = *rs;
	p->next = NULL;
	if (rxtail)
		rxtail->next = p;
	else
		rxhead = p;
	rxtail = p;
}

struct wab_packet *wab_rx_take(void)
{
	struct wab_packet *p = rxhead;

	if (p) {
		rxhead = p->next;
		if (!rxhead)
			rxtail = NULL;
		p->next = NULL;
	}
	return p;
}

u32 wab_tx_sent, wab_tx_lost;

void bcm4360_plat_txstatus(void *plat, void *pkt, const struct bcm4360_txstatus *ts)
{
	(void)plat;
	wab_tx_sent++;
	wab_os_tx_done(pkt, ts);
	((struct wab_packet *)pkt)->next = NULL;
	osl_pktfree(NULL, pkt, false);
}

void bcm4360_plat_txdrop(void *plat, void *pkt)
{
	(void)plat;
	wab_tx_lost++;
	wab_os_tx_done(pkt, NULL);
	((struct wab_packet *)pkt)->next = NULL;
	osl_pktfree(NULL, pkt, false);
}

void bcm4360_plat_tx_wake(void *plat, u8 fifo) { (void)plat; wab_os_tx_wake(fifo); }

/* ------------------------------------------------------------- timers */

struct timer {
	struct timer *next;
	void (*fn)(void *arg);
	void *arg;
	u64 due;
	u32 ms;
	bool periodic, armed;
};
static struct timer *timers;

static void rearm(void)
{
	struct timer *t;
	u64 now = wab_os_ms(), due = ~0ull;

	for (t = timers; t; t = t->next)
		if (t->armed && t->due < due)
			due = t->due;
	if (due != ~0ull)
		wab_os_timer_arm(due > now ? (u32)min(due - now, (u64)60000) : 1);
}

void *bcm4360_plat_timer_init(void *plat, void (*fn)(void *arg), void *arg, const char *name)
{
	struct timer *t = osl_malloc(NULL, sizeof(*t));

	(void)plat; (void)name;
	if (!t)
		return NULL;
	osl_memset(t, 0, sizeof(*t));
	t->fn = fn;
	t->arg = arg;
	t->next = timers;
	timers = t;
	return t;
}

void bcm4360_plat_timer_add(void *plat, void *timer, u32 ms, bool periodic)
{
	struct timer *t = timer;

	(void)plat;
	if (!t)
		return;
	t->ms = ms;
	t->periodic = periodic;
	t->due = wab_os_ms() + ms;
	t->armed = true;
	rearm();
}

bool bcm4360_plat_timer_del(void *plat, void *timer)
{
	struct timer *t = timer;
	bool was = t && t->armed;

	(void)plat;
	if (t)
		t->armed = false;
	return was;
}

void bcm4360_plat_timer_free(void *plat, void *timer)
{
	struct timer **p;

	(void)plat;
	for (p = &timers; *p; p = &(*p)->next)
		if (*p == timer) {
			*p = (*p)->next;
			osl_mfree(NULL, timer, 0);
			return;
		}
}

/* Each timer due now runs once. A callback may add, stop or free timers, so
 * the list is read again from the start after each one. */
void wab_timers_run(void)
{
	u64 now = wab_os_ms();
	struct timer *t;
	u32 left = 64;

	for (t = timers; t && left; ) {
		if (!t->armed || t->due > now) {
			t = t->next;
			continue;
		}
		if (t->periodic)
			t->due = now + max(t->ms, 1u);
		else
			t->armed = false;
		left--;
		t->fn(t->arg);
		t = timers;
	}
	rearm();
}

void wab_timers_stop(void)
{
	struct timer *t;

	for (t = timers; t; t = t->next)
		t->armed = false;
}

/* ---------------------------------------------- Broadcom's data (Data.S) */

struct entry { char name[48]; u32 offset, size; };
extern const u8 wab_data[], wab_data_end[];
static u8 *clm;
static u32 clm_size, clm_header;

static const struct entry *directory(u32 *count)
{
	*count = *(const u32 *)(wab_data + 8);
	return (const struct entry *)(wab_data + 16);
}

static const void *find(const char *name, u32 *size)
{
	u32 i, count;
	const struct entry *e = directory(&count);

	for (i = 0; i < count; i++, e++)
		if (!osl_strcmp(e->name, name)) {
			if (size)
				*size = e->size;
			return wab_data + e->offset;
		}
	return NULL;
}

const void *hw_fw_data(struct bcm4360_hw *hw, const char *name, u32 *size)
{
	(void)hw;
	return find(name, size);
}

/* Checks the data once; makes the copy of the regulatory database with
 * addresses in place of its offsets. */
bool wab_data_start(void)
{
	u64 total = (u64)(wab_data_end - wab_data);
	const u32 *reloc, *root;
	const struct entry *e;
	u32 i, count, size, rsize, nroot;
	const u8 *db;

	if (total < 16 || osl_memcmp(wab_data, "B4360FW1", 8))
		return false;
	e = directory(&count);
	if (!count || count > 4096 || 16 + (u64)count * sizeof(*e) > total)
		return false;
	for (i = 0; i < count; i++)
		if ((u64)e[i].offset + e[i].size > total || e[i].name[47])
			return false;
	db = find("clm_db", &size);
	reloc = find("clm_db.reloc", &rsize);
	root = find("clm_db.root", &nroot);
	if (!db || !reloc || !root || rsize % 4 || nroot < 4 || size < 8 || root[0] > size - 8)
		return false;
	clm = osl_malloc(NULL, size);
	if (!clm)
		return false;
	clm_size = size;
	clm_header = root[0];
	osl_memcpy(clm, db, size);
	for (i = 0; i < rsize / 4; i++) {
		u64 v = 0;

		if (reloc[i] <= size - 8)
			osl_memcpy(&v, clm + reloc[i], 8);
		if (reloc[i] > size - 8 || v >= size) {
			wab_data_stop();
			return false;
		}
		v += (u64)clm;
		osl_memcpy(clm + reloc[i], &v, 8);
	}
	return true;
}

void wab_data_stop(void)
{
	osl_mfree(NULL, clm, 0);
	clm = NULL;
}

const void *bcm4360_plat_clm(void *plat)
{
	(void)plat;
	return clm ? clm + clm_header : NULL;
}
