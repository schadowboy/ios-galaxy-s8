# Hardware item 5: thermal (analysis, test design, IOKit stand-in)

Status: written without hardware access. Nothing below was run on the phone. Verified = read from the patches; unverified = everything about runtime.

## 1. What exists (read from patches 0136, 0141, 0142)

CPU governor (0136, osfmk/kern/s8_acpm.c, thread `s8g_thread`, boot-arg `s8dvfs=1`):
- Sensor: max over TMU sensors 0..5 of block 0x10080000 (`s8t_read_max`).
- Levels: thresholds `s8g_thr = {75, 85, 95}` C -> level 1/2/3; `s8g_reset_c = 105` C.
- Frequency cap per level `s8g_cap_idx = {0, 2, 5, 8}` = 1690 / 1248 / 832 / 455 MHz (comment in patch).
- Release: a level drops only when `level(temp + 3)` is lower, i.e. 3 C of hysteresis below the threshold; it can drop several levels at once.
- Overtemp: temp > reset_c on 3 consecutive samples -> `s8_reset_to_recovery("overtemp")` (phone reboots to recovery).
- `s8therm_max=<V>` (accepted only for 50..90): shift = V - 75, applied to all three thresholds AND to the reset temperature. So V=50 gives 50/60/70 and reset 80.
- `s8therm_off=1`: no TMU map, no thermal handling at all.
- Log lines: `S8DVFS: start interval=%u ms ... therm=on thr=a/b/c reset=r` (proves the thresholds in effect); `S8DVFS: tmu sensor %u trim=... code=...` (once); `S8DVFS: thermal level %d -> %d (temp=%d C raw=%u)` on every level change in either direction; `S8DVFS: OVERTEMP ...`.

GPU (0141 reading, 0142 cap, needs `s8gputmu=1` and `s8gpudvfs=<busy kHz>`):
- `s8t_gpu_read` reads sensor 0 of block 0x10084000 (calibration identical to CPU). The ISP sensors 1,2 (0x10084040 bits 17:9, 0x10084044 bits 8:0) are NOT read anywhere.
- Log line each governor loop with `s8gputmu=1`: `S8DVFS: gpu temp=%d C raw=%u`; the first read also logs `S8DVFS: gpu tmu trim=... CONTROL=... STATUS=...`.
- `s8_gpu_cap_khz()` (called by the Mali driver idle/thermal thread every 200 ms and on submit): trips `{85, 95, 105}` C -> 546000 / 455000 / 338000 / 260000 kHz for level 0..3; release when `t < trip[level-1] - 3`, one level per call. `s8gputrip=<C>` (nonzero) makes the trips `C, C+10, C+20` (no clamp, no reset path for the GPU).
- The cap is applied by `gpu_set(cap, "thermal cap")` in the Mali driver; it prints through the driver's `P(...)` logger (exact text of `gpu_set` is in 0142/0138; grep the serial log for `thermal cap`).
- No GPU overtemp reset exists. The CPU overtemp reset only looks at CPU sensors.

Not exercised on hardware before: CPU levels 2 and 3, all release paths, GPU levels 2/3 and release.

## 2. Test design (no hot phone needed)

Principle: shift the thresholds down to just above the cold-start temperature (about 30-40 C) so a short CPU/GPU load walks through all levels, then stop the load and watch the release. Each step needs the preceding `gpu temp=` / `thermal level` log lines as proof, and the phone must be watched by the serial/log channel only (no extra writes).

Safety: the CPU reset threshold moves with `s8therm_max`. With the minimum V=50 the reset is 80 C, still safe for the real silicon (DT critical is far higher) and above anything a short test reaches; never combine it with a heat source. If the idle temperature is already above 47 C, let the phone cool first (level 1 at 50 would trigger immediately, which is itself a valid level-1 test but not a level test sequence).

Limit: the CPU shift cannot go below 50/60/70 C (the 50 lower bound in 0136). Reaching 60 and 70 C on the CPU needs real load (all 8 cores busy, `s8dvfs=1` so the governor raises clocks) for some minutes; the GPU side has no such floor, so it is the cheap way to prove its levels.

### Set A: GPU levels 1-3 and release (cold phone friendly)
Boot-args: `s8dvfs=1 s8gputmu=1 s8gpudvfs=546000 s8gputrip=<T0>` where T0 = idle GPU temperature (read it first from a run with only `s8gputmu=1`, line `gpu temp=`) + 3. Trips are then T0, T0+10, T0+20.
- Level 1 (455 MHz): GL load (the existing stress clients) until `gpu temp` >= T0; expected log: `thermal cap` setting 455000.
- Level 2 (338 MHz) at T0+10, level 3 (260 MHz) at T0+20: a cold phone rarely reaches +20 C above idle in a short test; use `s8gputrip` = idle+1 for levels 1/2 only, or a second run with idle-8 for 3 (trips idle-8, idle+2, idle+12 give level 1 at once, level 2 after a few degrees).
- Release: stop the load. Expected: cap goes up by one level each time `gpu temp` falls below `trip[level-1] - 3` (one step per 200 ms call, so 3 -> 2 -> 1 -> 0 quickly once cool). Proof is the sequence of `thermal cap`/`gpu_set` rates 260000 -> 338000 -> 455000 -> back to the busy rate 546000 on the next submit.
- Caveat to record: the GPU temperature only updates when the CPU governor thread runs (`s8dvfs=1` required) and only in the governor loop (interval `s8dvfs_ms`, default 200 ms per 0136 or 500 ms per the 0141 comment).

### Set B: CPU levels 1-3 and release
Boot-args: `s8dvfs=1 s8therm_max=50`. Thresholds 50/60/70, reset 80 (the start line prints `thr=50/60/70 reset=80`).
- Load: burn on all cores (the existing CPU stress). Expected: `S8DVFS: thermal level 0 -> 1 (temp=50..51 C ...)`, then `1 -> 2` at 60, `2 -> 3` at 70.
- Release proof: stop load; expect `thermal level 3 -> 1` (or stepwise) when temp+3 < the threshold, i.e. at 66 C for level 3 -> 2, and so on; the final `-> 0` at 46 C or less. The release lines show `temp` 3 C or more below each threshold.
- If the idle phone is already warm, use a single step: `s8therm_max=60` (60/70/80, reset 90) only if the phone is below 55 C.

### Set C: stand-in reading (item 3 below)
Boot-args: `s8dvfs=1 s8gputmu=1 s8thermd=1` (plus any of A/B). Log lines `S8THERM: AppleDieTempController registered (cpu=TMU gpu=s8_gpu_temp_c)` and `S8THERM: cpu die N C gpu M C` on each 5 C step. In iOS: `ioreg -l -w0 | grep -A12 AppleDieTempController` shows `temperature`, `cpu-temperature-c`, `gpu-temperature-c`.

### Negative test
`s8therm_off=1`: no `thermal level` or `tmu` lines at all; the stand-in then still reads the CPU block on its own and works (its own mapping), only the GPU value stays absent.

## 3. IOKit stand-in: patch 0190 (xnu/patches/0190-s8-thermal-standin.patch)

Contents: new file `iokit/Kernel/arm/S8Thermal.cpp` + `iokit/conf/files.arm64` line + a personality in `iokit/KernelConfigTables.cpp` (provider IOResources, same as SweetBattery, match category AppleDieTempController). It does not touch `osfmk/kern/s8_acpm.c`.

Behaviour:
- Default off: `AppleDieTempController::start` returns false unless boot-arg `s8thermd=1`, so the matched personality is inert.
- Classes `AppleDieTempController` and the subclass `AppleVTempDispatcher` (both found by IOServiceMatching of either name; only the first is instantiated by the personality, add a second personality later if thermalmonitord needs a separate VTemp object).
- Reads the CPU TMU (block 0x10080000, read-only, a copy of `s8t_read_max`'s decoding) every 2 s from a workloop timer; GPU value taken from the exported `s8_gpu_temp_c` (written by the governor with `s8gputmu=1`; the stand-in never maps the GPU block itself, because its clock is unproven).
- Properties: `temperature` (centi-degrees, inferred unit), `cpu-temperature-c`, `gpu-temperature`, `gpu-temperature-c`, `sensor-count`, `IONameMatched`=`dietempctl,t8015`.
- `registerService()` is called after the first poll, so thermalmonitord never sees an empty object (same order as SweetBattery).
- Read-only: it cannot throttle or reset.

What thermalmonitord needs that this does NOT provide (from ios-hw-map.md and ios-iokit-map.md):
- AppleCLPC / ApplePPM services and user clients (the throttle channel), AppleSMC + AppleSMCSensorDispatcher, ApplePMPThermal, the `AppleARMPerformanceControllerDVDFactor1-hip/-lpm/-slowloop/-upo` properties (on AppleCLPC), AppleHDQGasGaugeHID, AppleC26Charger, AppleOrionManager, AppleARMBacklight, `AppleDieTempControllerUserClient`. Without them thermalmonitord probably still loops on IOServiceFirstMatch (inferred in ios-hw-map.md); the stand-in only removes the AppleDieTempController wait.
- Real property names: the temperature key names/units of Apple's AppleEmbeddedTempSensor were NOT extracted from the kext here; `temperature` in 1/100 C is a guess. Next step: read AppleDieTempController's property getters in the kext (`ios-re` index) and adjust the keys; a user client (`AppleDieTempControllerUserClient`) is likely required for the actual reads.

## 4. Verified / not verified
- Verified: the patch applies (`git apply --check`) against synthetic reconstructions of the three target contexts (new file hunk exact, files.arm64 context copied from 0062/0133/0150/0151, KernelConfigTables context copied from 0062). The two shared files could not be reconstructed with `mk-base.sh` (no XNU base tree in the worktree), so the real check is `chk-patch3.sh` run by the integrator with 0190 last; the KernelConfigTables hunk may need an offset or context fix if later patches (0173..0189) touched the same lines.
- Not verified: compilation (never built; uses only APIs seen in SweetBattery/S8Mali), any runtime behaviour, the levels 2/3 and release paths, TMU block clocks at the time of read, the unit of `temperature`, whether thermalmonitord is satisfied.
- Payload: about 6 KB of C++, negligible for the 16 MiB limit.
- Open from the task: ISP sensors (GPU block 0x10084040 bits 17:9 and 0x10084044 bits 8:0) are not read by 0141 and not by the stand-in (adding them needs s8_acpm.c, off limits here; they could be read in S8Thermal.cpp behind `s8gputmu=1` once the GPU block is proven alive).

## Lead's note, 2026-11-30 00:25: patch 0190 does NOT apply on the real stack (CI run 46320731474 skipped it)
Both hunks failed ("patch failed: iokit/conf/files.arm64:19" and "iokit/KernelConfigTables.cpp:95"). The agent built them against /root/work/xnu-gpu, which is older than the series. Fixes needed before it can be built:
- files.arm64: after patch 0167 the S8 block reads S8Mali.cpp, S8Rtc.cpp, S8Scaler.cpp (S8Agx.cpp was removed), then SweetHID.cpp, IOHIDEvent.cpp, IOHIDEventServiceQueue.cpp; the S8Thermal.cpp line goes after S8Scaler.cpp with 3 lines of context each side. (0200/0201 add their S8Backlight/S8Vsync lines in the same block: apply order is by number, so 0190 comes first.)
- KernelConfigTables.cpp: the true text around the SweetBattery personality is unknown here (patches 0016..0155 edit it, base file not available offline). Either regenerate the hunk from the Mac's tree (read dxb/xnu/iokit/KernelConfigTables.cpp on the runner) or avoid the personality: create the service from an existing stand-in's start() (as S8Scaler is created by its provider) so no table edit is needed.
Value is low for now (thermalmonitord only reads a die temperature); parked behind the performance work.

## Throttle levels on the phone, 2026-12-05 (kernel of 0296, unattended boots, no panic, no failed frequency change)
- cpu1, `s8therm_max=60 s8gputmu=1 s8gpudvfs=546000 s8gputrip=40`: CPU thresholds 60/70/80, reset 90; temperature 41..63 C;
  CPU level 0<->1 engaged and released (53 changes into level 1). GPU cap 455 MHz at 41 C, 338 MHz at 50 C.
- cpu2, `s8therm_max=50 s8gputmu=1 s8gpudvfs=546000 s8gputrip=30`: thresholds 50/60/70, reset 80; temperature 41..62 C;
  CPU levels 0->1->2 and back 2->1->0. GPU cap 338 MHz at 41 C, 260 MHz at 50 C.
- Not exercised: CPU level 3 (needs 70 C at the lowest setting, not reached without load); GPU release back to a higher cap
  (the temperature only rose during these runs).
- `s8mct=1` printed nothing because 0185 uses kprintf, which is not in the log; 0297 changes it to printf.
