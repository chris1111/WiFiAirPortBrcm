/*
 * WiFiAirPortBrcm - the card, whichever engine drives it: the first (engine/) the 802.11ac cards, the second
 * (engine-n/) the 802.11n ones. The meaning of every function is that of bcm4360_core_... in
 * engine/include/bcm4360/core.h.
 */
#ifndef WAB_CARD_H
#define WAB_CARD_H
#include "Glue.h"
#ifdef __cplusplus
extern "C" {
#endif
/* true: an 802.11n card */
bool wab_card_older(u16 device);
struct bcm4360_core *wab_card_attach(struct bcm4360_hw *hw, void *pci, u16 vendor, u16 device, u16 board_vendor,
				     u16 board, void *plat, int *error);
void wab_card_detach(struct bcm4360_core *c);
void wab_card_get_info(struct bcm4360_core *c, struct bcm4360_core_info *info);
int wab_card_up(struct bcm4360_core *c, u16 chanspec);
void wab_card_down(struct bcm4360_core *c);
int wab_card_set_chanspec(struct bcm4360_core *c, u16 chanspec);
int wab_card_set_country(struct bcm4360_core *c, const char *code);
void wab_card_set_macaddr(struct bcm4360_core *c, const u8 *addr);
void wab_card_set_bss(struct bcm4360_core *c, const struct bcm4360_bss *bss);
void wab_card_set_second(struct bcm4360_core *c, const u8 *addr, const u8 *bssid);
/* To a channel of the direct link. A card with a single address has the second one there, instead of its own, until
 * the slot ends or the channel is changed. The 802.11ac cards have both all the time. */
int wab_card_slot(struct bcm4360_core *c, u16 chanspec);
void wab_card_slot_end(struct bcm4360_core *c);
void wab_card_set_filter(struct bcm4360_core *c, u32 filter);
void wab_card_set_edca(struct bcm4360_core *c, u8 fifo, u16 cwmin, u16 cwmax, u8 aifs, u16 txop);
void wab_card_set_scanning(struct bcm4360_core *c, bool on);
bool wab_card_isr(struct bcm4360_core *c);
bool wab_card_dpc(struct bcm4360_core *c, u32 budget);
void wab_card_intrsoff(struct bcm4360_core *c);
void wab_card_intrson(struct bcm4360_core *c);
int wab_card_tx(struct bcm4360_core *c, void *packet, const struct bcm4360_txparams *how);
void wab_card_ampdu_tx_start(struct bcm4360_core *c, u8 peer, u8 tid, u16 first, u8 most, u8 density);
void wab_card_ampdu_tx_operational(struct bcm4360_core *c, u8 peer, u8 tid, u8 window);
void wab_card_ampdu_tx_stop(struct bcm4360_core *c, u8 peer, u8 tid);
int wab_card_set_key(struct bcm4360_core *c, u8 cipher, u8 id, const u8 *addr, const u8 *key, u8 size,
		     const u16 *rx_p1k, u32 rx_iv32);
void wab_card_del_key(struct bcm4360_core *c, u8 entry);
void wab_card_key_state(struct bcm4360_core *c, bool wpa, bool group);
void wab_card_set_ps(struct bcm4360_core *c, bool on);
int wab_card_join_start(struct bcm4360_core *c, u16 chanspec, const u8 *bssid, u16 basic_rates, bool again);
bool wab_card_rfkill_poll(struct bcm4360_core *c);
int wab_card_noise(struct bcm4360_core *c);
#ifdef __cplusplus
}
#endif
#endif
