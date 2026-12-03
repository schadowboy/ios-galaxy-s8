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
#include "s8_wifi_info.h"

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
	S8A_IOC_SSID = 1, S8A_IOC_AUTH_TYPE = 2, S8A_IOC_CIPHER_KEY = 3, S8A_IOC_CHANNEL = 4, S8A_IOC_POWERSAVE = 5, S8A_IOC_PROTMODE = 6,
	S8A_IOC_RATE = 8, S8A_IOC_BSSID = 9, S8A_IOC_SCAN_REQ = 10, S8A_IOC_SCAN_RESULT = 11, S8A_IOC_CARD_CAPABILITIES = 12, S8A_IOC_STATE = 13,
	S8A_IOC_PHY_MODE = 14, S8A_IOC_OP_MODE = 15, S8A_IOC_RSSI = 16, S8A_IOC_NOISE = 17, S8A_IOC_INT_MIT = 18, S8A_IOC_POWER = 19,
	S8A_IOC_ASSOCIATE = 20, S8A_IOC_ASSOCIATE_RESULT = 21, S8A_IOC_DISASSOCIATE = 22, S8A_IOC_HOST_AP_MODE = 25, S8A_IOC_SUPPORTED_CHANNELS = 27, S8A_IOC_DRIVER_VERSION = 43,
	S8A_IOC_HARDWARE_VERSION = 44, S8A_IOC_COUNTRY_CODE = 51, S8A_IOC_HW_SUPPORTED_CHANNELS = 254, S8A_IOC_MCS = 57, S8A_IOC_CURRENT_NETWORK = 103, S8A_IOC_DISPLAY_STATE = 365, S8A_IOC_SET_PROPERTY = 383,
};

static unsigned s8a_logged;
static unsigned s8a_scan_next;          /* next network handed out by SCAN_RESULT */
#define S8A_SCAN_RESULT_LEN 1164        /* apple80211_scan_result with 1024 bytes of information elements */

static void
s8a_put16(uint8_t *p, int v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void
s8a_put32(uint8_t *p, uint32_t v)
{
	s8a_put16(p, (int)(v & 0xffff));
	s8a_put16(p + 2, (int)(v >> 16));
}

static uint32_t
s8a_chan_flags(int ch)
{
	return (ch > 14 ? 0x10u : 0x8u) | 0x2u | 0x80u;         /* band, 20 MHz, active scan */
}

/* apple80211_scan_result (published layout, packed) from a scan record */
static unsigned
s8a_scan_result(const struct s8wl_bss *b, uint8_t *o)
{
	bzero(o, S8A_SCAN_RESULT_LEN);
	s8a_put32(o, S8A_VERSION);
	s8a_put32(o + 4, S8A_VERSION);                          /* apple80211_channel */
	s8a_put32(o + 8, b->channel);
	s8a_put32(o + 12, s8a_chan_flags(b->channel));
	s8a_put16(o + 18, b->noise);
	s8a_put16(o + 20, b->rssi - b->noise);
	s8a_put16(o + 22, b->rssi);
	s8a_put16(o + 24, b->beacon);
	s8a_put16(o + 26, b->cap);
	memcpy(o + 28, b->bssid, 6);
	o[34] = b->nrates;
	for (unsigned i = 0; i < b->nrates && i < 15; i++) {
		s8a_put32(o + 36 + 4 * i, (b->rates[i] & 0x7f) / 2);
	}
	o[96] = b->ssid_len;
	memcpy(o + 97, b->ssid, b->ssid_len);
	s8a_put16(o + 138, b->ie_len);
	memcpy(o + 140, b->ie, b->ie_len);
	return S8A_SCAN_RESULT_LEN;
}

/* The network we are on: its scan record if the last scan saw it, otherwise one made from the link data (WPA2-PSK, CCMP). */
static int
s8a_current_bss(struct s8wl_bss *b)
{
	static const uint8_t rsn[] = { 0x30, 0x14, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 0, 0 };
	struct s8wl_link l;

	s8wl_link_get(&l);
	if (!l.valid) {
		return -1;
	}
	for (unsigned i = 0; s8wl_scan_get(i, b) == 0; i++) {
		if (memcmp(b->bssid, l.bssid, 6) == 0) {
			b->rssi = (int16_t)l.rssi;
			return 0;
		}
	}
	bzero(b, sizeof(*b));
	memcpy(b->bssid, l.bssid, 6);
	b->channel = (uint8_t)l.channel;
	b->rssi = (int16_t)l.rssi;
	b->noise = (int16_t)l.noise;
	b->beacon = 100;
	b->cap = 0x0411;
	b->ssid_len = l.ssid_len;
	memcpy(b->ssid, l.ssid, l.ssid_len);
	b->ie_len = sizeof(rsn);
	memcpy(b->ie, rsn, sizeof(rsn));
	return 0;
}

/*
 * Patch 0279: APPLE80211_IOC_ASSOCIATE. Layout of iOS 16.7's 592-byte request, read from _performAssociation: infrastructure mode u16 @4, auth
 * types u16 @6 and @8, network name length u32 @12 and name @16; the key block @56: length u32 @60, cipher u32 @64 (6 = the 32-byte pairwise
 * master key, 10 = passphrase), key bytes @72. The framework then polls ASSOCIATE_RESULT for the outcome.
 */
#define S8A_ASSOC_LEN 592
static int
s8a_associate(const struct s8a_req *r)
{
	uint8_t *d;
	uint32_t sl, kl, cipher;
	int err = EINVAL;

	if (r->data == 0 || r->len < 136 || r->len > 4096) {
		return EINVAL;
	}
	d = (uint8_t *)IOMalloc(S8A_ASSOC_LEN);
	if (d == NULL) {
		return ENOMEM;
	}
	bzero(d, S8A_ASSOC_LEN);
	if (copyin((user_addr_t)r->data, d, r->len < S8A_ASSOC_LEN ? r->len : S8A_ASSOC_LEN) == 0) {
		memcpy(&sl, d + 12, 4);
		memcpy(&kl, d + 60, 4);
		memcpy(&cipher, d + 64, 4);
		printf("S8A80211: join request: len %u, mode %u, auth %u/%u, name length %u, key length %u, cipher %u\n", r->len, d[4] | (d[5] << 8),
		    d[6] | (d[7] << 8), d[8] | (d[9] << 8), sl, kl, cipher);
		if (cipher != 0 && cipher != 6 && (kl < 8 || kl > 63)) {
			for (kl = 0; kl < 63 && d[72 + kl] != 0; kl++) {
			}
		}
		if (sl >= 1 && sl <= 32) {
			err = s8wl_join(d + 16, sl, d + 72, cipher == 0 ? 0 : (kl > 63 ? 0 : kl), cipher) == 0 ? 0 : EINVAL;
		}
	}
	bzero(d, S8A_ASSOC_LEN);
	IOFree(d, S8A_ASSOC_LEN);
	return err;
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
	case S8A_IOC_SSID: {                    /* version, length, 32 bytes */
		struct s8wl_link l;

		s8wl_link_get(&l);
		w[1] = l.valid ? l.ssid_len : 0;
		memcpy(buf + 8, l.ssid, w[1]);
		return 8 + 32;
	}
	case S8A_IOC_ASSOCIATE_RESULT:          /* no buffer: the value is the result (0 not ready, 1 joined, else failed) */
		w[1] = s8wl_join_result();
		return 8;
	case S8A_IOC_CARD_CAPABILITIES:         /* version, capability bit map */
		buf[4] = 0xeb;                  /* WEP, TKIP, AES-CCM, power management, ... (the map itlwm gives Apple's daemons) */
		buf[5] = 0x7e;
		buf[6] = 0x03;
		return 4 + 11;
	case S8A_IOC_STATE: {
		struct s8wl_link l;

		s8wl_link_get(&l);
		w[1] = l.valid ? 4 : 0;         /* run while associated, otherwise initial */
		return 8;
	}
	case S8A_IOC_OP_MODE:
		w[1] = 1;                       /* station */
		return 8;
	case S8A_IOC_POWER:                     /* version, radios, state of each */
		w[1] = 1;
		w[2] = 1;                       /* on */
		return 8 + 4 * 4;
	case S8A_IOC_SUPPORTED_CHANNELS:
	case S8A_IOC_HW_SUPPORTED_CHANNELS: {
		/* version, count, {version, channel, flags}: the same layout for both (patch 0277; read from _Apple80211GetWithIOCTL, request 254) */
		static const uint8_t ch5[] = { 36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 132, 136, 140, 149, 153, 157, 161, 165 };
		unsigned n = 0;

		for (unsigned i = 0; i < 13 + sizeof(ch5); i++, n++) {
			int ch = i < 13 ? (int)i + 1 : ch5[i - 13];

			w[2 + 3 * n] = S8A_VERSION;
			w[3 + 3 * n] = (uint32_t)ch;
			w[4 + 3 * n] = s8a_chan_flags(ch);
		}
		w[1] = n;
		return 8 + n * 12;
	}
	case S8A_IOC_COUNTRY_CODE:                      /* callers pass the three characters alone */
		memcpy(buf, "DE", 3);
		return 3;
	case S8A_IOC_DRIVER_VERSION:
	case S8A_IOC_HARDWARE_VERSION: {        /* version, u16 length, characters */
		const char *s = type == S8A_IOC_DRIVER_VERSION ? "S8 kernel Wi-Fi 1.0" : "BCM4361 B2";
		uint16_t n = (uint16_t)strlen(s);

		memcpy(buf + 4, &n, 2);
		memcpy(buf + 6, s, n);
		return 6 + 256;
	}
	case S8A_IOC_BSSID:
	case S8A_IOC_CHANNEL:
	case S8A_IOC_RSSI:
	case S8A_IOC_NOISE:
	case S8A_IOC_PHY_MODE:
	case S8A_IOC_RATE:
	case S8A_IOC_MCS: {
		struct s8wl_link l;

		s8wl_link_get(&l);
		if (!l.valid) {
			return 0;
		}
		if (type == S8A_IOC_BSSID) {            /* callers pass six bytes: the address alone */
			memcpy(buf, l.bssid, 6);
			return 6;
		}
		if (type == S8A_IOC_CHANNEL) {          /* version, {version, channel, flags} */
			w[1] = S8A_VERSION;
			w[2] = (uint32_t)l.channel;
			w[3] = s8a_chan_flags(l.channel);
			return 16;
		}
		if (type == S8A_IOC_RSSI || type == S8A_IOC_NOISE) {
			int v = type == S8A_IOC_RSSI ? l.rssi : l.noise;

			w[1] = 1;                       /* radios */
			w[2] = 0;                       /* unit: dBm */
			w[3] = (uint32_t)v;             /* per radio [4], then the sum */
			w[7] = (uint32_t)v;
			w[8] = (uint32_t)v;             /* extension [4], then the sum */
			w[12] = (uint32_t)v;
			return 52;
		}
		if (type == S8A_IOC_PHY_MODE) {         /* version, supported, active: a g/n/ac bits 2 4 8 16 128 */
			w[1] = 2 | 4 | 8 | 16 | 128;
			w[2] = l.channel > 14 ? 128 : 16;
			return 12;
		}
		w[1] = type == S8A_IOC_RATE ? (uint32_t)l.rate_mbps : 7;
		return 8;
	}
	case S8A_IOC_AUTH_TYPE:                         /* version, lower (open), upper (WPA2 PSK) */
		w[1] = 1;
		w[2] = 8;
		return 12;
	case S8A_IOC_POWERSAVE:
		w[1] = 0;
		return 8;
	case S8A_IOC_PROTMODE:
		return 12;
	case S8A_IOC_INT_MIT:
		w[1] = 0;
		return 8;
	case S8A_IOC_CURRENT_NETWORK: {
		struct s8wl_bss *b = (struct s8wl_bss *)IOMalloc(sizeof(*b));
		unsigned n = 0;

		if (b != NULL) {
			if (s8a_current_bss(b) == 0) {
				n = s8a_scan_result(b, buf);
			}
			IOFree(b, sizeof(*b));
		}
		return n;
	}
	case S8A_IOC_SCAN_RESULT: {                     /* one network per request until there are no more */
		struct s8wl_bss *b = (struct s8wl_bss *)IOMalloc(sizeof(*b));
		unsigned n = 0;

		if (b != NULL) {
			if (s8wl_scan_get(s8a_scan_next, b) == 0) {
				s8a_scan_next++;
				n = s8a_scan_result(b, buf);
			}
			IOFree(b, sizeof(*b));
		}
		return n;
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
		if (answered == 0 && r->type == S8A_IOC_SCAN_RESULT) {
			err = EIO;                      /* the end of the list */
			s8a_scan_next = 0;
		}
	} else if (r->type == S8A_IOC_SCAN_REQ) {
		s8a_scan_next = 0;
		s8wl_scan_request();
		err = 0;
	} else if (r->type == S8A_IOC_ASSOCIATE) {
		err = s8a_associate(r);
	} else if (r->type == S8A_IOC_DISASSOCIATE) {
		s8wl_leave();
		err = 0;
	} else if (r->type == S8A_IOC_POWER || r->type == S8A_IOC_HOST_AP_MODE || r->type == S8A_IOC_DISPLAY_STATE ||
	    r->type == S8A_IOC_SET_PROPERTY || r->type == S8A_IOC_COUNTRY_CODE) {
		err = 0;
	}
	if (s8a_logged < 6000) {
		uint8_t peek[16] = { 0 };
		unsigned n = r->len < sizeof(peek) ? r->len : (unsigned)sizeof(peek);

		s8a_logged++;
		/* no data of set requests that can carry a passphrase or a key (properties included) */
		if (cmd == S8A_SET && r->type != S8A_IOC_ASSOCIATE && r->type != S8A_IOC_CIPHER_KEY && r->type != S8A_IOC_SET_PROPERTY && r->data != 0 &&
		    n != 0 &&
		    copyin((user_addr_t)r->data, peek, n) == 0) {
			printf("S8A80211: %s set type %d val %d len %u -> %d, data %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n", who, r->type,
			    r->val, r->len, err, peek[0], peek[1], peek[2], peek[3], peek[4], peek[5], peek[6], peek[7], peek[8], peek[9], peek[10], peek[11]);
		} else {
			printf("S8A80211: %s %s type %d val %d len %u -> %d\n", who, cmd == S8A_GET ? "get" : "set", r->type, r->val, r->len, err);
		}
	}
	return err;
}
