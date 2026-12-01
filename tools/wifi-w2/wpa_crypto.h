/* SPDX-License-Identifier: GPL-2.0-only
 *
 * The crypto of a WPA2-PSK host supplicant, freestanding (no libc), byte accesses only (the kernel runs with SCTLR_EL1.A set: any unaligned access faults):
 *   SHA-1, HMAC-SHA1, PBKDF2-HMAC-SHA1 (passphrase + SSID -> 32 byte PMK), the 802.11i PRF (PTK = KCK|KEK|TK), AES-128 decryption and
 *   RFC 3394 key unwrap (the GTK in message 3). Verified on the host by tools/wpa-crypto-test.c against published test vectors (IEEE 802.11i
 *   annex H.4, RFC 6070/2202/3394, FIPS 197). Names carry the wpa_ prefix so the file can be pasted into the loader and the kernel unchanged.
 */
#ifndef WPA_CRYPTO_H
#define WPA_CRYPTO_H

#include <stdint.h>

struct wpa_sha1 {
	uint32_t h[5];
	uint8_t buf[64];
	uint32_t blen;
	uint64_t total;
};

static inline uint32_t wpa_rol(uint32_t x, unsigned n) { return (x << n) | (x >> (32 - n)); }

static void wpa_sha1_block(struct wpa_sha1 *s, const uint8_t *p)
{
	uint32_t w[80], a, b, c, d, e, t, i;

	for (i = 0; i < 16; i++)
		w[i] = ((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16) | ((uint32_t)p[4 * i + 2] << 8) | p[4 * i + 3];
	for (; i < 80; i++)
		w[i] = wpa_rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
	a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3]; e = s->h[4];
	for (i = 0; i < 80; i++) {
		uint32_t f, k;

		if (i < 20) { f = (b & c) | (~b & d); k = 0x5a827999u; }
		else if (i < 40) { f = b ^ c ^ d; k = 0x6ed9eba1u; }
		else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdcu; }
		else { f = b ^ c ^ d; k = 0xca62c1d6u; }
		t = wpa_rol(a, 5) + f + e + k + w[i];
		e = d; d = c; c = wpa_rol(b, 30); b = a; a = t;
	}
	s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}

static void wpa_sha1_init(struct wpa_sha1 *s)
{
	s->h[0] = 0x67452301u; s->h[1] = 0xefcdab89u; s->h[2] = 0x98badcfeu; s->h[3] = 0x10325476u; s->h[4] = 0xc3d2e1f0u;
	s->blen = 0;
	s->total = 0;
}

static void wpa_sha1_update(struct wpa_sha1 *s, const uint8_t *d, uint32_t n)
{
	s->total += n;
	while (n) {
		uint32_t c = 64 - s->blen;

		if (c > n)
			c = n;
		for (uint32_t i = 0; i < c; i++)
			s->buf[s->blen + i] = d[i];
		s->blen += c;
		d += c;
		n -= c;
		if (s->blen == 64) {
			wpa_sha1_block(s, s->buf);
			s->blen = 0;
		}
	}
}

static void wpa_sha1_final(struct wpa_sha1 *s, uint8_t out[20])
{
	uint64_t bits = s->total * 8;
	uint8_t pad = 0x80, z = 0, l[8];

	for (int i = 0; i < 8; i++)
		l[i] = (uint8_t)(bits >> (56 - 8 * i));
	wpa_sha1_update(s, &pad, 1);
	while (s->blen != 56)
		wpa_sha1_update(s, &z, 1);
	wpa_sha1_update(s, l, 8);
	for (int i = 0; i < 5; i++) {
		out[4 * i] = (uint8_t)(s->h[i] >> 24);
		out[4 * i + 1] = (uint8_t)(s->h[i] >> 16);
		out[4 * i + 2] = (uint8_t)(s->h[i] >> 8);
		out[4 * i + 3] = (uint8_t)s->h[i];
	}
}

/* HMAC-SHA1 over up to three pieces (the PRF and the EAPOL MIC need prefix + data + suffix without a copy) */
static void wpa_hmac_sha1(const uint8_t *key, uint32_t klen, const uint8_t *d1, uint32_t n1, const uint8_t *d2, uint32_t n2,
			  const uint8_t *d3, uint32_t n3, uint8_t out[20])
{
	struct wpa_sha1 s;
	uint8_t k[64], pad[64], inner[20];
	uint32_t i;

	for (i = 0; i < 64; i++)
		k[i] = 0;
	if (klen > 64) {
		wpa_sha1_init(&s);
		wpa_sha1_update(&s, key, klen);
		wpa_sha1_final(&s, k);
	} else {
		for (i = 0; i < klen; i++)
			k[i] = key[i];
	}
	for (i = 0; i < 64; i++)
		pad[i] = k[i] ^ 0x36;
	wpa_sha1_init(&s);
	wpa_sha1_update(&s, pad, 64);
	if (n1) wpa_sha1_update(&s, d1, n1);
	if (n2) wpa_sha1_update(&s, d2, n2);
	if (n3) wpa_sha1_update(&s, d3, n3);
	wpa_sha1_final(&s, inner);
	for (i = 0; i < 64; i++)
		pad[i] = k[i] ^ 0x5c;
	wpa_sha1_init(&s);
	wpa_sha1_update(&s, pad, 64);
	wpa_sha1_update(&s, inner, 20);
	wpa_sha1_final(&s, out);
}

/* PBKDF2-HMAC-SHA1 (RFC 2898), as 802.11i: pass = passphrase (8..63 chars), salt = SSID, 4096 iterations, 32 bytes out = the PMK */
static void wpa_pbkdf2_sha1(const uint8_t *pass, uint32_t plen, const uint8_t *salt, uint32_t slen, uint32_t iter, uint8_t *out, uint32_t outlen)
{
	uint8_t u[20], t[20], blk[4];
	uint32_t block = 1, done = 0;

	while (done < outlen) {
		blk[0] = (uint8_t)(block >> 24); blk[1] = (uint8_t)(block >> 16); blk[2] = (uint8_t)(block >> 8); blk[3] = (uint8_t)block;
		wpa_hmac_sha1(pass, plen, salt, slen, blk, 4, 0, 0, u);
		for (uint32_t i = 0; i < 20; i++)
			t[i] = u[i];
		for (uint32_t r = 1; r < iter; r++) {
			wpa_hmac_sha1(pass, plen, u, 20, 0, 0, 0, 0, u);
			for (uint32_t i = 0; i < 20; i++)
				t[i] ^= u[i];
		}
		for (uint32_t i = 0; i < 20 && done < outlen; i++)
			out[done++] = t[i];
		block++;
	}
}

/* IEEE 802.11i PRF-n: out = HMAC-SHA1(key, label || 0x00 || data || counter) blocks, truncated to outlen bytes */
static void wpa_prf(const uint8_t *key, uint32_t klen, const char *label, const uint8_t *data, uint32_t dlen, uint8_t *out, uint32_t outlen)
{
	uint8_t h[20], c = 0;
	uint32_t ll = 0, done = 0;

	while (label[ll])
		ll++;
	/* the HMAC input is label | 0 | data | counter: build it in a small buffer (data <= 76 bytes for the PTK: 2 MACs + 2 nonces) */
	while (done < outlen) {
		uint8_t buf[160];
		uint32_t n = 0;

		for (uint32_t i = 0; i < ll; i++)
			buf[n++] = (uint8_t)label[i];
		buf[n++] = 0;
		for (uint32_t i = 0; i < dlen; i++)
			buf[n++] = data[i];
		buf[n++] = c++;
		wpa_hmac_sha1(key, klen, buf, n, 0, 0, 0, 0, h);
		for (uint32_t i = 0; i < 20 && done < outlen; i++)
			out[done++] = h[i];
	}
}

/* ---- AES-128 decryption (FIPS 197 inverse cipher), tables built at first use so there is nothing to mistype ---- */
struct wpa_aes {
	uint8_t sbox[256], inv[256], rk[176];
	int ready;
};

static uint8_t wpa_xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }

static uint8_t wpa_gmul(uint8_t a, uint8_t b)
{
	uint8_t p = 0;

	while (b) {
		if (b & 1)
			p ^= a;
		a = wpa_xtime(a);
		b >>= 1;
	}
	return p;
}

static void wpa_aes_tables(struct wpa_aes *a)
{
	uint8_t p = 1, q = 1;

	do {	/* the standard generator walk: p runs through 3^i, q through its inverse */
		uint8_t x;

		p = (uint8_t)(p ^ (p << 1) ^ ((p & 0x80) ? 0x1b : 0));
		q ^= (uint8_t)(q << 1);
		q ^= (uint8_t)(q << 2);
		q ^= (uint8_t)(q << 4);
		if (q & 0x80)
			q ^= 0x09;
		x = (uint8_t)(q ^ (uint8_t)((q << 1) | (q >> 7)) ^ (uint8_t)((q << 2) | (q >> 6)) ^ (uint8_t)((q << 3) | (q >> 5)) ^
			      (uint8_t)((q << 4) | (q >> 4)) ^ 0x63);
		a->sbox[p] = x;
		a->inv[x] = p;
	} while (p != 1);
	a->sbox[0] = 0x63;
	a->inv[0x63] = 0;
	a->ready = 1;
}

static void wpa_aes_setkey(struct wpa_aes *a, const uint8_t key[16])
{
	static const uint8_t rcon[10] = { 1, 2, 4, 8, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36 };

	if (!a->ready)
		wpa_aes_tables(a);
	for (int i = 0; i < 16; i++)
		a->rk[i] = key[i];
	for (int i = 16, r = 0; i < 176; i += 4) {
		uint8_t t[4] = { a->rk[i - 4], a->rk[i - 3], a->rk[i - 2], a->rk[i - 1] };

		if (i % 16 == 0) {
			uint8_t x = t[0];

			t[0] = (uint8_t)(a->sbox[t[1]] ^ rcon[r++]);
			t[1] = a->sbox[t[2]];
			t[2] = a->sbox[t[3]];
			t[3] = a->sbox[x];
		}
		for (int j = 0; j < 4; j++)
			a->rk[i + j] = (uint8_t)(a->rk[i - 16 + j] ^ t[j]);
	}
}

static void wpa_aes_decrypt_block(const struct wpa_aes *a, const uint8_t in[16], uint8_t out[16])
{
	uint8_t s[16], t[16];

	for (int i = 0; i < 16; i++)
		s[i] = (uint8_t)(in[i] ^ a->rk[160 + i]);
	for (int round = 9; round >= 0; round--) {
		/* InvShiftRows then InvSubBytes */
		for (int c = 0; c < 4; c++)
			for (int r = 0; r < 4; r++)
				t[((c + r) % 4) * 4 + r] = s[c * 4 + r];
		for (int i = 0; i < 16; i++)
			s[i] = a->inv[t[i]];
		for (int i = 0; i < 16; i++)	/* AddRoundKey */
			s[i] ^= a->rk[round * 16 + i];
		if (round) {			/* InvMixColumns (not in the last round) */
			for (int c = 0; c < 4; c++) {
				uint8_t b0 = s[c * 4], b1 = s[c * 4 + 1], b2 = s[c * 4 + 2], b3 = s[c * 4 + 3];

				s[c * 4] = (uint8_t)(wpa_gmul(b0, 14) ^ wpa_gmul(b1, 11) ^ wpa_gmul(b2, 13) ^ wpa_gmul(b3, 9));
				s[c * 4 + 1] = (uint8_t)(wpa_gmul(b0, 9) ^ wpa_gmul(b1, 14) ^ wpa_gmul(b2, 11) ^ wpa_gmul(b3, 13));
				s[c * 4 + 2] = (uint8_t)(wpa_gmul(b0, 13) ^ wpa_gmul(b1, 9) ^ wpa_gmul(b2, 14) ^ wpa_gmul(b3, 11));
				s[c * 4 + 3] = (uint8_t)(wpa_gmul(b0, 11) ^ wpa_gmul(b1, 13) ^ wpa_gmul(b2, 9) ^ wpa_gmul(b3, 14));
			}
		}
	}
	for (int i = 0; i < 16; i++)
		out[i] = s[i];
}

/* RFC 3394 AES key unwrap with the 128-bit KEK: in = (n+1) * 8 bytes, out = n * 8 bytes; returns 0 when the integrity check value is right */
static int wpa_aes_unwrap(const uint8_t kek[16], const uint8_t *in, uint32_t n, uint8_t *out)
{
	struct wpa_aes a;
	uint8_t A[8], B[16];

	a.ready = 0;
	wpa_aes_setkey(&a, kek);
	for (int i = 0; i < 8; i++)
		A[i] = in[i];
	for (uint32_t i = 0; i < 8 * n; i++)
		out[i] = in[8 + i];
	for (int j = 5; j >= 0; j--) {
		for (uint32_t i = n; i >= 1; i--) {
			uint32_t t = (uint32_t)n * (uint32_t)j + i;

			for (int k = 0; k < 8; k++)
				B[k] = A[k];
			B[7] ^= (uint8_t)t;
			B[6] ^= (uint8_t)(t >> 8);
			B[5] ^= (uint8_t)(t >> 16);
			B[4] ^= (uint8_t)(t >> 24);
			for (int k = 0; k < 8; k++)
				B[8 + k] = out[8 * (i - 1) + k];
			wpa_aes_decrypt_block(&a, B, B);
			for (int k = 0; k < 8; k++)
				A[k] = B[k];
			for (int k = 0; k < 8; k++)
				out[8 * (i - 1) + k] = B[8 + k];
		}
	}
	for (int i = 0; i < 8; i++)
		if (A[i] != 0xa6)
			return -1;
	return 0;
}

#endif
