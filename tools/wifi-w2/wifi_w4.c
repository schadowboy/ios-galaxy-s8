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

static void w6_on_eapol(uintptr_t b);	/* W6 below: remember the handshake frame the event carries */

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
			/* the EAPOL frame is the event data, after wl_event_msg_t: datalen BE32 @44, data @72; words 0,1 = 01 03 len len | 02 keyinfo(2) keylen(2) */
			w2_k("W4:   EAPOL datalen", w3_be32(b + 44));
			w2_k("W4:   EAPOL words 0,1 (version type length | descriptor keyinfo keylength)", ((uint64_t)w3_be32(b + 72) << 32) | w3_be32(b + 76));
			w6_on_eapol(b);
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
 * (MSG_TYPE_RX_CMPLT 0x12: request_id @4 = pktid, data_len u16 @14, data_offset u16 @16; the 802.3 frame starts at buffer + data_offset). ---- */
#define W5_RX_BASE	0x8c030000UL
#define W5_RX_BUFS	32u
#define W5_RX_SZ	2048u
#define PKTID_RX0	0x200u
#define MT_RXBUF_POST	0x11
#define MT_RX_CMPLT	0x12

static uint32_t w5_rx_seen, w5_eapol;
static uint8_t w7_rx[640];		/* one received IPv4 packet for the DHCP client (W7) */
static uint32_t w7_xid;
static struct dhcp_reply w7_rep, w7_tmp;
static int w7_wait, w7_got, w7_want, w7_ok;	/* w7_wait: a DHCP exchange is running; w7_got: the reply type that arrived; w7_ok: we have a lease */
static void (*w5_sink)(uintptr_t b, uint32_t len);	/* the network interface (kernel only, s8_en0.c): takes every received frame */
static uint32_t w6_tx_posted, w6_tx_done;		/* TX buffers in flight: posted minus completed */
static int w6_quiet;					/* set once the data path runs permanently: no per-packet prints */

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
			/* host_rxbuf_cmpl_t: metadata_len @12, data_len @14, data_offset @16, flags @18 (up to gl105 this read @20 = rx_status) */
			uint32_t idx = pktid - PKTID_RX0, len = w2_rd(d + 12) >> 16, off = w2_rd(d + 16) & 0xffff, et;
			uintptr_t b;

			if (!off)
				off = w2_rxoff;
			if (off > W5_RX_SZ - 64 || len > W5_RX_SZ - off)
				len = off = 0;
			b = W5_RX_BASE + (uintptr_t)idx * W5_RX_SZ + off;
			et = ((uint32_t)w3_b(b + 12) << 8) | w3_b(b + 13);
			w5_rx_seen++;
			if (w5_rx_seen <= 12)
				w2_k("W5: rx frame (offset << 48 | length << 32 | ethertype)", ((uint64_t)off << 48) | ((uint64_t)len << 32) | et);
			if (et == 0x888e)
				w5_eapol++;
			if (et == 0x0800 && w7_wait && len > 14 && len - 14 <= sizeof(w7_rx)) {
				uint32_t i;

				for (i = 0; i < len - 14; i++)
					w7_rx[i] = w3_b(b + 14 + i);
				/* parse into a scratch struct: dhcp_parse clears it first, so a later unrelated packet must not wipe the lease */
				if (dhcp_parse(w7_rx, len - 14, w7_xid, &w7_tmp) == 0 && (w7_tmp.type == w7_want || w7_tmp.type == DHCP_NAK)) {
					for (i = 0; i < sizeof(w7_rep); i++)
						((volatile uint8_t *)&w7_rep)[i] = ((volatile uint8_t *)&w7_tmp)[i];
					w7_got = w7_tmp.type;
				}
			}
			if (w5_sink && len >= 14)
				w5_sink(b, len);
			(void)w5_rx_post_one(idx);	/* give the buffer back */
		} else {
			w2_k("W5: other item on the rx completion ring, type", type);
		}
		w2_d2h_done(r);
	}
}

/* ---- W6: the host supplicant. The dongle has no usable one (sup_wpa unsupported, WSEC_PMK refused: gl93-gl103) but forwards the AP's handshake frames
 * as WLC_E_EAPOL_MSG events (gl102/gl103: message 1, key info 0x008a, 99 bytes, four times). So: a TX flow ring to the AP, message 2 / message 4 from
 * wpa_sup.h (host-tested), WLC_SET_KEY for the pairwise and the group key, WLC_SCB_AUTHORIZE. Layouts: tx_flowring_create_request_t and
 * host_txbuf_post_t of Samsung's bcmmsgbuf.h; wl_wsec_key_t of wlioctl.h (164 bytes). ---- */
#define W6_FLOW_BASE	0x8c050000UL	/* flow ring memory: 64 items of 48 bytes */
#define W6_FLOW_ITEMS	64u
#define W6_FLOW_ILEN	48u
#define W6_TX_BASE	0x8c054000UL	/* 8 transmit buffers of 2 KiB */
#define W6_TX_BUFS	8u
#define W6_WINDOW	0x8000u		/* both areas: 0x8c050000 .. 0x8c058000 */
#define W6_FLOW_ID	2u		/* H2D ring ids 0 and 1 are the common rings, flow rings start at 2 */
#define MT_FLOW_CREATE	0x03
#define MT_FLOW_CMPLT	0x04
#define MT_TX_POST	0x0F

static const uint8_t w6_rsn[22] = { 0x30, 0x14, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04,
				    0x01, 0x00, 0x00, 0x0f, 0xac, 0x02, 0x00, 0x00 };
static struct w2_ring w6_flow;
static struct wpa_sup w6_sup;
static uint8_t w6_mac[6], w6_aa[6], w6_f1[128], w6_f3[256], w6_m2[160];
static uint32_t w6_f1len, w6_f3len, w6_m2len, w6_tx_next, w6_ctr;
static int w6_flow_ok, w6_state, w6_pend1, w6_pend3;	/* state: 0 waiting for message 1, 1 message 2 sent, 2 message 4 sent and the keys installed */

static uint32_t w6_le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

/* an EAPOL_MSG event: copy the frame (event data at +72, length BE32 at +44) and the peer address (+48), remember what it is */
static void w6_on_eapol(uintptr_t b)
{
	uint32_t len = w3_be32(b + 44), i, ki;
	uint8_t tmp[256];

	if (len < 99 || len > sizeof(tmp))
		return;
	for (i = 0; i < len; i++)
		tmp[i] = w3_b(b + 72 + i);
	for (i = 0; i < 6; i++)
		w6_aa[i] = w3_b(b + 48 + i);
	ki = ((uint32_t)tmp[5] << 8) | tmp[6];
	if ((ki & 0x1fff) == 0x008a && len <= sizeof(w6_f1)) {		/* message 1 */
		for (i = 0; i < len; i++)
			w6_f1[i] = tmp[i];
		w6_f1len = len;
		w6_pend1 = 1;
	} else if ((ki & 0x1fff) == 0x13ca) {				/* message 3 */
		for (i = 0; i < len; i++)
			w6_f3[i] = tmp[i];
		w6_f3len = len;
		w6_pend3 = 1;
	}
}

static void w6_snonce(uint8_t sn[32])
{
	uint64_t t[3];
	uint8_t h[20], h2[20];
	uint32_t i;

	t[0] = w2_ticks();
	t[1] = w2_ticks() * 3 + 1;
	t[2] = ++w6_ctr;
	wpa_hmac_sha1(w6_sup.pmk, 32, (const uint8_t *)t, sizeof(t), w6_mac, 6, 0, 0, h);
	t[2]++;
	wpa_hmac_sha1(w6_sup.pmk, 32, (const uint8_t *)t, sizeof(t), w6_aa, 6, 0, 0, h2);
	for (i = 0; i < 20; i++)
		sn[i] = h[i];
	for (i = 0; i < 12; i++)
		sn[20 + i] = h2[i];
}

static int w6_flow_create(void)
{
	struct w2_ring *c = &w2_rg[0];
	uintptr_t it, d;
	uint64_t t0;
	uint32_t i;

	w6_flow.id = W6_FLOW_ID;
	w6_flow.depth = W6_FLOW_ITEMS;
	w6_flow.ilen = W6_FLOW_ILEN;
	w6_flow.host = W6_FLOW_BASE;
	w6_flow.widx = w2_rg[0].widx + 4 * W6_FLOW_ID;	/* index cells are indexed by the H2D ring id (4 bytes apart, no 2-byte indices) */
	w6_flow.ridx = w2_rg[0].ridx + 4 * W6_FLOW_ID;
	w6_flow.wr = 0;
	w6_flow.rd = 0;
	w6_flow.seq = EPOCH_INIT;
	for (i = 0; i < W6_FLOW_ITEMS * W6_FLOW_ILEN; i += 4)
		w2_wr(W6_FLOW_BASE + i, 0);
	w2_tw16(w6_flow.widx, 0);
	w2_tw16(w6_flow.ridx, 0);
	it = w2_h2d_begin(c, MT_FLOW_CREATE);
	if (!it)
		return -1;
	w2_wr(it + 4, 0x77);							/* request_id */
	w2_wr(it + 8, w6_le32(w6_aa));						/* da[6] @8, sa[6] @14 */
	w2_wr(it + 12, (uint32_t)w6_aa[4] | ((uint32_t)w6_aa[5] << 8) | ((uint32_t)w6_mac[0] << 16) | ((uint32_t)w6_mac[1] << 24));
	w2_wr(it + 16, w6_le32(w6_mac + 2));
	w2_wr(it + 20, W6_FLOW_ID << 16);					/* tid 0, if_flags 0, flow_ring_id @22 */
	w2_wr(it + 24, 0);							/* tc 0, priority 0, int_vector 0 */
	w2_wr(it + 28, W6_FLOW_ITEMS | (W6_FLOW_ILEN << 16));			/* max_items @28, len_item @30 */
	w2_wr(it + 32, (uint32_t)W6_FLOW_BASE);
	w2_wr(it + 36, (uint32_t)(W6_FLOW_BASE >> 32));
	w2_h2d_commit(c);
	t0 = w2_ticks();
	while (w2_ms_since(t0) < 2000) {
		while ((d = w2_d2h_peek(&w2_rg[2])) != 0) {
			uint32_t type = w2_rd(d) & 0xff;

			w2_typecnt[type & 63]++;
			if (type == MT_FLOW_CMPLT) {
				uint32_t st = w2_rd(d + 8) & 0xffff;

				w2_d2h_done(&w2_rg[2]);
				w2_k("W6: flow ring create completion status (0 = ok)", st);
				w6_flow_ok = (st == 0);
				return st ? -2 : 0;
			}
			if (type == MT_WL_EVENT)
				w4_on_event(d);
			w2_d2h_done(&w2_rg[2]);
		}
		w2_us(10000);
	}
	w2_out("W6: flow ring create: no completion within 2 s\n");
	return -3;
}

/* one Ethernet frame to the AP's flow ring: destination, ethertype, payload (without the 14 byte header) */
static int w6_tx_frame(const uint8_t *da, uint32_t ethertype, const uint8_t *data, uint32_t len)
{
	uint32_t i = w6_tx_next++ % W6_TX_BUFS, j;
	uintptr_t b = W6_TX_BASE + (uintptr_t)i * 2048, it;

	if (!w6_flow_ok || len > 2048)
		return -1;
	if (w6_tx_posted - w6_tx_done >= W6_TX_BUFS)		/* every buffer is still owned by the chip */
		return -4;
	for (j = 0; j < len; j++)
		*(volatile uint8_t *)W2_VA(b + j) = data[j];
	it = w2_h2d_begin(&w6_flow, MT_TX_POST);
	if (!it)
		return -2;
	w2_wr(it + 4, 0x4000 + i);						/* request_id = packet id */
	w2_wr(it + 8, w6_le32(da));						/* txhdr[14]: da, sa, ethertype */
	w2_wr(it + 12, (uint32_t)da[4] | ((uint32_t)da[5] << 8) | ((uint32_t)w6_mac[0] << 16) | ((uint32_t)w6_mac[1] << 24));
	w2_wr(it + 16, w6_le32(w6_mac + 2));
	w2_wr(it + 20, (ethertype >> 8) | ((ethertype & 0xff) << 8) | (1u << 16) | (1u << 24));	/* ethertype bytes 20,21; flags = 802.3 frame @22; seg_cnt 1 @23 */
	w2_wr(it + 32, (uint32_t)b);						/* data buffer: the payload without the 14 byte header */
	w2_wr(it + 36, (uint32_t)(b >> 32));
	w2_wr(it + 40, len << 16);						/* metadata_buf_len 0 | data_len @42 */
	w2_h2d_commit(&w6_flow);
	w6_tx_posted++;
	return 0;
}

static int w6_tx_eapol(const uint8_t *eapol, uint32_t len)
{
	return w6_tx_frame(w6_aa, 0x888eu, eapol, len);
}

static void w6_tx_poll(void)
{
	struct w2_ring *r = &w2_rg[3];
	uintptr_t d;

	while ((d = w2_d2h_peek(r)) != 0) {
		if ((w2_rd(d) & 0xff) == 0x10u)		/* TX_STATUS: one buffer is free again */
			w6_tx_done++;
		if (!w6_quiet) {
			w2_k("W6: tx status item (type << 32 | status word @8)", ((uint64_t)(w2_rd(d) & 0xff) << 32) | w2_rd(d + 8));
			w2_k("W6:   metadata_len | tx_status << 16 (tx_status 0 = acked on air)", w2_rd(d + 12));
		}
		w2_d2h_done(r);
	}
}

/* WLC_SET_KEY (45), wl_wsec_key_t: index @0, len @4, data[32] @8, algo @112 (AES_CCM = 4), flags @116 (1 = primary), iv_initialized @132, rxiv hi @140 lo @144, ea @156 */
static void w6_set_key(const char *label, uint32_t index, const uint8_t *key, uint32_t klen, const uint8_t *ea, const uint8_t *rsc)
{
	uint8_t k[164];
	struct w2_resp rs;
	uint32_t i;
	int rc;

	for (i = 0; i < sizeof(k); i++)
		k[i] = 0;
	k[0] = (uint8_t)index;
	k[4] = (uint8_t)klen;
	for (i = 0; i < klen; i++)
		k[8 + i] = key[i];
	k[112] = 4;
	k[132] = 1;
	if (rsc) {
		for (i = 0; i < 4; i++)
			k[140 + i] = rsc[2 + i];
		k[144] = rsc[0];
		k[145] = rsc[1];
	}
	for (i = 0; i < 6; i++)
		k[156 + i] = ea[i];
	rc = w2_ioctl(45u, label, k, sizeof(k), sizeof(k), sizeof(k), 2500, &rs);
	w3_status(label, rc, &rs);
	for (i = 0; i < sizeof(k); i++)
		k[i] = 0;
}

static void w6_service(void)
{
	uint8_t out[256], gtk[32];
	uint32_t olen, gl = 0, gid = 0;
	int rc;

	if (w6_pend1) {
		w6_pend1 = 0;
		if (!w6_flow_ok)
			(void)w6_flow_create();
		if (w6_flow_ok && w6_state == 0) {
			uint8_t sn[32];

			w6_snonce(sn);
			for (int i = 0; i < 6; i++)	/* gl104: this was missing, the PTK was derived with an all zero AP address and the AP ignored message 2 */
				w6_sup.aa[i] = w6_aa[i];
			rc = wpa_sup_m1(&w6_sup, w6_f1, w6_f1len, sn, w6_rsn, sizeof(w6_rsn), w6_m2, &w6_m2len);
			w2_k("W6: message 1 parsed, PTK derived (0 = ok)", (uint32_t)rc);
			if (rc == 0) {
				w6_state = 1;
				rc = w6_tx_eapol(w6_m2, w6_m2len);
				w2_k("W6: message 2 posted for transmission (0 = ok)", (uint32_t)rc);
			}
		} else if (w6_flow_ok && w6_state == 1) {
			rc = w6_tx_eapol(w6_m2, w6_m2len);	/* the AP retransmitted message 1: answer with the same message 2 */
			w2_k("W6: message 1 again: message 2 posted again (0 = ok)", (uint32_t)rc);
		}
	}
	if (w6_pend3) {
		w6_pend3 = 0;
		if (w6_state == 1 && w6_flow_ok) {
			rc = wpa_sup_m3(&w6_sup, w6_f3, w6_f3len, out, &olen, gtk, &gl, &gid);
			w2_k("W6: message 3 check (0 = MIC, replay counter, ANonce and key unwrap fine)", (uint32_t)rc);
			if (rc == 0) {
				static const uint8_t zero6[6] = { 0, 0, 0, 0, 0, 0 };
				struct w2_resp rs;
				uint8_t ea[8] = { w6_aa[0], w6_aa[1], w6_aa[2], w6_aa[3], w6_aa[4], w6_aa[5], 0, 0 };

				rc = w6_tx_eapol(out, olen);
				w2_k("W6: message 4 posted for transmission (0 = ok)", (uint32_t)rc);
				w2_us(100000);			/* let message 4 leave unencrypted before any key is installed */
				w6_tx_poll();
				w6_set_key("WLC_SET_KEY pairwise (TK)", 0, w6_sup.ptk + 32, 16, w6_aa, 0);
				w6_set_key("WLC_SET_KEY group (GTK)", gid, gtk, gl, zero6, w6_f3 + 65);
				rc = w2_ioctl(67u, "WLC_SCB_AUTHORIZE", ea, 6, 6, 6, 2500, &rs);
				w3_status("WLC_SCB_AUTHORIZE", rc, &rs);
				w6_state = 2;
			}
		}
	}
	w6_tx_poll();
}

/* ---- W7: DHCP over the keyed link (dhcp.h, host-tested): DISCOVER -> OFFER -> REQUEST -> ACK. First test of data frames in both directions. ---- */
static uint32_t w7_word(const volatile uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

static int w7_exchange(int send_type, int want_type, const uint8_t *want_ip, const uint8_t *server)
{
	static uint8_t pkt[640];
	static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	uint32_t try, t, n;
	int rc;

	for (try = 0; try < 5; try++) {
		n = dhcp_build(pkt, send_type, w6_mac, w7_xid, want_ip, server);
		w7_got = 0;
		w7_want = want_type;
		rc = w6_tx_frame(bcast, 0x0800u, pkt, n);
		w2_k("W7: DHCP message posted (type << 32 | result, 0 = ok)", ((uint64_t)(uint32_t)send_type << 32) | (uint32_t)rc);
		for (t = 0; t < 1500; t += 100) {
			w4_pump(100);
			w5_rx_poll();
			w6_service();
			if (w7_got == want_type || w7_got == DHCP_NAK)
				return w7_got;
		}
	}
	return 0;
}

static void w7_dhcp(void)
{
	uint8_t ip[4], srv[4];
	uint32_t i;
	int got;

	w7_xid = (uint32_t)w2_ticks() | 1u;
	w7_wait = 1;
	got = w7_exchange(DHCP_DISCOVER, DHCP_OFFER, 0, 0);
	w2_k("W7: reply to DISCOVER (2 = offer, 0 = none)", (uint32_t)got);
	if (got == DHCP_OFFER) {
		for (i = 0; i < 4; i++) {
			ip[i] = w7_rep.yiaddr[i];
			srv[i] = w7_rep.server[i];
		}
		got = w7_exchange(DHCP_REQUEST, DHCP_ACK, ip, srv);
		w2_k("W7: reply to REQUEST (5 = ack, 6 = nak, 0 = none)", (uint32_t)got);
		if (got == DHCP_ACK) {
			w7_ok = 1;
			w2_k("W7: our address", w7_word(w7_rep.yiaddr));
			w2_k("W7: netmask", w7_word(w7_rep.mask));
			w2_k("W7: router", w7_word(w7_rep.router));
			w2_k("W7: dns", w7_word(w7_rep.dns));
			w2_k("W7: lease seconds", w7_rep.lease);
		}
	}
	w7_wait = 0;
	w6_tx_poll();
	w2_k("W7: rx frames seen so far", w5_rx_seen);
	w2_k("W7: rx complete ring: chip write index", w2_t16(w2_rg[4].widx));
	w2_k("W7: deauth/disassoc events so far", w4_down);
}

void wifi_w4(void (*kv)(const char *, uint64_t), void (*out)(const char *), void (*flush)(void), const char *cmdline);
void wifi_w4(void (*kv)(const char *, uint64_t), void (*out)(const char *), void (*flush)(void), const char *cmdline)
{
	struct w2_resp rs;
	char ssid[33], psk[65];
	uint8_t mask[16], ss[36];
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

	/*
	 * Order as brcmfmac / Samsung's connect: wpa_auth FIRST, then auth type, wsec (AES), THEN sup_wpa, then the passphrase (PMK), then the SSID.
	 * gl93-gl102 turned sup_wpa on BEFORE wpa_auth: "BCME_UNSUPPORTED", and WSEC_PMK then "BCME_BADARG". But the dongle DOES have a supplicant: gl102 saw
	 * WLC_E_EAPOL_MSG events (type 25, four of them: the AP's first handshake frame, retransmitted) and the AP then deauthenticated us (reason 2 =
	 * handshake timeout). (bsscfg:wpa_auth 0xc0 makes the join fail: stay with the legacy WLC_SET_WPA_AUTH 0x80.)
	 */
	w4_set32(WLC_SET_INFRA, "WLC_SET_INFRA 1", 1);
	w4_set32(WLC_SET_WPA_AUTH, "WLC_SET_WPA_AUTH WPA2_PSK", W4_WPA2_AUTH_PSK);
	w4_set32(WLC_SET_AUTH, "WLC_SET_AUTH 0 (open)", 0);
	w4_set32(WLC_SET_WSEC, "WLC_SET_WSEC AES", W4_AES_ENABLED);
	/* (gl103: sup_wpa and WLC_SET_WSEC_PMK stay refused in any order: no usable in-dongle supplicant, so they are not tried any more) */

	/* W6: the PMK on the host (PBKDF2, 4096 rounds) and our MAC; the passphrase buffer is wiped right after */
	wpa_pbkdf2_sha1((const uint8_t *)psk, pl, (const uint8_t *)ssid, sl, 4096, w6_sup.pmk, 32);
	for (i = 0; i < sizeof(psk); i++)
		psk[i] = 0;
	{
		struct w2_resp mr;

		if (w2_iovar("cur_etheraddr", WLC_GET_VAR, 256, 2500, &mr) == 0 && mr.cmplt) {
			uint32_t m0 = w5_resp_word(&mr, 0), m1 = w5_resp_word(&mr, 4);

			for (i = 0; i < 4; i++)
				w6_mac[i] = (uint8_t)(m0 >> (8 * i));
			w6_mac[4] = (uint8_t)m1;
			w6_mac[5] = (uint8_t)(m1 >> 8);
		}
		for (i = 0; i < 6; i++)
			w6_sup.spa[i] = w6_mac[i];
		kv("W6: our MAC is read (non-zero bytes)", (w6_mac[0] | w6_mac[1] | w6_mac[2] | w6_mac[3] | w6_mac[4] | w6_mac[5]) != 0);
	}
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
		rc = w3_setvar("wpaie", w6_rsn, sizeof(w6_rsn), &rs);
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
			w6_service();
			arc = w2_ioctl(23u, "WLC_GET_BSSID", z, 8, 8, 8, 1500, &ar);
			polls++;
			if (arc == 0 && ar.cmplt && ar.status == 0) {
				assoc_at = t + 500;
				break;
			}
		}
		kv("W4: association polls", polls);
		kv("W4: associated (WLC_GET_BSSID answered 0), after ms (0 = never)", assoc_at);
		{	/* W5/W6: keep listening (events and rx frames) and answer the handshake; stop 3 s after the keys are in */
			uint32_t done_at = 0;

			for (t = 0; t < 15000; t += 250) {
				w4_pump(250);
				w5_rx_poll();
				w6_service();
				if (w6_state == 2 && !done_at)
					done_at = t;
				if (done_at && t >= done_at + 3000)
					break;
			}
			kv("W6: handshake state (0 no message 1, 1 message 2 sent, 2 keys installed)", (uint32_t)w6_state);
			kv("W6: deauth/disassoc events so far", w4_down);
			if (w6_state == 2)
				w7_dhcp();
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
