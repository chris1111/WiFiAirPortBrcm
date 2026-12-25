/* WiFiAirPortBrcm - between Support.c and Card.c */
#ifndef WAB_UNDER_CARD_H
#define WAB_UNDER_CARD_H
extern bool wabn_quiet;			/* interrupt time: no text */
bool wabn_packets_start(void);
void wabn_packets_stop(void);
struct sk_buff *wabn_skb_wrap(void *packet, u8 *head, u32 offset, u32 len, u32 room);
void *wabn_skb_unwrap(struct sk_buff *b);
/* Card.c: a frame of the driver leaves the engine without having been sent */
void wabn_not_sent(void *packet);
#endif
