/* SPDX-License-Identifier: GPL-2.0-only
 *
 * W4: WPA2-PSK join with the firmware's internal supplicant, over the MSGBUF ioctl/event channel of W2a/W3.
 * MUST FOLLOW wifi_w2.c and wifi_w3.c in the same translation unit (uses w2_ioctl, w3_setvar, w3_on_event, w3_post_event ...).
 * Call wifi_w4() after wifi_w3() in the same boot (wifiprobe=11). SSID and passphrase come ONLY from the boot-args
 * 'wifissid=' and 'wifipsk=' (no spaces; never put real values in any file). The passphrase is never printed.
 * Sources for the structures: bcmdhd wlioctl.h (wlc_ssid_t, wsec_pmk_t), wl_cfg80211.c / dhd_linux.c join order,
 * bcmevent.h event numbers. UNTESTED on hardware: compile-checked only.
 */

#define WLC_SET_INFRA		20u
#define WLC_SET_AUTH		22u
#define WLC_SET_SSID		26u
#define WLC_SET_WSEC		134u
#define WLC_SET_WPA_AUTH	165u
#define WLC_SET_WSEC_PMK	268u
#define W4_AES_ENABLED		4u
#define W4_WPA2_AUTH_PSK	0x80u
#define W4_WSEC_PASSPHRASE	1u
#define WLC_E_SET_SSID		0u
#define WLC_E_AUTH		3u
#define WLC_E_DEAUTH_IND	6u
#define WLC_E_ASSOC		7u
#define WLC_E_DISASSOC_IND	12u
#define WLC_E_LINK		16u
#define WLC_E_PSK_SUP		46u
#ifndef W4_JOIN_MS
#define W4_JOIN_MS		15000u
#endif

static uint32_t w4_set_ssid_st = 0xffffffffu, w4_link = 0, w4_psk_st = 0xffffffffu, w4_down = 0;

static int w4_hex(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

/* copy the value of 'key' (e.g. "wifissid=") from the boot line, up to a space; returns its length (0 = absent).
 * A space inside a value is written %20 (any byte as %XX; a literal percent sign as %25): the boot line is split at spaces. */
static uint32_t w4_arg(const char *cl, const char *key, char *dst, uint32_t max)
{
	for (uint32_t i = 0; cl[i]; i++) {
		uint32_t m = 0, n = 0, q;

		if (i && cl[i - 1] != ' ')
			continue;
		while (key[m] && cl[i + m] == key[m])
			m++;
		if (key[m])
			continue;
		q = i + m;
		while (cl[q] && cl[q] != ' ' && n < max - 1) {
			char c = cl[q];

			if (c == '%' && w4_hex(cl[q + 1]) >= 0 && w4_hex(cl[q + 2]) >= 0) {
				c = (char)((w4_hex(cl[q + 1]) << 4) | w4_hex(cl[q + 2]));
				q += 2;
			}
			dst[n++] = c;
			q++;
		}
		dst[n] = 0;
		return n;
	}
	dst[0] = 0;
	return 0;
}

static int w4_set32(uint32_t cmd, const char *label, uint32_t v)
{
	struct w2_resp rs;
	uint8_t a[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
	int rc = w2_ioctl(cmd, label, a, 4, 4, 4, 2500, &rs);

	w3_status(label, rc, &rs);
	return rc == 0 && rs.cmplt && rs.status == 0;
}

/* look at the event BEFORE w3_on_event (that one counts it, logs it and re-posts / clears the buffer) */
static void w4_on_event(uintptr_t d)
{
	uint32_t idx = w2_rd(d + 4) - PKTID_EVT0, et, st, rsn;
	uintptr_t b;

	if (idx < EVT_BUFS) {
		b = W2_DMA_BASE + L_EVENT + (uintptr_t)idx * EVT_SZ;
		et = w3_be32(b + 28);
		st = w3_be32(b + 32);
		rsn = w3_be32(b + 36);
		if (et == WLC_E_SET_SSID) {
			w4_set_ssid_st = st;
			w2_k("W4: EVENT SET_SSID status (0 = joined BSS)", st);
		} else if (et == WLC_E_LINK) {
			w4_link = (uint32_t)(w3_b(b + 27) & 1);	/* wl_event_msg_t.flags BE u16 @ 26, WLC_EVENT_MSG_LINK = 1 */
			w2_k("W4: EVENT LINK flags-bit0|reason", ((uint64_t)w4_link << 32) | rsn);
		} else if (et == WLC_E_PSK_SUP) {
			w4_psk_st = st;
			w2_k("W4: EVENT PSK_SUP status|reason (status 6 = WLC_SUP_KEYED)", ((uint64_t)st << 32) | rsn);
		} else if (et == WLC_E_DEAUTH_IND || et == WLC_E_DISASSOC_IND) {
			w4_down++;
			w2_k("W4: EVENT DEAUTH/DISASSOC type|reason", ((uint64_t)et << 32) | rsn);
		} else if (et == WLC_E_AUTH || et == WLC_E_ASSOC) {
			w2_k("W4: EVENT AUTH/ASSOC type|status", ((uint64_t)et << 32) | st);
		} else if (et == 25u) {	/* WLC_E_EAPOL_MSG: some dongle builds hand the handshake frames up as events, not as rx buffers */
			w2_k("W4: EVENT EAPOL_MSG status|reason", ((uint64_t)st << 32) | rsn);
			w2_k("W4:   its datalen (event_data_len u16 @12 of the D2H item)", w2_rd(d + 12) & 0xffff);
		}
	}
	w3_on_event(d);
}

static void w4_pump(uint32_t ms)
{
	struct w2_ring *cp = &w2_rg[2];
	uint64_t t0 = w2_ticks();
	uintptr_t d;

	while (w2_ms_since(t0) < ms && !(w4_link && w4_psk_st == 6u)) {
		while ((d = w2_d2h_peek(cp)) != 0) {
			uint32_t type = w2_rd(d) & 0xff;

			w2_typecnt[type & 63]++;
			if (type == MT_WL_EVENT)
				w4_on_event(d);
			w2_d2h_done(cp);
		}
		w2_us(20000);
	}
	w2_k("W4: join wait finished after ms", w2_ms_since(t0));
}

/* ---- W5: the receive path. After association the access point starts the WPA2 handshake by sending an EAPOL-Key frame (ethertype 0x888e), so
 * receiving it proves the data path without any transmit code. 32 buffers of 2 KiB behind the CLM copy; posted on H2D ring 1 (MSG_TYPE_RXBUF_POST 0x11,
 * host_rxbuf_post_t 32 bytes: hdr, metadata_buf_len u16 @8, data_buf_len u16 @10, metadata addr @16, data addr @24), completed on D2H ring 4
 * (MSG_TYPE_RX_CMPLT 0x12: request_id @4 = pktid, data_len u16 @20, data_offset u16 @22; the 802.3 frame starts at buffer + data_offset). ---- */
#define W5_RX_BASE	0x8c030000UL
#define W5_RX_BUFS	32u
#define W5_RX_SZ	2048u
#define PKTID_RX0	0x200u
#define MT_RXBUF_POST	0x11
#define MT_RX_CMPLT	0x12

static uint32_t w5_rx_seen, w5_eapol;

static uint32_t w5_resp_word(const struct w2_resp *rs, uint32_t off)
{
	return w2_rd(W2_DMA_BASE + (rs->pktid == PKTID_RESP1 ? L_RESP1 : L_RESP0) + off);
}

static int w5_rx_post_one(uint32_t i)
{
	struct w2_ring *r = &w2_rg[1];
	uintptr_t it = w2_h2d_begin(r, MT_RXBUF_POST), b = W5_RX_BASE + (uintptr_t)i * W5_RX_SZ;

	if (!it)
		return -1;
	w2_wr(it + 4, PKTID_RX0 + i);
	w2_wr(it + 8, W5_RX_SZ << 16);			/* metadata_buf_len = 0 (low u16), data_buf_len = 2048 (high u16) */
	w2_wr(it + 24, (uint32_t)b);
	w2_wr(it + 28, (uint32_t)(b >> 32));
	w2_h2d_commit(r);
	return 0;
}

/* the firmware's own radio counters (iovar "counters", wl_cnt_t): words 1..40 as raw u32 (word index = byte offset / 4; txframe @1, rxframe @16,
 * rxbyte @17, rxerror @18, rxctl @19, rxnobuf @20, rxnondata @21, rxbadds @22, rxbadcm @23, rxfragerr @24, rxrunt @25 ... in wl_cnt_ver_6) */
static void w5_counters(const char *when)
{
	struct w2_resp rs;
	uint32_t i;

	if (w2_iovar("counters", WLC_GET_VAR, 1500, 2500, &rs) != 0 || !rs.cmplt) {
		w2_k("W5: counters iovar failed", (uint32_t)rs.status);
		return;
	}
	w2_k(when, w5_resp_word(&rs, 0));	/* version | length << 16 */
	/* version 30: an xtlv list (id u16, len u16, data); the chip has two radio slices: print every NON-ZERO word of the 1224-byte reply (index << 32 | word) */
	for (i = 1; i < 306; i++) {
		uint32_t w = w5_resp_word(&rs, 4 * i);

		if (w)
			w2_k("W5:   cnt word", ((uint64_t)i << 32) | w);
	}
}

static void w5_rx_poll(void)
{
	struct w2_ring *r = &w2_rg[4];
	uintptr_t d;

	while ((d = w2_d2h_peek(r)) != 0) {
		uint32_t type = w2_rd(d) & 0xff, pktid = w2_rd(d + 4);

		if (type == MT_RX_CMPLT && pktid - PKTID_RX0 < W5_RX_BUFS) {
			uint32_t idx = pktid - PKTID_RX0, w = w2_rd(d + 20), len = w & 0xffff, off = (w >> 16) & 0xffff;
			uintptr_t b = W5_RX_BASE + (uintptr_t)idx * W5_RX_SZ + off;
			uint32_t et = ((uint32_t)w3_b(b + 12) << 8) | w3_b(b + 13);

			w5_rx_seen++;
			if (w5_rx_seen <= 12)
				w2_k("W5: rx frame (length << 32 | ethertype)", ((uint64_t)len << 32) | et);
			if (et == 0x888e)
				w5_eapol++;
			(void)w5_rx_post_one(idx);	/* give the buffer back */
		} else {
			w2_k("W5: other item on the rx completion ring, type", type);
		}
		w2_d2h_done(r);
	}
}

void wifi_w4(void (*kv)(const char *, uint64_t), void (*out)(const char *), void (*flush)(void), const char *cmdline);
void wifi_w4(void (*kv)(const char *, uint64_t), void (*out)(const char *), void (*flush)(void), const char *cmdline)
{
	struct w2_resp rs;
	char ssid[33], psk[65];
	uint8_t one[4] = { 1, 0, 0, 0 }, mask[16], pmk[68], ss[36];
	uint32_t sl, pl, i, cons_from = 0;
	int rc;

	w2_kv = kv;
	w2_out = out;
	w2_flush = flush;
	out("W4: WPA2-PSK join (firmware supplicant)\n");
	if (!w2_ready) {
		out("W4: ABORT: W2a rings not ready\n");
		w2_fl();
		return;
	}
	sl = w4_arg(cmdline, "wifissid=", ssid, sizeof(ssid));
	pl = w4_arg(cmdline, "wifipsk=", psk, sizeof(psk));
	kv("W4: ssid length", sl);
	kv("W4: passphrase length (value never printed)", pl);
	if (!sl || pl < 8 || pl > 63) {
		out("W4: ABORT: need wifissid=<1..32 chars> and wifipsk=<8..63 chars> on the boot line\n");
		w2_fl();
		return;
	}

	/* all event bits on (escan worked with the default mask; join events may be masked) */
	for (i = 0; i < 16; i++)
		mask[i] = 0xff;
	rc = w3_setvar("event_msgs", mask, 16, &rs);
	w3_status("SET event_msgs all", rc, &rs);

	/* order as wl_cfg80211 connect: infra, auth open, wsec AES, sup_wpa 1, wpa_auth WPA2-PSK, pmk passphrase, ssid */
	w4_set32(10u, "WLC_SET_PROMISC 1 (diagnostic: the firmware hands up every frame it receives)", 1);
	w4_set32(WLC_SET_INFRA, "WLC_SET_INFRA 1", 1);
	w4_set32(WLC_SET_AUTH, "WLC_SET_AUTH 0 (open)", 0);
	w4_set32(WLC_SET_WSEC, "WLC_SET_WSEC AES", W4_AES_ENABLED);
	w3_get_text("cap", 256);	/* firmware capability list: does it name the supplicant ('sup')? */
	{
		/* brcmfmac sends this one as a bsscfg iovar: name "bsscfg:sup_wpa", data = u32 bsscfg index (0), u32 value (1) (gl93: the plain
		 * "sup_wpa" gave BCME_UNSUPPORTED and WLC_SET_WSEC_PMK then BCME_BADARG: the PMK needs the firmware supplicant on first) */
		uint8_t bc[8] = { 0, 0, 0, 0, 1, 0, 0, 0 };

		rc = w3_setvar("bsscfg:sup_wpa", bc, 8, &rs);
	}
	(void)one;
	w3_status("SET bsscfg:sup_wpa 0 1", rc, &rs);
	w4_set32(WLC_SET_WPA_AUTH, "WLC_SET_WPA_AUTH WPA2_PSK", W4_WPA2_AUTH_PSK);
	{
		/* Samsung's wl_set_wpa_version: iovar "wpa_auth" per bsscfg (index 0) with WPA2_AUTH_PSK | WPA2_AUTH_UNSPECIFIED = 0x80 | 0x40; the host
		 * supplicant, not the dongle, picks the key management. gl96/gl97 had only 0x80 through the legacy ioctl: the AP's EAPOL frame never came up. */
		/* gl98/gl99: bsscfg:wpa_auth 0xc0 makes the join FAIL (SET_SSID status 1, not associated), also without any mfp change: stay with the
		 * legacy WLC_SET_WPA_AUTH 0x80 above, which associates. */
		w3_get_text("mfp", 8);	/* just log the firmware's management-frame-protection default */
	}

	for (i = 0; i < sizeof(pmk); i++)
		pmk[i] = 0;
	pmk[0] = (uint8_t)pl;			/* wsec_pmk_t: u16 key_len, u16 flags, u8 key[64] */
	pmk[2] = W4_WSEC_PASSPHRASE;
	for (i = 0; i < pl; i++)
		pmk[4 + i] = (uint8_t)psk[i];
	rc = w2_ioctl(WLC_SET_WSEC_PMK, "WLC_SET_WSEC_PMK (passphrase)", pmk, sizeof(pmk), sizeof(pmk), sizeof(pmk), 2500, &rs);
	w3_status("WLC_SET_WSEC_PMK", rc, &rs);
	for (i = 0; i < sizeof(pmk); i++)	/* do not leave the key in the request buffer copy */
		pmk[i] = 0;
	for (i = 0; i < sizeof(psk); i++)
		psk[i] = 0;
	w2_fl();

	{	/* W5: receive buffers first: the AP's first handshake frame follows the association within milliseconds */
		uint32_t posted = 0;

		for (i = 0; i < W5_RX_BUFS; i++)
			if (w5_rx_post_one(i) == 0)
				posted++;
		kv("W5: rx buffers posted", posted);
	}
	if (!w3_ev_posted) {	/* W3 posts the event buffers only when its legacy scan found nothing: without them no join event can ever arrive (gl95) */
		uint32_t evp = 0;

		for (i = 0; i < EVT_BUFS; i++)
			if (w3_post_event(i) == 0)
				evp++;
		w3_ev_posted = evp;
		kv("W4: event buffers posted", evp);
	}
	cons_from = w2_t32(w2_cons + 16);	/* where the firmware console is now: the join's own messages come after this */
	{	/* with a host-side supplicant (the firmware has none) the association request needs the RSN IE from the host: WPA2, group+pairwise CCMP, AKM PSK */
		static const uint8_t rsn[22] = { 0x30, 0x14, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04,
						 0x01, 0x00, 0x00, 0x0f, 0xac, 0x02, 0x00, 0x00 };

		rc = w3_setvar("wpaie", rsn, sizeof(rsn), &rs);
		w3_status("SET wpaie (RSN IE: CCMP, PSK)", rc, &rs);
	}
	for (i = 0; i < sizeof(ss); i++)
		ss[i] = 0;
	ss[0] = (uint8_t)sl;			/* wlc_ssid_t: u32 SSID_len, u8 SSID[32] */
	for (i = 0; i < sl; i++)
		ss[4 + i] = (uint8_t)ssid[i];
	rc = w2_ioctl(WLC_SET_SSID, "WLC_SET_SSID", ss, sizeof(ss), sizeof(ss), sizeof(ss), 5000, &rs);
	w3_status("WLC_SET_SSID (join started)", rc, &rs);
	w2_fl();

	/* events do not arrive in this setup (W3a result bit 6 never set): ask the firmware directly, WLC_GET_BSSID (23) answers 0 only while associated */
	{
		uint32_t t, polls = 0, assoc_at = 0;

		for (t = 0; t < W4_JOIN_MS; t += 500) {
			uint8_t z[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
			struct w2_resp ar;
			int arc;

			w4_pump(500);
			w5_rx_poll();
			arc = w2_ioctl(23u, "WLC_GET_BSSID", z, 8, 8, 8, 1500, &ar);
			polls++;
			if (arc == 0 && ar.cmplt && ar.status == 0) {
				assoc_at = t + 500;
				break;
			}
		}
		kv("W4: association polls", polls);
		kv("W4: associated (WLC_GET_BSSID answered 0), after ms (0 = never)", assoc_at);
		for (t = 0; t < 5000; t += 250) {	/* W5: keep listening (events and rx frames) for the AP's handshake frame */
			w4_pump(250);
			w5_rx_poll();
		}
		for (i = 0; i < 16; i++)	/* every WLC event type seen so far (type << 32 | count) */
			if (w3_evt_cnt[i])
				kv("W4: WLC event type count (type<<32|count)", ((uint64_t)w3_evt_type[i] << 32) | w3_evt_cnt[i]);
		for (i = 0; i < 64; i++)
			if (w2_typecnt[i])
				kv("W4: D2H control message type count (type<<32|count)", ((uint64_t)i << 32) | w2_typecnt[i]);
		w5_counters("W5: firmware radio counters after the join (version | length << 16)");
		kv("W5: rx post ring: our write index", w2_rg[1].wr);
		kv("W5: rx post ring: chip read index (equal = the chip took every buffer)", w2_t16(w2_rg[1].ridx));
		kv("W5: rx complete ring: chip write index", w2_t16(w2_rg[4].widx));
		kv("W5: PCIe2 MAILBOXINT", w2_rd(W2_BAR0 + W2_REG_MBINT));
		kv("W5: rx frames seen", w5_rx_seen);
		kv("W5: of them EAPOL (ethertype 0x888e)", w5_eapol);
		{	/* is the association real? what the firmware itself says (nothing private is printed: no BSSID, SSID text or MAC) */
			uint8_t z[40] = { 0 };
			struct w2_resp r2;

			(void)w2_ioctl(23u, "WLC_GET_BSSID", z, 8, 8, 8, 1500, &r2);
			kv("W5: GET_BSSID status", (uint32_t)r2.status);
			kv("W5: GET_BSSID reply has non-zero bytes", (w5_resp_word(&r2, 0) != 0) || ((w5_resp_word(&r2, 4) & 0xffff) != 0));
			(void)w2_ioctl(25u, "WLC_GET_SSID", z, 36, 36, 36, 1500, &r2);
			kv("W5: GET_SSID status", (uint32_t)r2.status);
			kv("W5: GET_SSID length field (our SSID has 12)", w5_resp_word(&r2, 0));
			(void)w2_ioctl(127u, "WLC_GET_RSSI", z, 4, 4, 4, 1500, &r2);
			kv("W5: GET_RSSI status", (uint32_t)r2.status);
			kv("W5: GET_RSSI (signed dBm, two's complement)", w5_resp_word(&r2, 0));
		}
		w2_console(w2_cons, cons_from, "W4: firmware console during the join: ");
	}
	kv("W4: SET_SSID status (0 ok, ffffffff none)", w4_set_ssid_st);
	kv("W4: LINK up", w4_link);
	kv("W4: PSK_SUP status (6 keyed, ffffffff none)", w4_psk_st);
	kv("W4: deauth/disassoc events", w4_down);
	kv("W4: JOIN OK", w4_set_ssid_st == 0 && w4_link && w4_psk_st == 6u);
	w2_fl();
}
