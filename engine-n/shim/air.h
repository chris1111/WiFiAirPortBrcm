/* What Broadcom's code uses of Linux's Wi-Fi layer: numbers of the 802.11 standard and a few structures. */
#ifndef WAB_AIR_H
#define WAB_AIR_H
#define ETH_ALEN 6
struct ethhdr { u8 h_dest[6], h_source[6]; u16 h_proto; } __packed;
static inline bool is_zero_ether_addr(const u8 *a) { return !(a[0] | a[1] | a[2] | a[3] | a[4] | a[5]); }
static inline bool is_multicast_ether_addr(const u8 *a) { return a[0] & 1; }
static inline bool is_broadcast_ether_addr(const u8 *a) { return (a[0] & a[1] & a[2] & a[3] & a[4] & a[5]) == 0xFF; }
static inline bool is_valid_ether_addr(const u8 *a) { return !(a[0] & 1) && !is_zero_ether_addr(a); }
static inline bool ether_addr_equal(const u8 *a, const u8 *b) { return !memcmp(a, b, 6); }
static inline bool ether_addr_equal_64bits(const u8 *a, const u8 *b) { return !memcmp(a, b, 6); }
static inline void eth_zero_addr(u8 *a) { memset(a, 0, 6); }
static inline void ether_addr_copy(u8 *a, const u8 *b) { memcpy(a, b, 6); }
struct ieee80211_hdr { u16 frame_control, duration_id; u8 addr1[6], addr2[6], addr3[6]; u16 seq_ctrl; u8 addr4[6]; } __packed __aligned(2);
struct ieee80211_rts { u16 frame_control, duration; u8 ra[6], ta[6]; } __packed __aligned(2);
struct ieee80211_mgmt { u16 frame_control, duration; u8 da[6], sa[6], bssid[6]; u16 seq_ctrl; union { struct { u64 timestamp; u16 beacon_int, capab_info; u8 variable[0]; } __packed beacon; } u; } __packed __aligned(2);
#define IEEE80211_FCTL_FTYPE 0x000c
#define IEEE80211_FCTL_STYPE 0x00f0
#define IEEE80211_FCTL_MOREFRAGS 0x0400
#define IEEE80211_FTYPE_MGMT 0
#define IEEE80211_FTYPE_CTL 4
#define IEEE80211_FTYPE_DATA 8
#define IEEE80211_STYPE_QOS_DATA 0x80
#define IEEE80211_STYPE_BEACON 0x80
#define IEEE80211_STYPE_PROBE_RESP 0x50
#define IEEE80211_STYPE_PSPOLL 0xA0
#define IEEE80211_STYPE_RTS 0xB0
#define IEEE80211_STYPE_CTS 0xC0
#define IEEE80211_SCTL_FRAG 0x000F
#define IEEE80211_SCTL_SEQ 0xFFF0
#define IEEE80211_QOS_CTL_TID_MASK 0x000f
#define IEEE80211_MAX_SSID_LEN 32
#define IEEE80211_MAX_DATA_LEN 2304
#define IEEE80211_MAX_FRAG_THRESHOLD 2352
#define IEEE80211_MAX_RTS_THRESHOLD 2353
#define FCS_LEN 4
#define fcf(t, s) ((fc & 0xfc) == ((t) | (s)))
static inline bool ieee80211_has_morefrags(u16 fc) { return fc & IEEE80211_FCTL_MOREFRAGS; }
static inline bool ieee80211_is_data(u16 fc) { return (fc & 0xc) == 8; }
static inline bool ieee80211_is_mgmt(u16 fc) { return (fc & 0xc) == 0; }
static inline bool ieee80211_is_data_qos(u16 fc) { return (fc & 0x8c) == 0x88; }
static inline bool ieee80211_is_beacon(u16 fc) { return fcf(0, 0x80); }
static inline bool ieee80211_is_probe_resp(u16 fc) { return fcf(0, 0x50); }
static inline bool ieee80211_is_pspoll(u16 fc) { return fcf(4, 0xA0); }
static inline bool ieee80211_is_rts(u16 fc) { return fcf(4, 0xB0); }
static inline bool ieee80211_is_cts(u16 fc) { return fcf(4, 0xC0); }
#undef fcf
static inline unsigned ieee80211_hdrlen(u16 fc) { return (fc & 0xc) == 8 ? ((fc & 0x300) == 0x300 ? 30 : 24) + (fc & 0x80 ? 2 : 0) : (fc & 0xc) == 4 ? 16 : 24; }
static inline u8 *ieee80211_get_qos_ctl(struct ieee80211_hdr *h) { return (u8 *)h + ((h->frame_control & 0x300) == 0x300 ? 30 : 24); }

enum nl80211_band { NL80211_BAND_2GHZ, NL80211_BAND_5GHZ, NUM_NL80211_BANDS };
enum nl80211_iftype { NL80211_IFTYPE_UNSPECIFIED, NL80211_IFTYPE_ADHOC, NL80211_IFTYPE_STATION, NL80211_IFTYPE_AP };
enum { IEEE80211_AC_VO, IEEE80211_AC_VI, IEEE80211_AC_BE, IEEE80211_AC_BK, IEEE80211_NUM_ACS };
#define IEEE80211_NUM_TIDS 16
enum { IEEE80211_CHAN_DISABLED = 1, IEEE80211_CHAN_NO_IR = 2, IEEE80211_CHAN_RADAR = 8, IEEE80211_CHAN_NO_HT40PLUS = 16, IEEE80211_CHAN_NO_HT40MINUS = 32, IEEE80211_CHAN_NO_OFDM = 64, IEEE80211_CHAN_NO_HT40 = 48 };
struct ieee80211_channel { enum nl80211_band band; u32 center_freq; u16 hw_value; u32 flags; int max_antenna_gain, max_power, max_reg_power; bool beacon_found; u32 orig_flags; int orig_mag, orig_mpwr; };
struct ieee80211_rate { u32 flags; u16 bitrate, hw_value, hw_value_short; };
#define IEEE80211_HT_MCS_MASK_LEN 10
struct ieee80211_mcs_info { u8 rx_mask[10]; u16 rx_highest; u8 tx_params, reserved[3]; };
enum { IEEE80211_HT_MAX_AMPDU_8K, IEEE80211_HT_MAX_AMPDU_16K, IEEE80211_HT_MAX_AMPDU_32K, IEEE80211_HT_MAX_AMPDU_64K };
#define IEEE80211_HT_MAX_AMPDU_FACTOR 13
#define IEEE80211_HT_AMPDU_PARM_FACTOR 3
#define IEEE80211_HT_CAP_SM_PS 0x000C
#define IEEE80211_HT_CAP_GRN_FLD 0x0010
#define IEEE80211_HT_CAP_SGI_20 0x0020
#define IEEE80211_HT_CAP_SGI_40 0x0040
#define IEEE80211_HT_CAP_RX_STBC 0x0300
#define IEEE80211_HT_CAP_RX_STBC_SHIFT 8
struct ieee80211_sta_ht_cap { u16 cap; bool ht_supported; u8 ampdu_factor, ampdu_density; struct ieee80211_mcs_info mcs; };
struct ieee80211_supported_band { struct ieee80211_channel *channels; struct ieee80211_rate *bitrates; enum nl80211_band band; int n_channels, n_bitrates; struct ieee80211_sta_ht_cap ht_cap; };
struct cfg80211_chan_def { struct ieee80211_channel *chan; int width; };
enum nl80211_channel_type { NL80211_CHAN_NO_HT, NL80211_CHAN_HT20, NL80211_CHAN_HT40MINUS, NL80211_CHAN_HT40PLUS };
struct ieee80211_conf { struct cfg80211_chan_def chandef; };
struct device; struct regulatory_request { int initiator; char alpha2[2]; bool country_ie; };
enum nl80211_reg_initiator { NL80211_REGDOM_SET_BY_CORE, NL80211_REGDOM_SET_BY_USER, NL80211_REGDOM_SET_BY_DRIVER, NL80211_REGDOM_SET_BY_COUNTRY_IE };
struct wiphy { struct ieee80211_supported_band *bands[NUM_NL80211_BANDS]; void (*reg_notifier)(struct wiphy *, struct regulatory_request *); u32 regulatory_flags; void *hw; char fw_version[32]; };
enum { FIF_ALLMULTI = 2, FIF_FCSFAIL = 4, FIF_PLCPFAIL = 8, FIF_BCN_PRBRESP_PROMISC = 16, FIF_CONTROL = 32, FIF_OTHER_BSS = 64, FIF_PSPOLL = 128 };
#define REGULATORY_CUSTOM_REG 1
#define REGULATORY_STRICT_REG 2
struct ieee80211_hw { struct ieee80211_conf conf; struct wiphy *wiphy; void *priv; u8 max_rates; };
static inline struct ieee80211_hw *wiphy_to_ieee80211_hw(struct wiphy *w) { return (struct ieee80211_hw *)w->hw; }
struct ieee80211_freq_range { u32 start_freq_khz, end_freq_khz, max_bandwidth_khz; };
struct ieee80211_power_rule { u32 max_antenna_gain, max_eirp; };
struct ieee80211_reg_rule { struct ieee80211_freq_range freq_range; struct ieee80211_power_rule power_rule; u32 flags; };
struct ieee80211_regdomain { u32 n_reg_rules; char alpha2[3]; struct ieee80211_reg_rule reg_rules[8]; };
enum { NL80211_RRF_NO_OFDM = 1, NL80211_RRF_DFS = 16, NL80211_RRF_NO_IR = 128 };
#define MHZ_TO_KHZ(f) ((f) * 1000)
#define DBI_TO_MBI(g) ((g) * 100)
#define DBM_TO_MBM(g) ((g) * 100)
#define REG_RULE(s, e, bw, g, p, f) { .freq_range = { MHZ_TO_KHZ(s), MHZ_TO_KHZ(e), MHZ_TO_KHZ(bw) }, .power_rule = { DBI_TO_MBI(g), DBM_TO_MBM(p) }, .flags = f }
#define IS_ERR(p) ((p) == NULL)
const struct ieee80211_reg_rule *freq_reg_info(struct wiphy *w, u32 khz);
void wiphy_apply_custom_regulatory(struct wiphy *w, const struct ieee80211_regdomain *r);
struct ieee80211_vif; struct ieee80211_sta { u8 addr[6]; struct { struct ieee80211_sta_ht_cap ht_cap; } deflink; void *priv; };
struct ieee80211_tx_queue_params { u16 txop, cw_min, cw_max; u8 aifs; bool acm; };

#define IEEE80211_TX_MAX_RATES 4
enum { IEEE80211_TX_RC_USE_RTS_CTS = 1, IEEE80211_TX_RC_USE_CTS_PROTECT = 2, IEEE80211_TX_RC_USE_SHORT_PREAMBLE = 4, IEEE80211_TX_RC_MCS = 8, IEEE80211_TX_RC_GREEN_FIELD = 16, IEEE80211_TX_RC_40_MHZ_WIDTH = 32, IEEE80211_TX_RC_DUP_DATA = 64, IEEE80211_TX_RC_SHORT_GI = 128 };
struct ieee80211_tx_rate { s8 idx; u8 count; u16 flags; };
enum { IEEE80211_TX_CTL_ASSIGN_SEQ = 2, IEEE80211_TX_CTL_NO_ACK = 4, IEEE80211_TX_CTL_FIRST_FRAGMENT = 16, IEEE80211_TX_CTL_AMPDU = 64, IEEE80211_TX_STAT_ACK = 512, IEEE80211_TX_STAT_AMPDU = 1024, IEEE80211_TX_STAT_AMPDU_NO_BACK = 2048 };
struct ieee80211_tx_info {
	u32 flags; u8 band, hw_queue;
	union {
		struct { struct ieee80211_tx_rate rates[4]; struct ieee80211_vif *vif; } control;
		struct { struct ieee80211_tx_rate rates[4]; u8 ampdu_ack_len, ampdu_len, antenna; } status;
		struct { struct ieee80211_tx_rate driver_rates[4]; void *rate_driver_data[4]; };
	};
};
#define IEEE80211_SKB_CB(p) ((struct ieee80211_tx_info *)(p)->cb)
static inline void ieee80211_tx_info_clear_status(struct ieee80211_tx_info *i) { int k; for (k = 0; k < 4; k++) i->status.rates[k].count = 0; i->status.ampdu_ack_len = i->status.ampdu_len = 0; }
enum { RX_ENC_LEGACY, RX_ENC_HT }; enum { RATE_INFO_BW_20, RATE_INFO_BW_40 };
enum { RX_ENC_FLAG_SHORTPRE = 1, RX_ENC_FLAG_SHORT_GI = 4, RX_ENC_FLAG_HT_GF = 8 };
enum { RX_FLAG_FAILED_FCS_CRC = 32, RX_FLAG_FAILED_PLCP_CRC = 64, RX_FLAG_MACTIME_START = 128, RX_FLAG_NO_SIGNAL_VAL = 256 };
struct ieee80211_rx_status { u64 mactime; u32 flag; u16 freq; u8 enc_flags, encoding, bw, rate_idx, band, antenna; s8 signal; };
#define IEEE80211_SKB_RXCB(p) ((struct ieee80211_rx_status *)(p)->cb)
static inline int ieee80211_channel_to_frequency(int c, int band) { return band == NL80211_BAND_2GHZ ? (c == 14 ? 2484 : 2407 + 5 * c) : 5000 + 5 * c; }
/* what goes back to the platform (Engine.c) */
void ieee80211_rx_irqsafe(struct ieee80211_hw *h, struct sk_buff *p);
void ieee80211_tx_status_irqsafe(struct ieee80211_hw *h, struct sk_buff *p);
bool ieee80211_queue_stopped(struct ieee80211_hw *h, int q);
void ieee80211_wake_queue(struct ieee80211_hw *h, int q);
void ieee80211_stop_queue(struct ieee80211_hw *h, int q);
struct ieee80211_rate *ieee80211_get_tx_rate(struct ieee80211_hw *h, const struct ieee80211_tx_info *i);
#endif
