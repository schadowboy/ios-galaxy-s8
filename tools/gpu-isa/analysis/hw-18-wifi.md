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
