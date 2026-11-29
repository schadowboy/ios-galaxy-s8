# W4: join, data path, kernel plan (BCM4361, PCIe0)

Status 2026-11-29: `wifi_w4.c` written and **compile-checked only** (loader flags of `_check.sh`, -Werror, 0 ABS64 relocations,
no memset/memcpy imports). Not appended, not built into a loader, not run on the phone. Data path and kernel parts below are design only.

## 1. W4 join (tools/wifi-w2/wifi_w4.c)

Sequence (wl_cfg80211 connect order, firmware internal supplicant):
`event_msgs` = all ones (16 B) -> `WLC_SET_INFRA` 1 -> `WLC_SET_AUTH` 0 -> `WLC_SET_WSEC` 4 (AES) -> iovar `sup_wpa` 1 ->
`WLC_SET_WPA_AUTH` 0x80 (WPA2_AUTH_PSK) -> `WLC_SET_WSEC_PMK` (268; wsec_pmk_t {u16 len, u16 flags=WSEC_PASSPHRASE, u8 key[64]}) ->
`WLC_SET_SSID` (26; wlc_ssid_t {u32 len, u8 ssid[32]}) -> pump events up to 15 s.
Watched events: SET_SSID(0) status, LINK(16) flags bit0, PSK_SUP(46) status 6 = WLC_SUP_KEYED, AUTH(3)/ASSOC(7), DEAUTH_IND(6)/DISASSOC_IND(12).
Each event is inspected first, then handed to `w3_on_event` (keeps the W3 counters and re-posts the buffer).
Result line: `W4: JOIN OK` = 1 when SET_SSID status 0 + LINK up + PSK_SUP keyed.

Credentials: only from the boot line, `wifissid=<ssid> wifipsk=<passphrase>` (no spaces supported). Only the lengths are printed;
the passphrase buffers are zeroed after the PMK ioctl. Never put real values in a committed file (the boot line lives in the
private build/flash script, not in git).

Hook-in (NOT applied; the files must be edited by whoever builds the test image):

`_append.sh`: change the cat line to
```
  cat $W/tools/wifi-w2/wifi_w2.c $W/tools/wifi-w2/wifi_w3.c $W/tools/wifi-w2/wifi_w4.c
```
`_check.sh`: same addition to its `cat` line.

`shim/dreamlte/loader.c` (block around line 563):
```c
			if (wp == 9 || wp == 10 || wp == 11) {
				extern void wifi_w2(...);
				extern void wifi_w3(...);
				extern void wifi_w4(void (*)(const char *, uint64_t), void (*)(const char *), void (*)(void), const char *);
				wifi_w2(kv, out, gpu0_flush);
				if (wp >= 10)
					wifi_w3(kv, out, gpu0_flush);
				if (wp == 11)	/* W4 (tools/wifi-w2/PROGRESS-W4.md): WPA2-PSK join, wifissid=/wifipsk= */
					wifi_w4(kv, out, gpu0_flush, (const char *)p->cmdline);
			}
```
(the two-digit parse of `wifiprobe=` already handles 11; `wifi_link` is called for all wp >= 3, as for 9/10.)
Note: W3 runs the scan first (radio up, country, CLM) which W4 needs. If the escan pump of W3 has consumed all event buffers,
w3_on_event re-posts them, so W4 still has 8 buffers.

Open risks (unverified): event mask iovar may be `event_msgs_ext` on this firmware (check the BCME status line); WPA3/SAE-only
APs will not join (WPA2_AUTH_PSK only); `WLC_SET_WSEC_PMK` may need to be issued after WLC_UP (it is, W3 brought the radio up).

## 2. Data path design (loader, pcie_shared v7, no DMA indices)

Rings already set up by W2a: H2D 0 ctrl submit, H2D 1 rxpost submit, D2H 2 ctrl complete, D2H 3 tx complete, D2H 4 rx complete.
Index access stays the TCM read/write-index words used by W2 (no DMA index mode in v7 here).

a. **Flow ring create** (MSG_TYPE_FLOW_RING_CREATE = 0x03 on the ctrl submit ring, tx_flowring_create_request_t, 64 B):
   hdr(msg_type, if_id=0, flags, epoch, request_id) @0; da[6] @8 (broadcast or AP BSSID); sa[6] @14 (own MAC from W2 `cur_etheraddr`);
   tid @20 (0); if_flags @21; flow_ring_id u16 @22 (= first id after the common rings, i.e. 5, max from shared->max_flowrings);
   tc @24; priority @25; int_vector u16 @26; max_items u16 @28 (e.g. 256); len_item u16 @30 (48 = host_txbuf_post_t v7);
   ring base u64 @32 (DMA address in W2_DMA_BASE area). Completion: MSG_TYPE_FLOW_RING_CREATE_CMPLT (0x04) on D2H ctrl, status 0.
   The flow ring's write/read index words are at h2d_w_idx_ptr/h2d_r_idx_ptr + 4*flow_ring_id - (common H2D count 2)*0 per
   ring_info (DHD: `dhd_prot_flowrings_pool` indexing = ringid - BCMPCIE_H2D_COMMON_MSGRINGS + common). Ring doorbell: same
   H2D mailbox write as the ctrl ring.
b. **Rx buffer post** (MSG_TYPE_RXBUF_POST 0x11 on H2D ring 1, host_rxbuf_post_t 32 B): hdr @0 (request_id = pktid),
   metadata_buf_len u16 @8 (0), data_buf_len u16 @10 (2048), metadata addr u64 @12 (0), data_buf_addr u64 @24 -> 32 buffers of 2 KiB.
   Completion on D2H ring 4: MSG_TYPE_RX_CMPLT (0x12), host_rxbuf_cmpl_t: request_id @4 = pktid, data_len u16 @20, data_offset u16 @22,
   flags u16 @24; the 802.3 frame starts at buf + data_offset. Re-post each buffer after use.
c. **Tx** (MSG_TYPE_TX_POST 0x0F on the flow ring, host_txbuf_post_t v7 48 B): hdr @0 (request_id = pktid); txhdr[14] @8 =
   the Ethernet header; flags u8 @22 (BCMPCIE_PKT_FLAGS_FRAME_802_3 = 1 | priority<<5); seg_cnt @23 (1); metadata addr u64 @24 (0),
   data_buf_addr u64 @32 -> payload WITHOUT the 14-byte header; metadata_buf_len u16 @40 (0); data_len u16 @42.
   Completion MSG_TYPE_TX_STATUS (0x10) on D2H ring 3: request_id + status u16.
d. **ARP probe sketch** (needs link from W4 and the own MAC):
```c
static int w5_tx_arp(uint32_t ip_src_be, uint32_t ip_dst_be)
{	/* payload = ARP request, header goes in txhdr */
	uintptr_t b = W2_DMA_BASE + L_TXBUF, it = w2_h2d_begin(&w5_flow, 0x0F);
	if (!it) return -1;
	/* ARP: htype 1, ptype 0x0800, hlen 6, plen 4, op 1, sha=own MAC, spa, tha=0, tpa */
	w5_put_arp(b, w2_mac, ip_src_be, ip_dst_be);		/* 28 bytes, byte writes */
	w5_put_eth(it + 8, bcast, w2_mac, 0x0806);		/* da, sa, ethertype */
	w2_wr(it + 4, PKTID_TX0);
	w2_wr8(it + 22, 1); w2_wr8(it + 23, 1);
	w2_wr(it + 32, (uint32_t)b); w2_wr(it + 36, (uint32_t)(b >> 32));
	w2_wr16(it + 42, 28);
	w2_h2d_commit(&w5_flow);
	return 0;
}
/* then pump ring 3 (TX_STATUS) and ring 4 (RX_CMPLT): look for ethertype 0x0806 op 2 with spa == ip_dst -> log the AP/gateway reply */
```
   DHCP is the same path with a UDP/IP header (src 0.0.0.0:68 -> 255.255.255.255:67, DISCOVER with option 53=1) and a reply
   match on UDP port 68; ARP needs a known address, so DHCP DISCOVER/OFFER is the better first proof (no static IP needed).
   Cache: the DMA area is non-cacheable in the loader (as W2/W3 use it), so no cache maintenance in the loader; the kernel needs it.

## 3. Kernel plan (summary; details in tools/gpu-isa/analysis/hw-18-wifi.md)

The loader code becomes a kext-style stand-in in XNU: `S8BCM4361` (IOService on the PCIe0 node) + an `IO80211Controller`
stand-in publishing `IO80211Interface` 'en0' (BSD name via ifnet attach). No kernel patch was written in this session
(0215-0224 unused): the safe minimum needs PCIe config, a DMA buffer and an interrupt that do not exist in the tree yet.
