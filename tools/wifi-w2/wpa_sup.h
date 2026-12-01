/* SPDX-License-Identifier: GPL-2.0-only
 *
 * The WPA2-PSK 4-way handshake, supplicant side (IEEE 802.11i, key descriptor version 2 = AES-CCMP + HMAC-SHA1-128), freestanding: it only turns
 * EAPOL-Key frames into EAPOL-Key frames. Transmit and key installation are the caller's job. Needs wpa_crypto.h first.
 * Verified on the host against a simulated authenticator (tools/wpa-sup-test.c).
 *
 * EAPOL-Key frame (all multi-byte fields big endian): version(1) type(1)=3 length(2) | descriptor(1)=2 keyinfo(2) keylen(2) replay(8) nonce(32)
 * iv(16) rsc(8) id(8) mic(16) keydatalen(2) keydata... : the fixed part is 99 bytes, the MIC field is at byte 81.
 */
#ifndef WPA_SUP_H
#define WPA_SUP_H

#include "wpa_crypto.h"

#define WPA_KEYINFO_VER2	0x0002u
#define WPA_KEYINFO_PAIRWISE	0x0008u
#define WPA_KEYINFO_INSTALL	0x0040u
#define WPA_KEYINFO_ACK		0x0080u
#define WPA_KEYINFO_MIC		0x0100u
#define WPA_KEYINFO_SECURE	0x0200u
#define WPA_KEYINFO_ENCRYPTED	0x1000u
#define WPA_EAPOL_HDR		99u
#define WPA_MIC_OFF		81u

struct wpa_sup {
	uint8_t pmk[32];
	uint8_t aa[6], spa[6];		/* authenticator (AP) and supplicant (our) MAC */
	uint8_t anonce[32], snonce[32];
	uint8_t ptk[48];		/* KCK 0..15, KEK 16..31, TK 32..47 */
	uint8_t replay[8];		/* replay counter of the last accepted message from the AP */
	int have_ptk;
};

static inline int wpa_lt(const uint8_t *a, const uint8_t *b, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		if (a[i] != b[i])
			return a[i] < b[i];
	return 0;
}

static inline uint32_t wpa_be16(const uint8_t *p) { return ((uint32_t)p[0] << 8) | p[1]; }

/* PTK = PRF-384(PMK, "Pairwise key expansion", min(AA,SPA) | max(AA,SPA) | min(ANonce,SNonce) | max(ANonce,SNonce)) */
static void wpa_sup_ptk(struct wpa_sup *s)
{
	uint8_t d[76];
	const uint8_t *lo = wpa_lt(s->aa, s->spa, 6) ? s->aa : s->spa, *hi = lo == s->aa ? s->spa : s->aa;
	const uint8_t *nlo = wpa_lt(s->anonce, s->snonce, 32) ? s->anonce : s->snonce, *nhi = nlo == s->anonce ? s->snonce : s->anonce;

	for (int i = 0; i < 6; i++) { d[i] = lo[i]; d[6 + i] = hi[i]; }
	for (int i = 0; i < 32; i++) { d[12 + i] = nlo[i]; d[44 + i] = nhi[i]; }
	wpa_prf(s->pmk, 32, "Pairwise key expansion", d, 76, s->ptk, 48);
	s->have_ptk = 1;
}

/* fill the common part of a supplicant EAPOL-Key frame; returns its total length (4 + 95 + keydatalen) */
static uint32_t wpa_sup_frame(uint8_t *o, uint8_t version, uint32_t keyinfo, const uint8_t keylen[2], const uint8_t replay[8], const uint8_t nonce[32],
			      const uint8_t *keydata, uint32_t kdlen)
{
	uint32_t body = 95 + kdlen, i;

	for (i = 0; i < 4 + body; i++)
		o[i] = 0;
	o[0] = version;
	o[1] = 3;
	o[2] = (uint8_t)(body >> 8);
	o[3] = (uint8_t)body;
	o[4] = 2;			/* RSN key descriptor */
	o[5] = (uint8_t)(keyinfo >> 8);
	o[6] = (uint8_t)keyinfo;
	o[7] = keylen[0];
	o[8] = keylen[1];
	for (i = 0; i < 8; i++)
		o[9 + i] = replay[i];
	for (i = 0; i < 32; i++)
		o[17 + i] = nonce[i];
	o[97] = (uint8_t)(kdlen >> 8);
	o[98] = (uint8_t)kdlen;
	for (i = 0; i < kdlen; i++)
		o[99 + i] = keydata[i];
	return 4 + body;
}

static void wpa_sup_mic(const struct wpa_sup *s, uint8_t *f, uint32_t len)
{
	uint8_t h[20];

	for (int i = 0; i < 16; i++)
		f[WPA_MIC_OFF + i] = 0;
	wpa_hmac_sha1(s->ptk, 16, f, len, 0, 0, 0, 0, h);
	for (int i = 0; i < 16; i++)
		f[WPA_MIC_OFF + i] = h[i];
}

/*
 * Message 1 from the AP (f, len) -> message 2 (out, *outlen). snonce = 32 fresh random bytes; rsnie = our RSN IE exactly as sent in the association
 * request (the AP compares it). Returns 0 on success, <0 when the frame is not a message 1.
 */
static int wpa_sup_m1(struct wpa_sup *s, const uint8_t *f, uint32_t len, const uint8_t snonce[32], const uint8_t *rsnie, uint32_t rsnlen,
		      uint8_t *out, uint32_t *outlen)
{
	uint32_t ki;

	if (len < WPA_EAPOL_HDR || f[1] != 3 || f[4] != 2)
		return -1;
	ki = wpa_be16(f + 5);
	if ((ki & 0x1fff) != (WPA_KEYINFO_VER2 | WPA_KEYINFO_PAIRWISE | WPA_KEYINFO_ACK))
		return -2;
	for (int i = 0; i < 32; i++) {
		s->anonce[i] = f[17 + i];
		s->snonce[i] = snonce[i];
	}
	for (int i = 0; i < 8; i++)
		s->replay[i] = f[9 + i];
	wpa_sup_ptk(s);
	{
		static const uint8_t zero2[2] = { 0, 0 };	/* wpa_supplicant sends key length 0 in message 2 for RSN */

		*outlen = wpa_sup_frame(out, f[0], WPA_KEYINFO_VER2 | WPA_KEYINFO_PAIRWISE | WPA_KEYINFO_MIC, zero2, f + 9, s->snonce, rsnie, rsnlen);
	}
	wpa_sup_mic(s, out, *outlen);
	return 0;
}

/*
 * Message 3 from the AP -> message 4 and the group key. Checks: key info, replay counter strictly greater than message 1's, same ANonce, MIC. Then the key data
 * is unwrapped with the KEK and the GTK key data encapsulation (dd len 00-0f-ac 01 keyid/tx rsvd gtk...) is parsed. gtk (up to 32 bytes), *gtklen, *gtkid.
 * Returns 0 on success, <0 on any failure (nothing must be installed then).
 */
static int wpa_sup_m3(struct wpa_sup *s, const uint8_t *f, uint32_t len, uint8_t *out, uint32_t *outlen, uint8_t *gtk, uint32_t *gtklen, uint32_t *gtkid)
{
	uint8_t copy[256], h[20], kd[256];
	uint32_t ki, kdl, i, pos;
	static const uint8_t zero2[2] = { 0, 0 };
	static const uint8_t zero32[32] = { 0 };
	uint8_t keylen[2];

	if (!s->have_ptk || len < WPA_EAPOL_HDR || len > sizeof(copy) || f[1] != 3 || f[4] != 2)
		return -1;
	ki = wpa_be16(f + 5);
	if ((ki & 0x1fff) != (WPA_KEYINFO_VER2 | WPA_KEYINFO_PAIRWISE | WPA_KEYINFO_INSTALL | WPA_KEYINFO_ACK | WPA_KEYINFO_MIC | WPA_KEYINFO_SECURE |
			      WPA_KEYINFO_ENCRYPTED))
		return -2;
	for (i = 0; i < 8; i++) {	/* replay counter must be larger than the one of message 1 */
		if (f[9 + i] != s->replay[i]) {
			if (f[9 + i] < s->replay[i])
				return -3;
			break;
		}
		if (i == 7)
			return -3;
	}
	for (i = 0; i < 32; i++)
		if (f[17 + i] != s->anonce[i])
			return -4;
	for (i = 0; i < len; i++)
		copy[i] = f[i];
	for (i = 0; i < 16; i++)
		copy[WPA_MIC_OFF + i] = 0;
	wpa_hmac_sha1(s->ptk, 16, copy, len, 0, 0, 0, 0, h);
	for (i = 0; i < 16; i++)
		if (h[i] != f[WPA_MIC_OFF + i])
			return -5;
	kdl = wpa_be16(f + 97);
	if (kdl < 24 || (kdl & 7) || WPA_EAPOL_HDR + kdl > len || kdl - 8 > sizeof(kd))
		return -6;
	if (wpa_aes_unwrap(s->ptk + 16, f + 99, (kdl - 8) / 8, kd))
		return -7;
	*gtklen = 0;
	for (pos = 0; pos + 2 <= kdl - 8;) {
		uint32_t t = kd[pos], l = kd[pos + 1];

		if (t == 0xdd && l == 0)
			break;			/* padding */
		if (pos + 2 + l > kdl - 8)
			return -8;
		if (t == 0xdd && l >= 6 && kd[pos + 2] == 0x00 && kd[pos + 3] == 0x0f && kd[pos + 4] == 0xac && kd[pos + 5] == 0x01) {
			uint32_t g = l - 6;

			if (g > 32)
				return -9;
			*gtkid = kd[pos + 6] & 3;
			for (i = 0; i < g; i++)
				gtk[i] = kd[pos + 8 + i];
			*gtklen = g;
		}
		pos += 2 + l;
	}
	if (!*gtklen)
		return -10;
	keylen[0] = 0;
	keylen[1] = 0;
	for (i = 0; i < 8; i++)
		s->replay[i] = f[9 + i];
	*outlen = wpa_sup_frame(out, f[0], WPA_KEYINFO_VER2 | WPA_KEYINFO_PAIRWISE | WPA_KEYINFO_MIC | WPA_KEYINFO_SECURE, keylen, f + 9, zero32, zero2, 0);
	wpa_sup_mic(s, out, *outlen);
	return 0;
}

#endif
