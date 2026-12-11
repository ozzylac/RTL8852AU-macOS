//
//  rtw_wpa_crypto.h
//  RTL8852AU-macOS
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#ifndef RTW_WPA_CRYPTO_H
#define RTW_WPA_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

void rtw_wpa_hmac_sha1_vec(const uint8_t *key, size_t key_len, size_t n,
			   const uint8_t *addr[], const size_t len[],
			   uint8_t mac[20]);
void rtw_wpa_hmac_sha1(const uint8_t *key, size_t key_len,
		       const uint8_t *data, size_t data_len, uint8_t mac[20]);
void rtw_wpa_prf_sha1(const uint8_t *key, size_t key_len, const char *label,
		      const uint8_t *data, size_t data_len,
		      uint8_t *out, size_t out_len);
void rtw_wpa_aes128_decrypt_block(const uint8_t key[16], const uint8_t in[16],
				  uint8_t out[16]);
int rtw_wpa_aes_unwrap(const uint8_t *kek, size_t n, const uint8_t *in,
		       uint8_t *out);

#endif /* RTW_WPA_CRYPTO_H */
