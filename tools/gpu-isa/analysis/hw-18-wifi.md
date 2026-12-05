# Hardware item #18: Wi-Fi (BCM4361, PCIe0)

Evidence status (2026-11-29): loader W2/W3 = firmware runs, MSGBUF ioctl + events, scan finds networks (on device, earlier).
W4 join = `tools/wifi-w2/wifi_w4.c`, compile-checked only, never run. Data path and kernel = design only, nothing built.
Details of the join, hook-in lines and descriptor layouts: `tools/wifi-w2/PROGRESS-W4.md`.

## Steps
1. W4 join in the loader (`wifiprobe=11 wifissid=.. wifipsk=..`): expect `W4: JOIN OK 1`.
2. W5 data path in the loader: flow ring create, rx post, DHCP DISCOVER -> OFFER (layouts in PROGRESS-W4.md section 2).
3. Kernel move (below).

## Kernel design
What moves: everything after "firmware running" (rings, ioctl, events, flow rings). Firmware download + PCIe link bring-up
(wifi_link stages 3-8) stays in the loader first: the kernel then attaches to a running dongle, which avoids porting the
PMU/regulator/link-training code. The loader leaves the DMA area reserved (carve-out in the device tree `/reserved-memory`
or the bootloader memory map) and passes its physical address plus the shared-area address as device-tree properties
(`s8,wifi-dma`, `s8,wifi-shared`).

Kernel needs:
- PCIe config / BAR access: map BAR0 (registers) and BAR2 (TCM) via the existing device-tree `reg` entries as ml_io_map
  (no PCI enumeration in XNU needed for one fixed device).
- DMA: the reserved carve-out mapped uncached (ml_io_map with WIMG IO/WC) so the loader's no-cache assumption holds;
  later IOBufferMemoryDescriptor with cache ops.
- Interrupts: PCIe MSI is not available; start with a polled IOTimerEventSource (1-2 ms) on the D2H rings, then
  the PCIe0 legacy INTx/SPI through the GIC once its number is confirmed from the Samsung DT.
- Network: `ifnet_allocate` 'en' unit 0 (Ethernet type, MTU 1500, the own MAC from `cur_etheraddr`), `ifnet_attach`,
  output = TX_POST on the flow ring, input = RX_CMPLT -> mbuf -> `ifnet_input`.
- iOS side: wifid/airportd expect `IO80211Controller` + `IO80211Interface` (ios-iokit-map.md, ~120 properties) and the
  Apple80211 ioctl set; a full IO80211 family stand-in is large. First target: plain `en0` with configd/DHCP (no Wi-Fi UI),
  join triggered from boot-args as in W4. IO80211 property stand-in after that, per the kext stand-in method.

## Patches
None written (0215-0224 free). Reason: no tested loader data path yet, and the kernel pieces (carve-out, BAR mapping,
polling source) cannot be verified without the phone. Proposed first patch when W5 works: 0215 `s8wifi=1` (default off)
attaching to the running dongle, ioctl channel only, logging the firmware version - small, no network stack involvement.

## 2026-11-30 RESULTS ON THE PHONE (kernel stages 1 and 2; logs sweetlog-gl81..gl84)
- Stage 1 (0218, s8wifi=1, loader wifiprobe=9): the kernel attaches read-only: ELBI link up, chip id 0x4361, pcie_shared at 0x1fc8b4, flags 0x30040007, fwid
  0x2c4297ff, ring indices as the loader left them. PASS.
- Stage 2 (0219-0221, s8wifi=2, loader wifiprobe=8 = firmware running, rings NOT set up): bsd/dev/s8_wifi.c is GENERATED from tools/wifi-w2/wifi_w2.c
  by tools/wifi-w2/mk-kernel.sh (one source of truth; loader and kernel run the same MSGBUF host code). W2_VA() translates physical addresses to
  ml_io_map windows (ELBI, CFG0, BAR0, TCM 0x11808000+0x2C1000, DMA 0x8c000000 + 0x1c000); W2_BC() breadcrumbs; kernel time via mach_absolute_time()/delay().
  PASS: host-ready, rings, ioctl cur_etheraddr (MAC) and ver ("wl0: Feb 28 2020 11:39:20 version 13.38.63 (B0 Network/rsdb) FWID 01-2c4297ff") from the kernel.
- Bug found on the way: the loader's direct `mrs cntpct_el0` timing loop never returned in the kernel (first w2_us() after the doorbell) - the kernel build
  uses mach_absolute_time()/delay() (W2_KERNEL_TIME).
- NEXT: stage 3 = wifi_w3 (CLM, country, radio up, scan) + W4 (join, credentials from the boot line only). Problem: the CLM blob is proprietary and
  cannot be in the git-built kernel: the loader leaves it in its own image and passes its physical address + size as a boot-arg (to be written).
  Then the data path (flow rings, rx buffers, DMA) + ifnet en0, then the IO80211 stand-in. User chose all steps (1-3), 2026-11-30.

## 2026-12-01 RESULTS ON THE PHONE (kernel stages 3 and 4; patches 0222-0227, payload compression)
- Stage 3 (s8wifi=3) PASS from the kernel (gl92): CLM (from the loader's copy at 0x8c020000), country, radio up, legacy scan found networks: W3a result 0x1f.
- Layer-2 JOIN from the kernel (gl94, s8wifi=4): WLC_SET_INFRA/AUTH/WSEC/WPA_AUTH + WLC_SET_SSID -> WLC_GET_BSSID answered 0 after 2.5 s = the chip ASSOCIATED
  with a WPA2-PSK network. But: this firmware has NO supplicant: "sup_wpa" and "bsscfg:sup_wpa" are BCME_UNSUPPORTED and WLC_SET_WSEC_PMK is BCME_BADARG
  (Samsung's driver uses wpa_supplicant on the host). Association events (WLC_E_*) never reach the host in this setup (W3a bit 6 never set).
- So a working join needs: the DATA PATH (flow ring create, rx buffer post, tx post, D2H completions: stage 5 in the MSGBUF notes, PROGRESS-W4.md section 2) +
  a host WPA2-PSK supplicant (PBKDF2-HMAC-SHA1 4096 rounds, PRF, EAPOL 4-way handshake with MIC, AES key unwrap for the GTK, key install with WLC_SET_KEY / "wsec_key",
  then CCMP is done by the firmware) + DHCP; then ifnet en0 and the IO80211 stand-in for iOS.
- Gotchas found on the way (all fixed or noted): (1) the boot firmware leaves SCTLR_EL1.A set (loader log SCTLR=0x30c5183e): ANY unaligned access faults, even in normal memory;
  -O2 vectorised a byte copy into 32-byte loads (use volatile reads for such copies); a whole-file "optimize off" killed the kernel (stack). (2) the loader's direct
  cntpct timing loop never returned in the kernel (use mach_absolute_time()/delay()). (3) never drop vm_compression_limit=524288, s8dvfs_ms=100, s8panicwait=30 from the boot line:
  without them the kernel died within seconds, silently (gl87-gl91). (4) after adb reboot the phone is still listed as "recovery" for a few seconds: wait for it to go down first
  (tmp waitrec2.sh) or you read the PREVIOUS run's log. (5) the 16 MiB payload window was full: mkpayload.py --lz4 (S8_LZ4=1) + loader lz4dec.h: payload 16.78 MB -> 7.57 MB.
- Credentials never go in git/logs: they live only in the private build script (job tmp dir); the join test images and logs that held them were deleted/scrubbed 2026-12-01.

## Handoff 2026-12-02 (host supplicant stage)
- Patch 0237 (commit c0c9b77) wires the host WPA2 supplicant into the join: PBKDF2 PMK on the host, flow ring create (id 2, ring 0x8c050000), TX_POST of message 2/4, WLC_SET_KEY pairwise + GTK, WLC_SCB_AUTHORIZE. NOT yet run on the phone.
- Its Mac build (run 46774789592) failed only because the Mac runner went offline mid-build, not because of the code (the loader build of the same sources compiles). Rerun the run once the runner is online, then build the join image with the private build-gl93.sh <name> 480 <out-vNNN>.
- Pass criteria: "W6: message 1 parsed ... (0 = ok)", "message 3 check (0 = ...)", both WLC_SET_KEY and WLC_SCB_AUTHORIZE status 0, handshake state 2, no deauth within ~3 s.
- Next after a pass: DHCP over the same TX path (tools/wifi-w2/dhcp.h, host-tested by tools/dhcp-test.c, 17 checks), then en0 (ifnet), then the IO80211 stand-in.
- Phone state: clean image gl73 flashed and verified.

## PASS 2026-12-02: WPA2 join + DHCP from the kernel (gl105, gl106; patches 0238, 0239)
- gl104 (0237): message 2 was ignored: the supplicant's AP address (aa) was never set, PTK derived with zeros (the host test set it itself). Fixed in 0238.
- gl105 (0238): full 4-way handshake, TK + GTK installed (WLC_SET_KEY), WLC_SCB_AUTHORIZE ok, no deauth.
- gl106 (0239): DHCP DISCOVER/OFFER/REQUEST/ACK over the TX flow ring and the RX completion ring; address, mask, router, DNS, lease received. 2 rx frames,
  frame at data_offset 0x32 of the posted buffer, completion layout: metadata_len @12, data_len @14, data_offset @16 (was read at @20 before).
- "W4: JOIN OK=0" in the log is stale (it expects the in-dongle supplicant's PSK_SUP event): judge by "W6: handshake state=2" and the W7 lines.
- Test images use s8recov=180. Mac builds: a push run can appear minutes late and then cancels a hand-dispatched one (concurrency); tmp waitsha.sh handles it.
- Next: en0 (ifnet in the kernel, rx thread, output path), then what iOS needs to see it (IOKit network stack / IO80211 stand-in).

## PASS 2026-12-02: en0 in the kernel (gl107, patch 0240, boot-arg s8wifi=5, tools/wifi-w2/s8_en0.c)
- ifnet_allocate/attach ok, SIOCPROTOATTACH / SIOCAIFADDR with the W7 lease ok, default route ok; 5/5 ICMP echo replies from the router through the socket
  layer (ARP, output, input, route); 110 s: rx 9 tx 8, nothing dropped, no deauth, no panic. iOS boots on (configd, mDNSResponder exec).
- NOT yet: iOS userland does not configure or report en0: configd finds interfaces through IOKit (IONetworkInterface / IOEthernetInterface and the
  controller's properties), which this kernel does not publish. Next: kext stand-in method on configd's InterfaceNamer / SCNetworkInterface + IPConfiguration,
  then IOKit stand-in classes; later IO80211 for the Wi-Fi UI. Also open: group key rekey (EAPOL group handshake is ignored), DHCP renewal, no MSI/IRQ (the
  thread polls every 2 ms), join only from boot-args.
- Local kernel compile check: tmp kcc.sh (xnu-cc.py + the CI buildtree + log, distro clang-21); symbols checked with llvm-nm on the previous kernel.

## iOS visibility: build Apple's open-source IONetworkingFamily into the kernel (feasibility PASS 2026-12-02)
- configd/InterfaceNamer finds interfaces through IOKit (IONetworkInterface, IONetworkStack user client). IONetworkingFamily is APSL open source:
  github.com/apple-oss-distributions/IONetworkingFamily tag IONetworkingFamily-170.140.2 (the macOS 13.5 release set, matches our xnu-8796).
- All 12 .cpp files compile against our CI build tree and need NO symbol our kernel lacks. Needed options: -D__PRIVATE_SPI__, headers as IOKit/network/,
  -I xnu/bsd (net/classq/classq.h), a TargetConditionals.h stand-in (arm64 iPhoneOS), forced includes libkern/c++/OSMetaClass.h and kern/startup.h.
- Plan: (1) patch adds the family under iokit/ + conf/files + the IONetworkStack personality in KernelConfigTables (IOProviderClass IOResources,
  IOResourceMatch IOBSD); (2) a small IOEthernetController subclass for our link (getHardwareAddress, outputPacket -> w6_tx_frame, input from the
  data-path thread, medium + link status) replacing s8_en0.c's ifnet; (3) then configd names en0 and IPConfiguration runs DHCP itself (needs BPF, which
  IONetworkInterface provides). IO80211 (the Wi-Fi settings UI) stays a later, separate step.

## 2026-12-02 late: iOS names the interface (gl111, patches 0241-0246, s8wifi=6 s8iokitquiet=1)
- Root cause of "never named": macOS-style kernel holds IOKit busy for kextd (IOStartIOKit.cpp); with s8iokitquiet=1 the registry gets quiet, configd (pid 33)
  talks to IONetworkStack, en0 attaches to BSD (interface state 3). The user saw iOS create an "Ethernet" entry in Settings.
- Still: iOS never enabled the interface (no enable(), nothing sent) in 110+ s. Next build (0247/0248): report the link down/up after naming; log en0
  flags and IPv4 addresses.
- Boot 2 of 3: association failed (AUTH status 2 then no SET_SSID, weak signal): the join needs a retry.
- Test files with the credentials deleted after each run; clean image gl73 on the phone.
- gl114 (0247/0248): link re-reported after naming; en0 flags stay 0x8822 (not UP, not RUNNING), 0 IPv4 addresses, iOS sends nothing. So configd names the
  interface but nothing brings it up. Next: read what iOS stored for it (preferences.plist / NetworkInterfaces.plist on the phone's root:
  images\pull-root-changes.ps1 + assemble-root.sh, read-only) and IPConfiguration's rules for starting a service on an Ethernet interface.

## Why iOS does not switch en0 on (read-only look at the phone's root after gl114, 2026-12-02 23:20)
- NetworkInterfaces.plist (written 22:56:57, ~30 s into that boot): en0 recorded, IOBuiltin, Ethernet, path IOService:/IOResources/S8WiFiNet/en0. So
  InterfaceNamer ran to "registry quiet".
- preferences.plist is untouched since 2026-11-23: no CurrentSet, no NetworkServices. configd's PreferencesMonitor should create the first configuration
  (default set + a service per interface) when the namer reports quiet (open source configd-1241.140.6, Plugins/PreferencesMonitor/prefsmon.c,
  storeCallback -> establishNewPreferences -> SCNetworkSetEstablishDefaultConfiguration; on iOS InterfaceNamer itself does not do it). Without a
  service IPConfiguration never brings en0 up. => not the driver: that step does not happen or does not get written on this port.
- Next: find why (kernel-side only): log configd's sandbox/privilege denials and file errors around /var/preferences/SystemConfiguration (the port's
  Sandbox stand-in already logs "privilege denied" for mDNSResponder), or read the persisted unified log for "network configuration" messages.

## gl115 trace (0249, s8nctrace=1): what configd does with its settings
- configd opens preferences.plist, once creates preferences.plist-lock BEFORE en0 exists, reads, deletes the lock without writing (no preferences.plist-new).
- After IONetworkStack attaches en0 it rewrites NetworkInterfaces.plist (lock, -new, rename: file writing works), but never locks or writes
  preferences.plist again. So no sandbox/file error blocks the write: PreferencesMonitor never attempts the initial configuration after the quiet report.
- Next: decompile the iOS configd (RE workspace: bash /root/work/re/tools/decomp.sh /usr/libexec/configd <fn>) for PreferencesMonitor's store callback
  and its "haveConfiguration" conditions on iOS 16 (open source 1241.140.6 is the macOS 13.5 set and may differ), and the InterfaceNamer quiet/timeout
  key publication; then decide what kernel-side fact it is waiting for.
- Handover state: clean gl73 on the phone; test images/logs deleted.

## Root cause of "no network service" (iOS configd decompile, FUN_100054db4 / FUN_100056d50 = open source prefsmon.c)
- PreferencesMonitor creates the first configuration only once, at the first "registry quiet" (haveConfiguration = 1 afterwards); if there is nothing to add,
  SCNetworkSetEstablishDefaultConfiguration returns FALSE and nothing is written (the lock/unlock in the gl115 trace). With s8iokitquiet=1 the registry got
  quiet ~30 s before en0 existed.
- Fix 0250: boot WITHOUT s8iokitquiet; S8WiFiNet calls IOService::iokitDaemonLaunched() right after registering the interface, releasing the original
  hold: the first quiet then includes en0. (If the join fails, the hold stays: same as before 0246.)

## PASS 2026-12-02 23:57: iOS configures and uses en0 (gl116, patches 0241-0250, boot: wifiprobe=8 s8wifi=6 [s8nctrace=1], NO s8iokitquiet)
- configd wrote the first network configuration (preferences.plist-lock/-new/rename), enabled en0, flags 0x8863 (UP, RUNNING), ran its own DHCP and set
  IPv4 192.168.179.3; 110 s: system sent ARP 15, IPv4 326 (DHCP 2), IPv6 1549; rx 1907 / tx 1890, tx drops 0, deauth 0, no panic. apsd, trustd, timed started.
- Open: 308 received frames dropped in a burst (S8IO_QLEN 16: enlarge / drain faster); data thread polls every 2 ms (no IRQ); join has no retry (one boot
  failed to associate); no GTK rekey handling; DHCP/credentials only from boot args; Settings > Wi-Fi needs IO80211 (separate); Wi-Fi is only in test
  images (the clean image gl73 predates it and carries no credentials).

## Native iOS Wi-Fi (user order 2026-12-03: Wi-Fi and Bluetooth fully into native iOS before anything else)
- Why wifid never ran: com.apple.wifid.plist has _LimitLoadToDeviceTree [wlan, marconi-wifi] (launchd asks io_device_tree_entry_exists_with_name);
  our ADT had neither. The job itself is in the launch cache. Fix: arm-io/wlan node in tools/mkadt_dreamlte.py (payload only, no kernel build).
- wd1 (kernel out-v268, no join): wifid runs without crash. It looks up IONameMatch wlan (found), marconi-wifi / sdio / ApplePPM (absent), and
  waits for IOServiceMatched {IOPropertyMatch: {IO80211InterfaceRole: Infrastructure}}. That service is what the kernel has to provide next.
- IO80211.framework (decompiled): Apple80211Open = datagram socket; BindToInterface finds the service by IOPropertyMatch {IOInterfaceName: en0},
  tries a user client and falls back to ioctls on any failure (SIOCGA80211 0xc02869c9 / SIOCSA80211 0x802869c8, 40-byte apple80211req);
  an interface counts as infrastructure when IO80211InterfaceRole = Infrastructure. So no IO80211Family driver stack is needed for requests.
- 0269 (tools/wifi-w2/s8_apple80211.h): both properties on en0, the two ioctls answered for the basic get requests, every request logged
  (no data of associate / key requests). First step; events, scan and associate are still to do.
- nat1 (0269): wifid watches IOPropertyMatch {IO80211InterfaceRole: Infrastructure} but sent no request. Its callback (decompiled FUN_10006e64c)
  reads IOInterfaceName and takes the interface only when ioctl SIOCGIFMEDIA reports an IEEE 802.11 medium (ifm_current & 0xe0 == 0x80).
  0271: en0 publishes kIOMediumIEEE80211Auto instead of the Ethernet medium.
- nat2 (0271): wifid takes en0 and sends 109 requests (power, capabilities, SSID, state, op mode answered; BSSID, current network, RSSI, noise,
  PHY mode, properties, hardware channels and others refused). DHCP by the system still works.
- 0273: BSSID, channel, RSSI, noise, PHY mode, rate, auth type, current network from the firmware; scan request -> firmware scan, results one per
  request, APPLE80211_M_SCAN_DONE as a kernel event (IO80211.framework reads vendor 1, class 6, subclass 1 from a PF_SYSTEM socket).
- nat3 (0274): the join succeeded (keys installed) but the router answered the kernel's own DHCP request with NAK, and the code then created no
  interface at all. 0276: in s8wifi=6 the IOKit en0 exists whenever the firmware is up and the kernel runs no DHCP client; state/SSID follow the link.
- 0275: full logs for analysis: s8logenv=NAMES (iOS's log on stderr into the kernel log; libsystem_trace needs the AMFI policy bit 0x100).
- full1 (0276 + wifid's own log): en0 up with an address, wifid creates its WiFiDevice. Failures it names: APPLE80211_IOC_HW_SUPPORTED_CHANNELS
  (254) err -3903, which stops auto-join ("FAILED to get supported channels"); CHANNELS_INFO (207) err -3903; SystemConfiguration reports en0
  as type Ethernet, not IEEE80211. 0277 answers 254 (same layout as 4, read from _Apple80211GetWithIOCTL) and COUNTRY_CODE (51).
- full2 (0277 + 0278): VERIFIED IN THE LOG inside iOS. wifid: "FOUND network service with matching BSD name en0 and interface type IEEE80211",
  link session started on the joined network, IPv4 callback on en0, no supported-channel errors; scan results delivered to wifid clients
  including 'Preferences' (Apple's Settings app). The join itself is still the kernel's (credentials from boot args). Still refused:
  CHANNELS_INFO 207, set COUNTRY_CODE 51, 96, 97, 106, 115, 423. Not done: ASSOCIATE from iOS, reliability.
- nc1 (no credentials on the boot line): en0 comes up, the firmware scans (10 networks), Bluetooth still receives. wifid asked for no scan
  without Settings open.
- 0279: join on iOS's request. ASSOCIATE (592 bytes; key block @56, cipher 6 = PMK), ASSOCIATE_RESULT (value in the request: 0 wait, 1 ok),
  DISASSOCIATE, set COUNTRY_CODE; the SSID reported comes from the firmware. Test path: boot-arg s8wljoin=1 joins 40 s after boot through the same
  code with the boot line's credentials. Not yet run on the phone; iOS's own ASSOCIATE needs a tap in Settings.
- join1 (0279, s8wljoin=1): the join through the request path WORKS on the phone: 5 of 5 settings accepted, handshake messages 1..4, "joined on
  request", events 9/3/2/4 posted. Open: iOS got no IPv4 address after it (DHCP repeats; as many frames received as sent after the join).
  0280 logs every DHCP frame in both directions.
- User on the phone (full2 boot): Settings listed the surrounding networks. Entering the password failed: the keyboard did not switch to the
  number layout. The kernel log shows the presses delivered on the 123 key's position (and shift, delete, globe); cause not yet known.
- join2 (0280): after the join on request, DHCP runs fully: offers arrive for the main LAN's range, and every request for the offered address is
  answered with a refusal. Boots with the join at startup got a lease in a different (guest) range. The network name is broadcast by two access
  points. 0281 logs which one we join and which station sends each DHCP answer.
- join3 (0281): the join on request lands on the same, stronger access point as the successful boots, so the two-access-point idea is WRONG.
  Every DHCP answer comes from the guest router, and its server identifier is the guest address (earlier line "offers arrive for the main LAN's
  range": the offered address is main-range, the server itself is the guest one). The router offers our MAC an address from the main range and
  then refuses the request for it; other clients are offered guest addresses. Boots that joined at startup sent one single request for the
  stored guest lease and were accepted, without a discover. In the join tests that first request is sent before the link is up and is lost, so
  iOS starts a discover. Likely cause (not proven): the router remembers this MAC with a main-network address.
- join4 (0282, link follows the association): PASS. After the join on request iOS sent one request for its saved lease, the router accepted it,
  en0 got its IPv4 address and carried about 1000 frames each way; no panic. So the join path iOS's own request takes now ends in a working en0
  (the request itself was generated by the kernel's test switch; Settings has not sent one yet). About 14 % of received frames were dropped:
  0283 enlarges the receive queue and counts drops by cause.
- join5/join6 (0283): join5 failed (authentication answered, then no association and no handshake within 12 s); join6 joined and got the
  address, receive drops 14 of about 950 (one burst filled the queue), before about 14 %. So 5 of 6 attempts joined. 0284 repeats a stalled
  attempt after 3 s.
- join7 (0284): join worked, en0 got its address, about 1025 frames received with 0 dropped, no panic; the retry did not need to fire.
- clean2 image (kernel of 0284, no password, no test join, no extra logging, no auto-reset): put on BOOT, not booted. Its test twin with
  auto-reset (clean2t) booted without panic: en0 present with the link down (nothing asks it to join), scans work, wifid, bluetoothd and
  SpringBoard started, Bluetooth host traffic runs.
- Working rule from the user (2026-12-03): batch kernel changes; every push starts a full build on the Mac.
- jtest1 (2026-12-05, out-v287, root v56, 1125x2436 screen, s8wljoin=1, 180 s): the join through the request path PASSES again (5 of 5
  settings accepted, handshake, link up), DHCP frames flow both ways. NO IPv4 address: the DHCP server offers iOS an address outside the
  server's own subnet and then refuses the request for exactly that address (4 rounds of request and NAK), the same pattern as
  join2/join3. join4/join7 passed because iOS reused a stored lease; this boot started with a discover. Link went down before the
  reset; 26 received frames dropped with a full queue.
- Settings on the phone (hand9, same day): the number keys work now (see `tools/s8-qemu/docs/status-2026-12-05.md`), but no ASSOCIATE
  request reached the driver after the password entry.

## 2026-12-05: join from Settings, and what the firmware says about WPA3
- Join of a WPA2/WPA3 transition network from Settings: wifid "Failed to associate: -3903" right after request 422, no ASSOCIATE. iOS
  prefers SAE; the driver has none. Kernel workaround 0289: offer iOS only the PSK suites, accept 422. Not yet confirmed by a join.
- Probe 0290 on the phone (image probe1, kernel 2c22a69): capability list (75 words) names no SAE, supplicant or external-auth feature;
  sup_wpa, sae_password, sae_pwe, auth_status, extsae = BCME_UNSUPPORTED. SET_WPA_AUTH 0x40000 and SET_AUTH 3 return OK, which only shows
  the values are accepted. Samsung S8 wl_cfg80211.c (public tree) defines WPA3_AUTH_SAE_PSK but no SAE connect path was found.
- So: no known way to do a real WPA3 login with this firmware. WPA3-only networks stay unsupported. Untried: other firmware builds.
- Correction (2026-12-05, probe1 boot): both join attempts still gave -3903 with request 422 answered 0 and no ASSOCIATE, so SAE and
  422 were not the (only) cause. Found: _Apple80211BindToInterfaceWithIOCTL reads request 12 as 13 bytes of bare bit map into the handle,
  and _performAssociation needs byte 1 bit 5 for a network with an RSN element; our reply had a version first, byte 1 = 0. Fix 0291
  (0289 stays needed for transition networks: SAE bit is clear). Not yet confirmed on the phone.

## 2026-12-05 15:30, image wjoin1 (kernel 5f64ae8, with 0291)
- Join from Settings to a phone hotspot in WPA2 mode (2.4 GHz): iOS now sends ASSOCIATE (592 bytes, auth 1/8, 32-byte PMK); no -3903.
- Firmware: AUTH ok, link up, ASSOC status 0; no EAPOL message 1 arrived; both 0284 retries got SET_SSID status 3; join failed after 12 s,
  handshake state 0, no deauth. The successful kernel-started join (jtest1, router) got EAPOL_MSG right after ASSOC. Cause not known.
- wjoin2 (same, Bluetooth off, s8bt=0): same failure (ASSOC ok, no message 1, SET_SSID 3 on retries). Bluetooth is not the cause.
  Hotspot scanned on channel 11, association reported on channel 6. Successful joins on record that show a channel were 5 GHz (36).

## 2026-12-05 evening: unattended 2.4 GHz experiments (kernel joins, made-up passphrase; message 1 arrives whatever the passphrase)
- exp24a (hotspot): same failure as from Settings, so iOS request handling is not the cause. exp24b (both NVRAM btc settings 0): the
  radio saw no network on either band; not a usable coexistence test.
- 0292 (switches s8wlpre/s8wlset/s8wlget/s8wlnoretry, all events, console), 0293 (probe request events 44/71/72 off).
- wx1 (counters of nothing new), wx2 (PM 0): hotspot join fails the same way. wx3 (0293): flood gone, still no message 1; association
  only on the second retry, two attempts before it SET_SSID 3. Event flood was not the cause.
- wx4, control, 5 GHz guest network: message 1 arrives at once and repeats, then deauth reason 2. The method is valid.
- wx5, home network with WLC_SET_BAND 2.4: all three attempts SET_SSID 3 (no network), though ordinary scans list it. Never associated.
- Ruled out as cause: iOS request, Bluetooth, power saving, event flood, weak signal (failed at -15 dBm too), wrong calibration file
  (staged file is identical to the prep of nvram.txt_r02j_b0, the variant the chip's vendor ID selects).
- Open suspicion (not shown): 2.4 GHz transmit path. Next: counters and single-chain joins (wx6-wx8).
- wx6-wx9, wx11 (hotspot): counters request #41 refused; txchain 1 or 2 (wx7: one auth frame got no ACK, retry ok), btc_mode 0 set at
  run time, mpc 0: all the same failure. wx10 invalid (nmode refused, BCME_NOTDOWN).
- Console in wx8/wx9/wx11: "dngl_sendpkt: dropped pkt" within 6 ms of "txpwr advertised by STA" (association response), where message 1
  is due. 8 event buffers; seven events arrive in that burst. Hypothesis (not shown): message 1 finds no free event buffer. Test: wx12.
- wx12 (events 54/87/88/117 also off, 3 notices before message 1 would be due): still no message 1. The event-buffer hypothesis is
  wrong; "dropped pkt" came 1 ms BEFORE the association response here, so it is not message 1.
- Console in wx3, wx5, wx7, wx8, wx12 at the join: "wl1: wlc_bmac_coex_flush_a2dp_buffers: BT still active" (wl1 = second radio slice).
  Next (wx13): channel and RSSI read 3 s after association, no retry, to see whether the radio hears the access point at all.
- wx13 (3 s after association, no retry): WLC_GET_CHANNEL hw 11 / target 11 (right channel), WLC_GET_RSSI 0 (no successful control
  reading yet to compare). One earlier boot of this image was void: the Wi-Fi PCIe link did not come up (1 of 71 logged boots).
- CORRECTION: wjoin2 did NOT rule Bluetooth out. s8bt=0 only removed the iOS stand-in; btprobe=5 still powered the chip and left its
  patch RAM running. Test with the chip untouched (btprobe=0 s8bt=0): wx14.
- wx14 (Bluetooth chip never powered by us, btprobe=0 s8bt=0): same failure, and no coexistence message. Bluetooth is not the cause.
- 0294 readouts. r1 (hotspot), 2.7 s after the join request: rssi -57, access point named, channel 11 (chanspec 0x100b): associated and
  hearing it ("radio goes deaf" was wrong). Counters: unicast data frames from it rxdtucastmbss 2 at 2.7 s, 112 by failure, but rxframe 0
  (none delivered); rxnobuf 8, rxf1ovfl 189, rxfrag frozen after 2.7 s. r2 (5 GHz reference): rxdtucastmbss 10 = rxframe 10.
  Cause candidate: we post 32 host receive buffers; the firmware reports max_host_rxbufs 511. Fix 0295 (480 buffers at 0x8c100000).

## 2026-12-05 19:00: 2.4 GHz cause found and fixed (0295, kernel e48eb0e)
- r1 (hotspot, made-up passphrase) with 480 receive buffers: message 1 arrives (7 times), message 2 sent, access point disconnects as
  expected for a wrong passphrase; rxframe = rxdtucastmbss, no FIFO overflow. r2 (5 GHz, same) unchanged. Cause: 32 host receive buffers.
- real1 (kernel join with the real passphrase, 5 GHz guest network): complete 4-way handshake, link up, about 2000 frames in and 1750
  out in 60 s, none dropped. iOS got NO IPv4: the router offers an address from another subnet than its own and then refuses it (the
  join2/join3 pattern). Suspect: the router's stored entry for the phone's factory MAC; not shown. Test: another MAC address.
- Not yet done: join of the 2.4 GHz hotspot with its real passphrase (user types it; image wjoin4 on the phone).
- real2 (same real join, temporary locally administered address via s8wlpre=cur_etheraddr!..): joined; DHCP offer from the right subnet,
  ACK, en0 has 1 IPv4 address; iOS sent 495 IPv4 packets, 2400 frames each way, none dropped. So the earlier "no address" came from the
  router's treatment of the factory address, not from the driver. Not checked: that web pages load.

## 2026-12-05 21:35: join of the 2.4 GHz hotspot from Settings (wjoin4, kernel e48eb0e)
- User typed the password in Settings: 4-way handshake complete, DHCP ACK, en0 has 1 IPv4 address, about 1600 frames in / 1300 out in
  under a minute, none dropped by the driver. User: connected; no Wi-Fi symbol in the status bar; Safari on google.com kept loading.
- Safari: com.apple.WebKit crashed 6 times after the join (5 x SIGSEGV pc 0, 1 x SIGILL, both from run-time generated code), stack in
  WebCore style matching during finishedParsing. Reading: browser engine JIT fault, not the link; cause not known. Whether any web data
  arrived was not shown by this log.
- Status bar: wifid logged captiveChanged=1 40 s after the join, captiveagent ran; the missing symbol is not explained yet.
  "connectx() - failed necp_set_socket_domain_attributes" is only a printf in the kernel, the connect goes on.

## 0296: likely cause of the Safari (WebKit JIT) crashes
- Disassembly of iOS's libsystem_platform _sys_icache_invalidate: only "ic ivau" + barriers, no "dc cvau". Apple cores keep the instruction and
  data caches coherent; the Exynos 8895 cores (ARMv8.0) need the data cache cleaned first. Generated code can therefore run stale instructions,
  which fits SIGILL / jumps to 0 inside generated regions. Not proven until a boot with the fix loads pages without those crashes.
- 0296: while a task with a MAP_JIT region runs, SCTLR_EL1.UCI is clear; its cache instructions trap and the kernel cleans the data cache line
  and invalidates the instruction cache. boot-arg s8icfix=0 disables it; "S8IC:" lines count the traps. Not yet built or run.
- j296a / j296b (kernel out-v296, unattended 180 s): builds and boots, no panic, userland crash list as before. No "S8IC:" line: nothing ran
  generated code in these boots, so the fix itself is still untested.
- j296u (kernel out-v296, used by hand, 180 s): 0296 CONFIRMED against the crashes: "S8IC:" reports over 1000 cache instructions done for generated
  code, no com.apple.WebKit crash (6 in the earlier run), no SIGILL, no panic. User: Google apparently loads but Safari shows black; no Wi-Fi symbol.
  captiveagent's web check ended "Success" (it took about 37 s from opening the stream to the first bytes). The black page is not explained: the
  log of that boot does not include the browser processes' own messages.
