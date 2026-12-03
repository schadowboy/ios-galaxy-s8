/* SPDX-License-Identifier: GPL-2.0-only
 *
 * Item #18, native Wi-Fi: the Apple80211 request interface on the S8 en0. iOS's IO80211.framework (decompiled) opens a datagram socket and, when the
 * registry service refuses a user client, sends its requests as ioctls on the interface (_Apple80211BindToInterfaceWithIOCTL): 0xc02869c9 = get,
 * 0x802869c8 = set, with the structure below. wifid finds the interface by the registry property IO80211InterfaceRole = Infrastructure and the
 * framework by IOInterfaceName. Request numbers: _convertApple80211IOCTLToString; data layouts as published in the itlwm project's apple80211
 * headers. Every request is logged (S8A80211), so that the next ones to answer are known from the phone. Included by S8WiFiNet.cpp.
 */
#include <sys/errno.h>
#include <sys/systm.h>

#define S8A_GET         0xc02869c9UL
#define S8A_SET         0x802869c8UL
#define S8A_VERSION     1

struct s8a_req {
	char name[16];
	int type;
	int val;
	uint32_t len;
	uint32_t pad;
	uint64_t data;          /* user pointer */
};

enum {
	S8A_IOC_SSID = 1, S8A_IOC_CIPHER_KEY = 3, S8A_IOC_CHANNEL = 4, S8A_IOC_CARD_CAPABILITIES = 12, S8A_IOC_STATE = 13, S8A_IOC_OP_MODE = 15,
	S8A_IOC_POWER = 19, S8A_IOC_ASSOCIATE = 20, S8A_IOC_SUPPORTED_CHANNELS = 27, S8A_IOC_DRIVER_VERSION = 43, S8A_IOC_HARDWARE_VERSION = 44,
};

static unsigned s8a_logged;

/* The network name the kernel joined (boot-arg wifissid, %20 for a space). Returns its length. */
static unsigned
s8a_ssid(uint8_t *out)
{
	char raw[100];
	unsigned n = 0;

	if (!PE_parse_boot_arg_str("wifissid", raw, sizeof(raw))) {
		return 0;
	}
	for (const char *p = raw; *p != 0 && n < 32; p++) {
		if (p[0] == '%' && p[1] == '2' && p[2] == '0') {
			out[n++] = ' ';
			p += 2;
		} else {
			out[n++] = (uint8_t)*p;
		}
	}
	return n;
}

/* Fill the reply for a get request into buf (size S8A_BUF). Returns the reply length, 0 if this request is not answered. */
#define S8A_BUF 1600
static unsigned
s8a_get(int type, uint8_t *buf)
{
	uint32_t *w = (uint32_t *)(void *)buf;

	bzero(buf, S8A_BUF);
	w[0] = S8A_VERSION;
	switch (type) {
	case S8A_IOC_SSID:                      /* version, length, 32 bytes */
		w[1] = s8a_ssid(buf + 8);
		return 8 + 32;
	case S8A_IOC_CARD_CAPABILITIES:         /* version, capability bit map */
		buf[4] = 0xeb;                  /* WEP, TKIP, AES-CCM, power management, ... (the map itlwm gives Apple's daemons) */
		buf[5] = 0x7e;
		buf[6] = 0x03;
		return 4 + 11;
	case S8A_IOC_STATE:
		w[1] = 4;                       /* run: the kernel joined before the interface existed */
		return 8;
	case S8A_IOC_OP_MODE:
		w[1] = 1;                       /* station */
		return 8;
	case S8A_IOC_POWER:                     /* version, radios, state of each */
		w[1] = 1;
		w[2] = 1;                       /* on */
		return 8 + 4 * 4;
	case S8A_IOC_SUPPORTED_CHANNELS: {      /* version, count, {version, channel, flags} */
		w[1] = 13;
		for (unsigned i = 0; i < 13; i++) {
			w[2 + 3 * i] = S8A_VERSION;
			w[3 + 3 * i] = i + 1;
			w[4 + 3 * i] = 0x8a;    /* 2.4 GHz, 20 MHz, active scan */
		}
		return 8 + 13 * 12;
	}
	case S8A_IOC_DRIVER_VERSION:
	case S8A_IOC_HARDWARE_VERSION: {        /* version, u16 length, characters */
		const char *s = type == S8A_IOC_DRIVER_VERSION ? "S8 kernel Wi-Fi 1.0" : "BCM4361 B2";
		uint16_t n = (uint16_t)strlen(s);

		memcpy(buf + 4, &n, 2);
		memcpy(buf + 6, s, n);
		return 6 + 256;
	}
	default:
		return 0;
	}
}

static int
s8a_ioctl(unsigned long cmd, void *arg)
{
	struct s8a_req *r = (struct s8a_req *)arg;
	char who[32] = "?";
	int err = EOPNOTSUPP;
	unsigned answered = 0;

	proc_selfname(who, sizeof(who));
	if (cmd == S8A_GET) {
		uint8_t *buf = (uint8_t *)IOMalloc(S8A_BUF);

		if (buf == NULL) {
			return ENOMEM;
		}
		answered = s8a_get(r->type, buf);
		if (answered != 0) {
			unsigned n = answered < r->len ? answered : r->len;

			err = 0;
			if (n != 0 && r->data != 0) {
				err = copyout(buf, (user_addr_t)r->data, n);
			} else {
				r->val = (int)((uint32_t *)(void *)buf)[1];     /* requests without a buffer take the value here */
			}
		}
		IOFree(buf, S8A_BUF);
	} else if (r->type == S8A_IOC_POWER) {
		err = 0;
	}
	if (s8a_logged < 400) {
		uint8_t peek[16] = { 0 };
		unsigned n = r->len < sizeof(peek) ? r->len : (unsigned)sizeof(peek);

		s8a_logged++;
		/* no data of set requests that can carry a passphrase or a key */
		if (cmd == S8A_SET && r->type != S8A_IOC_ASSOCIATE && r->type != S8A_IOC_CIPHER_KEY && r->data != 0 && n != 0 &&
		    copyin((user_addr_t)r->data, peek, n) == 0) {
			printf("S8A80211: %s set type %d val %d len %u -> %d, data %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n", who, r->type,
			    r->val, r->len, err, peek[0], peek[1], peek[2], peek[3], peek[4], peek[5], peek[6], peek[7], peek[8], peek[9], peek[10], peek[11]);
		} else {
			printf("S8A80211: %s %s type %d val %d len %u -> %d\n", who, cmd == S8A_GET ? "get" : "set", r->type, r->val, r->len, err);
		}
	}
	return err;
}
