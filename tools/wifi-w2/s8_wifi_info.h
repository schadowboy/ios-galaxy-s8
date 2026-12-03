/* SPDX-License-Identifier: GPL-2.0-only
 *
 * Item #18: what the kernel Wi-Fi driver (bsd/dev/s8_wifi.c) tells the Apple80211 request interface on en0 (S8WiFiNet.cpp), and the other way
 * round. Installed as iokit/IOKit/network/s8_wifi_info.h (patch 0273); s8_wifi.c includes it by that path.
 */
#ifndef S8_WIFI_INFO_H
#define S8_WIFI_INFO_H

#include <stdint.h>

#define S8WL_SCAN_MAX   48
#define S8WL_IE_MAX     768

struct s8wl_bss {
	uint8_t bssid[6];
	uint8_t ssid_len;
	uint8_t ssid[32];
	uint8_t channel;
	uint8_t nrates;
	uint8_t rates[15];              /* units of 500 kbit/s, bit 7 = basic */
	int16_t rssi, noise;
	uint16_t beacon, cap;
	uint16_t ie_len;
	uint8_t ie[S8WL_IE_MAX];
};

struct s8wl_link {
	int valid;                      /* the firmware says we are associated */
	uint8_t bssid[6];
	int channel;
	int rssi;                       /* dBm */
	int noise;                      /* dBm */
	int rate_mbps;
	uint8_t ssid_len;
	uint8_t ssid[32];
};

#ifdef __cplusplus
extern "C" {
#endif
/* s8_wifi.c */
void s8wl_link_get(struct s8wl_link *out);
void s8wl_scan_request(void);                           /* done is reported by s8net_event(10) */
unsigned s8wl_scan_count(void);
int s8wl_scan_get(unsigned i, struct s8wl_bss *out);    /* 0 = filled */
/*
 * Patch 0279: joining on iOS's request. key_len 0 = open network; cipher 6 = the 32-byte pairwise master key (what IO80211.framework sends for
 * WPA2 PSK), any other cipher with 8..63 bytes = the passphrase. 0 = queued, the data thread does the rest.
 */
int s8wl_join(const uint8_t *ssid, unsigned ssid_len, const uint8_t *key, unsigned key_len, unsigned cipher);
unsigned s8wl_join_result(void);                        /* 0 not ready, 1 joined, 2 failed */
void s8wl_leave(void);
/* S8WiFiNet.cpp */
void s8net_event(unsigned int code);                    /* an APPLE80211_M_ event for en0 */
void s8net_relink(void);                                /* link down and up again: the system starts its address configuration anew */
void s8net_link(int active);                            /* patch 0282: en0's link follows the association; the system configures addresses on "up" */
#ifdef __cplusplus
}
#endif

#endif
