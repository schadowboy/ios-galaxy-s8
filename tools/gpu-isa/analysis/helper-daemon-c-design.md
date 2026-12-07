# Helper daemon (option C) design sketch, 2026-12-07

Status: design only, nothing built. Derived from hook-free-path.md (option C, B+C recommendation) and userland/s8mali/s8mali_drm.h. Statements marked [G] are guesses.

## What exists today
- Kernel S8Mali IOKit service: panfrost-style ioctls (SUBMIT, CREATE_BO, MMAP_BO, WAIT_BO, GET_PARAM, GEM_CLOSE) plus 0x7e (IOSurface memory as a GPU buffer, patch 0163), 0x7d (wait for a job number). Userland shim: userland/s8mali/s8mali_drm.c.
- The kernel AGX stand-in captures Apple's command lists (option A/B front end). The hook (userland/hook/eagl_s8.c, gl_osmesa_s8.c) instead replaces EAGL/GL inside the compositor and renders with Mesa onto IOSurfaces.

## What C adds
A launchd daemon of our own ("s8gpud", not an Apple process, so nothing is injected into Apple userland):
1. Opens S8Mali through s8mali_drm, owns the Mesa/panfrost instance (the part now inside the hook).
2. Receives work from the AGX stand-in. Transport [G]: an IOKit shared-memory ring that the stand-in exposes through IOConnectMapMemory64 plus a notification port (IODataQueue style), so the daemon sleeps until the kernel has a command list. One entry = {job id, command list address in the shared window, target IOSurface id(s), fence}.
3. Renders (today: only through the translator of option B; for the first milestone: a known test command, the S8GL test) into the IOSurface memory through selector 0x7e, signals completion by job number (0x7d), so the display path (AppleCLCD swap) waits on it like on any job.

## Milestones
1. Daemon skeleton under launchd: opens S8Mali, runs the existing s8gl_test draw against a surface, exits cleanly (proves launchd start, entitlement, surface BO path without the hook). [E needed]
2. Shared ring in the kernel stand-in with a test producer in the kernel (a synthetic "clear to colour" entry); daemon consumes it and fills the surface; kernel waits on the job number. Proves IPC, memory sharing, wake-up, fence.
3. First real AGX command list through the ring with CPU-executor output as oracle (option A code), then translator work of option B (constant colour, interpolated colour, textured quad with blend).

## Risks
- A launchd daemon needs the usual entitlement/sandbox setup in our root image; allowed under the "removable test scaffolding" rule only if it is part of the product path, so it must be a normal system service, not injected into Apple processes.
- Latency: ring wake-up and cache flushes between kernel and daemon (the GPU is not coherent; SUBMIT already cleans/invalidates) must not add to the 61 ms frame time. Measure in milestone 2.

Next action when the user says go: milestone 1.

## Correction (same day, after reading userland/s8mali/s8gl_test.c)
Milestone 1 is mostly there already: s8gl_test is a standalone program (header: no window server, "a launchd daemon gets a small fatal per-task memory limit", it raises its own memorystatus limit) that draws through Mesa/panfrost on the Mali and checks the pixels. What is NOT there is a daemon that stays up and an input from the kernel. So the first real step is milestone 2 (kernel ring + synthetic producer + daemon consumer), which is kernel work in the AGX stand-in and needs a Mac build plus a test boot, and a root image change only for the daemon plist.

## Where the ring fits (read of xnu/patches/0150-s8-agx-standin.patch)
- AGXDeviceUserClient (Apple's client of the stand-in) already implements registerNotificationPort (line ~456), clientMemoryForType (~2072, a 64 KiB zeroed buffer) and externalMethod (~2090) for Apple's own userland. The ring for our daemon should NOT go through that class (Apple's userland talks to it and its memory types are Apple's ABI).
- Better home: the S8Mali service (already our own user-client ABI, selectors 0x7c-0x7f reserved for extras): add a "work ring" memory type + notification port there, and let the AGX stand-in's submit path push entries into it via an in-kernel call. The daemon then opens only S8Mali, as s8gl_test does. [G, not yet checked against S8Mali's source patch]
- Next read: the S8Mali patch (0163 and the base patch) for its clientMemoryForType/notification handling, then write the in-kernel producer for the synthetic "clear to colour" entry.

## S8Mali read (0133), simpler ring design
- S8MaliUserClient is per client; its memory types are BO handles (clientMemoryForType(type) = buffer(type)->memory, mapped by IOConnectMapMemory64), BOs come from CREATE_BO, calls are externalMethod selectors with a union of drm_* structs. No notification port today.
- So no new memory type is needed: the daemon creates the ring as an ordinary BO (CREATE_BO + MMAP_BO), then calls one new selector RING_REGISTER {handle, entries} so the kernel keeps that buffer's descriptor in a global (gRing). Entries are fixed size slots with head/tail words; the kernel producer (the AGX stand-in submit path, later; a boot-arg test thread first) writes slots and bumps head through the buffer's kernel mapping.
- Wake-up without Mach ports: a second selector RING_WAIT {tail, timeout} blocks in the kernel (IOLockSleepDeadline on gLock, as WAIT_SEQ presumably does) until head != tail; the producer does IOLockWakeup. [G: check how 0133's WAIT_SEQ sleeps and copy it]
- Cache coherence: ring buffer is a normal BO (write-combined by 0181); the producer must write through the same mapping type or flush; consumer side reads after the wait returns. Check 0181 before writing code.

## 2026-12-07 status: s8gpud built, root v57 assembled, flash pending
- Userland run 47766178163 (3ae5c2f) built s8gpud on the Mac (compiled and ad-hoc signed with the s8mali entitlements; no compile errors). sha256 035c8a10ce7158b638ad7e967fdb954978475069e748567daa82c09fdbe2b7d8, 71456 bytes.
- Root cycle per feedback_root_edit_procedure: pulled the phone's current root against manifest v56 (124 chunks differed: iOS writes the root on every boot), assembled onto ios16-phone-v56.img as ios16-phone-v57.img, fsck clean before and after, installed /usr/local/bin/s8gpud, /System/Library/LaunchDaemons/com.s8.gpud.plist (RunAtLoad, one run, argument 20 = leave after 20 s without an entry) and its entry in launchd's cache (531 -> 532 jobs). 13 chunks differ from the phone's own state: 0, 22, 27, 49, 122, 124, 141, 146, 200, 215, 227, 237, 240 (images/gpud-v57/ios16-root-v57.changed.txt). Manifest images/ios16-root-v57.json.
- Next: tools/flash-delta.ps1 with those chunks (each verified), then a test boot of out-v327 or later with s8ringtest=20 and read S8RING / S8GPUD lines (s8gpud logs to /var/mobile/s8gpud.log and, through selector 0x70, into the kernel log).

## 2026-12-07 bd21: the ring works on the phone (kernel out-v327, root v57, s8ringtest=20) [E]
- Flash: the first manifest's chunk 0 (volume header) differed from the image (the manifest was computed before a last fsck pass touched it); recomputed manifest + chunk list from the image, all 13 chunks verified against it, delta flash 13 chunks to sda24 verified. fsck.hfsplus -n reports "Volume header needs minor repair" even on the known-good v56 image: a quirk of -n, use -y.
- Boot log: `exec s8gpud` (launchd started it from the cache entry), `S8RING: registered, 128 slots, 16384 bytes`, `S8GPUD: ring registered, handle 1, magic 0x47523853 slots 128`, kernel producer pushed 20 entries 200 ms apart (never full), `S8GPUD: consumed 20 entries, 0 wrong, last seq 20`, `S8GPUD: ring test PASS`. No panic in 242 s. So: launchd service of our own, IOKit open of S8Mali, BO create + map, RING_REG, RING_WAIT sleep/wake, in-order delivery all work.
- Open detail: the kernel's end-of-producer line (500 ms after the last push) read "daemon tail 19 of head 20": either the 20th entry was still unconsumed 500 ms after its push (a visibility lag between the kernel's and the daemon's mapping of the ring, or the daemon waiting out a 2 s timeout) or just a race of the log line. Not measured. Next: stamp each entry with mach_absolute_time in the kernel and have the daemon log push-to-consume latency (min/avg/max), which is also the number that decides whether this path can match the hook's frame time.

## 2026-12-07 bd26/bd27: ring throughput and latency (kernel out-v328 with the blocking wait, s8gpud v2, root v58) [E]
- bd26 (s8ringtest=2000 s8ringms=0, 128 slots): all 2000 entries in order, 0 wrong; the producer found the ring full 242 times. push to consume: min 69, avg 17686, max 263617 us; <100us 301, <500us 1217, <1ms 67, <2ms 32, <5ms 127, <20ms 128, more 128.
- bd27 (s8ringtest=300 s8ringms=16, 60 Hz pacing): 300 of 300 in order, never full. min 61, avg 497021, max 2088276 us; <100us 90, <500us 35, <1ms 6, <2ms 2, <5ms 14, <20ms 8, MORE THAN 20 ms 145.
- Reading: the fast entries (61-500 us) show the mechanism itself is fine (kernel stamp -> daemon read in well under a millisecond when the daemon runs). The slow ones are the daemon not being scheduled: the producer starts at ring registration, i.e. in the middle of the iOS boot storm, and the daemon is a plain launchd job (no ProcessType, default QoS). Both tests ran at boot + ~45 s while launchd, SpringBoard etc. are busy. Not yet known: steady state after boot, and whether a QoS/ProcessType fix removes the slow mode. Next kernel/root bundle: s8ringat=<s> (producer waits that long after registration), daemon sets QOS_CLASS_USER_INTERACTIVE, plist ProcessType Interactive, no-producer timeout 60 s -> 120 s.

## 2026-12-07 bd28/bd29: the slow mode was the daemon's priority; ring latency is ~0.1 ms [E] (kernel out-v329 = 0dce5d5, s8gpud with QOS_CLASS_USER_INTERACTIVE + plist ProcessType Interactive, root v59)
- bd28 (s8ringtest=300, 16 ms pacing, producer 40 s after registration): 300 of 300 in order, min 53 / avg 92 / max 328 us; all under 500 us (210 under 100 us).
- bd29 (same, producer right at registration, during the iOS boot storm): min 53 / avg 111 / max 2988 us; 181 under 100 us, 118 under 500 us, one entry 2-5 ms, none over 5 ms. Before the QoS change (bd27) half the entries took more than 20 ms (avg 497 ms, max 2.09 s). No panic in either boot, 242 s each.
- Meaning for the hook-free decision: the kernel -> own-daemon hand-off (the part option C adds over the hook) costs about 0.1 ms per submission against a 61 ms frame, i.e. 0.15 %. The hook-free path will not be slower for the IPC; what decides its speed is the draw itself (Mesa on the Mali, same as the hook) plus the AGX -> Mali shader translation of option B, which does not exist yet. The ring carries synthetic "clear" entries only; no real AGX command list goes through it and nothing is drawn by the daemon yet.
- The daemon thread priority matters: a launchd job without ProcessType/QoS is throttled by iOS during and after boot.

## 2026-12-07 bd30: s8gpud draws on the Mali for every ring entry [E] (kernel out-v329, s8gpud from userland run 47795030201 = 0118a63, root v60; boot-args s8ringtest=200 s8ringms=100 s8ringat=60)
- The daemon brought Mesa up in 204 ms inside the launchd job: renderer "Mali-G71 (Panfrost)", 1800 MB memory limit accepted, FBO texture 256 x 256 complete.
- All 200 ring entries arrived in order (push to consume min 55 / avg 102 / max 241 us) and each one was drawn: glClearColor + glClear + glFinish + glReadPixels of the centre pixel took min 1038 / avg 1816 / max 34464 us (about 1.8 ms for a real GPU clear, round trip).
- 199 of 200 read back exactly the colour the kernel asked for (0xff00ff00). The first entry read 0x00000000. Not yet explained: either the first clear of a fresh texture was not flushed by glFinish or the first read raced it. The next build re-reads the pixel once on a mismatch and logs whether the second read is right, to tell a lost clear from a late one.
- So this is the first hook-free kernel -> own daemon -> Mesa -> Mali -> result round trip with a known command; the AGX command list and shader translator (option B) are still missing. No panic, 242 s boot.
- Root cycle lesson: a root pull made while C: was full had 38 empty or short chunk files, and the hash check against my own manifest cannot see that. gpud-install-generic.sh now checks every pulled chunk against the hashes the phone reported before assembling anything.

## 2026-12-07 bd31-bd34: some clears are dropped, intermittently [E] (same kernel, s8gpud with the wrong-pixel diagnostic, root v61/v62)
- Wrong pixels out of 200 or 600 draws: bd30 1, bd31 2, bd32 0, bd33 7 (of 600), bd34 0 (of 600). The daemon, ring (200/200 and 600/600 in order, avg 0.1 ms) and Mesa start (150-200 ms) are the same in every boot.
- What a dropped clear looks like (bd33, all 7 lines): the pixel holds the PREVIOUS entry's colour, identically on the immediate re-read, the corner read and a re-read 30 ms later, glGetError 0; repeating the same glClear + glFinish then gives the right colour every time. So the clear was not applied, it was not late, and there was no GL error. The drops come in clusters (entries 73, 84, 124, then 417, 419), not evenly.
- Not the GPU clock governor on the evidence so far: bd32 and bd34 (0 drops) had 11 and 13 GPUDVFS idle/busy lines, bd33 (7 drops) 13. The kernel log shows no job fault or timeout line in either boot. Open: which layer loses the batch (Mesa skipping a clear-only batch, S8Mali submit, or the job not run). Next diagnostic if it matters: per-submit job status and the Mali JOB_IRQ state in S8Mali, with the entry number, to line a drop up with a kernel event.
- Meaning for the hook-free path: the full kernel -> daemon -> Mesa -> Mali loop works and a fresh result is correct about 99 % of the time with one simple command; the daemon cannot treat glFinish as proof of completion yet. The hook route had the same Mesa/S8Mali stack, so a rare dropped batch there would show as a missing draw, not a crash.

## 2026-12-07 bd35-bd37: dropped clears fixed by a per-client pairing flag [E] (kernel out-v330 = 8307e29, patch 0318; same s8gpud and root v62)
- Cause found in S8Mali.cpp: the "vertex job done, fragment job pending" flag of patch 0162 was ONE static for all clients. A fragment job of client B that found it set by client A's vertex job skipped its own "before the job" cache clean, so the clear colour (in a framebuffer descriptor Mesa wrote through the CPU cache) could reach the GPU stale: the previous entry's colour, no fault, no GL error. This also fits the pattern of the drops: boots with more concurrent GPU work (iOS UI plus the daemon) had more of them (bd33 4464 submits / 7 drops, bd32 944 / 0).
- 0318 makes the flag a member of the client; a shadow of the old global flag only counts how often the old rule would have skipped a clean it must not skip ("0318 cross-client pairing" lines).
- Result: bd35 600/600, bd36 600/600, bd37 600/600 clears correct (0 wrong pixels, draw test PASS), with the old rule firing 1, 1 and 4 times in them. Before 0318: 1, 2, 0, 7, 0 wrong pixels in bd30-bd34. No panic. Clear + finish + readback avg 1.7-1.8 ms.
- Caveat: all three boots were quiet ones (about 137 SUBMIT16 lines each); bd34 (old kernel, same quiet level) was clean too. The cross-client lines show the mechanism was present in these boots, and no wrong pixel appeared, but a busy-UI boot would be the harder test.
- Side effect to watch: the same flag sharing may have caused rare corrupt frames or stale tiles in the UI on the hook route.

## 2026-12-07 bd38/bd39: the daemon under full load [E] (kernel out-v330, s8burn=120 = 8 kernel threads at low priority, iOS UI on the GL hook, s8ringms=50)
- bd38 (1800 entries): all 8 CPUs 91-99 % busy (S8SCHED), GPU 77-78 C at full clock (cap 546000 kHz), no panic; the 1800-entry run was longer than the 180 s boot window, so the daemon's summary never printed (lesson: keep ring tests under ~100 s, and the boot line under 607 characters: s8burnat left at its default).
- bd39 (900 entries, burn + UI + daemon): 900 of 900 in order, push to consume min 59 / avg 170 / max 1664 us, 900 of 900 clears read back right (0 wrong pixels), clear + finish + readback avg 2.75 ms (max 21 ms), 5+ cross-client events in which the old shared flag would have skipped a sync. No panic. The iOS UI frames ran in parallel (hook frames of 135 ms under the load).
