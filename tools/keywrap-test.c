/* Host test of tools/bt-probe/s8_keywrap.h against RFC 3394 section 4.6 (256-bit key, 256-bit data). Build: cc keywrap-test.c -lcrypto */
#include <stdio.h>
#include <string.h>
#include <openssl/aes.h>
#include "bt-probe/s8_keywrap.h"

static void enc(void *c, const uint8_t in[16], uint8_t out[16]) { AES_encrypt(in, out, (AES_KEY *)c); }
static void dec(void *c, const uint8_t in[16], uint8_t out[16]) { AES_decrypt(in, out, (AES_KEY *)c); }

static int fails, checks;
static void check(int ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL %s\n", what); } }

int main(void)
{
	static const uint8_t want[40] = {
		0x28, 0xc9, 0xf4, 0x04, 0xc4, 0xb8, 0x10, 0xf4, 0xcb, 0xcc, 0xb3, 0x5c, 0xfb, 0x87, 0xf8, 0x26, 0x3f, 0x57, 0x86, 0xe2,
		0xd8, 0x0e, 0xd3, 0x26, 0xcb, 0xc7, 0xf0, 0xe7, 0x1a, 0x99, 0xf4, 0x3b, 0xfb, 0x98, 0x8b, 0x9b, 0x7a, 0x02, 0xdd, 0x21,
	};
	uint8_t kek[32], plain[32], out[40], back[32];
	AES_KEY e, d;
	int i;

	for (i = 0; i < 32; i++) {
		kek[i] = (uint8_t)i;
		plain[i] = i < 16 ? (uint8_t)(i * 0x11) : (uint8_t)(i - 16);
	}
	AES_set_encrypt_key(kek, 256, &e);
	AES_set_decrypt_key(kek, 256, &d);
	check(s8_kw_wrap(enc, &e, plain, 32, out) == 0, "wrap returns 0");
	check(memcmp(out, want, 40) == 0, "wrap matches RFC 3394 4.6");
	check(s8_kw_unwrap(dec, &d, want, 40, back) == 0, "unwrap returns 0");
	check(memcmp(back, plain, 32) == 0, "unwrap gives the data back");
	out[5] ^= 1;
	check(s8_kw_unwrap(dec, &d, out, 40, back) == -2, "damaged input is refused");
	for (i = 0; i < 32; i++) {
		check(back[i] == 0, "refused output is cleared");
	}
	check(s8_kw_wrap(enc, &e, plain, 12, out) == -1, "bad wrap length");
	check(s8_kw_unwrap(dec, &d, want, 16, back) == -1, "bad unwrap length");
	printf("%d checks, %d failed\n", checks, fails);
	return fails != 0;
}
