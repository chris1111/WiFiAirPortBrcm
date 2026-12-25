/*
 * WiFiAirPortBrcm - the second engine: Broadcom's 802.11n cards (BCM43224, BCM43225, BCM4313).
 * The same operations as those of the first engine (engine/include/bcm4360/core.h), with the same meaning.
 */
#ifndef WAB_CARD_N_H
#define WAB_CARD_N_H
struct wabn_card;
struct wabn_card *wabn_attach(void *bar0, void *pci, u16 vendor, u16 device, u16 board_vendor, u16 board, void *plat,
			      int *error);
void wabn_detach(struct wabn_card *c);
void wabn_info(struct wabn_card *c, struct bcm4360_core_info *info);
int wabn_up(struct wabn_card *c, u16 chanspec);
void wabn_down(struct wabn_card *c);
int wabn_channel(struct wabn_card *c, u16 chanspec);
int wabn_country(struct wabn_card *c, const char *code);
void wabn_address(struct wabn_card *c, const u8 *addr);
/* The address of the direct link. This card compares with one address only, and it answers for that one alone:
 * while it is on a slot of the link it carries this one, at home its own. wabn_channel() ends a slot, too. */
void wabn_second(struct wabn_card *c, const u8 *addr);
int wabn_slot(struct wabn_card *c, u16 chanspec);
void wabn_slot_end(struct wabn_card *c);
void wabn_bss(struct wabn_card *c, const struct bcm4360_bss *bss);
void wabn_filter(struct wabn_card *c, u32 filter);
void wabn_awake(struct wabn_card *c);
void wabn_edca(struct wabn_card *c, u8 fifo, u16 cwmin, u16 cwmax, u8 aifs, u16 txop);
void wabn_scanning(struct wabn_card *c, bool on);
bool wabn_isr(struct wabn_card *c);
bool wabn_dpc(struct wabn_card *c, u32 budget);
void wabn_interrupts(struct wabn_card *c, bool on);
int wabn_send(struct wabn_card *c, void *packet, const struct bcm4360_txparams *how);
void wabn_session(struct wabn_card *c, u8 most, u8 window);	/* window 0: it ends */
int wabn_key(struct wabn_card *c, u8 cipher, u8 id, const u8 *addr, const u8 *key, u8 size);
void wabn_key_gone(struct wabn_card *c, u8 entry);
int wabn_join(struct wabn_card *c, u16 chanspec, const u8 *bssid, u16 basic_rates);
bool wabn_switched_off(struct wabn_card *c);
/* the noise around, in dBm; 0: not measured yet */
int wabn_noise(struct wabn_card *c);
#endif
