//
//  rtw_wpa_crypto.c
//  RTL8852AU-macOS
//
//  Primitives WPA2-PSK (IEEE 802.11-2016, 12.7) au-dessus de la crypto du
//  noyau (libkern/crypto) : HMAC-SHA1, PRF-SHA1, AES Key Unwrap (RFC 3394).
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#include <stdint.h>
#include <string.h>
#ifdef RTW_WPA_TEST
/* Test hors noyau : SHA-1 de CommonCrypto */
#include <CommonCrypto/CommonDigest.h>
typedef CC_SHA1_CTX SHA1_CTX;
#define SHA1Init(c)		CC_SHA1_Init(c)
#define SHA1Update(c, d, l)	CC_SHA1_Update(c, d, (CC_LONG)(l))
#define SHA1Final(m, c)		CC_SHA1_Final(m, c)
#else
#include <libkern/crypto/sha1.h>
#endif

#include "rtw_wpa_crypto.h"

#define SHA1_BLOCK 64
#define SHA1_LEN   20

void rtw_wpa_hmac_sha1_vec(const uint8_t *key, size_t key_len, size_t n,
			   const uint8_t *addr[], const size_t len[],
			   uint8_t mac[20])
{
	SHA1_CTX ctx;
	uint8_t k[SHA1_BLOCK];
	uint8_t pad[SHA1_BLOCK];
	uint8_t inner[SHA1_LEN];
	size_t i;

	memset(k, 0, sizeof(k));
	if (key_len > SHA1_BLOCK) {
		SHA1Init(&ctx);
		SHA1Update(&ctx, key, key_len);
		SHA1Final(k, &ctx);
	} else {
		memcpy(k, key, key_len);
	}

	for (i = 0; i < SHA1_BLOCK; i++)
		pad[i] = k[i] ^ 0x36;
	SHA1Init(&ctx);
	SHA1Update(&ctx, pad, SHA1_BLOCK);
	for (i = 0; i < n; i++)
		SHA1Update(&ctx, addr[i], len[i]);
	SHA1Final(inner, &ctx);

	for (i = 0; i < SHA1_BLOCK; i++)
		pad[i] = k[i] ^ 0x5c;
	SHA1Init(&ctx);
	SHA1Update(&ctx, pad, SHA1_BLOCK);
	SHA1Update(&ctx, inner, SHA1_LEN);
	SHA1Final(mac, &ctx);

	memset(k, 0, sizeof(k));
	memset(pad, 0, sizeof(pad));
	memset(inner, 0, sizeof(inner));
}

void rtw_wpa_hmac_sha1(const uint8_t *key, size_t key_len,
		       const uint8_t *data, size_t data_len, uint8_t mac[20])
{
	const uint8_t *addr[1] = { data };
	const size_t len[1] = { data_len };

	rtw_wpa_hmac_sha1_vec(key, key_len, 1, addr, len, mac);
}

/* PRF-n(K, A, B) = HMAC-SHA1(K, A || 0 || B || i), i = 0, 1, ... */
void rtw_wpa_prf_sha1(const uint8_t *key, size_t key_len, const char *label,
		      const uint8_t *data, size_t data_len,
		      uint8_t *out, size_t out_len)
{
	uint8_t zero = 0, counter = 0;
	uint8_t hash[SHA1_LEN];
	const uint8_t *addr[4];
	size_t len[4];
	size_t pos = 0;

	addr[0] = (const uint8_t *)label;
	len[0] = strlen(label);
	addr[1] = &zero;
	len[1] = 1;
	addr[2] = data;
	len[2] = data_len;
	addr[3] = &counter;
	len[3] = 1;

	while (pos < out_len) {
		size_t n = out_len - pos;

		rtw_wpa_hmac_sha1_vec(key, key_len, 4, addr, len, hash);
		if (n > SHA1_LEN)
			n = SHA1_LEN;
		memcpy(out + pos, hash, n);
		pos += n;
		counter++;
	}
	memset(hash, 0, sizeof(hash));
}

/* --- AES-128, déchiffrement d'un bloc (FIPS-197) ---------------------------------
 * Les fonctions AES du noyau ne sont exportées que par des KPI privées : on
 * a besoin de peu (déballage de la clé de groupe), une version simple suffit. */

static const uint8_t aes_sbox[256] = {
	0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
	0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
	0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
	0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
	0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
	0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
	0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
	0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
	0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
	0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
	0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
	0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
	0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
	0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
	0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
	0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
};

struct aes128_key {
	uint8_t rk[11][16];
	uint8_t inv_sbox[256];
};

static uint8_t xtime(uint8_t x)
{
	return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0));
}

static uint8_t gmul(uint8_t a, uint8_t b)
{
	uint8_t r = 0;

	while (b) {
		if (b & 1)
			r ^= a;
		a = xtime(a);
		b >>= 1;
	}
	return r;
}

static void aes128_setkey(struct aes128_key *k, const uint8_t key[16])
{
	uint8_t rcon = 1;
	int i, r;

	for (i = 0; i < 256; i++)
		k->inv_sbox[aes_sbox[i]] = (uint8_t)i;

	memcpy(k->rk[0], key, 16);
	for (r = 1; r <= 10; r++) {
		const uint8_t *p = k->rk[r - 1];
		uint8_t *n = k->rk[r];
		uint8_t t[4] = {
			(uint8_t)(aes_sbox[p[13]] ^ rcon), aes_sbox[p[14]],
			aes_sbox[p[15]], aes_sbox[p[12]]
		};

		for (i = 0; i < 4; i++)
			n[i] = p[i] ^ t[i];
		for (i = 4; i < 16; i++)
			n[i] = p[i] ^ n[i - 4];
		rcon = xtime(rcon);
	}
}

static void aes128_decrypt(const struct aes128_key *k, const uint8_t in[16],
			   uint8_t out[16])
{
	uint8_t s[16], t[16];
	int r, i, c;

	for (i = 0; i < 16; i++)
		s[i] = in[i] ^ k->rk[10][i];

	for (r = 9; r >= 0; r--) {
		/* InvShiftRows + InvSubBytes (état en colonnes : s[4c + ligne]) */
		for (c = 0; c < 4; c++)
			for (i = 0; i < 4; i++)
				t[4 * c + i] = k->inv_sbox[s[4 * ((c - i + 4) % 4) + i]];
		for (i = 0; i < 16; i++)
			s[i] = t[i] ^ k->rk[r][i];
		if (r == 0)
			break;
		/* InvMixColumns */
		for (c = 0; c < 4; c++) {
			uint8_t a0 = s[4 * c], a1 = s[4 * c + 1];
			uint8_t a2 = s[4 * c + 2], a3 = s[4 * c + 3];

			s[4 * c]     = gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9);
			s[4 * c + 1] = gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13);
			s[4 * c + 2] = gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11);
			s[4 * c + 3] = gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14);
		}
	}
	memcpy(out, s, 16);
	memset(s, 0, sizeof(s));
	memset(t, 0, sizeof(t));
}

void rtw_wpa_aes128_decrypt_block(const uint8_t key[16], const uint8_t in[16],
				  uint8_t out[16])
{
	struct aes128_key k;

	aes128_setkey(&k, key);
	aes128_decrypt(&k, in, out);
	memset(&k, 0, sizeof(k));
}

/* RFC 3394 : in = (n + 1) blocs de 8 octets, out = n blocs. 0 si correct. */
int rtw_wpa_aes_unwrap(const uint8_t *kek, size_t n, const uint8_t *in,
		       uint8_t *out)
{
	struct aes128_key ctx;
	uint8_t a[8], b[16];
	size_t i;
	int j;

	if (n == 0)
		return -1;
	aes128_setkey(&ctx, kek);

	memcpy(a, in, 8);
	memcpy(out, in + 8, 8 * n);

	for (j = 5; j >= 0; j--) {
		for (i = n; i >= 1; i--) {
			uint64_t t = (uint64_t)n * (uint64_t)j + i;
			int k;

			memcpy(b, a, 8);
			for (k = 7; k >= 0 && t != 0; k--) {
				b[k] ^= (uint8_t)(t & 0xff);
				t >>= 8;
			}
			memcpy(b + 8, out + (i - 1) * 8, 8);
			aes128_decrypt(&ctx, b, b);
			memcpy(a, b, 8);
			memcpy(out + (i - 1) * 8, b + 8, 8);
		}
	}

	memset(&ctx, 0, sizeof(ctx));
	memset(b, 0, sizeof(b));
	for (i = 0; i < 8; i++) {
		if (a[i] != 0xa6)
			return -1;
	}
	return 0;
}
