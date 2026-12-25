/*
 * WiFiAirPortBrcm - one connection to one access point: authentication,
 * association, WPA2 key exchange, encryption headers, choice of the rate.
 * Plain C, no IOKit. Driver.cpp provides the wab_link_os_* functions.
 */
#ifndef WAB_LINK_H
#define WAB_LINK_H
#include "Networks.h"
#include "Rates.h"
#include "Order.h"
#ifdef __cplusplus
extern "C" {
#endif

enum wab_state { WAB_IDLE, WAB_AUTH, WAB_ASSOC, WAB_KEYS, WAB_CONNECTED };

/* why the last connection ended */
enum wab_end {
	WAB_END_NONE, WAB_END_ASKED, WAB_END_NO_ANSWER, WAB_END_REFUSED, WAB_END_PASSWORD,
	WAB_END_KEYS, WAB_END_SENT_AWAY, WAB_END_LOST, WAB_END_UNSUPPORTED
};

#define WAB_DATA_HEADER	42	/* 802.11 header 26, CCMP 8, LLC 8 */
#define WAB_KEY_TID	7	/* key frames have packet numbers of their own */

struct wab_link {
	enum wab_state state;
	enum wab_end end;
	u16 code;			/* status or reason code of the access point */
	u8 own[6], pmk[32];
	struct wab_network ap;
	u16 aid;
	u64 due, last_beacon, last_null;
	u32 tries;
	bool open;			/* a network without encryption */
	bool plain;			/* set by wab_link_os_join: a card without space-time code */
	bool beacon_given;		/* the first beacon after the association was passed on */
	/* key exchange */
	u8 anonce[32], snonce[32];
	u8 next[48], keys[48];		/* confirmation, encryption, traffic: being agreed / in use */
	bool next_ready, keyed, answered, protected_seen;
	u8 replay[8];
	bool replay_seen;
	u8 group[4][16];
	u8 group_known;			/* bit per key number */
	int entry;			/* the card's place of the pairwise key */
	/* packet numbers */
	u64 sent_pn, seen_pn[17], group_pn[4][17];
	u16 last_seq[17];
	u32 last_seq_known;		/* bit per queue */
	/* 802.11n and ac */
	bool qos, ht, vht;
	u8 width, streams;		/* MHz in use; ours */
	struct wab_rates rates;
	u32 heard_speed;		/* of the last packet for us, 100 kb/s */
	/* aggregates: received */
	struct wab_order order[WAB_TIDS];
	/* aggregates: sent */
	u16 next_seq;			/* number of our next packet */
	bool send_agg;
	u8 agg_token, agg_tries, agg_window;
	u64 agg_due;
	u8 part_left;			/* frames of the present aggregate whose fate is still to come */
	bool part_lost;
	/* counters */
	u32 dropped_replay, dropped_plain, dropped_crypto, rekeys, aggregates, received_agg;
	u32 dropped_joined;		/* several packets in one frame */
	u8 work[1200];
};

/* ---- given by the driver ---- */
/* tunes to l->width at the access point; makes it smaller if the card refuses */
/* sends one management or key frame; entry < 0: as it is, else with that key */
void wab_link_os_send(const u8 *frame, u32 len, int entry, bool high);
/* gives a key to the card; the entry, or < 0 */
int wab_link_os_key(bool pairwise, u8 id, const u8 *addr, const u8 key[16]);
void wab_link_os_join(struct wab_link *l);
void wab_link_os_associated(const struct wab_link *l, u64 tsf, u8 dtim);
/* a session for aggregates we send begins (window > 0) or ends */
void wab_link_os_aggregate(const struct wab_link *l, u16 first, u8 window);
void wab_link_os_left(void);
void wab_link_os_random(u8 *p, u32 len);

/* ---- used by the driver ---- */
/* false: this network cannot be joined (l->end says why) */
bool wab_link_start(struct wab_link *l, const struct wab_network *ap, const u8 *own, const u8 *pmk, u8 streams,
		    u64 now);
void wab_link_stop(struct wab_link *l);
/* every 50 ms or so */
void wab_link_tick(struct wab_link *l, u64 now);
/* takes a received frame; the frames to give to wab_link_frame() now, in order, as a chain */
struct wab_packet *wab_link_order(struct wab_link *l, struct wab_packet *p, u64 now);
/* the same for frames that waited long enough for a missing one */
struct wab_packet *wab_link_late(struct wab_link *l, u64 now);
/* frames wait for a missing one; how many never came */
/* and frames with several packets inside, which we ask the access point not to send */
bool wab_link_holds(const struct wab_link *l);
u32 wab_link_missed(const struct wab_link *l);
/* gives back every frame still held */
void wab_link_forget(struct wab_link *l);
/* a received frame with its checksum. True: *eth and *eth_len are an Ethernet packet inside it */
bool wab_link_frame(struct wab_link *l, u8 *frame, u32 len, const struct bcm4360_rxstatus *rs, u64 now,
		    u8 **eth, u32 *eth_len);
/* writes the header that replaces the 14 bytes of an Ethernet header; its length, 0: not connected */
u32 wab_link_header(struct wab_link *l, const u8 *eth, u8 out[WAB_DATA_HEADER]);
/* the number, rates and aggregation of the frame whose header was just written */
void wab_link_params(struct wab_link *l, struct wab_packet *p, struct bcm4360_txparams *how);
/* the card did not take that frame */
void wab_link_not_sent(struct wab_link *l, struct wab_packet *p);
/* what became of it (NULL: it never went out) */
void wab_link_sent(struct wab_link *l, struct wab_packet *p, const struct bcm4360_txstatus *ts);
/* the engine's number of the channel */
u16 wab_link_chanspec(const struct wab_link *l);
/* basic rates of the access point as the engine counts them */
u16 wab_link_basic(const struct wab_network *ap);
const char *wab_link_end_text(enum wab_end end);

#ifdef __cplusplus
}
#endif
#endif
