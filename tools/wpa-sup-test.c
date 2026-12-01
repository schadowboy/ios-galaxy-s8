/* Host test of tools/wifi-w2/wpa_sup.h against a simulated authenticator: message 1 -> our message 2 (MIC checked with an independently derived PTK), then a
 * message 3 with an AES-wrapped GTK -> our message 4 and the recovered GTK; plus bad-MIC, bad-replay and wrong-key rejections.
 * Build: gcc -O2 -Wall -Wextra -Werror -o wpa-sup-test wpa-sup-test.c */
#include <stdio.h>
#include <string.h>
#include "wifi-w2/wpa_sup.h"

static int bad;

static void expect(const char *name, int cond)
{
	printf("%s %s\n", cond ? "ok  " : "FAIL", name);
	bad += !cond;
}

/* AES-128 encryption (test only; the supplicant needs decryption): the authenticator side wraps the GTK */
static void aes_enc(const struct wpa_aes *a, const uint8_t in[16], uint8_t out[16])
{
	uint8_t s[16], t[16];

	for (int i = 0; i < 16; i++)
		s[i] = (uint8_t)(in[i] ^ a->rk[i]);
	for (int round = 1; round <= 10; round++) {
		for (int i = 0; i < 16; i++)
			s[i] = a->sbox[s[i]];
		for (int c = 0; c < 4; c++)
			for (int r = 0; r < 4; r++)
				t[c * 4 + r] = s[((c + r) % 4) * 4 + r];
		if (round < 10) {
			for (int c = 0; c < 4; c++) {
				uint8_t b0 = t[c * 4], b1 = t[c * 4 + 1], b2 = t[c * 4 + 2], b3 = t[c * 4 + 3];

				s[c * 4] = (uint8_t)(wpa_gmul(b0, 2) ^ wpa_gmul(b1, 3) ^ b2 ^ b3);
				s[c * 4 + 1] = (uint8_t)(b0 ^ wpa_gmul(b1, 2) ^ wpa_gmul(b2, 3) ^ b3);
				s[c * 4 + 2] = (uint8_t)(b0 ^ b1 ^ wpa_gmul(b2, 2) ^ wpa_gmul(b3, 3));
				s[c * 4 + 3] = (uint8_t)(wpa_gmul(b0, 3) ^ b1 ^ b2 ^ wpa_gmul(b3, 2));
			}
		} else {
			for (int i = 0; i < 16; i++)
				s[i] = t[i];
		}
		for (int i = 0; i < 16; i++)
			s[i] ^= a->rk[round * 16 + i];
	}
	for (int i = 0; i < 16; i++)
		out[i] = s[i];
}

static void aes_wrap(const uint8_t kek[16], const uint8_t *in, uint32_t n, uint8_t *out)	/* RFC 3394 */
{
	struct wpa_aes a;
	uint8_t A[8], B[16];

	a.ready = 0;
	wpa_aes_setkey(&a, kek);
	memset(A, 0xa6, 8);
	memcpy(out + 8, in, 8 * n);
	for (uint32_t j = 0; j < 6; j++)
		for (uint32_t i = 1; i <= n; i++) {
			uint32_t t = n * j + i;

			memcpy(B, A, 8);
			memcpy(B + 8, out + 8 * i, 8);
			aes_enc(&a, B, B);
			memcpy(A, B, 8);
			A[7] ^= (uint8_t)t;
			A[6] ^= (uint8_t)(t >> 8);
			memcpy(out + 8 * i, B + 8, 8);
		}
	memcpy(out, A, 8);
}

int main(void)
{
	static const uint8_t ssid[] = "TestSsid", psk[] = "correct horse battery";
	static const uint8_t aa[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 }, spa[6] = { 0x04, 0xd6, 0xaa, 0x49, 0x74, 0x0d };
	static const uint8_t rsn[22] = { 0x30, 0x14, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 0, 0 };
	struct wpa_sup s;
	uint8_t pmk[32], anonce[32], snonce[32], m1[99], m2[256], m3[256], m4[256], ptk[48], h[20], mic[16], d[76], gtk[16], got[32];
	uint32_t m2len, m4len, gl, gid, kdl;

	memset(&s, 0, sizeof(s));
	wpa_pbkdf2_sha1(psk, sizeof(psk) - 1, ssid, sizeof(ssid) - 1, 4096, pmk, 32);
	memcpy(s.pmk, pmk, 32);
	memcpy(s.aa, aa, 6);
	memcpy(s.spa, spa, 6);
	for (int i = 0; i < 32; i++) {
		anonce[i] = (uint8_t)(0x40 + 3 * i);
		snonce[i] = (uint8_t)(0xa0 ^ (i * 11));
	}
	for (int i = 0; i < 16; i++)
		gtk[i] = (uint8_t)(0x77 + i);

	/* message 1 as seen on the phone: 02 03 005f | 02 008a 0010 | replay 1 | anonce | zeros */
	memset(m1, 0, sizeof(m1));
	m1[0] = 2; m1[1] = 3; m1[2] = 0; m1[3] = 0x5f; m1[4] = 2; m1[5] = 0x00; m1[6] = 0x8a; m1[8] = 0x10; m1[16] = 1;
	memcpy(m1 + 17, anonce, 32);
	expect("message 1 accepted", wpa_sup_m1(&s, m1, sizeof(m1), snonce, rsn, sizeof(rsn), m2, &m2len) == 0);
	expect("message 2 length = 99 + RSN IE", m2len == 99 + sizeof(rsn));
	expect("message 2 key info 0x010a", m2[5] == 0x01 && m2[6] == 0x0a);
	expect("message 2 echoes the replay counter", m2[16] == 1);
	expect("message 2 carries our nonce", memcmp(m2 + 17, snonce, 32) == 0);
	expect("message 2 carries the RSN IE", memcmp(m2 + 99, rsn, sizeof(rsn)) == 0);

	/* the authenticator derives the PTK on its own (min/max ordering written out separately) and checks the MIC of message 2 */
	{
		const uint8_t *amin = memcmp(aa, spa, 6) < 0 ? aa : spa, *amax = amin == aa ? spa : aa;
		const uint8_t *nmin = memcmp(anonce, snonce, 32) < 0 ? anonce : snonce, *nmax = nmin == anonce ? snonce : anonce;

		memcpy(d, amin, 6); memcpy(d + 6, amax, 6); memcpy(d + 12, nmin, 32); memcpy(d + 44, nmax, 32);
		wpa_prf(pmk, 32, "Pairwise key expansion", d, 76, ptk, 48);
		memcpy(mic, m2 + WPA_MIC_OFF, 16);
		memset(m2 + WPA_MIC_OFF, 0, 16);
		wpa_hmac_sha1(ptk, 16, m2, m2len, 0, 0, 0, 0, h);
		expect("message 2 MIC verifies with the independently derived KCK", memcmp(mic, h, 16) == 0);
		expect("the supplicant's PTK equals the authenticator's", memcmp(s.ptk, ptk, 48) == 0);
		memcpy(m2 + WPA_MIC_OFF, mic, 16);
	}

	/* message 3: replay counter 2, key info 0x13ca, key data = RSN IE + GTK KDE + padding, wrapped with the KEK */
	{
		uint8_t kd[64], wrapped[72];
		uint32_t n = 0;

		memcpy(kd, rsn, sizeof(rsn)); n = sizeof(rsn);
		kd[n++] = 0xdd; kd[n++] = 22; kd[n++] = 0x00; kd[n++] = 0x0f; kd[n++] = 0xac; kd[n++] = 0x01; kd[n++] = 0x01; kd[n++] = 0x00;
		memcpy(kd + n, gtk, 16); n += 16;
		kd[n++] = 0xdd;
		while (n & 7)
			kd[n++] = 0;
		aes_wrap(ptk + 16, kd, n / 8, wrapped);
		kdl = n + 8;
		memset(m3, 0, sizeof(m3));
		m3[0] = 2; m3[1] = 3; m3[2] = (uint8_t)((95 + kdl) >> 8); m3[3] = (uint8_t)(95 + kdl); m3[4] = 2; m3[5] = 0x13; m3[6] = 0xca; m3[8] = 0x10; m3[16] = 2;
		memcpy(m3 + 17, anonce, 32);
		m3[97] = (uint8_t)(kdl >> 8); m3[98] = (uint8_t)kdl;
		memcpy(m3 + 99, wrapped, kdl);
		memset(m3 + WPA_MIC_OFF, 0, 16);
		wpa_hmac_sha1(ptk, 16, m3, 99 + kdl, 0, 0, 0, 0, h);
		memcpy(m3 + WPA_MIC_OFF, h, 16);
	}
	{
		struct wpa_sup t = s;
		uint8_t m3bad[256];

		memcpy(m3bad, m3, 99 + kdl);
		m3bad[WPA_MIC_OFF + 3] ^= 1;
		expect("message 3 with a wrong MIC is rejected", wpa_sup_m3(&t, m3bad, 99 + kdl, m4, &m4len, got, &gl, &gid) < 0);
		memcpy(m3bad, m3, 99 + kdl);
		m3bad[16] = 1;
		expect("message 3 with a replayed counter is rejected", wpa_sup_m3(&t, m3bad, 99 + kdl, m4, &m4len, got, &gl, &gid) < 0);
		memcpy(m3bad, m3, 99 + kdl);
		m3bad[20] ^= 1;
		expect("message 3 with a different ANonce is rejected", wpa_sup_m3(&t, m3bad, 99 + kdl, m4, &m4len, got, &gl, &gid) < 0);
	}
	expect("message 3 accepted", wpa_sup_m3(&s, m3, 99 + kdl, m4, &m4len, got, &gl, &gid) == 0);
	expect("the GTK is recovered", gl == 16 && memcmp(got, gtk, 16) == 0);
	expect("the GTK key id is 1", gid == 1);
	expect("message 4 length is 99", m4len == 99);
	expect("message 4 key info 0x030a", m4[5] == 0x03 && m4[6] == 0x0a);
	expect("message 4 echoes replay counter 2", m4[16] == 2);
	memcpy(mic, m4 + WPA_MIC_OFF, 16);
	memset(m4 + WPA_MIC_OFF, 0, 16);
	wpa_hmac_sha1(ptk, 16, m4, m4len, 0, 0, 0, 0, h);
	expect("message 4 MIC verifies", memcmp(mic, h, 16) == 0);
	printf(bad ? "RESULT: %d FAILED\n" : "RESULT: ALL OK\n", bad);
	return bad != 0;
}
