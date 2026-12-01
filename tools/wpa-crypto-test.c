/* Host test of tools/wifi-w2/wpa_crypto.h against published vectors. Build: gcc -O2 -Wall -Wextra -Werror -o wpa-crypto-test wpa-crypto-test.c */
#include <stdio.h>
#include <string.h>
#include "wifi-w2/wpa_crypto.h"

static int bad;

static void hex(const uint8_t *p, int n, char *o)
{
	for (int i = 0; i < n; i++)
		sprintf(o + 2 * i, "%02x", p[i]);
}

static void check(const char *name, const uint8_t *got, int n, const char *want)
{
	char h[256];

	hex(got, n, h);
	if (strcmp(h, want)) {
		printf("FAIL %s\n   got  %s\n   want %s\n", name, h, want);
		bad++;
	} else {
		printf("ok   %s\n", name);
	}
}

static void unhex(const char *s, uint8_t *o)
{
	for (; s[0] && s[1]; s += 2)
		sscanf(s, "%2hhx", o++);
}

int main(int argc, char **argv)
{
	struct wpa_sha1 s;
	uint8_t d[64], k[96], pmk[32];

	(void)argv;

	wpa_sha1_init(&s);
	wpa_sha1_update(&s, (const uint8_t *)"abc", 3);
	wpa_sha1_final(&s, d);
	check("SHA-1 abc (FIPS 180)", d, 20, "a9993e364706816aba3e25717850c26c9cd0d89d");

	memset(k, 0x0b, 20);
	wpa_hmac_sha1(k, 20, (const uint8_t *)"Hi There", 8, 0, 0, 0, 0, d);
	check("HMAC-SHA1 RFC 2202 case 1", d, 20, "b617318655057264e28bc0b6fb378c8ef146be00");
	wpa_hmac_sha1((const uint8_t *)"Jefe", 4, (const uint8_t *)"what do ya want ", 16, (const uint8_t *)"for nothing?", 12, 0, 0, d);
	check("HMAC-SHA1 RFC 2202 case 2 (data in two pieces)", d, 20, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79");
	memset(k, 0xaa, 80);
	wpa_hmac_sha1(k, 80, (const uint8_t *)"Test Using Larger Than Block-Size Key - Hash Key First", 54, 0, 0, 0, 0, d);
	check("HMAC-SHA1 RFC 2202 case 6 (key longer than a block)", d, 20, "aa4ae5e15272d00e95705637ce8a3b55ed402112");

	wpa_pbkdf2_sha1((const uint8_t *)"password", 8, (const uint8_t *)"IEEE", 4, 4096, pmk, 32);
	check("PBKDF2 802.11i H.4.1 test 1 (password/IEEE)", pmk, 32, "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e");
	wpa_pbkdf2_sha1((const uint8_t *)"ThisIsAPassword", 15, (const uint8_t *)"ThisIsASSID", 11, 4096, pmk, 32);
	check("PBKDF2 802.11i H.4.1 test 2", pmk, 32, "0dc0d6eb90555ed6419756b9a15ec3e3209b63df707dd508d14581f8982721af");
	wpa_pbkdf2_sha1((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 2, pmk, 20);
	check("PBKDF2 RFC 6070 (2 iterations)", pmk, 20, "ea6c014dc72d6f8ccd1ed92ace1d41f0d8de8957");

	{	/* AES-128: FIPS 197 appendix C.1 */
		struct wpa_aes a;
		uint8_t key[16], ct[16], pt[16];

		a.ready = 0;
		unhex("000102030405060708090a0b0c0d0e0f", key);
		unhex("69c4e0d86a7b0430d8cdb78070b4c55a", ct);
		wpa_aes_setkey(&a, key);
		wpa_aes_decrypt_block(&a, ct, pt);
		check("AES-128 decrypt FIPS 197 C.1", pt, 16, "00112233445566778899aabbccddeeff");
	}
	{	/* RFC 3394 section 4.1: 128 bit KEK, 128 bit key data */
		uint8_t kek[16], wrapped[24], out[16];
		int rc;

		unhex("000102030405060708090a0b0c0d0e0f", kek);
		unhex("1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5", wrapped);
		rc = wpa_aes_unwrap(kek, wrapped, 2, out);
		if (rc) {
			printf("FAIL RFC 3394 unwrap: integrity check failed\n");
			bad++;
		} else {
			check("AES key unwrap RFC 3394 4.1", out, 16, "00112233445566778899aabbccddeeff");
		}
		wrapped[3] ^= 1;	/* a corrupted wrap must be rejected */
		if (wpa_aes_unwrap(kek, wrapped, 2, out) == 0) {
			printf("FAIL RFC 3394: corrupted input accepted\n");
			bad++;
		} else {
			printf("ok   AES key unwrap rejects corrupted input\n");
		}
	}
	if (argc > 1) {	/* print PRF and PBKDF2 outputs for the cross-check against Python's hmac/hashlib (tools/wpa-crypto-cross.py) */
		uint8_t out[64], data[76];

		for (int i = 0; i < 76; i++)
			data[i] = (uint8_t)(i * 7 + 3);
		for (int i = 0; i < 32; i++)
			k[i] = (uint8_t)(i * 5 + 1);
		wpa_prf(k, 32, "Pairwise key expansion", data, 76, out, 48);
		hex(out, 48, (char *)d);
		printf("PRF %s\n", (char *)d);
	}
	printf(bad ? "RESULT: %d FAILED\n" : "RESULT: ALL OK\n", bad);
	return bad != 0;
}
