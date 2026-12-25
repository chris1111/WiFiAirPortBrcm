/* WiFiAirPortBrcm - see Card.h. The PCI number of the card decides once, at its start. */
#include "Card.h"
#include "../engine-n/Card.h"

static bool older;
static u8 most_frames;
#define N ((struct wabn_card *)c)

bool wab_card_older(u16 device)
{
	static const u16 list[] = { 0x4353, 0x0576, 0x4357, 0x4727 };
	u32 i;

	for (i = 0; i < sizeof(list) / sizeof(list[0]); i++)
		if (list[i] == device)
			return true;
	return false;
}

struct bcm4360_core *wab_card_attach(struct bcm4360_hw *hw, void *pci, u16 vendor, u16 device, u16 board_vendor,
				     u16 board, void *plat, int *error)
{
	older = wab_card_older(device);
	if (older)
		return (struct bcm4360_core *)wabn_attach(hw->bar0, pci, vendor, device, board_vendor, board, plat, error);
	return bcm4360_core_attach(hw, pci, vendor, device, plat, error);
}

void wab_card_detach(struct bcm4360_core *c) { if (older) wabn_detach(N); else bcm4360_core_detach(c); }
void wab_card_get_info(struct bcm4360_core *c, struct bcm4360_core_info *info)
{
	if (older) wabn_info(N, info); else bcm4360_core_get_info(c, info);
}
int wab_card_up(struct bcm4360_core *c, u16 chanspec) { return older ? wabn_up(N, chanspec) : bcm4360_core_up(c, chanspec); }
void wab_card_down(struct bcm4360_core *c) { if (older) wabn_down(N); else bcm4360_core_down(c); }
int wab_card_set_chanspec(struct bcm4360_core *c, u16 chanspec)
{
	return older ? wabn_channel(N, chanspec) : bcm4360_core_set_chanspec(c, chanspec);
}
int wab_card_set_country(struct bcm4360_core *c, const char *code)
{
	return older ? wabn_country(N, code) : bcm4360_core_set_country(c, code);
}
void wab_card_set_macaddr(struct bcm4360_core *c, const u8 *addr)
{
	if (older) wabn_address(N, addr); else bcm4360_core_set_macaddr(c, addr);
}
void wab_card_set_bss(struct bcm4360_core *c, const struct bcm4360_bss *bss)
{
	if (older) wabn_bss(N, bss); else bcm4360_core_set_bss(c, bss);
}
void wab_card_set_second(struct bcm4360_core *c, const u8 *addr, const u8 *bssid)
{
	if (older) wabn_second(N, addr); else bcm4360_core_set_second(c, addr, bssid);
}
int wab_card_slot(struct bcm4360_core *c, u16 chanspec)
{
	return older ? wabn_slot(N, chanspec) : bcm4360_core_set_chanspec(c, chanspec);
}
void wab_card_slot_end(struct bcm4360_core *c) { if (older) wabn_slot_end(N); }
void wab_card_set_filter(struct bcm4360_core *c, u32 filter)
{
	if (older) wabn_filter(N, filter); else bcm4360_core_set_filter(c, filter);
}
void wab_card_set_edca(struct bcm4360_core *c, u8 fifo, u16 cwmin, u16 cwmax, u8 aifs, u16 txop)
{
	if (older) wabn_edca(N, fifo, cwmin, cwmax, aifs, txop);
	else bcm4360_core_set_edca(c, fifo, cwmin, cwmax, aifs, txop);
}
void wab_card_set_scanning(struct bcm4360_core *c, bool on)
{
	if (older) wabn_scanning(N, on); else bcm4360_core_set_scanning(c, on);
}
bool wab_card_isr(struct bcm4360_core *c) { return older ? wabn_isr(N) : bcm4360_core_isr(c); }
bool wab_card_dpc(struct bcm4360_core *c, u32 budget) { return older ? wabn_dpc(N, budget) : bcm4360_core_dpc(c, budget); }
void wab_card_intrsoff(struct bcm4360_core *c) { if (older) wabn_interrupts(N, false); else bcm4360_core_intrsoff(c); }
void wab_card_intrson(struct bcm4360_core *c) { if (older) wabn_interrupts(N, true); else bcm4360_core_intrson(c); }
int wab_card_tx(struct bcm4360_core *c, void *packet, const struct bcm4360_txparams *how)
{
	return older ? wabn_send(N, packet, how) : bcm4360_core_tx(c, packet, how);
}
void wab_card_ampdu_tx_start(struct bcm4360_core *c, u8 peer, u8 tid, u16 first, u8 most, u8 density)
{
	if (older) most_frames = most;
	else bcm4360_core_ampdu_tx_start(c, peer, tid, first, most, density);
}
void wab_card_ampdu_tx_operational(struct bcm4360_core *c, u8 peer, u8 tid, u8 window)
{
	if (older) wabn_session(N, most_frames, window ? window : 64);
	else bcm4360_core_ampdu_tx_operational(c, peer, tid, window);
}
void wab_card_ampdu_tx_stop(struct bcm4360_core *c, u8 peer, u8 tid)
{
	if (older) wabn_session(N, 0, 0); else bcm4360_core_ampdu_tx_stop(c, peer, tid);
}
int wab_card_set_key(struct bcm4360_core *c, u8 cipher, u8 id, const u8 *addr, const u8 *key, u8 size,
		     const u16 *rx_p1k, u32 rx_iv32)
{
	return older ? wabn_key(N, cipher, id, addr, key, size) :
		       bcm4360_core_set_key(c, cipher, id, addr, key, size, rx_p1k, rx_iv32);
}
void wab_card_del_key(struct bcm4360_core *c, u8 entry) { if (older) wabn_key_gone(N, entry); else bcm4360_core_del_key(c, entry); }
void wab_card_key_state(struct bcm4360_core *c, bool wpa, bool group) { if (!older) bcm4360_core_key_state(c, wpa, group); }
void wab_card_set_ps(struct bcm4360_core *c, bool on) { if (!older) bcm4360_core_set_ps(c, on); else if (!on) wabn_awake(N); }
int wab_card_join_start(struct bcm4360_core *c, u16 chanspec, const u8 *bssid, u16 basic_rates, bool again)
{
	return older ? wabn_join(N, chanspec, bssid, basic_rates) :
		       bcm4360_core_join_start(c, chanspec, bssid, basic_rates, again);
}
bool wab_card_rfkill_poll(struct bcm4360_core *c) { return older ? wabn_switched_off(N) : bcm4360_core_rfkill_poll(c); }
int wab_card_noise(struct bcm4360_core *c) { return older ? wabn_noise(N) : wab_noise(c); }
