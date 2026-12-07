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
