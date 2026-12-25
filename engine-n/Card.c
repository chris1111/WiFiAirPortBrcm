/*
 * WiFiAirPortBrcm - see Card.h. Above it is our driver (src/), below Broadcom's own open code for its 802.11n
 * cards (smac/, ISC licence), unchanged. This file is what connects them: the start and the stop, channels,
 * frames and their fate, and the cipher.
 */
#include "under.h"
#include "main.h"
#include "mac80211_if.h"
#include "channel.h"
#include "stf.h"
#include "ampdu.h"
#include "ucode_loader.h"
#include "scb.h"
#include "phy/phy_hal.h"
#include "phy/phy_int.h"
#include "Support.h"
#include "Ccmp.h"
#define BCM4360_TYPES_H			/* the same names, from under.h */
#include <bcm4360/core.h>
#include "Card.h"

int wabn_bus_attach(struct bcma_bus *bus);
/* src/Driver.cpp: against our own interrupt, for a few register accesses */
unsigned long wab_os_lock(void);
void wab_os_unlock(unsigned long state);

enum { KEYS = 5, PAIR = 4 };		/* four group keys by number, then the access point's */

struct wabn_card {
	struct brcms_info wl;
	struct bcma_bus bus;
	struct pci_dev pci;
	struct ieee80211_hw hw;
	struct wiphy wiphy;
	struct bcma_device *core;
	void *plat;
	bool on;			/* interrupts wanted */
	bool stopped[4];		/* a queue of the card is full */
	bool failed;
	void *giving;			/* the packet wabn_send() is working on */
	bool taken_back;
	struct wabn_aes key[KEYS];
	bool keyed[KEYS];
	struct ieee80211_sta peer;
	u8 last_rate;			/* of the first frame of an aggregate */
	u8 last_flags;
	u8 last_bw;
	u16 now;			/* Broadcom's number of the channel in use */
	u8 second[6];			/* the address of the direct link */
	bool has_second, on_second, looking;
	bool joined;
	struct ieee80211_channel home;	/* that of our network: it was heard there, the card may speak at once */
};
/* one card at a time, as in the driver */
static struct wabn_card *card;

/* ---------------------------------------------------------------- channels, rates */

#define LOW(n) { .band = NL80211_BAND_2GHZ, .center_freq = 2407 + 5 * (n), .hw_value = n, .max_power = 19, \
		 .flags = (n) > 11 ? IEEE80211_CHAN_NO_IR : 0 }
#define HIGH(n) { .band = NL80211_BAND_5GHZ, .center_freq = 5000 + 5 * (n), .hw_value = n, .max_power = 21, \
		  .flags = IEEE80211_CHAN_NO_IR }
static const struct ieee80211_channel low_channels[] = { LOW(1), LOW(2), LOW(3), LOW(4), LOW(5), LOW(6), LOW(7),
	LOW(8), LOW(9), LOW(10), LOW(11), LOW(12), LOW(13) };
static const struct ieee80211_channel high_channels[] = { HIGH(36), HIGH(40), HIGH(44), HIGH(48), HIGH(52), HIGH(56),
	HIGH(60), HIGH(64), HIGH(100), HIGH(104), HIGH(108), HIGH(112), HIGH(116), HIGH(120), HIGH(124), HIGH(128),
	HIGH(132), HIGH(136), HIGH(140), HIGH(149), HIGH(153), HIGH(157), HIGH(161), HIGH(165) };
static struct ieee80211_channel low[ARRAY_SIZE(low_channels)], high[ARRAY_SIZE(high_channels)];
/* in 500 kb/s; the upper band begins with the fifth */
static struct ieee80211_rate speeds[12] = { { .hw_value = 2 }, { .hw_value = 4 }, { .hw_value = 11 }, { .hw_value = 22 },
	{ .hw_value = 12 }, { .hw_value = 18 }, { .hw_value = 24 }, { .hw_value = 36 }, { .hw_value = 48 },
	{ .hw_value = 72 }, { .hw_value = 96 }, { .hw_value = 108 } };

static struct ieee80211_channel *channel(struct wabn_card *c, u32 number)
{
	u32 b;
	int i;

	for (b = 0; b < NUM_NL80211_BANDS; b++)
		for (i = 0; c->wiphy.bands[b] && i < c->wiphy.bands[b]->n_channels; i++)
			if (c->wiphy.bands[b]->channels[i].hw_value == number)
				return &c->wiphy.bands[b]->channels[i];
	return NULL;
}

static void bands(struct wabn_card *c)
{
	struct brcms_c_info *wlc = c->wl.wlc;
	bool one = wlc->stf->hw_rxchain == 1;
	u32 b;

	memcpy(low, low_channels, sizeof(low));
	memcpy(high, high_channels, sizeof(high));
	for (b = 0; b < wlc->pub->_nbands && b < 2; b++) {
		struct ieee80211_supported_band *s = &wlc->bandstate[b]->band;

		s->band = b;
		s->channels = b ? high : low;
		s->n_channels = b ? ARRAY_SIZE(high) : ARRAY_SIZE(low);
		s->bitrates = b ? speeds + BRCMS_LEGACY_5G_RATE_OFFSET : speeds;
		s->n_bitrates = b ? 12 - BRCMS_LEGACY_5G_RATE_OFFSET : 12;
		s->ht_cap.ht_supported = true;
		s->ht_cap.cap = IEEE80211_HT_CAP_SGI_20;
		s->ht_cap.ampdu_factor = IEEE80211_HT_MAX_AMPDU_64K;
		s->ht_cap.mcs.rx_mask[0] = 0xFF;
		s->ht_cap.mcs.rx_mask[1] = one ? 0 : 0xFF;
		c->wiphy.bands[b] = s;
	}
}

/* the flags in the tables above are those of the rules Broadcom's code brings along ("X2") */
void wiphy_apply_custom_regulatory(struct wiphy *w, const struct ieee80211_regdomain *r) { (void)w; (void)r; }
const struct ieee80211_reg_rule *freq_reg_info(struct wiphy *w, u32 khz) { (void)w; (void)khz; return NULL; }

/* Where the upper band may be used without having heard a network first: channels 36 to 48 everywhere, 149 to
 * 165 in these countries. On all others the card speaks once it has heard an access point there. */
int wabn_country(struct wabn_card *c, const char *code)
{
	static const char upper[] = "USCAMXBRARCLCOPEAUNZCNHKTWSGKRINMYTHPHIDVNZAILAE";
	bool also = false;
	u32 i, n;

	if (code[0] < 'A' || code[0] > 'Z' || code[1] < 'A' || code[1] > 'Z' || code[0] == 'X')
		return -EINVAL;
	for (i = 0; upper[i]; i += 2)
		also |= upper[i] == code[0] && upper[i + 1] == code[1];
	for (i = 0; c->wiphy.bands[1] && i < ARRAY_SIZE(high); i++) {
		n = high[i].hw_value;
		if (high[i].flags & IEEE80211_CHAN_DISABLED)
			continue;
		if (n <= 48 || (n >= 149 && also))
			high[i].flags &= ~IEEE80211_CHAN_NO_IR;
		else
			high[i].flags |= IEEE80211_CHAN_NO_IR;
	}
	return 0;
}

/* a look around or a slot of the direct link began; each band has its own mark, and one may end in the other band */
static void hold(struct wabn_card *c, bool on)
{
	u32 i;

	for (i = 0; i < 2; i++)
		if (c->wl.wlc->bandstate[i] && c->wl.wlc->bandstate[i]->pi)
			wlc_phy_hold_upd(c->wl.wlc->bandstate[i]->pi, PHY_HOLD_FOR_SCAN, on);
}

/* the address the card compares with and answers for */
static void answer_for(struct wabn_card *c, bool second)
{
	if (c->on_second == second)
		return;
	c->on_second = second;
	if (c->wl.pub->up)
		brcms_c_set_addrmatch(c->wl.wlc, RCM_MAC_OFFSET, second ? c->second : c->wl.pub->cur_etheraddr);
}

static int tune(struct wabn_card *c, u16 chanspec)
{
	const bool wide = (chanspec & 0x3800) == 0x1800, above = chanspec & 0x700;
	const u8 middle = chanspec & 0xFF;
	/* 40 MHz: the driver names the middle, and whether our 20 MHz are the upper half */
	struct ieee80211_channel *to = channel(c, wide ? (above ? middle + 2 : middle - 2) : middle), *other;
	int e;

	if (!c->wl.pub->up)
		return -ENODEV;
	if ((!wide && (chanspec & 0x3800) != 0x1000) || !to || (to->flags & IEEE80211_CHAN_DISABLED))
		return -EINVAL;
	if (wide) {
		other = channel(c, above ? middle - 2 : middle + 2);
		/* the pairs of 802.11n: 36 with 40, 44 with 48 ... 149 with 153 */
		if (middle <= 14 || (middle - (middle > 144 ? 151 : 38)) % 8 || !other || (other->flags & IEEE80211_CHAN_DISABLED) ||
		    !c->wl.wlc->bandstate[BAND_5G_INDEX]->mimo_cap_40)
			return -EINVAL;
	}
	c->hw.conf.chandef.chan = c->joined && c->home.hw_value == to->hw_value ? &c->home : to;
	c->now = wide ? (u16)(middle | WL_CHANSPEC_BAND_5G | WL_CHANSPEC_BW_40 |
			      (above ? WL_CHANSPEC_CTL_SB_UPPER : WL_CHANSPEC_CTL_SB_LOWER)) :
			ch20mhz_chspec(to->hw_value);
	e = brcms_c_set_width(c->wl.wlc, c->now);
	return e;
}

/* Every change of the channel gives the card its own address back. On the way, too, the radio is not measured:
 * coming from the other band that would take long, and the values of our channel are still there. */
int wabn_channel(struct wabn_card *c, u16 chanspec)
{
	const bool slot = c->on_second;
	int e;

	answer_for(c, false);
	e = tune(c, chanspec);
	if (slot && !c->looking && c->wl.pub->up)
		hold(c, false);
	return e;
}

int wabn_slot(struct wabn_card *c, u16 chanspec)
{
	int e;

	if (!c->has_second || !c->wl.pub->up)
		return -ENODEV;
	answer_for(c, false);		/* the start of a band writes the card's own address */
	hold(c, true);
	e = tune(c, chanspec);
	if (e) {
		if (!c->looking)
			hold(c, false);
		return e;
	}
	answer_for(c, true);
	return 0;
}

void wabn_slot_end(struct wabn_card *c)
{
	if (!c->on_second)
		return;
	answer_for(c, false);
	if (!c->looking && c->wl.pub->up)
		hold(c, false);
}

void wabn_second(struct wabn_card *c, const u8 *addr)
{
	wabn_slot_end(c);
	c->has_second = addr != NULL;
	if (addr)
		memcpy(c->second, addr, 6);
}

/* The radio is measured again where it is used now, in small steps between the frames. The code for it is
 * Broadcom's; the watchdog alone would come to it only after two minutes. */
static void measure_radio(struct wabn_card *c, bool first)
{
	struct brcms_phy *pi = container_of(c->wl.wlc->band->pi, struct brcms_phy, pubpi_ro);

	if (!first && pi->nphy_txiqlocal_chanspec == pi->radio_chanspec)
		return;
	if (first)
		pi->first_cal_after_assoc = true;
	wlc_phy_cal_perical(c->wl.wlc->band->pi, PHY_PERICAL_PHYINIT);
}

/* ---------------------------------------------------------------- start and stop */

struct wabn_card *wabn_attach(void *bar0, void *pci, u16 vendor, u16 device, u16 board_vendor, u16 board, void *plat,
			      int *error)
{
	struct wabn_card *c = wabn_alloc(sizeof(*c));
	int e = 0;

	*error = -ENOMEM;
	if (!c)
		return NULL;
	if (!wabn_packets_start()) {
		wabn_free(c);
		return NULL;
	}
	card = c;
	wabn_quiet = false;
	c->plat = plat;
	wabn_host = pci;
	c->pci.vendor = vendor, c->pci.device = device;
	c->pci.subsystem_vendor = board_vendor, c->pci.subsystem_device = board;
	c->bus.host = pci;
	c->bus.mmio = bar0;
	c->bus.hosttype = BCMA_HOSTTYPE_PCI;
	c->bus.host_pci = &c->pci;
	c->bus.boardinfo.vendor = board_vendor, c->bus.boardinfo.type = board;
	c->hw.wiphy = &c->wiphy;
	c->hw.priv = &c->wl;
	c->hw.max_rates = 2;
	c->wiphy.hw = &c->hw;
	c->wl.wiphy = &c->wiphy;
	e = wabn_bus_attach(&c->bus);
	if (e)
		goto fail;
	c->core = bcma_find_core(&c->bus, BCMA_CORE_80211);
	e = brcms_ucode_data_init(&c->wl, &c->wl.ucode);
	if (e) {
		pr_err("Broadcom's microcode is missing or damaged");
		goto fail;
	}
	c->wl.wlc = brcms_c_attach(&c->wl, c->core, 0, false, (uint *)&e);
	if (!c->wl.wlc) {
		e = e ? -e : -EIO;
		goto fail;
	}
	c->wl.pub = brcms_c_pub(c->wl.wlc);
	c->wl.pub->ieee_hw = &c->hw;
	bands(c);
	c->hw.conf.chandef.chan = &low[0];
	brcms_c_regd_init(c->wl.wlc);
	*error = 0;
	return c;
fail:
	*error = e;
	wabn_packets_stop();
	card = NULL;
	wabn_free(c);
	return NULL;
}

void wabn_detach(struct wabn_card *c)
{
	if (c->wl.pub->up)
		wabn_down(c);
	brcms_c_detach(c->wl.wlc);
	wabn_packets_stop();
	card = NULL;
	memset(c->key, 0, sizeof(c->key));
	wabn_free(c);
}

void wabn_info(struct wabn_card *c, struct bcm4360_core_info *info)
{
	memset(info, 0, sizeof(*info));
	memcpy(info->etheraddr, c->wl.wlc->hw->etheraddr, 6);
	info->bands = c->wl.pub->_nbands > 1 ? 3 : 1;
	info->txchain = c->wl.wlc->stf->hw_txchain;
	info->rxchain = c->wl.wlc->stf->hw_rxchain;
	info->chip_id = c->bus.chipinfo.id;
	info->chip_rev = c->bus.chipinfo.rev;
	info->boardvendor = c->bus.boardinfo.vendor;
	info->boardtype = c->bus.boardinfo.type;
	info->ccode[0] = c->bus.sprom.alpha2[0], info->ccode[1] = c->bus.sprom.alpha2[1];
}

/* the radio measures it once a second for each antenna: the mean of the last 16 times */
int wabn_noise(struct wabn_card *c)
{
	const struct brcms_phy *pi;
	int sum = 0, count = 0, i, k;

	if (!c || !c->wl.wlc || !c->wl.wlc->band || !c->wl.wlc->band->pi)
		return 0;
	pi = container_of(c->wl.wlc->band->pi, struct brcms_phy, pubpi_ro);
	for (k = 0; k < pi->pubpi.phy_corenum && k < PHY_CORE_MAX; k++)
		for (i = 0; i < PHY_NOISE_WINDOW_SZ; i++)
			if (pi->nphy_noise_win[k][i] < -30 && pi->nphy_noise_win[k][i] > -120)
				sum += pi->nphy_noise_win[k][i], count++;
	return count ? sum / count : 0;
}

bool wabn_switched_off(struct wabn_card *c) { return brcms_c_check_radio_disabled(c->wl.wlc); }

int wabn_up(struct wabn_card *c, u16 chanspec)
{
	struct ieee80211_channel *to = channel(c, chanspec & 0xFF);
	int e;

	if (c->wl.pub->up)
		return 0;
	if (!to || (to->flags & IEEE80211_CHAN_DISABLED))
		return -EINVAL;
	c->hw.conf.chandef.chan = to;
	brcms_c_set_channel(c->wl.wlc, to->hw_value);
	if (wabn_switched_off(c))
		return 0;
	memset(c->stopped, 0, sizeof(c->stopped));
	c->failed = false;
	c->on_second = c->looking = false;
	c->wl.mute_tx = true;
	brcms_c_init_scb(&c->wl.wlc->pri_scb);
	e = brcms_c_up(c->wl.wlc);
	if (e)
		return e;
	if (!c->wl.pub->up)
		return c->wl.pub->radio_disabled ? 0 : -EIO;
	bcma_core_pci_power_save(&c->bus, true);
	c->wl.mute_tx = false;
	brcms_c_mute(c->wl.wlc, !!(to->flags & IEEE80211_CHAN_NO_IR));
	brcms_c_start_station(c->wl.wlc, c->wl.wlc->hw->etheraddr);
	pr_info("microcode %s, radio %x revision %u", c->wiphy.fw_version, c->wl.wlc->band->radioid,
		c->wl.wlc->band->radiorev);
	return c->failed ? -EIO : 0;
}

void wabn_down(struct wabn_card *c)
{
	c->on = false;
	c->joined = false;
	wabn_second(c, NULL);
	if (!c->wl.pub->up)
		return;
	bcma_core_pci_power_save(&c->bus, false);
	brcms_c_down(c->wl.wlc);
	memset(c->keyed, 0, sizeof(c->keyed));
}

/* asked for by Broadcom's code */
uint brcms_reset(struct brcms_info *wl)
{
	brcms_c_reset(wl->wlc);
	wl->resched = false;
	wl->pub->up = false;
	return 0;
}
void brcms_init(struct brcms_info *wl) { brcms_reset(wl); brcms_c_init(wl->wlc, wl->mute_tx); }
void brcms_fatal_error(struct brcms_info *wl)
{
	(void)wl;
	card->failed = true;
	bcm4360_plat_fatal(card->plat);
}
void brcms_down(struct brcms_info *wl) { brcms_fatal_error(wl); }	/* the card is gone: the driver ends it */
bool brcms_rfkill_set_hw_state(struct brcms_info *wl)
{
	bool off = brcms_c_check_radio_disabled(wl->wlc);

	bcm4360_plat_rfkill(card->plat, off);
	return off;
}

/* ------------------------------------------------------------------ interrupts */

/* The card may only ask for attention when the driver listens: not while it is being started. */
void brcms_intrson(struct brcms_info *wl)
{
	unsigned long s;

	if (!card->on)
		return;
	s = wab_os_lock();
	brcms_c_intrson(wl->wlc);
	wab_os_unlock(s);
}

u32 brcms_intrsoff(struct brcms_info *wl)
{
	unsigned long s = wab_os_lock();
	u32 mask = brcms_c_intrsoff(wl->wlc);

	wab_os_unlock(s);
	return mask;
}

void brcms_intrsrestore(struct brcms_info *wl, u32 mask)
{
	unsigned long s = wab_os_lock();

	brcms_c_intrsrestore(wl->wlc, mask);
	wab_os_unlock(s);
}

void wabn_interrupts(struct wabn_card *c, bool on)
{
	if (!c->wl.pub->up)
		return;
	c->on = on;
	if (on)
		brcms_intrson(&c->wl);
	else
		brcms_intrsoff(&c->wl);
}

/* The only function that runs at interrupt time. The windows are at the Wi-Fi block (Bus.c); if they ever are
 * not, the interrupt is left to come again. */
bool wabn_isr(struct wabn_card *c)
{
	unsigned long s;
	bool ours;

	if (!c->on || c->bus.mapped_core != c->core)
		return false;
	s = wab_os_lock();
	wabn_quiet = true;
	ours = brcms_c_isr(c->wl.wlc);
	wabn_quiet = false;
	wab_os_unlock(s);
	return ours;
}

bool wabn_dpc(struct wabn_card *c, u32 budget)
{
	struct brcms_info *wl = &c->wl;
	u32 round = 0;
	unsigned long s;

	if (!wl->pub->up || c->failed)
		return false;
	do {
		if (wl->resched) {
			s = wab_os_lock();
			brcms_c_intrsupd(wl->wlc);
			wab_os_unlock(s);
		}
		wl->resched = brcms_c_dpc(wl->wlc, true);
		if (!wl->pub->up || c->failed)
			return false;
	} while (wl->resched && ++round < budget / 8);
	if (!wl->resched)
		brcms_intrson(wl);
	return wl->resched;
}

/* ---------------------------------------------------------------- the network */

void wabn_address(struct wabn_card *c, const u8 *addr)
{
	wabn_slot_end(c);
	brcms_c_start_station(c->wl.wlc, (u8 *)addr);
	if (c->wl.pub->up)
		brcms_c_set_addrmatch(c->wl.wlc, RCM_MAC_OFFSET, addr);
}

/* `basic`: bit i is legacy rate i of the band, in the order of the speed; 0: as they were */
static void basic_rates(struct wabn_card *c, u16 basic)
{
	static const u8 order[12] = { 2, 4, 11, 12, 18, 22, 24, 36, 48, 72, 96, 108 };
	static const u8 order_high[8] = { 12, 18, 24, 36, 48, 72, 96, 108 };
	struct brcm_rateset rs;
	bool up = c->hw.conf.chandef.chan->hw_value > 14;
	const u8 *t = up ? order_high : order;
	u32 i, k;

	if (!basic)
		return;
	brcms_c_get_current_rateset(c->wl.wlc, &rs);
	for (i = 0; i < rs.count && i < sizeof(rs.rates); i++) {
		rs.rates[i] &= 0x7F;
		for (k = 0; k < (up ? 8u : 12u); k++)
			if (t[k] == rs.rates[i] && (basic & 1u << k))
				rs.rates[i] |= 0x80;
	}
	if (brcms_c_set_rateset(c->wl.wlc, &rs))
		pr_err("the rates of this network are not possible");
}

int wabn_join(struct wabn_card *c, u16 chanspec, const u8 *bssid, u16 basic)
{
	int e;

	if (!c->wl.pub->up)
		return -ENODEV;
	c->joined = false;
	e = wabn_channel(c, chanspec);
	if (e)
		return e;
	brcms_c_associate_upd(c->wl.wlc, false);
	brcms_c_init_scb(&c->wl.wlc->pri_scb);
	if (CHSPEC_IS40(c->now))
		c->wl.wlc->pri_scb.flags |= SCB_IS40;
	c->wl.pub->global_ampdu = &c->wl.wlc->pri_scb.scb_ampdu;
	c->wl.pub->global_ampdu->max_pdu = 16;
	brcms_c_set_addrmatch(c->wl.wlc, RCM_BSSID_OFFSET, bssid);
	basic_rates(c, basic);
	return 0;
}

void wabn_bss(struct wabn_card *c, const struct bcm4360_bss *bss)
{
	if (!c->wl.pub->up)
		return;
	if (bss->associated) {
		const bool first = !c->wl.pub->associated;

		brcms_c_set_addrmatch(c->wl.wlc, RCM_BSSID_OFFSET, bss->bssid);
		if (!c->wl.pub->associated)	/* told twice: after the answer, and with the first beacon */
			basic_rates(c, bss->basic_rates);
		brcms_c_set_shortslot_override(c->wl.wlc, bss->short_slot);
		if (bss->beacon_int)
			brcms_c_set_beacon_period(c->wl.wlc, bss->beacon_int);
		brcms_c_associate_upd(c->wl.wlc, true);
		c->home = *c->hw.conf.chandef.chan;
		c->home.flags &= ~IEEE80211_CHAN_NO_IR;
		c->joined = true;
		if (first)
			measure_radio(c, true);
		return;
	}
	c->joined = false;
	brcms_c_associate_upd(c->wl.wlc, false);
	brcms_c_set_addrmatch(c->wl.wlc, RCM_BSSID_OFFSET, bss->bssid);
}

void wabn_filter(struct wabn_card *c, u32 filter)
{
	if (c->wl.pub->up)
		brcms_c_mac_promisc(c->wl.wlc, (filter & BCM4360_FILTER_PROMISC ? FIF_OTHER_BSS : 0) |
				    (filter & (BCM4360_FILTER_BEACONS | BCM4360_FILTER_PROBE_RESP) ?
				     FIF_BCN_PRBRESP_PROMISC : 0) |
				    (filter & BCM4360_FILTER_CONTROL ? FIF_CONTROL : 0));
}

/* only the end of it is asked for from outside */
void wabn_awake(struct wabn_card *c)
{
	if (c->wl.pub->up)
		brcms_b_mctrl(c->wl.wlc->hw, MCTL_WAKE | MCTL_HPS, MCTL_WAKE);
}

void wabn_scanning(struct wabn_card *c, bool on)
{
	if (!c->wl.pub->up)
		return;
	wabn_slot_end(c);
	c->looking = on;
	hold(c, on);
	if (!on && c->wl.pub->associated)
		measure_radio(c, false);
}

/* our queues: background, best effort, video, voice */
void wabn_edca(struct wabn_card *c, u8 fifo, u16 cwmin, u16 cwmax, u8 aifs, u16 txop)
{
	struct ieee80211_tx_queue_params p = { .txop = txop, .cw_min = cwmin, .cw_max = cwmax, .aifs = aifs };

	if (c->wl.pub->up && fifo < 4)
		brcms_c_wme_setparams(c->wl.wlc, 3 - fifo, &p, true);
}

void wabn_session(struct wabn_card *c, u8 most, u8 window)
{
	if (!c->wl.pub->up)
		return;
	if (!window) {
		brcms_c_ampdu_flush(c->wl.wlc, &c->peer, 0);
		return;
	}
	c->wl.wlc->pri_scb.scb_ampdu.max_pdu = min(min(most, window), (u8)16);
	brcms_c_ampdu_tx_operational(c->wl.wlc, 0, min(most * 1568u + 8, 65535u));
}

/* ------------------------------------------------------------------------ keys */

int wabn_key(struct wabn_card *c, u8 cipher, u8 id, const u8 *addr, const u8 *key, u8 size)
{
	u32 entry = addr ? PAIR : id;

	if (cipher != BCM4360_CIPHER_CCMP || size != 16 || (!addr && id > 3))
		return -EINVAL;
	wabn_aes_key(&c->key[entry], key);
	c->keyed[entry] = true;
	return (int)entry;
}

void wabn_key_gone(struct wabn_card *c, u8 entry)
{
	if (entry >= KEYS)
		return;
	c->keyed[entry] = false;
	memset(&c->key[entry], 0, sizeof(c->key[entry]));
}

/* ---------------------------------------------------------------------- frames */

static void one_rate(struct ieee80211_tx_rate *to, const struct bcm4360_txrate *from, bool upper)
{
	u32 i, first = upper ? BRCMS_LEGACY_5G_RATE_OFFSET : 0;

	to->flags = 0;
	to->count = 1;
	if (from->enc == 1) {
		to->idx = (s8)from->rate;
		to->flags = IEEE80211_TX_RC_MCS;
		return;
	}
	to->idx = 0;
	for (i = first; i < 12; i++)
		if (speeds[i].hw_value == from->rate)
			to->idx = (s8)(i - first);
	if (from->flags & BCM4360_TX_SHORTPRE)
		to->flags = IEEE80211_TX_RC_USE_SHORT_PREAMBLE;
}

int wabn_send(struct wabn_card *c, void *packet, const struct bcm4360_txparams *how)
{
	u8 *d = osl_pktdata(NULL, packet);
	u32 len = osl_pktlen(NULL, packet), room, k;
	struct brcms_c_info *wlc = c->wl.wlc;
	struct ieee80211_tx_info *info;
	struct sk_buff *b;
	bool upper;
	u8 *head;

	if (!c->wl.pub->up || c->failed || how->fifo > 3 || !how->nrates || len < 16)
		return -1;
	if (!wlc->hw->di[how->fifo]->txavail)
		return -1;
	/* Whether we sleep or not is written into the frame by the card itself, from this bit; ours in the frame does
	 * not count. Linux never sets it here, so the access point was never told that the card leaves the channel.
	 * WAKE stays set: the card does not really sleep. */
	if (len == 24 && d[0] == 0x48 && (d[1] & 3) == 1)
		brcms_b_mctrl(wlc->hw, MCTL_WAKE | MCTL_HPS, MCTL_WAKE | (d[1] & 0x10 ? MCTL_HPS : 0));
	if (how->hw_key) {
		if (how->hw_key > KEYS || !c->keyed[how->hw_key - 1] || !(d[1] & 0x40))
			return -1;
		osl_pktsetlen(NULL, packet, len + 8);
		if (osl_pktlen(NULL, packet) != len + 8 || !wabn_ccmp_seal(&c->key[how->hw_key - 1], d, len)) {
			osl_pktsetlen(NULL, packet, len);
			return -1;
		}
		len += 8;
	}
	/* Broadcom's code writes its own header in front */
	room = D11_TXH_LEN + D11_PHY_HDR_LEN;
	head = osl_pktpush(NULL, packet, (int)room);
	if (!head)
		return -1;
	osl_pktpull(NULL, packet, (int)room);
	b = wabn_skb_wrap(packet, head, room, len, room + len);
	if (!b)
		return -1;
	b->sent = true;
	b->queue_mapping = 3 - how->fifo;
	upper = wlc->band->bandtype == BRCM_BAND_5G;
	info = IEEE80211_SKB_CB(b);
	info->band = upper ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ;
	info->flags = IEEE80211_TX_CTL_FIRST_FRAGMENT;
	if (how->seq_by_hw)
		info->flags |= IEEE80211_TX_CTL_ASSIGN_SEQ;
	if (how->no_ack)
		info->flags |= IEEE80211_TX_CTL_NO_ACK;
	/* aggregates need a rate of 802.11n in both places */
	k = how->nrates > 1 ? 1 : 0;
	if (how->ampdu && how->rates[0].enc == 1 && how->rates[k].enc == 1 && brcms_c_aggregatable(wlc, how->tid))
		info->flags |= IEEE80211_TX_CTL_AMPDU;
	one_rate(&info->control.rates[0], &how->rates[0], upper);
	one_rate(&info->control.rates[1], &how->rates[k], upper);
	info->control.rates[2].idx = info->control.rates[3].idx = -1;
	if (how->rts || how->cts)
		info->control.rates[0].flags |= how->rts ? IEEE80211_TX_RC_USE_RTS_CTS : IEEE80211_TX_RC_USE_CTS_PROTECT;
	info->rate_driver_data[0] = &c->peer;
	c->giving = packet;
	c->taken_back = false;
	brcms_c_sendpkt_mac80211(wlc, b, &c->hw);
	c->giving = NULL;
	if (c->taken_back)
		return -1;			/* as it was: the driver frees it */
	return c->stopped[how->fifo];
}

/* a frame that leaves without a report from the air */
void wabn_not_sent(void *packet)
{
	if (card->giving == packet) {
		card->taken_back = true;
		return;
	}
	bcm4360_plat_txdrop(card->plat, packet);
}

/* its fate */
void ieee80211_tx_status_irqsafe(struct ieee80211_hw *h, struct sk_buff *b)
{
	const struct ieee80211_tx_info *i = IEEE80211_SKB_CB(b);
	struct bcm4360_txstatus s = { .acked = !!(i->flags & IEEE80211_TX_STAT_ACK) };
	u32 tries = i->status.rates[0].count + i->status.rates[1].count;
	void *packet;

	(void)h;
	/* Broadcom's code repeats the lost frames of an aggregate itself and tells of each one alone */
	if (i->flags & IEEE80211_TX_STAT_AMPDU_NO_BACK)
		tries = 5;
	s.tries = (u8)min(tries ? tries : 1u, 255u);
	s.rate_idx = i->status.rates[1].count > 0;
	packet = wabn_skb_unwrap(b);
	if (packet)
		bcm4360_plat_txstatus(card->plat, packet, &s);
}

bool ieee80211_queue_stopped(struct ieee80211_hw *h, int q) { (void)h; return card->stopped[3 - q]; }
void ieee80211_stop_queue(struct ieee80211_hw *h, int q) { (void)h; card->stopped[3 - q] = true; }
void ieee80211_wake_queue(struct ieee80211_hw *h, int q)
{
	(void)h;
	card->stopped[3 - q] = false;
	bcm4360_plat_tx_wake(card->plat, (u8)(3 - q));
}
struct ieee80211_rate *ieee80211_get_tx_rate(struct ieee80211_hw *h, const struct ieee80211_tx_info *i)
{
	return &h->wiphy->bands[i->band]->bitrates[max(i->control.rates[0].idx, (s8)0)];
}

/* A received frame. Our driver expects what the first engine gives: the frame with its check sum at the end,
 * opened if it was sealed. */
void ieee80211_rx_irqsafe(struct ieee80211_hw *h, struct sk_buff *b)
{
	const struct ieee80211_rx_status *in = IEEE80211_SKB_RXCB(b);
	struct bcm4360_rxstatus out = { .tsf = in->mactime, .rssi = in->signal, .nss = 1 };
	u8 *f = b->data, number;
	const u8 *before = f - D11_PHY_HDR_LEN;		/* the radio's own header is still there */
	u32 len = b->len, first = in->band == NL80211_BAND_5GHZ ? BRCMS_LEGACY_5G_RATE_OFFSET : 0, at, entry;
	void *packet;

	(void)h;
	number = (u8)(first ? (in->freq - 5000) / 5 : (in->freq - 2407) / 5);
	/* on a wide channel the card names the middle */
	out.chanspec = (u16)((first ? 0xC000 : 0) | (CHSPEC_IS40(card->now) ? 0x1800 : 0x1000) | number);
	if (in->encoding == RX_ENC_HT) {
		bool follows = !(before[0] | before[1] | before[2]);	/* told by the first of the aggregate */

		out.enc = 1;
		out.rate = follows ? card->last_rate : in->rate_idx;
		out.bw = follows ? card->last_bw : in->bw == RATE_INFO_BW_40;
		out.flags = follows ? card->last_flags : (in->enc_flags & RX_ENC_FLAG_SHORT_GI ? BCM4360_RX_SGI : 0);
		if (!follows)
			card->last_rate = out.rate, card->last_flags = out.flags, card->last_bw = out.bw;
		if (follows || (before[3] & 0x08))
			out.flags |= BCM4360_RX_AMPDU;
		out.nss = out.rate / 8 + 1;
	} else if (in->rate_idx + first < 12) {
		out.rate = (u8)speeds[in->rate_idx + first].hw_value;
	}
	if (len >= 40 && (f[0] & 0x0C) == 0x08 && (f[1] & 0x40)) {
		at = ieee80211_hdrlen((u16)(f[0] | f[1] << 8)) + ((f[0] & 0x80) && (f[1] & 0x80) ? 4 : 0);
		entry = f[4] & 1 ? f[at + 3] >> 6 : PAIR;
		out.key = (u8)entry;
		if (card->keyed[entry] && (f[at + 3] & 0x20) && len >= at + 16)
			out.flags |= wabn_ccmp_open(&card->key[entry], f, len - 8) ? BCM4360_RX_DECRYPTED :
				     BCM4360_RX_DECRYPT_ERR;
	}
	at = (u32)(b->data - b->head);
	packet = wabn_skb_unwrap(b);
	if (!packet)
		return;
	osl_pktsetlen(NULL, packet, at + len + 4);
	osl_pktpull(NULL, packet, (int)at);
	bcm4360_plat_rx(card->plat, packet, &out);
}
