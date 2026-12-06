# GL hook route (CoreAnimation GLES on Mesa/Panfrost/Mali): status 2026-11-27

Evidence = observations on the phone; guesses are marked. Route and rule: see memory project-s8-gl-hook-route. The hook (libs8gl in backboardd) is TEST ONLY
(user 2026-11-23); every working part has to move into kernel/loader/driver stand-ins before it counts.

## Observed
- libs8gl injected into backboardd (kernel patch 0135, boot-arg `s8_inject=/usr/local/lib/libs8gl.dylib:backboardd`), replaces the 12 EAGLContext methods,
  Mesa 25.0.7 OSMesa ES3 context: software (`s8gl_sw=1`, softpipe) and `Mali-G71 (Panfrost)` on the S8Mali service. No GL errors with `glerrors=1`.
- User photo 2026-11-27 (Mali run): SpringBoard home screen drawn (clock, battery, app labels Photos/App Store/Settings/Search, two widgets "Waiting...", blue
  gradient). Missing: the app icons themselves, widget contents. Earlier runs: lock screen, gradient red->black (software run: red->blue).
- Phone responds to touch with the Mali path (not with softpipe), but is very slow.
- Frame cost (hook_log "frame N:" lines): simple frames 0.2 s, frames with 40-48 draws 3-6 s. Per frame ~16 MB of IOSurface textures are copied in and one picture out
  (no zero-copy IOSurface import yet).
- Kernel-call timing in the shim (this run): SUBMIT (0x40) is the cost: vertex/tiler jobs (0xf0) and fragment jobs (0xf1) both ~50 ms EACH, also for a 6-vertex
  quad; CREATE_BO (0x42) up to 80 ms for the heap buffer, otherwise a few ms; map/wait/madvise/get_offset negligible. Same ~40-50 ms with and without
  `s8gpudvfs=546000 s8gputmu=1` (the kernel log shows the GPUDVFS thread answering 546000 kHz).

## Guesses (not verified)
- A constant ~50 ms per job, independent of the work, points at the GPU running at a very low real clock (the DVFS request may not change the PLL; plan
  gpu-plan.md lists the 0x120 vs 0x140 PLL offset ambiguity) or at a fixed per-job latency in the driver. Test: read GPU CYCLE_COUNT (0x90) before/after a job
  in s8mali_gpu_submit and log it next to mach_absolute_time (kernel change, needs a Mac-built kernel).
- Colour difference (blue lost on the Mali run, correct on softpipe) is NOT a rejected GL call (no errors); suspects: texture/readback channel handling.

## Fixes found on the way (kernel, keep)
- 0156 IOSurface create: b3a8/w30r/w30R/l10r -> one plane BGRA. 0157: IOSurface selector 6 (WrapClientImage) makes a surface with a copy of the picture,
  selector 7 refused (an all-zero "success" reply made IOSurface.framework build a client with no state page: backboardd fault at address 0x30 in
  IOSurfaceClientGetBulkAttachments).
- 0158 (S8Mali selector 0x70: a text line into the kernel log): written, applies, never run (only built on the hosted runner, whose kernel panics).

## Tooling notes
- Hosted macos-15 builds a kernel that panics at boot (device tree pointer outside region): only the self-hosted Mac may build kernels. Userland/mesa builds are fine on hosted.
- Log extraction: tools/pull-root-changes.ps1 + tools/root-readfile.sh (read-only mount without the repair pass) ~6 min; console writes from backboardd are muted
  once the screen is up, so the kernel ring does not carry the hook's lines (0158 would).
- Boot-arg line limit: 608 bytes in the loader. Keep s8gpudvfs/s8gputmu/dvfsch/s8dvfs/s8dvfs_ms in test images (they were dropped by mistake for a while).

## Result of the 50 ms investigation (2026-11-28, phone, kernel printf lines S8MALI: JOBCLK / SUBMIT16)
- GPU clock is the requested 546 MHz; a job takes 50-500 us inside the kernel. Driver phases: lock wait 0, setup 15 us, tail 3 us.
- The 33-70 ms per submit were syncAll(): clean+invalidate of EVERY buffer (64 MiB tiler heap included) before and after every job.
- 0161 (listed buffers only, never the heap, s8mali_syncall=1 = old way): submit 3-14 ms, ~5x more GPU jobs in 8 minutes, frames: heavy 4-6 s -> 0.3-0.9 s, simple
  0.2 s -> 80 ms, typical 150-400 ms.
- 0162 (clean before a batch's vertex job, invalidate after its fragment job only): submit 1-7 ms, simple frames 40-70 ms, typical 120-250 ms, heavy 0.4-0.7 s.
- What is left in a ~150-250 ms frame: ~85 ms uploading screen-sized IOSurface textures into GL textures + ~55 ms reading the render target out into the surface (the
  zero-copy IOSurface import would remove both), the rest submits (two 17 MB buffers per job are still swept twice per batch).
- Hosted-runner kernels panic at boot: only Mac-built kernels. Mac runner drops out mid-build now and then: check the build result before using it.

## Next
1. Zero-copy IOSurface import: S8Mali selector 0x7e (IOSurface id -> GPU buffer object over the surface's own memory), Mesa patch 0006 (pan_kmod/pan_bo/osmesa surface +
   glEGLImageTargetTexture2DOES with a surface id), shim s8mali_surface (done); attrs: SweetSurface memory is cached, S9+ used write-combined.
2. Zero-copy IOSurface import: WRITTEN 2026-11-28, never built or run: kernel xnu/patches/0163-s8-mali-surface-bo.patch (selector 0x7e), Mesa
   userland/mesa/patches/0006-osmesa-panfrost-iosurface-import.patch (+ overlay `s8_drm_surface`/ops `Surface`), hook_gl_surface_texture() in gl_osmesa_s8.c.
   Test: Mac-built kernel with 0163, rebuilt Mesa (CI) and libs8gl, boot-arg `glshare=1` (log: "is a texture of its own memory", S8MALI "bo surface id=").
3. Colour channel problem on the Mali path; missing icons/widget contents.
4. Move the working parts into the kernel (the hook is test-only).

## 2026-11-28 evening: zero-copy IOSurface import (0163 + Mesa 0006/0007 + libs8gl) measured on the phone
- Kernel selector 0x7e imports the 1440x2960 BGRA surfaces as GPU buffers (kernel log `S8MALI: bo surface id=...`), Mesa textures of their own memory (hook log
  "is a texture of its own memory"), no faults, no GL errors on them. Small surfaces (194x237, pitch 776 not 64-aligned) are refused by Mesa (GL error 0x501) and copied.
- Frames: copy-out 0 ms, simple frames 15-25 ms, typical 150-200 ms, heaviest ~0.7 s. A typical frame is now 9 vertex + 9 fragment submits at ~7 ms each (cache
  sweeps of the 17 MB surfaces; the jobs run 0.2-0.5 ms).
- Next: 0164 (xnu/patches) logs COHERENCY_FEATURES and, with boot-arg s8mali_coh=1, enables ACE-Lite and skips the sweeps (experiment). Blocked on a kernel built with
  Xcode 15.4: the Mac's Xcode is 16.4 since the last build, see memory feedback-hosted-kernel-build-broken.

## 2026-11-28 late: coherency, Xcode, colour-matrix programs, icons
- COHERENCY_FEATURES reads 0x0 on this G71 (kernel log `S8MALI: coherency features 0x0`): no ACE-Lite, so the per-job cache sweeps cannot be dropped by enabling coherency
  (s8mali_coh=1 stays as an off-by-default knob, patch 0164). The sweeps have to get cheaper instead (idea: sweep big BOs once per frame, not per batch; the CPU does not
  write the textures/render targets between batches of one frame; the display copy must then invalidate the surface itself).
- Mac runner: Xcode is 15.4 again (build log: "Xcode 15.4, Build version 15F31d" at /Applications/Xcode.app); kernel 17370608 bytes, boot image 18950160 = the good signature.
- Colour-matrix substitutes (functions 45 vcm, 20 c4p, 28 ds8) built and used on the phone (census: ours 18/10/4, no faults); effect on the picture not yet looked at.
- Icons: no icon-sized surface or compressed upload ever reaches GL (only the ASTC wallpaper); SpringBoard creates almost no IOSurfaces; it asks IOSurface selectors 40
  and 41, which our stand-in answers with an empty success (patch 0165 logs their shape and refuses them like the S9+ port); iconservicesagent does start.

## 2026-11-28 night: the icons (kernel log of the 0165 run, Xcode 15.4 kernel from the Mac)
- Unknown IOSurface selectors (patch 0165 log): SpringBoard 40 (no scalars, no structure), 41 (one scalar that looks like a user pointer, 0x280f556a0); CollectionsPoster 20/21;
  backboardd 5/9/27. Nothing that returns data to the caller, so 40/41 are probably not what hides the icons; 40/41 are refused now (S9+ way), no visible change.
- IOSurface creators in the run: backboardd 24, CollectionsPoster 19, mediaserverd 12, SpringBoard 7 (272x184 BGRA, 230x186/105x144/102x144/360x246 LA08 masks, one 1440x2960).
  `exec iconservicesagent` happens but it (and iconservicesd) never creates an IOSurface: no icon bitmap is ever produced or handed over, so CoreAnimation has nothing to draw
  (matches the hook log: no icon-sized texture ever reaches GL, only one ASTC upload = the wallpaper).
- Working hypothesis (unverified): IconServices renders icons with Metal/CoreImage in iconservicesagent and fails without a Metal device (no AGX Metal here). Cheap checks: process
  logs of iconservicesagent (S9+ port's exec_applog_oslog sets OS_ACTIVITY_DT_MODE=YES for all programs so os_log reaches the console: ref/s9plus xnu/hakios.patch ~720-830),
  its sandbox denials, whether the baseline CPU image shows icons at all.

## 2026-11-28 night, CORRECTION of the icon conclusion above
- The icon analysis (iconservicesagent creates no IOSurface, SpringBoard creates few) was read from UNATTENDED runs: the kernel thumbnails (sweetfb_shot=5) of the baseline (no hook) run
  and of the 0165 run show only the LOCK screen; nobody swiped to the home screen, and the icon service builds icons when the home screen is shown. So that evidence says nothing
  about the icons. The only home-screen evidence is the user's photo (labels, widget frames, no icons) from an attended GL run.
- The decisive experiment needs the user: boot with the hook (s8_inject on) AND without (baseline image) and have the home screen shown (swipe up); compare icons, and pull the kernel
  log of the attended run (SWEET SURF creators, iconservicesagent surfaces, selectors 40/41) plus the hook log (icon-sized uploads).
- Baseline lock screen via CPU: red clock text (hook run: cyan clock) on the blue gradient; the hook run's colours differ on the lock screen too (wallpaper tint? colour matrix?).

## 2026-11-28 night, CORRECTION of the colour claim
- Three lock-screen thumbnails of three boots: CPU baseline = blue wallpaper + red clock; hook with the colour-matrix programs ON = teal/blue wallpaper + cyan clock; hook with
  glvibrant=0 glds8=0 = red->blue gradient wallpaper + white clock. The wallpaper is the default gradient poster made by CollectionsPoster and it is NOT the same on every boot, so
  "colours differ from the software renderer" cannot be concluded from different boots. A fair colour comparison needs the same wallpaper (e.g. fix a photo wallpaper in the root) or the
  same-boot A/B (not possible). The vcm/c4p/ds8 programs ran without faults/errors; their correctness is still unverified.

## 2026-11-28 late: first home-screen evidence on both paths (emulator CPU baseline vs phone GL run gl22)
- Emulator, kernel v188 (CPU rendering, no hook, s8autohome=480): home screen has ALL icons (Photos, App Store, Settings; dock Phone/Safari/Messages) and two "Waiting..." widgets.
  So the icons exist on the CPU path; the missing icons are a GL-path bug, not an icon-service gap.
- Phone, gl22 (v188 + hook on Mali-G71/Panfrost, s8autohome=150): no panic, Home key pressed at 150 s, thumbnails show the home screen with wallpaper, widget panels and an empty
  dock, NO icons. (Control Center in two shots: the user opened it by hand.)
- Hook log of that run (hook_log.txt holds several boots; the Mali contexts are the later ones): about 190 ms a frame, 90-150 draws, 14 GPU jobs a frame; the kernel calls take ~80 ms
  of it (0xf0 job waits ~75 ms), the rest ~110 ms is CPU work in the userland (command building / Mesa), "handing on" only 1 ms. Framerate target: the CPU part.
- Icon suspects in the same log: surfaces of 194x237 (icon + label, BGRA) fail glEGLImageTargetTexture2DOES with GL error 0x501 and are "copied"; IOSurfaces of format '....'
  (not BGRA: 1105x1160, 256x1) are "copied, not shared: not BGRA bytes"; a copy of the surface may be taken before the icon image is written, or the copy path loses the alpha/swizzle.
  Not yet proven: needs the draw that samples those textures (gltrace of one home-screen frame).
- Next: reproduce the icon loss on softpipe in the emulator (hook installed into the emulator root) to iterate unattended, then gltrace one home-screen frame.

## 2026-11-29: ROOT CAUSE of the missing icons: no IOSurfaceAccelerator (AppleM2ScalerCSC) stand-in
- Hook diagnostic (libs8gl "upload check", run gl28 on the phone): every icon surface (192x192, pixel format 0, created by backboardd) is ALL ZERO when the hook copies it
  (0 of 36864 pixels non-zero, seed 1), and so are 1105x1160 (fmt 0) and 1271x1823 (BGRA) surfaces and the 23x23/28x28 ones. The label surfaces (A008, 194x237 BGRA) have pixels.
  The draw of the icon quads (program 5, framebuffer 30, trace of frames 19-22, run gl27) is fine and has no GL error: it draws transparent pixels.
- QuartzCore imports IOSurfaceAcceleratorCreate / IOSurfaceAcceleratorTransformSurface (analysis qc.sym): CA scales / converts images into destination surfaces with the
  scaler-CSC engine. analysis/ios-kext-inventory.md lists AppleM2ScalerCSCDriver with no stand-in. Nobody fills the destination surfaces => zeros => empty icons.
- The CPU baseline (no GL) shows the icons: CA does the work on the CPU when it has no GL renderer, so the accelerator path is GL-mode only.
- This is a KERNEL gap (stand-in), so the fix is part of the final product, not of the test-only hook. Next: reverse the IOSurfaceAccelerator client (matching name,
  user client type, selectors, TransformSurface struct) from the dyld cache, write the IOKit stand-in (copy/scale/format conversion on the CPU, later by the GPU).
- Dead end noted: the emulator cannot show this bug (hook on softpipe = black lock screen, Home key ignored).

## 2026-11-29: icons FIXED (patches 0168-0170), root cause was in our IOSurface stand-in
- Real cause: CA::Render::Image::retain_iosurface (QuartzCore 0x1883c460c, report ca-image-surfaces.md) makes the surfaces of the images with no FourCC (app icons) with a plain
  IOSurfaceCreate carrying IOSurfaceAddress (= the image data already in backboardd's memory) and only locks/unlocks them afterwards. The real kernel makes the surface THAT memory;
  our create allocated zeroed pages (and the FourCC images, IOSurfaceWrapClientImage selector 6, were copied at wrap time).
- 0168: wrap shares the caller's memory. 0169: create honours IOSurfaceAddress. 0170: retries the wire read-only (the image data is read-only mapped) + logs why a surface is not aliased.
- gl33 phone run: the six 192x192 icon surfaces hold 35352 of 36864 non-zero pixels (were 0); 12 aliased creates, 0 wiring failures; the user sees most icons.
- The IOSurfaceAccelerator stand-in (0167, AppleM2ScalerCSCDriver) was NOT the icon fix but SpringBoard uses it for real (screen-size -> 360x740 -> 120x247 transforms), so it stays.
- Hard limit found on the way: the boot image ramdisk (kernel payload) must stay < 16 MiB (see memory s8-boot-payload-limit); S8Agx.cpp is no longer built.
- Still wrong (user, 2026-11-29): the UI is not fully rendered: window borders and similar are buggy. Next: find which CA effect / draw state is wrong (shaders without programs, blends, clip/scissor, shadows).

## 2026-11-29 evening: framerate work, state at the end of the session (handoff)
Frame time while swiping the home screen (phone, hook route): 190 ms (5 fps) at the start of the day -> 82 ms (12 fps, steady, p90 97 ms) now.
- Lazy cache sync (kernel 0166, boot-arg s8mali_lazy=1): submit 3.1 -> 1.8 ms mean, frame 158 -> 116 ms mean. User has NOT yet confirmed the picture is clean with it on (stale/garbled content is the risk): ask.
- Userland shim fast paths (s8mali_drm.c, userland.yml build, commit 585f9bc): MADVISE, MMAP_BO, WAIT_BO, SET_LABEL_BO, SYNC_BO answered locally (same answers as the kernel): median frame gap 117 -> 82 ms.
- Profilers in the hook (libs8gl): glprof=1 sampler of the render thread, glprof=2 per-process CPU top (pid 45 = backboardd, 27 = SpringBoard), glprof=3 sampler of every RUNNING thread; ranked lines only reach the hook log file on the phone root (/private/var/tmp/hook_log.txt, read via pull-root-changes + root-readfile), the kernel log keeps only headers. glframes=1 prints a timestamp per frame (kernel log keeps ~1000).
- Findings: backboardd uses ~100% of ONE core while swiping (SpringBoard 15-69%); its render thread is "running" ~75% of the time, ~55% inside mach_msg2_trap = our kernel stand-ins (IOKit round trips), 11% iokit traps, 4-9% the hook's own surface_changed checksum, Mesa ~1%, QuartzCore <2% per symbol. Kernel side: a submit = 6.2 ms during swiping, GPU job 1.15 ms, cache sweeps 5.0 ms (kernel 0171 accounting, run gl40): each submit sweeps ~20 buffers / ~23 MB by VA.
- NEXT (written, NOT built or run): kernel patch 0172 (boot-arg s8mali_skipunmapped=1, default OFF): skip the sweeps of buffers no program ever mapped (clientMemoryForType) that are not IOSurfaces; the SUBMIT16 line reports how many KB of the sweeps were such buffers. Build it (push = CI), emulator freeze check, flash with tools/flash-boot-checked.sh, boot with s8mali_skipunmapped=1 s8mali_lazy=1 and compare the SUBMIT16 line against gl40 (6190 us / 5019 us sweeps / 23196 KB). Expected: submit well under 2 ms, frame ~50 ms. Also candidate: the hook's surface_changed (4-9%).
- Other open items: UI bugs (window borders) not looked at; hook-free final path undesigned (the s8_inject hook is test-only); lazy sync visual check; items #4+ of the hardware list untouched (ORDER rule).
- Hazards learned today: (1) the boot payload (ramdisk) must stay < 16 MiB or the phone panics in arm_init and does NOT come back by itself (memory s8-boot-payload-limit; tools/flash-boot-checked.sh refuses it); (2) C: ran out of space once (0 GB free): delete used images\pulled-v* / delta-v* folders of the current session only; (3) verify a hook dylib really contains the new code before installing (a "!= 0" made the compiler drop a mode: identical hash = nothing new); (4) after hard resets the root assembly flashes ~40 chunks instead of 3 (journal replay): normal.
- Phone state: BOOT = gl40 (kernel v195 = patches up to 0171, args ... s8autohome=150 s8mali_lazy=1 glframes=1 glprof=2), root has libs8gl with the shim fast paths (hook-out-v8). In recovery. Manifest of the root = images/ios16-root-v48.json, base image in WSL /root/work/ios16-phone-v48.img.

## 2026-11-29 night: CPU clock + panel rate results (phone, kernel v196 = patches up to 0173, runs gl41..gl45)
- Patch 0173 (big-cluster DVFS governor, boot-arg s8dvfs_big=<max MHz>, default off) WORKS: every one of ~150 Mongoose frequency changes (741..2314 MHz, all 13 levels) showed PLL stable=1, zero failures, no thermal events. The big cluster had been sitting at 741 MHz (the lowest level) all along before; mngsfreq=1469 in the loader did not stick.
- Peak CPU temperature under boot+swipe load: 40 C (cap 1469), 55 C (1807), 65 C (2314). GPU submit time in the kernel: 6.4 ms (741) -> 4.3 (1469) -> 3.9 (1807) -> 2.9 ms (2314). Frame render gap: 82 ms (gl39) -> 42 ms (1807) -> 46 ms (2314): above 1807 MHz no more frame rate, only heat. Working cap: s8dvfs_big=1807.
- Patch 0172 (s8mali_skipunmapped) is USELESS: only 1% of the swept bytes (153 KB of 24.6 MB per submit) are buffers no program mapped. Do not enable.
- PANEL RATE: SweetFramebuffer's default sweetfb_hz is 10 (uint32_t hz = 10): the panel got at most 10 copies per second whatever CA rendered. With sweetfb_hz=60 (gl45): ~22 copies/s = every swap (swaps 21-22/s), copy ~14 ms each (~30% of a core). Use sweetfb_hz=60 (or change the default in the kernel). sweetfb_fpslog=1 prints swaps/s, copies, copy time every 5 s.
- Boot-arg line is cut at ~512 bytes: ALWAYS grep the built image for the last argument with its terminating NUL (a cut turned s8dvfs_big=1469 into =1 once). Recommended current line tail: s8mali_lazy=1 s8dvfs_big=1807 sweetfb_fpslog=1 sweetfb_hz=60 (images gl45; scripts in the job tmp dir are not in git: build-gl45.sh = make-boot-kernel.sh with CPUS=8 and the args of gl40 minus glerrors/glframes/sweetfb_shot).
- NEXT: (1) zero-copy flip (sweetfb_flip=1|2 exists in SweetFramebuffer, never run on this phone as far as I know) would remove the 14 ms copy; (2) render gap ~45 ms: backboardd render thread (use glprof=3 + hook log pull); (3) GPU reports gpu-opt-*.md (keep IOSurface GPU mappings alive after close; sweeps at IOSurface lock/unlock; merge vertex+fragment submits).
- Agents' work of the evening (unpushed kernel patches 0185 MCT log-only, 0190 thermal stand-in, 0200 backlight, 0201 vsync poll, 0210 multitouch+palm in local commit 008f805; analyses hw-02/04/05/06/09-10/11/18/19 in this folder, loader code s8x_04_idleprobe.c, bt_probe.c, wifi_w4.c not wired into the loader).

## 2026-11-30 01:15: S8CALLS found the missing frame time; surface recycle (0175) takes +20% fps (phone runs gl48/gl49, kernel v197/v198)
- Patch 0174 (S8CALLS, always on) times the IOSurface and IOMFB user clients per selector every 5 s. Result (gl48): IOSurface sel 0 (Create) x1851 at 8.4 ms = 15.6 s of ~95 s; everything else negligible (IOMFB SwapEnd 19 us, lookups 1 us, WrapClientImage 0.2 ms). backboardd creates a 1440x2960 BGRA surface (21,413,888 bytes) about once PER FRAME; each create allocated and bzero'd 21 MB on the render thread. (Why CA does not reuse its surfaces like real iOS is still unknown: agent report gpu-opt-ios-path.md suspects our stand-in defeats CA's 2-slot cache.)
- Patch 0175 (default on, opt-out boot-arg s8surf_norecycle=1): freed full-screen surface memory is parked (max 4, only if nothing else maps it) and zeroed by a background thread; the next create of the same size takes it clean. gl49: create 8.4 -> 2.1 ms mean, pool ~83% hits in steady state (misses while it warms up and when CA's in-flight count grows), swaps/s 20.1 -> 24.1. Big-core governor: 172 changes, 0 unstable.
- Remaining per-frame kernel cost (gl49): Create 2.1 ms (misses), Mali submits ~4.1 ms each (cache sweeps 2.9 ms of it, ~24.6 MB swept per submit = the 21 MB screen surface is swept every submit) x ~2 per frame, WrapClientImage 0.2 ms. ~12 ms of a ~41 ms frame; the other ~29 ms is userland (CA, Mesa, hook surface_changed ~4%).
- NEXT (ranked): (1) pool prefill: on a miss let the thread allocate+zero an extra buffer so the pool grows to the in-flight count (-2 ms/frame); (2) stop sweeping the screen surface every submit: pre-clean recycled buffers in the zero thread and seed them as swept (SweetSurface precleaned flag + S8Mali surfaceBO seed_valid/seed_seen), or find why its seed moves between the 2 submits of a frame (-3 to -6 ms/frame); (3) find why CA creates a surface per frame (would remove the churn entirely); (4) zero-copy flip (needs the user to look at the screen); (5) merge vertex+fragment submits (gpu-opt-userland.md R1).
- BOOT on the phone = gl49 (kernel v198 = patches up to 0175 + the agents' 0185/0200/0201/0210, args ... s8mali_lazy=1 s8dvfs_big=1807 sweetfb_fpslog=1 sweetfb_hz=60). Boot payload 16,688,xxx of 16,777,216 bytes: ~88 KB headroom. Patch 0190 (thermal) does not apply, see hw-05-thermal.md.

## 2026-11-30 01:40: looking at the screen from the logs (tools/shot-decode.py + sweetfb_shot=5 thumbnails, 96x197, up to 12 per boot)
Decoded the 9 thumbnails of the gl43 run (s8mali_lazy=1, big cap 2314, panel 10 Hz) and looked at them: lock screen with the blue gradient wallpaper, clock, status bar and home indicator all correct; the iOS first-run Setup Assistant pages ("Written and Spoken Languages" with list rows, heading and blue button; "Quick Start" page captured mid page-transition; a language list) have correct layout, no tearing, stale bands or garbage at this resolution. So the lazy sync (s8mali_lazy=1) shows no layout-level corruption; fine-detail corruption cannot be judged at 96x197. The phone is still in the Setup Assistant (not set up). Shot 6 (mid transition) shows a dark grey left third next to a black right two thirds: probably the outgoing page; if the user's "window border" bug is this kind of band, it needs a full-resolution look (sweetfb_shot only logs 96x197). The shots are decodable for any boot that had sweetfb_shot=5 (gl40..gl43 logs); the later images dropped the argument to make room in the boot line.

## 2026-11-30 02:45: surface pool finished (0176, 0177): swaps/s 27.2 (kernel v200, image gl51)
- 0176 (background refill after a miss) alone changed nothing (77.6% hits): the log's counters showed parked - hits = 3, i.e. the pool never overflowed, but creates (2304) exceeded parked frees (1767): ~23% of freed 21 MB buffers were not parked because of my own `getRetainCount() == 1` test (a user mapping still held the descriptor at free time).
- 0177 drops that test (the surface's own reference moves to the pool; other holders keep theirs). gl51: steady-state hit rate 100.0% (2176 hits, 0 misses), IOSurface create mean 372 us (the rest is warm-up; 8.4 ms before 0175), total create time 0.9 s per run (15.6 s before), swaps/s 27.2 (24.6 with 0175+0176, 20.1 before 0175). Big-core governor 160 changes, 0 unstable. No kernel trouble. Emulator freeze check passed for v200.
- Day total (display swaps/s measured by sweetfb_fpslog): ~5 at the start -> 12 (lazy sync, local GPU answers) -> ~22 (big cores un-stuck from 741 MHz by 0173, panel copy 10 Hz -> 60 Hz) -> 27.2 (surface pool).
- Phone BOOT = gl51 (kernel v200, patches to 0177). The recycle pool holds up to 4 x 21 MB; opt-out boot-arg s8surf_norecycle=1.
- Remaining ranked: (1) screen surface swept every submit (~24.6 MB per submit, ~8 ms per frame in submits' cache sweeps); (2) why CA creates one surface per frame; (3) zero-copy flip (needs the user's eyes); (4) merge vertex+fragment submits; then the user-decision items in hook-free-path.md.

## 2026-11-30 12:40: 0181 write-combined Mesa buffers (s8mali_wc=1) BREAKS the GPU: do not enable as implemented
- gl54 (user next to the phone, swiping): smoother, "feels like 30", graphical bugs unchanged; during REAL swiping the display ran 15.5 swaps/s (earlier 24-27 were measured with no one swiping). SYNCBIG: no buffer >= 4 MB is ever swept; the 17-24 MB swept per submit are ~21 ordinary Mesa buffers of ~1 MB (CPU-written through a cacheable mapping). 0179 (seed on the surface) had no effect; the rare "list not used" case (3 times) is not the cause.
- gl55 (s8mali_wc=1): 28 GPU fault lines (job did not finish, JS_STATUS 0x58 = data invalid, JOB_RAWSTAT 0x20000 JS1 / 0x10000 JS0, no MMU fault), swaps/s 9.1; the user saw the whole screen go black briefly whenever new things were drawn (the driver resets the GPU after each failed job), static screens normal. Cause not proven: suspect the write-combined user mapping vs the kernel's cacheable alias of the same pages (mismatched attributes) or a missing ordering before the job. BOOT put back to gl54.
- Ideas that need no new mappings: (a) split the sweep of the ~20 buffers across the four Mongoose cores (DC CIVAC by VA is coherent across cores; ~2.2 ms -> ~0.6 ms per submit); (b) sweep only the buffers Mesa really wrote since the last submit (needs a dirty signal: pmap modified bit per page, or Mesa-side hints); (c) map the kernel alias with the same write-combine attribute too and retry s8mali_wc.

## 2026-11-30 13:05: pool eviction (0182) fixes the collapse under real use (kernel v205, image gl56, user at the phone)
- gl54 (0177 pool): under real swiping the pool parked ~455 buffers and then none for the rest of the run (hits stuck at 452, 828 misses, creates 5.3 ms each, 7.9 s total): its 4 slots filled with other large surfaces (9.4 MB, 3.1 MB from apps) that no later create asks for. Display 15.5 swaps/s (min 5.9).
- 0182: when the pool is full the oldest parked buffer of a DIFFERENT size is evicted (freed outside the lock). gl56: 2354 hits / 14 misses over the whole run (192 hits per 4 log lines, 0 misses in every stretch), create mean 385 us, 0.9 s total, swaps/s 26.6 (min 22.1, max 29.9), GPU faults 0.
- State: BOOT = gl56 (kernel v205 = patches to 0182; 0181 s8mali_wc stays OFF: it makes jobs fault). Remaining ranked: (1) split the ~20 Mesa buffer sweeps (17-24 MB, 2.2-2.8 ms per submit, ~4 submits per frame) across the 4 Mongoose cores; (2) the graphical bugs the user sees (items not drawn properly; static images fine): need the user's description or a larger screenshot (sweetfb_shot is 96x197); (3) hook-free path decision (hook-free-path.md).

## 2026-11-30 13:45: parallel cache sweeps (0184) and big screenshots (0183) on the phone (kernel v207, image gl58, user at the phone)
- 0184 (3 helper threads + caller, pieces of 1 MB, 50 ms deadline fallback, opt-out s8mali_nopsweep=1): works, no GPU faults, no fallback message, pool 2931 hits / 13 misses. Sweeps per busy submit 2.97 -> 1.59 ms (this run swept less: 17.0 vs 24.2 MB per submit, so per MB only ~24% faster: 0.123 -> 0.094 ms/MB, far from 4x: suspects: helpers placed on the slow A53 cores 4-7 by the scheduler, wake latency, or memory bandwidth); submit 4.18 -> 2.50 ms. Swaps/s 22.6 (min 7.4) vs 26.6: not comparable (different screens/load).
- 0183 (sweetfb_shot=105 = big shots 192x394, up to 6): worked (cells 2364 per shot). gl57/gl58 shots show clean lock screen ("hello" greeting cycling languages), mid-unlock slide (lock screen at the top, black below), setup pages (language list, "Land oder Region waehlen", "Schnellstart" with the white "Hello" card and the colourful home-screen card, German UI by now). No clear corruption seen at this resolution; one oddity to check against the real screen: "Land oder Region waehlen" shows BOTH the small centred nav title (top) and the large title (middle) at once (iOS shows the small one only after scrolling the large one away), the shot may simply be mid-transition.
- The point-sampled shots cannot show thin lines, fine text details, the copy to the panel, or flicker. Still waiting for the user's concrete example of the bug.

## 2026-11-30 14:25: zero-copy flip (sweetfb_flip=1) tried properly: it works but shows wrong frames; left OFF (images gl59-gl62, user watching)
- gl59: pool slots (18 MiB) were smaller than backboardd's display surfaces (21,413,888 bytes) -> every surface refused -> 0 flips. 0185: slot 21 MiB. gl60: flips engaged (~38 per 5 s) but only ~30%: the 4-slot pool was full (8 "scan-out pool full" lines, 10 of 22 creates got a slot). 0186: 8 slots (168 MiB, 0xc1000000-0xcb7fffff). gl61: 86% of swaps flipped, copy time 1800 -> 454 ms per 5 s, no latch warnings, but swaps/s only 18.1 (flip=1 makes every SwapEnd wait for the latch) and the USER SAW FLASHING OF WRONG FRAMES when moving around.
- Likely cause (not proven): copy (async thread, <= 60 Hz, 16 ms per copy) and flip (CA's thread) hand over to each other: the panel buffer copy of an older frame can reach the screen for one refresh just before a newer flip latches (flipHome after a copy), and/or CA draws into a scan-out surface that is still being scanned out (SwapWait returns at once). Next attempt would be sweetfb_flip=2 + serialising copy/flip order (a frame sequence number checked under fPresentLock), only worth it if the copy load matters.
- gl62 (kernel v209 = patches to 0186, NO flip): the user confirmed the flashing is gone ("yes"). This is the best configuration so far: pool recycle with eviction (0175-0182), parallel sweeps (0184), big-core DVFS (0173, cap 1807), 60 Hz panel copy.

## 2026-11-30 15:10: HAPTICS (#13) hardware path proven from the loader; touch/buttons state (images gl64..gl66, user at the phone)
- hapticprobe=1 (150 ms) gl65: every register step ok (MAX77865 id 0x65 rev 2 on hsi2c_32 0x10970000, MCONFIG 0x82 -> 0xc2, boost FORCE_EN, PWM1 timer counts at 26 MHz, TCNTB1 0x4f4 / TCMPB1 0x1bb = 20.5 kHz 65% duty, TOUT1 pin gpd0-5 already function 2 from S-Boot) but the user felt nothing beyond the stock S-Boot buzz at every reboot. hapticprobe=2 (300 ms) gl66: "Buzzed". So the path (identical to Samsung's max77865_haptic.c: motor_vdd_en is dead code there too) works; 150 ms is simply too short to notice next to the stock buzz. NEXT: a kernel service (S8Haptic) doing the same through the kernel's I2C and PWM access, then find what CoreHaptics/hapticd/backboardd ask for (AppleHapticsSupport, AppleActuatorDeviceUserClient, AppleSPUHapticsManager*; entitlement com.apple.private.aea.haptics.user-access held by backboardd) and answer exactly that.
- TOUCH (#11), gl64 s8touch2=1 log: ids 0,1,2 many downs (97/36/9): multi-touch works; ids 3,4,5 once (a 3-contact burst low on the screen: three-finger test or an unrejected palm), id 7 at (0,0) once at the start (ghost contact: filter it); palm rejection is silent in the log. User feedback on palm/multi-finger/phantom taps still missing.
- BUTTONS (#12): already native at the HID level (sweet_hid_key: Power=kHIDUsage_Csmr_Power, Volume Increment/Decrement, Menu=Home from Bixby); log shows Power presses and a Power+VolDown+Bixby chord. No volume HUD expected without audio.

## 2026-12-05 night: frame path, patches 0298 and 0299 (written and apply to the series; NOT yet built or run when this was written)
Reading of the 0153/0185 code explains the wrong frames of the zero copy flip (gl61) by two ordering faults:
1. `present()` called `flipHome()` BEFORE copying: the panel buffer, holding an old picture, was on the screen for the length of
   the copy (about 14-16 ms) every time a swap fell back to copying (14 % of swaps in gl61).
2. The copy thread could still hold an older record while a newer frame was flipped to, and then copied it and switched back.
0299: copies go into the panel buffer first (preceded by the shown surface) and the switch follows; swaps are numbered and stale
copies dropped; the display-off fade copies the shown surface first. Not proven until the user has seen it (flashes are transient).
0299 also copies frames on the caller plus three helpers bound to logical CPUs 1..3 (`osfmk/kern/s8_pcopy.c`, opt-out
`sweetfb_nopcopy=1`, `s8par_bind=0`), binds the 0184 sweep helpers the same way, and cleans flipped surfaces on those cores.
The log line `S8PCOPY: last 128 frame copies N us each` is the measurement (before: 14-16 ms on one thread, gl45).
0298: `s8mali_corerot=<n>` restricts every nth job to one shader core, rotating; `S8MALI: CORES:` reports which of the 20 cores
finished work alone and which failed.

## 2026-12-06 night: glshare=1 (frames drawn straight into the IOSurface memory by the GPU, no copy-out) measured on the current kernel (boot gs1, kernel v310 = patches to 0309, libs8gl as installed)

- Control (boots ip1 and gclk1, glshare off): every frame "1 picture copied out", mean frame 86-92 ms of which 18.5-19.5 ms copying out (glReadPixels into the IOSurface), 0 drawn in place. [E: python tools of the job dir, fr.py over the frame lines.]
- gs1 (glshare=1 glerrors=1 sweetfb_shot=5): 77 of 77 frame lines "0 copied out, N drawn in place", mean copy-out 51 us, mean frame 61 ms (-30 %), handing on 2.4 ms, waiting 0.45 ms. Swaps/s over the run 7.7-11.7 (the boot is CPU heavy, so not a clean fps comparison). 0 GPU faults, 0 panics, no S8PANIC.
- GL errors 0x501 only on surfaces whose pitch is not 64-aligned (e.g. 194x237 pitch 776, 60x60 pitch 256, and also 1125x2436 pitch 4500 and 1271x1823 pitch 5088 once each): those fall back to the copy path as designed. [E]
- Picture check from the sweetfb_shot=5 thumbnails (96x197, decoded with tools/shot-decode.py): Settings Wi-Fi page and the keyboard come out with the right layout, colours and no torn or missing regions at that size. [E for what the thumbnails show; fine detail not judged, only the user's eyes could.]
- The hook reads glshare from the kernel's boot-args string (arg_get), so it has to stay on the boot line (not covered by the 0308 defaults). Default in the hook source is still 0.

## 2026-12-06 night: cache sweep switches on top of glshare=1 (boots gs1, gs3, gs4; kernel v310)
| boot | switches | mean submit | mean sweeps in it | mean frame (GL lines) | faults/panics |
|---|---|---|---|---|---|
| gs1 | glshare=1 | 1474 us | 1245 us | 61.1 ms | 0 / 0 |
| gs3 | glshare=1 s8mali_lazy=1 s8mali_skipunmapped=1 | 751 us | 547 us | 62.0 ms | 0 / 0 |
| gs4 | glshare=1 s8mali_skipunmapped=1 | 1725 us | 1442 us | 68.3 ms | 0 / 0 |
- The sweep saving (-55 %, -720 us per submit) comes entirely from s8mali_lazy=1 (IOSurface buffers swept only when their seed moved); s8mali_skipunmapped=1 alone saves nothing (only ~64 KB per submit is unmapped). [E]
- The mean frame time did not move (61 vs 62 ms): the frame is not limited by the submit sweeps on this boot (CPU saturated by the boot load, Mesa/userland time dominates). [E for numbers, G for the reason]
- gs3 thumbnail 6 (Settings Wi-Fi page) shows ghosted, overlapping text rows that gs1 did not show; the other 11 look right. It may be a mid-transition frame, it may be stale pixels from lazy sweeping; not decided. Keep s8mali_lazy OFF until a clean run shows no ghosting. [E for the image, G for the cause]
- Decision: nothing changes in the defaults. glshare=1 stays the one proven win of this round.
