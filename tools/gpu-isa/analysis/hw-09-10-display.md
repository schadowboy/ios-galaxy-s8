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

## 2026-11-30 results (gl67..gl73)
- DSIM0 is at 0x12870000 (exynos8895.dtsi), NOT 0x12880000. Loader dump (logs/loader-gl72.txt, gl72): registers follow Samsung dpu/regs-dsim.h:
  PKTHDR 0x58, PAYLOAD 0x5c, RXFIFO 0x60, FIFOCTRL 0x68 (0x1507), CONFIG 0x4c (0x48800ff), CMD_CONFIG 0x80 (0 = not in command-send mode), sizes 0x30/0x34 = 2960/3022 (bootloader left the panel at 1440x2960).
  0x100+ mirrors 0x0+ (shadow set). The dump read 0x60 (RXFIFO, popped once, harmless).
- Brightness stays log-only (0200): the panel needs per-level gamma/AID/ELVSS tables and a visual check; do it with the user at the phone.
- Zero-copy flip (sweetfb_flip=1, gl69): panel showed only clock, battery, i and home bar + flashing wrong frames. Cause (reading tryFlip): the copy path blits layers ONTO the persistent panel buffer; a flip replaces the whole panel with the single surface in the swap, so a swap that only contains the full-size overlay layer shows the overlay alone. Flip can only be safe after compositing; it stays off. Shipped path = copy (26-29 swaps/s, clean).
- Haptics: kernel pulse buzzes (user confirmed, gl69); AppleHapticsSupport registers (gl71, s8haptic_svc=1) but no iOS process opened it with no input; needs a run with touch/long-press.
- Touch: 0212 (TOUCH_FUNCTION 0x61) did not change the max (2 fingers, no palm); 0213 raw dump (s8touch2=2) built but not yet exercised by the user; gl73 uses s8touch2=1 (no trace).
- Clean image on the phone: gl73 (kernel v213, s8touch2=1, s8haptic_svc=1, copy path, no boot buzz).

## 2026-11-30 later: vsync measured (0214, gl74, sweetfb_vsync=1)
- The DECON frame-done (INTERRUPT_PENDING 0x4c bit 13) is NOT a free-running 60 Hz refresh: the panel is DSI command mode, frame-done only fires for frames that are pushed. Idle: 0 of 600 ticks saw one; while the screen was updating: 227..360 of 600. The counts and the mean offset (0.4..1.2 ms after the tick) therefore follow our own copies, not the panel.
- Consequence: phase-locking the vsync tick to frame-done (sweetfb_vsync=2) would lock to our own presents (circular), so it is NOT used. The real panel timing source is the TE line (GPIO to the panel, Samsung decon_dsi.c decon_vsync_thread), which needs an EINT/GIC handler; the 60 Hz tick stays the vsync source for CoreAnimation. 0214 stays in the tree, default off.
- Clean image on the phone again: gl73.

## 2026-12-07 bd1: first live DPU register dump from inside iOS (patch 0313, `s8dpuprobe=70`, kernel out-v322; the dump panicked after IDMA4)
- DECON_F: +0x0 0x133, +0x30 0x1001000, +0x40 0x303011, +0x70 0x1281, +0x200 0xb9005a0 (2960 x 1440 resolution), +0x214 0x100000. [E]
- Window blocks at DECON+0x1000+w*0x30: windows 0-4 read 0x300 / 0x1 (idle), window 5 reads 0x102 with +0xfc 0xb8f059f (position/size 1440 x 2960) and +0x100 0xff (alpha): exactly one window is live, the one S-Boot set up. [E]
- IDMA0 is the scanning channel: base 0xcc000000 (the boot framebuffer), source size 0xb9005a0, IN_CON +0x8 0x2000000; IDMA1-4 are idle (+0x4 0x1f6, no base), DPP0 +0x0 0x4 enabled, DPP1-5 only +0x4 0x42. [E] So a multi-window path has five unused channels for layer surfaces, and the live window's alpha/blend setup is known; still missing: the SYSMMU state (not reached) and what changes while frames go out (second pass, not reached).
- The panic was in the probe, not the display: ml_io_map ran out of mapping space on its 14th 16 KiB map (one per register block). Fixed: seven maps made once.

## 2026-12-07 later: complete dump and changed registers (bd10/bd11, kernel out-v324)
- SYSMMU0, 1, 2 read the same: CTRL +0x0 = 0x4, CFG +0x4 = 0x20000 (other registers abort on read). IDMA5 differs from IDMA0-4: +0x4 0x3ff6, +0x4c 0x2000000, +0x60/+0x64 0x44444444 (a different register layout, the "sixth DPP"). [E]
- Over 2 s on a static screen the only registers that changed: DECON +0x2a0 (0xdf6 -> 0xe78 / 0xe79, looks like a frame or pixel counter) and IDMA0 +0x0 (0x0 -> 0x4: the enable/update register pulses). The IDMA0 base register +0x40 (0xcc000000) and the window registers did NOT change. [E]
- Next for a multi-window path: the register meaning of window enable, IDMA/DPP channel enable and the window-to-channel map (DECON +0x230 reads 0xb1) is not known from these dumps alone; the Samsung dpu driver sources (exynos8895 decon_reg / dpp_reg) would give it.

## 2026-12-07 correction: the Samsung display source IS here (ref/s8kernel-tgp-p/drivers/video/fbdev/exynos/dpu, the S8's own kernel tree)
I said it was missing and blocked the work; wrong, it sits in ref/ and I had not looked. Reading it against the bd10/bd11 dump (kernel struct names: regs-decon.h, decon.h, decon_reg.c):
- DECON +0x2a0 = FRAME_ID (the counter I guessed); +0x230 = DATA_PATH_CONTROL_2 (enhance/DQE/writeback path, not a window map). [E: source + dump]
- DATA_PATH_CONTROL_0 (+0x214): WIN_EN_F(w) = bit 4w, WIN_MAPCOLOR_EN_F(w) = bit 4w+1. Dump 0x100000 = bit 20 = window 5 enabled, nothing else. DATA_PATH_CONTROL_1 (+0x218): WIN_CHMAP_F(w, ch) = ch << 4w; dump 0x500000 = window 5 -> channel code 5. [E]
- Exynos8895 channels (enum decon_idma_type): IDMA_G0 (dedicated to WIN5; its channel code is 5 for window 5), IDMA_G1, IDMA_VG0, IDMA_VG1, IDMA_VGF0, IDMA_VGF1, ODMA_WB, IDMA_G0_S. So the panel's one window is window 5 fed by IDMA_G0 (our "IDMA0", base 0xcc000000, size 0xb9005a0 = 2960 x 1440): consistent with the dump. [E]
- Window registers (+0x1000 + 0x30 * w): CONTROL_0 (alpha1 [31:24], alpha0 [23:16], WIN_FUNC [11:8], SRESET bit 4, alpha mult src [1:0]), CONTROL_1 (alpha selects), START_POSITION (Y [29:16], X [13:0]), END_POSITION, COLORMAP_0/1, START_TIME_CONTROL, PIXEL_COUNT (+0x1c). Window 5 end position 0xb8f059f = (1439, 2959) = the full panel. Windows 0-4 read CONTROL_0 = 0x300 (WIN_FUNC 3, alpha 0) i.e. reset values. [E]
- SHADOW_REG_UPDATE_REQ (+0x60): bit 31 global, bit w window w; register groups 0x0000-0x011c and 0x0230-0x209c are shadowed, so a new window setup needs the update request, and DECON0 uses mask 0x3f. [source]
- The multi-window recipe the driver follows (decon_core.c / decon_reg.c, to be read next): per layer pick IDMA_G1 / VG0 / VG1 / VGF0 / VGF1 for windows 0-4, set CHMAP, program the DPP/IDMA of that channel (format, base address, size: our IDMA0 dump shows +0x8 = 0x2000000 format, +0x10/+0x18 size, +0x40 base), set start/end position and WIN_FUNC (blend), set WIN_EN, then request the shadow update. The TE/vsync path: decon_reg trigger/TE handling (the mainline cover letter says S-Boot leaves the trigger control unset, which fits frames only appearing when pushed).

## 2026-12-07 bd20 (kernel out-v327): the panel link runs at 60 Hz by itself, read-only vsync works
- DECON FRAME_ID polled every 1 ms for 3.5 s while iOS ran: 210 changes, interval min 15525 / avg 16670 / max 17940 us (<16.3 ms 48, <17.3 ms 126, <20 ms 35, none over 20 ms): a steady 60 Hz (16.67 ms) with 1 ms polling jitter. HW_SW_TRIG_CONTROL stays 0x1281 (HW_TRIG_EN: the panel's TE line triggers each frame), INTERRUPT_PENDING 0x3000 (frame start + frame done latched). [E]
- Consequence: a vsync source exists without any GPIO or interrupt work: FRAME_ID is a free-running 60 Hz frame counter in the DECON registers, readable from the kernel. The compositor-facing "vsync" (display link / swap pacing) can wait on FRAME_ID changes (poll with 1 ms sleeps, or arm the frame-start interrupt later). The earlier note "frame done only fires on pushed frames" came from reading the latched pending bits, which nobody clears. [E for the rate; the swap pacing change itself is not built]

## 2026-12-07 bd43 (kernel out-v333 = 2725d2a, patch 0321, `sweetfb_vsync=3 sweetfb_fpslog=1`): the vsync tick follows the panel
- The tick that gives CoreAnimation its 60 Hz notification is now locked to DECON FRAME_ID (the free-running counter of bd20): the timer is armed 0.7 ms before the next step, the tick spins until FRAME_ID moves, and reports THAT time. [E]
- 6600 ticks (110 s): 6600 locked, 0 missed (FRAME_ID always moved within 4 ms), 92 frames skipped (1.4 %: a tick came a whole frame late; counted by the FRAME_ID jump), mean spin 2-3 us (the timer already wakes at the hardware step) and max 656 us. No panic, 242 s boot. [E]
- Not measured yet: the swap rate and smoothness the user sees under an animation (this boot's screen was idle: 0.3 swaps/s); the swaps themselves are still copies to the panel buffer at 26-29 per second (zero-copy flip shows wrong frames, see 2026-11-30), so the locked tick alone does not make the picture 60 fps: it removes the free-running clock's drift against the panel, which was the pacing half of the 60 Hz goal.
- Default stays off (`sweetfb_vsync=3` is a boot-arg); switch it on in the built-in defaults after an animation test.

## 2026-12-07 bd46 (kernel out-v336 = cad8f56, patch 0322, `s8win=40 sweetfb_vsync=3`): the second DECON window works at register level
- Setup (from the Samsung dpu source): window 4 = copy function like window 5, 1440 x 960 at y 2000, channel code 3 = IDMA_G1 (0x128b2000), fed from a stripe pattern in RAM at 0xcd000000; G0 / window 5 cropped to the top 2000 rows; DATA_PATH_CONTROL_0 bit 16 (window 4 enable), CONTROL_1 window-4 field = 3; one shadow update (0x8000003f). [E]
- Result after 40 s: G1 IRQ status 0x10000 = IDMA frame done, config-error state 0, base 0xcd000000 and src 0x3c005a0 (960 x 1440) latched; G0 IRQ 0x10001 (frame done); DECON path0 0x110000 (windows 4 and 5), path1 0x530000 (window 4 -> 3, window 5 -> 5); frame_id advancing; window removed again, G0 restored, no panic, boot to the end. [E] So the hardware composes two layers from two IDMA channels with no CPU copy.
- Not yet confirmed: what the panel showed (nobody was looking; the pattern should have been the bottom 960 rows in four colour bands for about 40 s from ~30 s after boot). [guess until seen]
- bd44 ran an old kernel (patch 0322 did not apply: it had been generated without 0321 under it), bd45 panicked with `kmem_alloc(2899968) failed with 3` right after a 5.5 MB `ml_io_map` of the buffer: use an IOMemoryDescriptor map (as the scan-out pool does) for large physical buffers. [E]
- Next: feed real layers: per swap, up to 4 layers (surface id, source rect a, dest rect b, enabled mask) -> windows 0..4 on G1, VG0, VG1, VGF0, VGF1 (window order bottom to top, window 5 on top), each layer's IOSurface must be physically contiguous below 4 GB (the scan-out pool) or be copied once.

## 2026-12-07 bd47-bd50: zero-copy flips of the real iOS layer (patch 0323, `sweetfb_flip=3`)
- Design: a single-layer swap whose surface is a scan-out pool surface of the logical size (1125 x 2436) is shown by pointing IDMA_G0 at it (SRC_SIZE stride/height, IMG_SIZE 1125 x 2436, base) and moving window 5 to its place (157, 262); window 0 is a black map colour over the whole panel behind it; one shadow update (0x8000003f). Anything else (several layers, other size, no pool slot) falls back to the CPU copy, which first puts G0 and window 5 back (flipHome). [source]
- bd47 ran a kernel that did not contain 0323 (the Mac build skipped it: 0299 also edits the driver and my base file lacked it); the build watcher now counts "Skipping patch ... 032x" lines. [E]
- bd48 panicked in backboardd: `pmap_enter_pv: unexpected PV head`. Cause: the old pool (0xc1000000, 8 x 21 MiB) lies inside the 188 MiB at 0xc0400000 that s8ram2 (bit 10) hands to the VM, so the same pages were scan-out buffers and ordinary memory. [E: log of the hand-over ranges; the mechanism is the most likely reading]
- bd49: taking the pool from the VM (IOBufferMemoryDescriptor, physically contiguous below 4 GB) failed even for 56 MiB at start-up: "no contiguous memory for the pool, flips off". [E]
- bd50 (out-v338, `s8ram2=959` = 1983 without bit 10, so the pool is outside the VM; 188 MiB less RAM in this boot): no panic; 8, 3, 2, then 17-22 flips per 5 s with 3-4 copies, i.e. most swaps now reach the panel without a CPU copy; fps 3.9-5.1 swaps/s (the GL hook route draws about 5 frames/s here, the copy is no longer the limit). "DECON did not take the previous flip in 25 ms" 151 times: the shadow update is slower than the wait, to be looked at (it only costs waiting). "scan-out pool full" a few times (8 slots, CoreAnimation keeps more surfaces alive). Panel contents NOT seen: not confirmed that the picture is right. [E for the counts]
- Next: patch 0324 starts the s8ram2 range of bit 10 at 0xc8000000 while `sweetfb_flip=3` so the pool (now 8 x 14 MiB, 0xc1000000-0xc8000000) stays outside the VM without a boot-arg; this costs 124 MiB of the 188. Then look at the panel (picture correct? colours, offset 157/262, black border), the latch wait, and more slots.

## 2026-12-07 bd51 (kernel out-v340 = 2e83986, patch 0324, `sweetfb_flip=3 sweetfb_vsync=3`, no s8ram2 override)
- The VM's 0xc0400000 range now starts at 0xc8000000 (64 MiB given, "S8RAM: gave 0xc8000000 +0x4000000"), the pool is 8 x 14 MiB at 0xc1000000, outside the VM: no panic, boot to the end, flips counted (3, 6, 3 per window; the screen was idle, 0.1-0.4 swaps/s), 12 "DECON did not take the previous flip in 25 ms". [E]
- Still not seen: the panel picture with flips (position 157/262 in a black frame, colours), the busy-screen flip share and frame rate on this kernel (bd50 had 17-22 flips per 5 s on the same route). Default stays off (`sweetfb_flip=3` is a boot-arg). [open]
