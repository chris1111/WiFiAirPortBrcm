/*
 * WiFiAirPortBrcm - what connects the card engine (engine/) to macOS.
 * Glue.c is plain C without IOKit; Driver.cpp provides the wab_os_* functions.
 * Everything here runs on the driver's work loop, except the register access
 * made by the interrupt filter.
 */
#ifndef WAB_GLUE_H
#define WAB_GLUE_H

/* the engine's own types.h is for C: the same types for C++ */
#ifdef __cplusplus
#include <stdint.h>
#include <string.h>
#define BCM4360_TYPES_H
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef unsigned long long u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef long long s64;
extern "C" {
#endif

#include <bcm4360/core.h>

/* ---- given by Driver.cpp ---- */
void *wab_os_alloc(unsigned int size);
void wab_os_free(void *p, unsigned int size);
u64 wab_os_ms(void);
/* the one hardware timer: fire in ms from now */
void wab_os_timer_arm(unsigned int ms);
/* memory both the processor and the card see, below 4 GB, zeroed and aligned to `align` */
void *wab_os_dma_alloc(unsigned int size, unsigned int align, u32 *bus);
void wab_os_dma_free(void *va);

/* ---- packets: slots of one page, always mapped for the card ---- */
#define WAB_SLOT		4096
#define WAB_BLOCK_SLOTS		16
#define WAB_BLOCKS		64
#define WAB_HEADROOM		256

struct bcm4360_core;
/* dBm, 0: not measured yet */
int wab_noise(struct bcm4360_core *core);

struct wab_packet {
	struct wab_packet *next;	/* chain of the engine, or our queue */
	struct wab_packet *free_next;
	u8 *head;
	u32 bus;
	u32 offset;			/* of the data in the slot */
	u32 len;
	bool used;
	bool data;			/* transmit: a packet of the network, not one of ours */
	bool counted;			/* transmit: carries a sequence number of ours */
	u8 rate;			/* transmit: its first rate, a place in wab_link.rate */
	u16 seq;
	u8 tells;			/* transmit: tells the access point that the card leaves (1) or is back (2) */
	u8 direct;			/* transmit: 0, or a frame of awdl0 (Air.cpp) */
	struct bcm4360_rxstatus rx;
};

bool wab_packets_start(void);
void wab_packets_stop(void);
u32 wab_packets_used(void);
struct wab_packet *wab_rx_take(void);
/* frames the card reported as sent / given back without having been sent */
extern u32 wab_tx_sent, wab_tx_lost;
/* given by Driver.cpp: a frame came back (ts NULL: not sent); the queue has room again */
void wab_os_tx_done(struct wab_packet *p, const struct bcm4360_txstatus *ts);
void wab_os_tx_wake(u8 fifo);

/* ---- Broadcom's data ---- */
bool wab_data_start(void);
void wab_data_stop(void);

/* ---- timers ---- */
void wab_timers_run(void);
void wab_timers_stop(void);

#ifdef __cplusplus
}
#endif
#endif
