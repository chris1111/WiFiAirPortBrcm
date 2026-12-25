/*
 * WiFiAirPortBrcm - the services macOS announces on awdl0 (AirDrop is one of them). On this link they
 * are not asked for by packets: each device writes its own into its frames. macOS gives them to the
 * driver one by one (request 120), and takes those of the others from the frames it is handed.
 */
#ifndef WAB_SERVICES_H
#define WAB_SERVICES_H

#include "Glue.h"
#ifdef __cplusplus
extern "C" {
#endif

#define WAB_SERVICES_ROOM	8192
#define WAB_SERVICES_NAME	512	/* the longest name or value of one record */

struct wab_services {
	u8 list[WAB_SERVICES_ROOM];	/* the records, each as it goes into a frame, one after the other */
	u32 used, count;
	u32 next;			/* the record a frame begins with when they do not all fit */
	u16 turn;			/* moves on with each change: the others then look again */
	u32 map;			/* what kinds of names there are, for those who search */
	u8 bytes[32];
	u8 host[WAB_SERVICES_NAME];	/* the name of this computer, asked for by its address */
	u32 host_len;
	u32 refused;
	u8 wanted;			/* AirDrop is looked for on this computer, bit by bit as below */
	u8 airdrop;			/* not 0: AirDrop is open, or somebody sends us something */
	u8 name[2 * WAB_SERVICES_NAME], value[2 * WAB_SERVICES_NAME], record[2 * WAB_SERVICES_NAME + 16];
};

void wab_services_clear(struct wab_services *s);
/* one request of macOS: 0, or an errno. *changed: what is announced is no longer the same */
int wab_services_request(struct wab_services *s, const u8 *request, u32 length, int *changed);
/* the blocks for a frame; each returns the bytes written, 0 when there is no room or nothing to say */
/* a name of a frame written out, with the 0 at its end; `key`: the name of the record, for its value. 0: not a name */
u32 wab_services_name(const u8 *in, u32 len, const u8 *key, u32 key_len, u8 *out, u32 max);
u32 wab_services_host(const struct wab_services *s, u8 *p, u32 max);
u32 wab_services_summary(const struct wab_services *s, u8 *p, u32 max);
u32 wab_services_records(struct wab_services *s, u8 *p, u32 max, int *all);

#ifdef __cplusplus
}
#endif
#endif
