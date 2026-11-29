# HW items #9 (panel + DECON) and #10 (backlight) - analysis 2026-11-29

Status: nothing built, run or flashed.
- xnu/patches/0200-s8-backlight-stand-in.patch: iokit/Kernel/arm/S8Backlight.cpp (boot-arg s8bl=1),
  publishes IODisplayParameters/brightness {0..1023}, setProperties logs the level, no panel write.
  Also adds S8Backlight.cpp + S8Vsync.cpp lines to iokit/conf/files.arm64.
- xnu/patches/0201-s8-vsync-poll.patch: iokit/Kernel/arm/S8Vsync.cpp (boot-arg s8vsync=1), maps DECON_F,
  enables bit 13, 16 ms IOTimer polls/clears 0x4c bit 13, logs counts every 600 ticks.
- Checked: files.arm64 copied from /root/work/xnu-gpu (as root), patch applied in temp copy, 0201 dry-run OK.
  Context against the real patch stack is NOT proven; nothing compiled.
- MISSING: no IOKit personality (KernelConfigTables.cpp) so neither class ever matches/starts yet;
  no IOMFB hook (0202 not written); the getWorkLoop()/timer setup and the 0x40 interrupt-enable write are
  unverified on hardware (a wrong DECON write could disturb the display).

## Facts found (verified by reading source)
- Panel: Samsung S6E3HA6 (ref s8kernel-tgp-p drivers/video/fbdev/exynos/panel/s6e3ha6,
  dream2 tables in s6e3ha6_dream2_a2_sa_panel.h). Brightness is NOT DCS 0x51: Samsung drives it
  with per-level gamma (0xCA), AID (0xB1), ELVSS (0xB5), HBM gamma (0xB3) tables selected by
  panel_bl.c/dimming.c, sent as DSI long writes under the 0xF0 0x5A5A key (test key unlock).
  Any kernel brightness path therefore needs (a) a DSIM command FIFO writer and (b) the level->table
  data (or a reduced table: e.g. 16 levels extracted from the dream2 header).
- Loader: shim/dreamlte/display_probe.c knows DECON_F at 0x12860000, shadow update (0x60), and
  INTERRUPT_EN 0x40 / INTERRUPT_PENDING 0x4c bit 13 = DPU_FRAME_DONE (polled, works per probe).
  No DSIM command code exists in loader or kernel; backlight is whatever the bootloader left.
- iOS side (ios-hw-map.md / ios-iokit-map.md): no AppleARMBacklight, no IODisplayParameters,
  so backboardd has no brightness target; IOMobileFramebuffer swap-complete/vsync selectors unserved.

## (A) Brightness plan
1. New stand-in `S8Backlight` (IOService, iokit/Drivers/S8Backlight.cpp, boot-arg `s8bl=1`, default off),
   matching on the framebuffer node; publishes `IODisplayParameters` dict
   { brightness = {min 0, max 1023, value N}, "linear-brightness" ..} and `backlight-control=true`,
   AppleARMBacklight-style keys (`display-backlight-compensation`, `max-nits`=~600 guess).
2. setProperties / IOMobileFramebuffer brightness selector -> `s8bl_set(level)`:
   phase 1 (safe): clamp, store, kprintf("s8bl: level %u"), republish value. This is all that is
   safe today.
3. Missing for a real panel write: DSIM base (Exynos8895 DSIM0 0x12880000 - CHECK in dts),
   FIFO regs (PKTHDR/PAYLOAD/FIFOCTRL per exynos_mipi_dsi_lowlevel.c / dpu/dsim_reg), command
   mode vs video-mode interleaving rules (write only during vblank / after FRAME_DONE), the
   0xF0 key sequence and a reduced gamma/AID table. Wrong ELVSS/gamma can damage-stress AMOLED;
   do not ship without a hardware test with the user present.

## (B) Vsync plan
- Panel runs DSI command mode with TE (Samsung decon_dsi.c decon_vsync_thread, TE GPIO -> irq).
  Cheapest source available now: DECON FRAME_DONE bit 13 in 0x4c (proven in loader probe).
- Sketch (new file iokit/Drivers/S8Vsync.cpp, boot-arg `s8vsync=1`):
  - map DECON 0x12860000 (4 KiB) via IODeviceMemory; set 0x40 |= (1<<13)|1.
  - Either register the DECON IRQ via the AIC/GIC interrupt index from DT (needs GIC SPI number,
    decon_f "frame done" irq - TODO from exynos8895 dtsi) or, first step, an IOTimerEventSource
    at 16.6 ms that polls 0x4c bit13, clears it (W1C), and calls
    SweetFramebuffer::vsyncTick(timestamp) -> sends IOMobileFramebuffer swap-complete /
    vsync notification (the async present of 0153 completes its pending swap id there instead of
    immediately).
  - Fallback if bit never sets (CPU copy path does no DECON trigger): pure 60 Hz timer, still
    gives iOS a steady swap-complete cadence.

## Next actions
1. mk-base.sh on iokit/conf/files, add S8Backlight.cpp (log-only) as patch 0200.
2. Add S8Vsync timer-poll as 0201, hook into SweetFramebuffer (0153 source) as 0202.
3. DSIM writer + reduced table only after a register dump of DSIM on the device.
