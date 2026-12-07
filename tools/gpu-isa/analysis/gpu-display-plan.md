# GPU + display to 100 %: plan (2026-12-07, after the user's "GPU up to 100 with the display, CPU fine tuning can wait")

100 % (user's definition): a smooth 60 Hz refresh on the display via the GPU, the GPU running all native iOS commands (Apple's own AGX
command lists, not only the test-only GL hook), the CPU the same. Rule: no Apple userland modification, so the hook is test scaffolding only.

## Where it stands [E = evidence in this repo]
- [E] hook route (libs8gl in backboardd, Mesa on the Mali): works, about 61 ms per frame (~16 fps), test-only.
- [E] hook-free carrier (milestone 2 of helper-daemon-c-design.md): kernel work ring + own launchd daemon `s8gpud` that draws on the Mali with
  Mesa for every entry; bd35-bd39: 3300 of 3300 clears right under full load, 0.1-0.2 ms hand-off, 1.7-2.8 ms per clear round trip.
- [E] AGX side, offline: the Metal control plane round-trips on the kernel stand-in (S8Agx.cpp, agx-kernel-interface.md section 11), the command
  stream grammar, pass blocks, draw lists, vertex/fragment programs of the compositor are decoded (compositor-stream.md), a CPU interpreter of the A11
  ISA (core/s8gfx_frag.h and friends) renders a real lock-screen frame on the host (capture21 s9, comp_render.c); ISA gaps are listed in
  compositor-frag-forms.md (f16 ALU forms, ld_tile blend forms, ops 0x56 0xc4 0x0a 0xc0, vertex-id corner selection).
- [E] the stand-in is NOT in the kernel any more (patch 0167 took S8Agx.cpp out of iokit/conf/files.arm64 because the payload hit the 16 MiB window;
  source kept as tools/gpu-isa/core/S8Agx.cpp.reference, 2518 lines).
- [E] The 16 MiB payload limit has a fix that already exists: `S8_LZ4=1` makes tools/mkpayload.py LZ4-pack the kernel segments and the loader unpacks
  them (shim/dreamlte/lz4dec.h); measured in the Wi-Fi work: payload 16.78 MB -> 7.57 MB (hw-18-wifi.md). So there is room for the stand-in again.
  (Keep tools/flash-boot-checked.sh's check on the ramdisk size; with LZ4 the number it reads is the packed size.)

## Stages (each ends in a phone test; bundle with the other hardware per kernel)
G1. Stand-in back in the kernel (S8_LZ4=1 boot images). Success: `s8mtl_test` creates the device and a command buffer completes again
    (agx-kernel-interface.md section 11), no payload panic. The stand-in only DECODES: pass blocks and draw lists (s8s_find_passes / s8s_scan).
G2. Kernel -> daemon draw entries. Ring entry kind 2 = one decoded draw (target IOSurface id, pass number, program ids, state words); the
    program bytes, vertex/index buffers and texture memory are reachable by the daemon through the S8Mali shared-surface selector (0x7e) or a new
    "map AGX resource" selector. Success: daemon logs the draw list of a real compositor frame, identical to the host decode.
G3. AGX -> GLSL translator in the daemon (or a host-generated table keyed by the program's content hash for the compositor corpus first). The
    interpreter in core/s8gfx_frag.h is the oracle: same program, compare pixels. Order of forms (compositor-frag-forms.md work list): constant colour,
    interpolated colour, textured A8 quad with source-over, then the blur taps, then the f16 / ld_tile forms. Success: lock-screen frame via Mesa
    on the Mali equals the host CPU render.
G4. Targets and sync: pass order, IOSurface targets as GL textures (zero copy, as the hook route does), kernel waits for the daemon's completion
    before the display copy (the same maliSeq fence the hook route uses).
G5. Display: pace swaps off DECON FRAME_ID (60 Hz vsync, hw-09-10-display.md), then the multi-window path (windows 0-4 on IDMA_G1/VG0/VG1/VGF0/VGF1,
    DPP/IDMA programming, shadow update) so layers can be composed by the display instead of the GPU.
G6. Measure: frames per second through the hook-free path, frame time split (decode, translate, draw, display), then optimise.

## Honest sizing
G1 and G5 are days of work with a phone test each. G2 is a few days. G3 is the big one (weeks): the ISA decode is partial and the shader
corpus is finite but not small (about 90 CoreAnimation functions, 25-28 fragment programs walked in one lock-screen frame). G4 is moderate.
Nothing here is built yet; this file is the plan.

## G1 result, 2026-12-07 [E] (kernel out-v331 = 2c170b6 with patch 0319; LZ4-packed payload; phone boots bd40, bd41)
- Payload: the LZ4-packed ramdisk is about 7.5 MB (initrd 0x89000000..0x89775990); the loader unpacks the kernel segments and the boot is normal (242 s test boots). The 16 MiB window is no longer the limit for the AGX work.
- bd40 (`s8agx=1`): the stand-in registers "AGXAcceleratorG10P_B0"; backboardd opens the user client (type 1), creates a command queue and notification queue and submits command buffers (selectors as in agx-kernel-interface.md section 11). Then a kernel panic: data abort in `s8v_find_start` (called from AGXDeviceUserClient::executeDraws <- executePasses), faulting in `___chkstk_darwin_probe`: the old CPU executor (default target process `s8mtl_test`) uses a stack frame bigger than the kernel stack. Not needed for the translator route; not fixed.
- bd41 (`s8agx=1 s8agxexec=none s8ringtest=150 s8ringat=60`): no panic, 242 s, 175 command-buffer submits on queue 1 with 22 completion records posted (the stand-in answers Apple's driver), the daemon draws 150 of 150 clears right (avg 1.78 ms) at the same time. The stand-in's own log prints the raw command-list words ("S8AGX: L <len> <hex>"), 16,690 log lines in the boot. No `s8gl: frame` lines: with the AGX service present backboardd no longer uses the GL hook (so the screen is not drawn by the hook in these boots).
- Next: G2 (decode-only path that turns a pass and its draws into ring entries; the executor stays off).
