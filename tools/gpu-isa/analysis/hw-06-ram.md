# HW item #6: RAM (second 2 GiB) - analysis and design (2026-11-29)

Status: ANALYSIS + inert range table only. Nothing built, nothing run, no XNU patch
written (deadline). New file: `shim/dreamlte/s8x_06_ram2.c` (not included anywhere).

## Facts (from Samsung tree s8kernel-tgp-p, exynos8895-dreamlte_common.dtsi / -rmem.dtsi)
- DRAM nodes: 0x80000000+0x3C800000 (to 0xBC800000; 0xBC800000-0xC0000000 is a hole, secure world),
  0xC0000000+0x40000000, 0x880000000+0x80000000 (today's XNU bank, loader.c XNU_RAM_BASE).
- reserved-memory in the low bank: 0x80002000+8K, TIMA 0xB1000000+2M, 0xC0000000+64K,
  0xC0400000+228M, 0xD0000000+20M, ION 0xE3C00000+56M / 0xE7400000+52M, abox 0xEA800000+4M,
  0xF3400000+24M, 0xF4C00000+144M, 0xFDC00000+32M, 0xFFC00000+4M.
- Hole-free usable low ranges (16K aligned, first 1 MiB skipped): 0x80100000-0xB1000000 (783 MiB),
  0xB1200000-0xBC800000 (182 MiB), 0xD1400000-0xE3C00000 (296 MiB), 0xEAC00000-0xF3400000 (136 MiB).
  Total ~1.36 GiB; the rest of the low 2 GiB is firmware-owned.

## How XNU consumes DRAM today
loader.c fills boot_args physBase/memSize (= 0x880000000 / 0x80000000). XNU arm64:
`arm_vm_init` sets gPhysBase/gPhysSize, builds the physmap (ptov_table) for one range;
`pmap_bootstrap` sets avail_start/avail_end and vm_first_phys/vm_last_phys; `pa_valid()`,
pv_head_table and pp_attr_table are indexed by `pa - vm_first_phys`; `pmap_next_page` hands
pages from one linear range. A PA outside [vm_first_phys, vm_last_phys) is treated as
unmanaged (I/O) -> using it as normal RAM breaks pmap. So one contiguous range is hard-wired.

## Options
1. Extend physBase down to 0x80000000 with memSize covering both banks: 34 GiB span, pv tables
   and physmap sized for the 32 GiB hole -> REJECTED (memory waste, maps firmware/secure holes).
2. Second managed region: patch pmap (pa_valid, pa_index, pv/pp tables per region),
   arm_vm_init physmap (extra ptov_table entry), pmap_next_page (continue into region 2),
   ml_static/kernel-managed checks. Correct but touches the hottest code; 4+ patches.
3. RECOMMENDED first step: region 2 = only 0x80100000-0xB1000000 (783 MiB, one range, no
   carve-out inside), still requires option 2's machinery but with exactly one extra range,
   boot-arg `s8ram2` default OFF, ranges handed through ADT /chosen property `s8ram2-ranges`
   (s8x_ram2_serialize()).

## Planned patches (not written): 0195 arm_vm_init extra physmap range; 0196 pmap pa_valid/
pa_index two-range + table sizing; 0197 pmap_next_page/pmap_free_pages second range;
0198 loader+ADT property and boot-arg gate.

## Risks / verify first (wrong map = panic in arm_init, no self-recovery)
- Where S-Boot, our shim (shim/dreamlte), the ramdisk and the bootloader data area physically
  live: if any is in 0x80000000-0xB1000000 it must be excluded. Check the shim link address first.
- The stock ramoops/sec_debug location also comes from bootargs (ess_setup=0x86000000!):
  0x86000000 is inside range 1 -> must be carved out (size from sec_debug driver) before use.
- DMA-capable firmware (modem, abox, DECON framebuffer) must not be in region 2.
- Payload limit 16 MiB unaffected; larger pv tables grow kernel bootstrap memory slightly.
- Test order: first boot with s8ram2 only logging the parsed ranges (no use), then use region 2.

## Stage 1 (log-only) follow-up, 22:41 - NOT DONE
- loader.c does not edit the ADT (the ADT comes prebuilt in the SWEETXNU payload from
  mkadt_dreamlte.py), so a /chosen `s8ram2-ranges` property needs either an ADT editor in the loader
  or a builder change. Neither was written; patch 0195 and s8x_06_loader_hook.diff were NOT created.
- Physical placement found: S-Boot hands the initrd (payload) in the LOW bank (loader.c LOW_RAM_BASE
  0x80000000, "initrd must be in the low bank"); the boot framebuffer is at 0xCC000000 (inside the
  0xC0400000+228M carve-out). The exact initrd address and the shim/S-Boot location were NOT verified.
  Range 1 (0x80100000-0xB1000000) very likely overlaps the initrd copy, so it is unusable until
  the initrd and ess_setup 0x86000000 are carved out.

## Patch 0297 (2026-12-05): second managed region - written, applies to the replayed series, NOT yet built or run
Replaces the planned 0195..0198: ranges are fixed in the kernel (osfmk/arm64/s8_ram2.c), no loader or ADT change.
- Ranges (mask bits 0..3): 0x93000000+480 MiB, 0xB1200000+182 MiB, 0xD1400000+296 MiB, 0xEAC00000+136 MiB = 1094 MiB.
  0x80000000..0x93000000 stays out entirely (S-Boot, loader, sec_debug, initrd, DTB, Wi-Fi DMA, core trampoline, log ring).
- `s8ramtest=<mask>`: pattern write after 15 s through uncached mappings, verified at once and twice more 45 s apart. Run first.
- `s8ram2=<mask>`: own physical aperture entries, pa_valid/pa_index extended (page indices behind the main range), pv tables
  sized for the span, pmap_object offsets by page index, s8mali_pa_ok accepts the ranges, hw.memsize grows, pages handed over
  with vm_page_create at EARLY_BOOT. Default off. max_mem is left alone.
- Risk: a fault in the aperture setup is in arm_init and may leave no automatic return to recovery.

## 2026-12-05 23:13: first run of the memory test (kernel of 0297, image ramt, unattended) and fix 0300
- Panic before the first word was written: `kmem_alloc(..., 16777216, ...) failed with 3` out of `ml_io_map_wcomb` (a permanent
  I/O mapping of 16 MiB does not fit). The test code's fault; nothing is known about the memory yet. The panic reset to recovery.
- 0300 maps 1 MiB at a time with `ml_io_map_unmappable`, and caps the mismatch lines.
- Same run, `s8mct=1`: the MCT global counter runs at 24 MHz (240002 ticks in 240000 timebase ticks), G_TCON 0x100, all eight
  local timers idle (TCON 0, INT_ENB 0): free to use as the wake source for deep idle.

## 2026-12-05 23:36: first complete memory test on the phone (kernel of 0300, image all1, unattended, all hardware switches)
- `s8ramtest=15`: 1094 MiB of the low bank (all four ranges) written and verified three times (about 45 s apart): 0 wrong words.
  This tests the ranges through a write-combined mapping while iOS ran from the high bank; it does not yet show that iOS can use
  them (`s8ram2`).
- Same boot, per module: A53 and big-cluster frequency changes without a failure; `s8mali_corerot=4`: 120 jobs restricted to one
  core, every present core (0x17771777) finished at least 6, no failure; battery gauge, charger registers, APM mailbox, UFS,
  Wi-Fi attach/scan, Bluetooth port and HCI traffic seen as before. No panic. Peak sensor reading 64 C, so no throttle step.
- One GPU job fault: job 13 (fragment, JS0), translation fault reading address 0. The same fault (job 11 or 13, address 0) is in
  the logs gl25, gl36, gl42, gl50 and gl109 from before core rotation, so it is not from this batch. Later jobs ran. Open.
- Frame copy: `S8PCOPY: 3 helper threads` started; its timing line needs 128 copies and the idle screen made 23. The fps lines
  average 10.5 ms per copy in the 1125x2436 mode, which is not comparable with the older full-panel figures. Not measured yet.
- Not exercised by an unattended boot: touch, buttons, joining Wi-Fi (no credentials in the image), RTC write-back, deep idle.

## 2026-12-06 00:00: s8ram2 would not have booted; found in the emulator, fixed in 0301
- Emulator (both banks modelled), kernel of 0300 with `s8ram2=15`: halt 7 ms into the boot. The same kernel without the switch
  reaches iOS. Cause: the check `pa >= gPhysBase` in `arm_vm_page_granular_helper` (arm_vm_init.c), which the page mapped low bank
  ranges cannot meet. Never tried on the phone.
- Proof before spending a build: an emulator-only copy of that kernel with the one assert branch replaced by NOP boots iOS with
  `S8RAM: 1094 MiB added` (197003 free pages at hand-over), no panic in 330 s, 298 programs started (control: 301).
- 0301: the check accepts the added ranges; `S8RAM: use at N s:` lines every 30 s (low bank pages mapped, free pages in all);
  `s8burn=<s>` (+`s8burnat=`) CPU load for the thermal steps; the first `S8PCOPY` timing line after 16 copies; `FAULTDUMP` lines
  (job header, framebuffer descriptor) for the first three failed GPU jobs. Changed files compile locally; not yet run.

## 2026-12-06 00:22-00:37: s8ram2 on the phone panics; attribution; 0302 diagnostics
- Kernel of 0301, image all2 (`s8ram2=15 s8burn=75 s8therm_max=60`): panic about 40 s in, `pmap.c:3238 Assertion failed:
  (tt_free_entry_t*)pmap->tt_entry_free == NULL` out of `pmap_destroy` (a task exiting). At 30 s no low bank page was mapped.
- all3ram (`s8ram2=15`, no load): the phone was away for the same 132 s; it saved no log (the pulled one is all2's, byte for
  byte). all3burn (`s8burn=75 s8therm_max=60`, no s8ram2): full run, no panic. So the extra memory is the suspect; cause open.
- all3burn also: 480 single core GPU jobs, every one of the 20 cores at least 24, no failure; `S8PCOPY` 1644 us per copy of
  10705 KiB on four cores (16 copies, idle screen); thermal step 0 -> 1 at 61 C, peak 65 C, steps 2 and 3 not reached.
- 0302: `S8PTFREE` dump of the leftover subtables before that check, `S8PTLOW` for the first page table pages from the low
  bank, memory use line every 5 s; `isphysmem` in arm/caches.c and the check in vm_map.c's contiguous path now accept the low
  bank (both assumed one bank; found by reading, not shown to be the panic).

## 2026-12-06 00:45-01:10: cause of the s8ram2 panic found on the phone, fixed in 0303
- One range alone panics the same way (ram8, 136 MiB). A failing boot that follows a failing boot saves no log (twice).
- diag1 (kernel of 0302, `s8ram2=8`): low bank pages untouched until 30 s, used from about 35 s; `S8PTFREE` shows all four 4 KiB
  tables of one 16 KiB page on the free list. Their aperture addresses are off from the physical addresses by 0x1000 (va
  ...881c1000 for pa 0xebbc0000), so `pmap_tt_deallocate` cannot tell they share a page.
- Cause: 0297 gave the ranges aperture addresses that simply follow the previous entry. On the phone that entry ends 4 KiB off
  a 16 KiB boundary; in the emulator it ends aligned, so the emulator could not show it. (The alignment was suspected on 12-06
  00:28 and wrongly dismissed on the emulator's table.)
- 0303: the ranges keep the block offset of their physical address (as the block mapped entries do); the hand-over line prints
  the aperture address and a range that disagrees within a page is not handed over (`S8RAM: FAIL`). `s8therm_max` accepts 40.

## 2026-12-06 01:33-01:37: 0303 on the phone, all four ranges (full1)
- `s8ram2=15 s8burn=75 s8therm_max=45 sweetfb_fpslog=1`: full 180 s, no panic. All four ranges aligned and handed over (1094 MiB).
  Low bank pages mapped: 0 until about 40 s, up to 51736 (808 MiB) at 145 s. Free pages fell to 2311 at 120 s.
- Thermal: step 0 -> 1 at 49 C, 1 -> 2 at 56 C, peak 60 C; step 3 (65 C here) not reached.
- `S8PCOPY` 2110 us per copy of 10705 KiB (16 copies, idle screen).
- GPU: the job 13 fragment fault appeared again, with `FAULTDUMP` of job and framebuffer descriptor (1125x2436). The tiler context
  the descriptor points to (+0x540) is outside the dump.
- 27 `crashed ... Too many corpses` lines (all3burn 14, all1 8, both without the low bank). Cause not read; control boot next.

## 2026-12-06 01:45-01:55: control and repeat (ctl1 without the low bank, full2 with `s8ram2=15`; both `s8burn=75 s8therm_max=40`)
- Both ran the full time without panic. full2 had 41749 low bank pages mapped (652 MiB) at 170 s. Two clean boots with all
  ranges now (full1, full2).
- `CRASH` lines grouped by signature are the same with and without the low bank (all1, all3burn, ctl1 / full1, full2):
  sig 5 at shared cache 0x1d1c00894 (locationd, WirelessRadioMan) 36 37 38 / 39 37; sig 6 (speech, spotlight, poster processes)
  35 35 30 / 36 30; sig 9 driverkitd 1. The differing `Too many corpses` counts (8..34) are not a measure of crashes.
- Thermal with thr 40/50/60: step 3 entered and left repeatedly (ctl1 76 times, full2 12), no over temperature reset. Return to
  step 0 not seen (the limits are below the idle temperature of the test).
- GPU: the job 13 fragment fault in both boots, so it does not depend on the low bank.
- Screen idle in these boots (7 copies in the whole boot), no `S8PCOPY` figure.

## 2026-12-06: GPU job 13 fault, what is known and 0304
- Every phone boot with `FAULTDUMP` shows the same failure: fragment job, JS0, translation fault, read of address 0, in a
  1125x2436 frame with an AFBC colour target, pre frame shader mode 1 and a tiler context at descriptor + 0x540.
  It happens with and without the low bank.
- 0304 adds to that dump: the last 16 jobs (chain, job types, tiler polygon list before and after), the tiler context, the
  tiler heap descriptor, the frame shader descriptors and what their pointers point at. Not yet run.

## 2026-12-06: first full capture of the job 13 fault (gpu1/hunt, kernel of 0304)
- gpu1 (`s8ram2=15 s8mali_corerot=4 sweetfb_fpslog=1`): no fault; 640 single core jobs, all 20 cores at least 32, no failure,
  low bank active; `S8PCOPY` 1710 us per 10705 KiB. hunt1 no fault, hunt2 fault.
- `JOBHIST` (hunt2): jobs 5, 7, 9, 11 are fragment jobs without a pre frame shader and finish; job 13 is the first with one
  (framebuffer word 0 = 1, "always") and faults. Job 12 before it (four IDVS jobs) finished; tiler context and heap look normal.
- The frame shader descriptor starts 64 bytes before a page end, so the dump showed only its first half. 0305 dumps across
  pages, follows its pointers two levels (texture -> surfaces) and shows the AFBC header of the colour buffer. Not yet run.

## 2026-12-06: job 13 fault, whole descriptor (dcd1, kernel of 0305)
- All structures of the pre frame draw are present and plausible when read after the fault: positions, texture (1125x2436, its
  surface is the frame's own AFBC header, whose first entries point into the AFBC body), sampler, renderer state and shader,
  varyings, viewport, thread storage, tiler heap. No zero pointer found in what was dumped (the blend descriptor behind the
  renderer state was not dumped; the AFBC header only at its start).
- Fault rate so far: all1, ctl1, full1, full2, hunt2, dcd1 had it; all3burn, gpu1, hunt1 not.
- Next: three boots with `s8mali_syncall=1` (every buffer cleaned and invalidated around every job) to test stale memory.

## 2026-12-06: cause of the job 13 fault and fix 0306
- sync1..3 (kernel of 0305, `s8mali_syncall=1`): no GPU fault in any (without it: 6 of 9 comparable boots).
- Mesa (`pan_jm.c`) lists on a submit the batch's resources, its two pools, the tiler heap and the sample positions. The screen
  wide pools "Preload shaders" and "Preload RSDs" (`pan_screen.c`) are listed nowhere, and patch 0161 sweeps only listed
  buffers. The first pre frame job of a boot creates the preload shader and renderer state with the CPU and the GPU reads
  them at once.
- 0306: before a fragment job with a pre/post frame shader the kernel cleans and invalidates that descriptor's renderer
  state, blend descriptors and shader page (`PRELOADSYNC` lines; `s8mali_nopresync=1` turns it off). Not yet run on the phone.

## 2026-12-06 03:40-05:00: 0306 on the phone (kernel of dff974e)
- Preload sweep on (fix1-4, fix12, fix13; `s8ram2=15`, burn or core rotation): no GPU fault in any of the six, no panic; `PRELOADSYNC`
  shows the job: renderer state 0xb724000, shader 0xa004200. fix3 (`s8mali_corerot=4`): 640 single core jobs, every core at least 32,
  no failure.
- Sweep off (`s8mali_nopresync=1`; off8..off12, cool start): fault in 1 of 5 (off11, same job 13 signature, JOBHIST identical).
  Before 0306 the fault showed in 6 of 9 boots, and in 0 of 3 with every buffer swept (`s8mali_syncall=1`). Fault rate is
  below 100 % and varies; 0 of 9 boots with a sweep (6 preload sweep, 3 full sweep) against 7 of 14 without is the evidence,
  not a proof.
- off5, off6, fix7 died at about 70 s without a log: they started at 70-71 C and the test images reset at 70 C
  (`s8therm_max=40`). Not related to the fix. `hwrun.sh` now waits in recovery for 48 C (zone0 of /sys/class/thermal) first.
  Peak with `s8therm_max=40` is 67-68 C, so use 45 (reset 75) for load tests.

## 2026-12-06 19:10: Mongoose cluster at Samsung's stock 2314 MHz under the combined load (big1, kernel of 0306)
- `s8dvfs_big=2314 s8ram2=15 s8burn=75 s8therm_max=45 sweetfb_fpslog=1`, start at 25 C: 2314 MHz reached at step 0 (45 C), then 1937;
  with the test limits 45/55/65 the thermal governor holds the cluster at 1703 (step 1) and 1261 MHz (step 2). All big steps
  `stable=1`, none unstable, no panic, no GPU fault, peak 58 C. Burn: 721188 rounds, all 8 threads finished.
- Throttle steps 0 -> 1 -> 2 and back 2 -> 1 seen again (52 C release).

## 2026-12-07 bd1: three more carve-outs tested clean (kernel out-v322, patch 0312, `s8ramtest=1792`)
- Bits 8, 9, 10 = 0xF4C00000 +144 MiB, 0xFDC00000 +32 MiB, 0xC0400000 +188 MiB (up to the boot framebuffer at 0xCC000000): 364 MiB written through write-combined mappings, verified at once and again after 45 s: 0 wrong words in both passes (verify 3 was cut off by the display dump panic below). No abort on first access, so none of these is protected by the secure world, and nothing wrote into them during the test. [E: S8RAM lines, sweetlog-bd1.txt]
- Next bundle hands them to iOS (`s8ram2` default 1807 = bits 0-3 plus 8-10, 3142 -> about 3506 MiB usable) and tests bits 4-7 (ION 56 + 52 MiB, 20 MiB, 24 MiB) in the same boot (s8ramtest now only tests the bits that s8ram2 does not hand over). Unproven: whether the 188 MiB block holds modem shared memory that only becomes live once a modem driver runs (we have none).

## 2026-12-07 later: handover failure explained, remaining carve-outs tested (bd2-bd11, kernels out-v323/v324)
- The three silent boot failures (bd2, bd8, bd9: s8ram2=1807 = seven low bank ranges, phone back in recovery after 91 s, no log) are the physical aperture table: PTOV_TABLE_SIZE is 8, the main bank uses two entries and every range one, so seven ranges need nine and arm_vm_physmap_slide panics ("PTOV table limit exceeded") before the log writer exists. Bits 8, 9, 10 each alone (bd5-bd7: 1238, 1126, 1282 MiB added) boot; five extra ranges fit, six exactly. Patch 0316 raises the table to 16 entries (the VA padding keeps its 8-entry size). [E for each single-bit boot; G for the table limit as the cause of the 7-range failure until the 0316 kernel boots with 1983]
- Test results (write + three verifies, iOS running, 0 wrong words): bits 4, 5, 7 (ION 56 MiB at 0xE3C00000, ION 52 MiB at 0xE7400000, 24 MiB at 0xF3400000) and, earlier, bits 8, 9, 10 (364 MiB). Bit 6 (0xD0000000 +20 MiB) aborts on first access ("Unhandled implementation specific error", bd3): protected, excluded in code. [E]
- iOS fills what it gets: with 1094 MiB handed over, up to 680 MiB of it mapped and only 2-4k pages (about 50 MiB) free from 80 s on (bd11). [E]
- Default handover now bits 0-5, 7-10 = s8ram2=1983: 1590 MiB, 2048 + 1590 = about 3638 of 4096 MiB (89 %). The rest is firmware: 0x80000000-0x93000000 (S-Boot, loader, ramoops, initrd), TIMA 2 MiB, the 0xBC800000-0xC0000000 secure hole, 64 KiB at 0xC0000000, 0xD0000000 +20 MiB (protected), the boot framebuffer and the 40 MiB behind it, abox 4 MiB, 4 MiB at 0xFFC00000. Pending: boot with 1983 on the 0316 kernel.

## 2026-12-07 bd12: full handover boots (kernel out-v325, built-in s8ram2=1983)
- Ten ranges, 1590 MiB added, 228461 free pages at start, no panic in 243 s: the 16-entry aperture table (0316) was the cause of the bd2/bd8/bd9 failures. iOS had 1045 MiB of the low bank mapped at 120 s with 7732 pages (~120 MiB) free. [E]
- Bursty busy phase at t=100: 12489 sleeps, late <10 ms 10484 (84 %), <30 ms 501, more 131, max 354 ms; against 98 % within 10 ms on the 1094 MiB boots. More late wakes with more memory in use: not yet explained (candidates: memory pressure / compressor work in the same window, not the handover). Open.
