/*
 * WiFiAirPortBrcm - what Broadcom's open 802.11n code expects around it, and nothing more: types, memory,
 * packets, the bus. Used by the second engine only (engine-n/).
 */
#ifndef WAB_UNDER_H
#define WAB_UNDER_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#ifndef KERNEL
#include <string.h>
#include <stdio.h>
#else
#include <string.h>
#endif

typedef uint8_t u8, __u8; typedef uint16_t u16, __u16, __le16, __be16; typedef uint32_t u32, __u32, __le32, __be32; typedef uint64_t u64, __u64, __le64;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;
typedef unsigned int uint, gfp_t; typedef u64 dma_addr_t; typedef unsigned long ulong;
#define KBUILD_MODNAME "WiFiAirPortBrcm"
#define __iomem
#define __force
#define __user
#define __packed __attribute__((packed))
#define __aligned(n) __attribute__((aligned(n)))
#define __always_unused __attribute__((unused))
#define __maybe_unused __attribute__((unused))
#define __printf(a, b)
#define noinline __attribute__((noinline))
#define fallthrough __attribute__((fallthrough))
#define ____cacheline_aligned
#define barrier() __asm__ volatile("" ::: "memory")
#define wmb() __asm__ volatile("sfence" ::: "memory")
#define rmb() __asm__ volatile("lfence" ::: "memory")
#define dma_wmb() barrier()
#define BIT(n) (1UL << (n))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define min(a, b) ({ __typeof__(a) _a = (a); __typeof__(b) _b = (b); _a < _b ? _a : _b; })
#define max(a, b) ({ __typeof__(a) _a = (a); __typeof__(b) _b = (b); _a > _b ? _a : _b; })
#define min_t(t, a, b) ({ t _a = (a); t _b = (b); _a < _b ? _a : _b; })
#define max_t(t, a, b) ({ t _a = (a); t _b = (b); _a > _b ? _a : _b; })
#define abs(x) ({ __typeof__(x) _x = (x); _x < 0 ? -_x : _x; })
#define swap(a, b) do { __typeof__(a) _t = (a); (a) = (b); (b) = _t; } while (0)
#define roundup(x, y) ((((x) + ((y) - 1)) / (y)) * (y))
#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#define ALIGN(x, a) (((x) + (__typeof__(x))(a) - 1) & ~((__typeof__(x))(a) - 1))
#ifndef offsetof
#define offsetof(t, m) __builtin_offsetof(t, m)
#endif
#define container_of(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))
#define likely(x) __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#define cpu_to_le16(x) ((u16)(x))
#define cpu_to_le32(x) ((u32)(x))
#define le16_to_cpu(x) ((u16)(x))
#define le32_to_cpu(x) ((u32)(x))
#define cpu_to_be16(x) __builtin_bswap16(x)
#define upper_32_bits(n) ((u32)((u64)(n) >> 32))
#define lower_32_bits(n) ((u32)(n))
static inline void le16_add_cpu(u16 *p, u16 v) { *p += v; }
static inline unsigned hweight8(u8 v) { return __builtin_popcount(v); }
static inline unsigned hweight16(u16 v) { return __builtin_popcount(v); }
static inline int fls(unsigned v) { return v ? 32 - __builtin_clz(v) : 0; }
static inline int ffs_(unsigned v) { return __builtin_ffs(v); }
static inline bool test_bit(int n, const unsigned long *p) { return p[n / 64] >> (n % 64) & 1; }
static inline void set_bit(int n, unsigned long *p) { p[n / 64] |= 1UL << (n % 64); }
static inline void clear_bit(int n, unsigned long *p) { p[n / 64] &= ~(1UL << (n % 64)); }

#define ENOENT 2
#define EIO 5
#define ENXIO 6
#define EBUSY 16
#define ENODEV 19
#define EINVAL 22
#define ENOMEM 12
#define ENOSPC 28
#define ENODATA 61
#define EBADE 52
#define EPROTO 71
#define ETIMEDOUT 110
#define ENOTSUPP 524
#define EOPNOTSUPP 95
#define ENOLINK 67
#define ERFKILL 132
#define ENOMEDIUM 123
#define ENOSR 63
#define ENOBUFS 105
#define PAGE_SIZE 4096
#define IS_ALIGNED(x, a) (((x) & ((__typeof__(x))(a) - 1)) == 0)
#define cpu_to_be32(x) __builtin_bswap32(x)
#ifdef KERNEL
#define ffs(x) __builtin_ffs(x)
int snprintf(char *, size_t, const char *, ...);
#endif
#define strscpy(d, s, n) snprintf(d, n, "%s", s)
#define printk_once(...) do { } while (0)

/* ---- given by the platform (Support.c) ---- */
void *wabn_alloc(size_t n);			/* zeroed; not for interrupt time */
void wabn_free(const void *p);
void wabn_delay(u32 us);
void wabn_sleep(u32 ms);
u32 wabn_ms(void);
void wabn_log(int level, const char *format, ...) __attribute__((format(printf, 2, 3)));

#define GFP_KERNEL 0
#define GFP_ATOMIC 1
#define kmalloc(n, f) wabn_alloc(n)
#define kzalloc(n, f) wabn_alloc(n)
#define kcalloc(n, s, f) wabn_alloc((size_t)(n) * (s))
#define kmalloc_array(n, s, f) wabn_alloc((size_t)(n) * (s))
#define kfree(p) wabn_free(p)
static inline void *kmemdup(const void *p, size_t n, gfp_t f) { void *q = wabn_alloc(n); (void)f; if (q) memcpy(q, p, n); return q; }
#define udelay(us) wabn_delay(us)
#define mdelay(ms) wabn_delay((ms) * 1000)
#define msleep(ms) wabn_sleep(ms)
#define usleep_range(a, b) wabn_delay(a)

#define pr_err(...) wabn_log(1, __VA_ARGS__)
#define pr_warn(...) wabn_log(1, __VA_ARGS__)
#define pr_info(...) wabn_log(2, __VA_ARGS__)
#define pr_debug(...) do { if (0) wabn_log(3, __VA_ARGS__); } while (0)
#define dev_err(d, ...) wabn_log(1, __VA_ARGS__)
#define dev_warn(d, ...) wabn_log(1, __VA_ARGS__)
#define dev_info(d, ...) wabn_log(2, __VA_ARGS__)
#define wiphy_err(w, ...) wabn_log(1, __VA_ARGS__)
#define wiphy_warn(w, ...) wabn_log(1, __VA_ARGS__)
#define net_ratelimit() 1
#define WARN_ON(c) ({ int _c = !!(c); if (_c) wabn_log(1, "%s:%d: %s\n", __func__, __LINE__, #c); _c; })
#define WARN_ON_ONCE(c) ({ static int _o; int _c = !!(c); if (_c && !_o) { _o = 1; wabn_log(1, "%s:%d: %s\n", __func__, __LINE__, #c); } _c; })
#define WARN_ONCE(c, ...) ({ static int _o; int _c = !!(c); if (_c && !_o) { _o = 1; wabn_log(1, __VA_ARGS__); } _c; })
#define WARN(c, ...) ({ int _c = !!(c); if (_c) wabn_log(1, __VA_ARGS__); _c; })
#define DIV_ROUND_CLOSEST(x, d) ({ __typeof__(x) _x = (x); __typeof__(d) _d = (d); (((__typeof__(x))-1) > 0 || (_x > 0) == (_d > 0)) ? (_x + _d / 2) / _d : (_x - _d / 2) / _d; })
static inline u32 int_sqrt(u32 x) { u32 r = 0, b = 1u << 30; while (b > x) b >>= 2; while (b) { if (x >= r + b) { x -= r + b; r = (r >> 1) + b; } else r >>= 1; b >>= 2; } return r; }
#define BUILD_BUG_ON(c) _Static_assert(!(c), #c)
#define EXPORT_SYMBOL(s)

/* everything runs in the work loop, one thing at a time */
typedef int spinlock_t; typedef struct { int counter; } atomic_t; typedef int wait_queue_head_t;
struct delayed_work { int unused; }; struct tasklet_struct { int unused; }; struct led_classdev { int unused; };
#define spin_lock_init(l) do { } while (0)
#define spin_lock_bh(l) do { } while (0)
#define spin_unlock_bh(l) do { } while (0)

/* ---- the card as the platform gives it ---- */
struct device { int unused; };
#define PCI_VENDOR_ID 0
#define PCI_VENDOR_ID_BROADCOM 0x14e4
#define pci_read_config_dword(d, o, v) (*(v) = (o) == 0 ? (d)->vendor | (u32)(d)->device << 16 : ~0u, 0)
struct pci_dev { u16 vendor, device, subsystem_vendor, subsystem_device; u8 revision; };

/* ---- memory the card reads and writes ---- */
void *wabn_dma_alloc(void *host, u32 size, u64 *bus);
void wabn_dma_free(void *host, void *p, u32 size, u64 bus);

/* ---- packets: one buffer each, always below what the card can address ---- */
struct sk_buff {
	struct sk_buff *next, *prev;
	unsigned char *head, *data;
	u32 len, room, priority;
	u16 queue_mapping;
	u8 cb[96] __attribute__((aligned(8)));
	u64 bus;		/* of head */
	void *owner;		/* the driver's packet the buffer belongs to */
	bool used, sent;	/* given out; a frame of the driver to transmit */
};
struct sk_buff_head { struct sk_buff *next, *prev; u32 qlen; spinlock_t lock; };
struct sk_buff *wabn_skb_alloc(u32 size);
void wabn_skb_free(struct sk_buff *p);
static inline void skb_queue_head_init(struct sk_buff_head *q) { q->next = q->prev = (struct sk_buff *)q; q->qlen = 0; }
static inline bool skb_queue_empty(const struct sk_buff_head *q) { return q->next == (const struct sk_buff *)q; }
static inline u32 skb_queue_len(const struct sk_buff_head *q) { return q->qlen; }
static inline struct sk_buff *skb_peek(const struct sk_buff_head *q) { return skb_queue_empty(q) ? NULL : q->next; }
static inline struct sk_buff *skb_peek_tail(const struct sk_buff_head *q) { return skb_queue_empty(q) ? NULL : q->prev; }
static inline void wabn_link(struct sk_buff *n, struct sk_buff *a, struct sk_buff *b, struct sk_buff_head *q) { n->prev = a; n->next = b; a->next = n; b->prev = n; q->qlen++; }
static inline void skb_queue_tail(struct sk_buff_head *q, struct sk_buff *n) { wabn_link(n, q->prev, (struct sk_buff *)q, q); }
static inline void skb_queue_head(struct sk_buff_head *q, struct sk_buff *n) { wabn_link(n, (struct sk_buff *)q, q->next, q); }
static inline void skb_unlink(struct sk_buff *n, struct sk_buff_head *q) { n->prev->next = n->next; n->next->prev = n->prev; n->next = n->prev = NULL; q->qlen--; }
static inline struct sk_buff *skb_dequeue(struct sk_buff_head *q) { struct sk_buff *n = skb_peek(q); if (n) skb_unlink(n, q); return n; }
static inline struct sk_buff *skb_dequeue_tail(struct sk_buff_head *q) { struct sk_buff *n = skb_peek_tail(q); if (n) skb_unlink(n, q); return n; }
static inline void skb_queue_splice_tail(struct sk_buff_head *from, struct sk_buff_head *to) { while (!skb_queue_empty(from)) skb_queue_tail(to, skb_dequeue(from)); }
#define skb_queue_splice_tail_init skb_queue_splice_tail
#define __skb_queue_tail skb_queue_tail
#define __skb_queue_head skb_queue_head
#define __skb_dequeue skb_dequeue
#define __skb_dequeue_tail skb_dequeue_tail
#define __skb_unlink skb_unlink
#define skb_queue_walk(q, p) for (p = (q)->next; p != (struct sk_buff *)(q); p = p->next)
#define skb_queue_walk_safe(q, p, t) for (p = (q)->next, t = p->next; p != (struct sk_buff *)(q); p = t, t = p->next)
static inline void *skb_pull(struct sk_buff *p, u32 n) { if (n > p->len) return NULL; p->len -= n; return p->data += n; }
static inline void *skb_push(struct sk_buff *p, u32 n) { p->data -= n; p->len += n; return p->data; }
static inline u32 skb_headroom(const struct sk_buff *p) { return (u32)(p->data - p->head); }
static inline u32 skb_tailroom(const struct sk_buff *p) { return p->room - skb_headroom(p) - p->len; }
static inline void skb_reserve(struct sk_buff *p, u32 n) { p->data += n; }
static inline void *skb_put(struct sk_buff *p, u32 n) { void *q = p->data + p->len; p->len += n; return q; }
static inline void __skb_trim(struct sk_buff *p, u32 n) { p->len = n; }
static inline void skb_trim(struct sk_buff *p, u32 n) { if (p->len > n) p->len = n; }
static inline void *skb_tail_pointer(const struct sk_buff *p) { return p->data + p->len; }
static inline u16 skb_get_queue_mapping(const struct sk_buff *p) { return p->queue_mapping; }
static inline void skb_set_queue_mapping(struct sk_buff *p, u16 q) { p->queue_mapping = q; }
#define dev_alloc_skb(n) wabn_skb_alloc(n)
#define dev_kfree_skb_any(p) wabn_skb_free(p)
#define dev_kfree_skb(p) wabn_skb_free(p)
#define kfree_skb(p) wabn_skb_free(p)

enum dma_data_direction { DMA_BIDIRECTIONAL, DMA_TO_DEVICE, DMA_FROM_DEVICE };
u64 wabn_bus_of(const void *data);
#define dma_map_single(d, p, n, w) wabn_bus_of(p)
#define dma_unmap_single(d, b, n, w) do { } while (0)
#define dma_mapping_error(d, b) ((b) == 0)
#define DMA_BIT_MASK(n) ((n) == 64 ? ~0ULL : (1ULL << (n)) - 1)

#include "bus.h"
#include "air.h"
#include "cordic.h"
#endif
