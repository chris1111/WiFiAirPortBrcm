/*
 * WiFiAirPortBrcm - the services the others announce on awdl0, for macOS 11. From macOS 13 a program of
 * macOS reads them in the frames itself; macOS 11 waits for them as answers of Bonjour, one packet for
 * each record. These packets are written here. Nothing here touches the card or the network.
 */
#ifndef WAB_FOUND_H
#define WAB_FOUND_H

#include "Services.h"
#ifdef __cplusplus
extern "C" {
#endif

#define WAB_FOUND_RECORDS	64
#define WAB_FOUND_RECORD	640	/* the longest record that is taken */
#define WAB_FOUND_PACKET	1280	/* the longest packet that is written */

struct wab_found_record {
	int used;
	u8 mac[6];
	u16 len;
	u64 heard, told;
	u8 data[WAB_FOUND_RECORD];
};

struct wab_found {
	struct wab_found_record record[WAB_FOUND_RECORDS];
	u32 count, told, ended, refused;
	u8 name[2 * WAB_SERVICES_NAME], value[2 * WAB_SERVICES_NAME], packet[WAB_FOUND_PACKET];
};

/* a packet of Bonjour from the device `mac` to everybody: its Ethernet head (14 bytes) and what follows */
typedef void (*wab_found_give)(void *who, const u8 *ethernet, const u8 *packet, u32 size);

void wab_found_clear(struct wab_found *f);
/* the body of a frame that wab_direct_input() took */
void wab_found_input(struct wab_found *f, const u8 *mac, const u8 *body, u32 len, u64 now, wab_found_give give, void *who);
/* what was not heard for a while is over: macOS is told */
void wab_found_tick(struct wab_found *f, u64 now, wab_found_give give, void *who);

#ifdef __cplusplus
}
#endif
#endif
