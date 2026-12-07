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
