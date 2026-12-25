/* WiFiAirPortBrcm - what the WPA2 key exchange needs: HMAC-SHA1, the 802.11 PRF, AES key unwrap. */
#ifndef WAB_CRYPTO_H
#define WAB_CRYPTO_H
#include "Glue.h"
#ifdef __cplusplus
extern "C" {
#endif
void wab_hmac_sha1(const u8 *key, u32 key_len, const u8 *data, u32 len, u8 out[20]);
/* IEEE 802.11 PRF: `size` bytes, at most 80; label + 1 + data_len + 1 at most 128 */
void wab_prf(const u8 *key, u32 key_len, const char *label, const u8 *data, u32 data_len, u8 *out, u32 size);
/* RFC 3394 with a 128-bit key; `len` counts the wrapped bytes; writes len - 8 bytes; false: wrong key or damaged */
bool wab_aes_unwrap(const u8 key[16], const u8 *in, u32 len, u8 *out);
/* the time does not depend on where the difference is */
bool wab_same(const u8 *a, const u8 *b, u32 len);
#ifdef __cplusplus
}
#endif
#endif
