# Hook-free final GPU path: options and a recommendation (2026-11-30, for the user's decision)

Rule (user, 2026-11-15, binding): the final product must not modify Apple userland or inject hooks into iOS processes. The GL route that gives the current 24 swaps/s (libs8gl injected into backboardd by boot-arg s8_inject, Mesa panfrost, kernel S8Mali) is TEST SCAFFOLDING. This note says what a final path could be. Everything below is design; nothing here is built except what the "proven" lines say.

## What is proven today (from the memory notes and analysis docs)
- Kernel AGX stand-in (patch 0150, S8Agx.cpp, no longer in the boot payload since 0167 for size): Apple's own userland opens AGXAcceleratorG10P, Metal reports "Apple A11 GPU", a library and pipeline compile, a command buffer round-trips (status completed, no error). 2026-11-15.
- Data plane started: the stand-in decoded submitted command lists and executed 7 triangle draws on a CPU software executor (exact 512 pixels for a 32x32 half-triangle); fragment interpreter, rasteriser and soft-float verified on the host; compositor vertex programs run 35 of 50 in the interpreter (analysis section 25).
- Mali path: S8Mali kernel driver + userland Mesa 25.0.7 panfrost (jobs submitted, pixels verified) works; today it is reached through the GLES hook.

## Why Apple's userland cannot just be pointed at Mali
iOS draws through GLES -> Metal -> AGXMetalA11 userland driver, which compiles shaders to AGX (G10) machine code in userland and talks to the kernel with command lists. Any kernel-level interface therefore receives AGX binaries and AGX command streams. There is no API-level place left in the kernel to intercept GL or Metal calls.

## Options
A. Kernel AGX stand-in + CPU executor only (interpret AGX ISA in the kernel).  Status: first draw works. Cost: speed (software shading was ~110 s per frame in QEMU at the time; far below 24 fps), no GPU use. Verdict: correct and hook-free but unusable as a final path; keep only as a reference/fallback.
B. Kernel AGX stand-in + translation to the Mali.  The kernel stand-in captures command lists exactly as today, and an own helper (see C) turns them into Mali work. Needs an AGX-ISA -> NIR (or -> Bifrost) shader translator. The disassembler/emulator for the A11 subset exists (tools/agx-disasm.py, agx-emu.py, calibrated opcodes), Mesa's compiler for Mali is on the machine. Cost: very large (a full ISA frontend: texture sampling, blending, loops, derivatives; plus state translation: tile/pass descriptors, viewport, depth, AFBC). This is the real final path.
C. Helper daemon instead of the hook.  A launchd service of OUR OWN (not an Apple process, so no injection) that owns Mesa/panfrost and receives work from the kernel stand-in through IOKit shared memory; it draws into the IOSurface memory that the kernel already shares. This replaces libs8gl in all variants of B and keeps Mesa out of the kernel. Cost: moderate (IPC and a work queue); it is also where the performance work done tonight (surface pool, sweeps, submit merging) carries over unchanged, since those live in the kernel and the Mali shim.
D. Keep the hook as the product.  Fastest to a working UI and already the best performing, but it breaks the user's rule. Only acceptable if the user lifts the rule for the final product.

## Recommendation
1. Decide whether D is acceptable. If not, the path is B on top of C.
2. Build C first, because it is independent of the shader translator: a daemon that draws a known command (the S8GL test) driven from the kernel stand-in proves the IPC, the memory sharing and the Mali submit without the hook.
3. Then grow the translator in the order the compositor needs: constant-colour fragment, interpolated colour, textured quad with blend (these three cover most of the lock screen and home screen; the corpus of compositor programs is in logs/sweetlog-progs2.txt and the capture tools), then the rest.
4. Keep the CPU executor as a correctness oracle for each translated shader (same program, compare pixels).

## Decision needed from the user
- Is the hook acceptable as the shipped path (D), or must the final path be B+C?
- If B+C: start with C (a few days of work by my estimate, unverified), then the translator (weeks).
