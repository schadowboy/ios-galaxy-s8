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
