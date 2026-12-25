/* WiFiAirPortBrcm - CCMP (AES-128) done by the processor: this engine leaves the card's own cipher alone. */
#ifndef WAB_CCMP_H
#define WAB_CCMP_H
struct wabn_aes { u32 round[44]; };
void wabn_aes_key(struct wabn_aes *k, const u8 key[16]);
void wabn_aes_block(const struct wabn_aes *k, const u8 in[16], u8 out[16]);
/* A frame of `len` bytes: header, CCMP header, content, and (sealed: written, opened: checked) 8 bytes more,
 * which `len` does not count. False: too short, or damaged / not encrypted with this key. */
bool wabn_ccmp_seal(const struct wabn_aes *k, u8 *frame, u32 len);
bool wabn_ccmp_open(const struct wabn_aes *k, u8 *frame, u32 len);
#endif
