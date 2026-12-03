/* SPDX-License-Identifier: GPL-2.0-only
 *
 * AES key wrap (RFC 3394) over a caller-supplied single-block cipher. Used by the AppleKeyStore stand-in (kernel: iokit/Kernel/arm/s8_keywrap.h) for
 * aks_wrap_key / aks_unwrap_key; host test: tools/keywrap-test.c.
 */
#ifndef S8_KEYWRAP_H
#define S8_KEYWRAP_H

#include <stdint.h>
#include <stddef.h>

#define S8_KW_MAX_PLAIN 128     /* bytes of key material, a multiple of 8 */

typedef void (*s8_kw_block)(void *ctx, const uint8_t in[16], uint8_t out[16]);

static const uint8_t s8_kw_iv[8] = { 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6 };

/* out takes len + 8 bytes. Returns 0, or -1 for a bad length. */
static inline int
s8_kw_wrap(s8_kw_block encrypt, void *ctx, const uint8_t *in, size_t len, uint8_t *out)
{
	uint8_t a[8], b[16], c[16];
	size_t n = len / 8, i, k;
	unsigned int j;

	if (len < 16 || len > S8_KW_MAX_PLAIN || (len & 7) != 0) {
		return -1;
	}
	for (k = 0; k < 8; k++) {
		a[k] = s8_kw_iv[k];
	}
	for (k = 0; k < len; k++) {
		out[8 + k] = in[k];
	}
	for (j = 0; j < 6; j++) {
		for (i = 1; i <= n; i++) {
			uint64_t t = (uint64_t)n * j + i;

			for (k = 0; k < 8; k++) {
				b[k] = a[k];
				b[8 + k] = out[8 * i + k];
			}
			encrypt(ctx, b, c);
			for (k = 0; k < 8; k++) {
				a[k] = c[k] ^ (uint8_t)(t >> (56 - 8 * k));
				out[8 * i + k] = c[8 + k];
			}
		}
	}
	for (k = 0; k < 8; k++) {
		out[k] = a[k];
	}
	return 0;
}

/* in holds len bytes (plain length + 8); out takes len - 8 bytes. Returns 0, -1 for a bad length, -2 when the integrity check fails (out is cleared). */
static inline int
s8_kw_unwrap(s8_kw_block decrypt, void *ctx, const uint8_t *in, size_t len, uint8_t *out)
{
	uint8_t a[8], b[16], c[16], bad = 0;
	size_t n, i, k;
	int j;

	if (len < 24 || len > S8_KW_MAX_PLAIN + 8 || (len & 7) != 0) {
		return -1;
	}
	n = len / 8 - 1;
	for (k = 0; k < 8; k++) {
		a[k] = in[k];
	}
	for (k = 0; k < 8 * n; k++) {
		out[k] = in[8 + k];
	}
	for (j = 5; j >= 0; j--) {
		for (i = n; i >= 1; i--) {
			uint64_t t = (uint64_t)n * (unsigned int)j + i;

			for (k = 0; k < 8; k++) {
				b[k] = a[k] ^ (uint8_t)(t >> (56 - 8 * k));
				b[8 + k] = out[8 * (i - 1) + k];
			}
			decrypt(ctx, b, c);
			for (k = 0; k < 8; k++) {
				a[k] = c[k];
				out[8 * (i - 1) + k] = c[8 + k];
			}
		}
	}
	for (k = 0; k < 8; k++) {
		bad |= a[k] ^ s8_kw_iv[k];
	}
	if (bad) {
		for (k = 0; k < 8 * n; k++) {
			out[k] = 0;
		}
		return -2;
	}
	return 0;
}

#endif
