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

## G2 first result, 2026-12-07 [E] (bd42: kernel out-v332 = de97ae3 with patches 0319+0320, s8gpud v5, root v63; boot-args `s8agx=1 s8agxexec=none s8agxcomp=backboardd`)
- No panic, 242 s boot. The stand-in decoded every command list backboardd submitted (185 submit lines) and handed each pass to the work ring as a kind 2 entry; the daemon consumed 220 pass entries in one boot (0 wrong, ring never full): this is the first time Apple's own compositor command lists reach the Mali-side daemon through the hook-free path.
- What the daemon saw: 219 draws in total in those 220 passes (at most 3 in one pass). Of the 219 draws the stand-in could resolve the vertex program bytes for 177 and the fragment program bytes for 105; 69 unknown stream words. Most passes are the 776x24 blocks that compositor-stream.md calls stale (0-3 draws each); the real display passes show up as 1125x2436 targets (for example target 0x1008a0000, pass 0 of 23).
- Meaning: the decode-only path costs nothing visible and works in the live system; the shader bytes are reachable for about half the draws without any extra dump rule. The picture on the screen is still not drawn (the daemon only counts).
- Next (G3 start): give the daemon the draw state and the memory it needs (program bytes, vertex/index buffers, textures, target surface): either a "map AGX resource" selector on S8Mali, or put the needed bytes in the ring entry's own buffer; then the first translator target: the constant-colour and interpolated-colour fragment programs of the lock screen, checked against comp_render.c.

## G3 sizing from the host lock-screen frames, 2026-12-07 [E] (tools/gpu-isa/logs/_render_f21s8.txt, _render_f21s9.txt, host interpreter render of capture21)
- One lock-screen frame = 29-31 draws in 10 passes, 25 distinct fragment programs and 22 distinct vertex programs (the translator's first denominator).
- Draw kinds: 2-4 constant-colour, 2 tile-only (full-screen dither/resolve, skipped by the host renderer), 16 textured (A8 glyph masks, layer textures, blur taps), the rest interpolated colour.
- What the host interpreter still cannot run: 4 draws of s9 (9 of s8): 3 stop at "program ended without st_tile" (programs entered at a wrong start, 0x100800670 form) and 1 at unknown op 0x0a. So even the oracle covers about 86 % (s9) of the draws; the translator's first milestone is to match the oracle on the draws it does render, then to close the 4 gaps.
- The live system shows far fewer draws (bd42: 219 draws in 220 passes over a whole boot, mostly small stale blocks), because the screen only redraws when something changes; a clock tick or a touch gives a real frame to translate.

## bd52 (kernel out-v341 = 0c602ba, root v65, `s8agx=1 s8agxexec=none s8agxcomp=backboardd`): first live draw census [E]
- 220 passes, 219 draws reached the daemon: 7 distinct fragment hashes and 5 distinct vertex hashes (hash 0 = "not mapped" counts as one value in each, so at most 6 and 4 real programs; hash of the first 64 bytes only).
- Two kinds of draw repeat: (a) kind 1, primitive 6, 6 vertices (quads), blend 0 or 1, in passes 0-3, viewport translate/scale 440ca000 (562.5, i.e. the 1125 wide target); vertex programs 8f424256, bec5bb39, 4d20c553; (b) kind 0, 25 vertices (indexed), blend 1, passes 6 and 10, viewport 43c20000 (388), fragment programs f63c5c73, f6e65fe4, 925756cd, vertex program 99cb37d4.
- Gap found: all quad draws of kind (a) have fragment hash 0: `resolveVa(fs.entry)` fails for them (fragment program mapped for 105 of 219 draws, vertex for 177). The decoder's fragment entry for this draw form is wrong or points outside the mapped resources. This blocks translating them and is the next thing to fix.
- The census is of the first seconds of a boot (the screen redraws rarely); a clock tick or a touch is needed for a full lock-screen frame.

## bd53 (kernel out-v342 = 3ceea2d): the quad draws have no fragment program in the decoder [E]
- 262 draws, still 7 / 5 distinct hashes. For every quad draw (kind 1, 6 vertices) the last ring word, the low half of `fs.entry`, is 0: `s8s_scan` never found a fragment program for this draw form, so it is a decoder gap and not an address-mapping problem. The 25-vertex draws have fragment entries (low halves 0x2e7f0, 0x2ea70, 0x2ec30).
- Next: find how the kind-1 draws bind their fragment state (the LOAD5 `c0` record the decoder expects is apparently absent or has another form) from a stream dump of one of these passes.

## bd56 (kernel out-v345 = 5096928, patch 0326): the live compositor's fragment programs are found [E]
- The state record of the indexed quad draws starts 0x0009051f / 0x0009851f (bd55); the decoder only accepted upper halves 0x0001 and 0x0011. With 0x0009 added: fragment program mapped for 207 of 216 draws (bd53: 117 of 262), 13 distinct fragment hashes, 5 vertex hashes (hash 0 included in both counts), no panic.
- The quads of the first passes use three fragment programs (hashes 165b8408, 0f9504c0, be239e26; VA low halves 0x20c80, 0x20f60, 0x21270), no-blend / blend / blend.
- Open: 9 draws without a fragment program; vertex program unresolved for 42 draws (e.g. draw 0 of passes 1, 2, 3); the viewport is missing in passes 2 and 3 (flag bit 0 clear).
- Next for the translator: get the bytes of these 13 programs off the phone (the ring entries only carry hashes), disassemble them with the host decoder (core/s8gfx_frag.h), and write the first GLSL translation for the three quad programs.

## bd57 (out-v345, `s8agxprogs=backboardd`): live shader code captured [E]
- No panic. The log holds 29 distinct fragment and 29 vertex program entries (768-byte windows). The raw bytes stay outside git.
- Walking each fragment program from its entry with `s8f_len`: 17 reach the end marker `08 01`, 12 stop on an unknown form (several at offset 0, so there the entry is probably not the first instruction [I]).
- The first quad program (VA low 0x20c80, same address as in bd56) is five instructions: `iter` (51), two `48` words, `st_tile` (09), end. It appears to write an interpolated value straight to the pixel [I].
- The other two quad programs of bd56 (0x20f60, 0x21270) are not among bd57's entries and the bytes at those addresses do not decode: either the layout differs between boots or the two decoders pick entries differently. To resolve, log the census and the program bytes in the same boot.

## bd59 (kernel out-v347 = 4ce2a43): all three quad shaders of the live compositor decode completely [E]
- No panic. With the bytes before the entry logged and the start found by `s8f_start_image` (entry-112 .. entry+0), 30 of 42 fragment programs walk to the end marker. The 12 that do not are all "how 0" (no start found).
- Quad program A (0x20c80, 5 instructions, no blend): `iter` then `st_tile`: interpolated colour to the pixel [I].
- Quad program B (0x20f60, 16 instructions): `iter`, `texture_sample`, `ld_tile`, four `c6` arithmetic, `st_tile`: a texture blended over the destination inside the shader [I].
- Quad program C (0x21270, 22 instructions): `ld_tile`, float immediates, arithmetic, `texture_sample`, `st_tile` [E for the list]; probably a colour/dither step [I]. Its start comes from the unverified fallback (how 3).
- For the translator this means the GPU side needs, in order: varyings (A), 2D sampling plus destination read = framebuffer fetch (B), then C.

## G3 started: AGX fragment -> GLSL ES translator (core/s8gfx_xlate.h, tests/xlate_test.c) [E, host]
- Of the 42 fragment programs captured in bd59, 16 translate, compile on Mesa llvmpipe and give the interpreter's pixel (difference 0 of 255 over 64 random inputs each), including quad programs A, B and C. 0 differ. 25 are not translated (no start found, or opcodes `0e`, `0a` functions other than rcp/sqrt, `de`, `e2` of other registers), 1 stops in the interpreter.
- Limits: this proves translator = interpreter, not interpreter = A11 hardware. Textures are 1x1 (coordinate units and filtering untested), one varying only, not yet run on the Mali.
- Interpreter fix: `09 .. f0 ff` (live compositor) stores the f16 halves; only `09 .. f2 ff` stores f32 r0..r3. The kernel's copy of the header still has the old behaviour (its executor is off: `s8agxexec=none`).
- Next: run these three in s8gpud on the Mali with the real varyings, uniforms and textures of their draws (the ring entries need to carry vertex output and texture addresses).

## bd60 (out-v347, root v66): translated AGX shaders run on the Mali [E, device]
- No panic. Renderer "Mali-G71 (Panfrost)", OpenGL ES 3.1 (Mesa 25.0.7), GL_EXT_shader_framebuffer_fetch present.
- s8gpud's two self-test programs (hand-assembled AGX encodings, translated by core/s8gfx_xlate.h on the phone) both give the expected pixel: constant store ff4080ff, destination read plus multiply ff286464. glError 0.
- Not yet shown: Apple's compositor programs on the Mali with their real varyings, uniforms and textures; nothing from this path reaches the screen.
- Next: the draw data. The ring entries must carry the draw's vertex output (or the vertex program and its buffers), the fragment uniforms and the texture descriptors and addresses, and the daemon needs the texel memory.

## bd61 (kernel out-v348 = 1561f32, root v67): Apple's compositor shaders run on the Mali [E, device]
- No panic. The kernel sends each fragment program to s8gpud (kind-4 ring entries); the daemon translates it on the phone, compiles it with Panfrost and compares 16 random pixels with the interpreter.
- 18 programs arrived: 3 match with difference 0 (quad programs A, B and C), 0 differ, 0 compile failures, 15 not translated (7 stop at opcode `0e` = integer add after `a2`, 8 start on zero bytes: no real start found).
- Compile plus link takes 28 to 40 ms per program on the Mali: programs must be compiled once and cached, never per frame.
- Still not shown: real varyings, uniforms and textures of the draws; nothing from this path reaches the screen.

## Next step, design: draw a real compositor pass on the Mali (not built yet)
What a pass needs, and where it can come from:
1. Target: the pass's attachment is IOSurface-backed (resource user pointer = surface id, patch 0150). The daemon can open a surface by id: `s8mali_surface()` / selector 0x7e (patch 0163). Open: how s8gpud binds that buffer as a GL texture or FBO under OSMesa (libs8gl and Mesa patch 0006 already import surfaces; reuse that path).
2. Vertex positions and varyings: run the vertex program in the kernel with the existing soft-float interpreter (4 to 6 vertices per quad) and send the results through the ring.
3. Fragment uniforms: the fragment slot's push records (type 03/33) give source address and size; send the words.
4. Textures: push record type 17 gives the descriptor. IOSurface-backed textures go by surface id; others (glyph atlases) need their texels copied, or a second buffer shared with the daemon.
5. Programs: already sent and translated (bd61); compile once, cache by hash.
Order: first a pass with only quad program A (no textures, no uniforms: needs 1, 2, 5), compared against the interpreter's rendering of the same pass; then B (texture), then C.

## bd62 to bd64: opening compositor surfaces on the Mali [E, device]
- Surfaces 2, 3, 4 (1125x2436 BGRA, row 4544) import under OSMesa through `glEGLImageTargetTexture2DOES` and give a complete framebuffer. Nothing was drawn into them.
- Surfaces 5 and 6 (same shape) fail, in all three boots: the describe call returns kIOReturnNotFound (0xe00002f0), so the kernel's lookup by ID does not know them at probe time. Why is open (released meanwhile, or a limit of the lookup).
- The width/height the kernel sends with a pass (776x24) is not the surface's size (1125x2436): the decoder's pass size cannot be used for the target.
- Next kernel-side work waits for a Mac builder.

## Program starts: entry 4 bytes inside an instruction (host, bd59 bytes) [E]
- Without a block pointer, a walk may step over the entry address by 4 (an 8-byte `f9` at entry-4). `s8f_start_image` now accepts that as a last resort (return 4), after all earlier rules. Putting it earlier broke four programs that the block rule already found, quad program C among them.
- Five more programs get a start, all at entry-48: 35 of 42 walk to the end (30 before). Translator: 18 match, 0 differ (17 before); four of the new ones stop at opcode `22` (meaning unknown). instruction test unchanged.
- Not covered: the kernel's and the installed daemon's copies still have the old rule.

## bd65: vertex programs of the live quad draws [E, device]
- The kernel ran them (compVertex) and sent positions and varyings: every logged vertex succeeded (36 of 36), no panic (kernel out-v350, root v70).
- First pass 0: draw 0 = full screen 1125x2436 with varyings (0,0,0,1); draw 1 = 466,1043 to 660,1280 with varyings 0..1 (texture coordinates, a 194x237 picture in the middle); draw 2 = full screen, no varyings.
- Next (bcba851, bd66): fragment uniforms per quad (ring kind 7) and an off-screen replay of the untextured ones on the Mali.

## bd66: first live compositor draw replayed on the Mali [E, device]
- Kernel out-v351, root v71, no panic. Draw 0 of the first pass (full-screen fill, its own Apple fragment program translated) was drawn into an off-screen 1125x2436 RGBA8 buffer: both sampled pixels 000000ff, GL error 0, 17 ms for draw + glFinish (first use, one sample: not a performance figure).
- Draws 1 and 2 were skipped: their programs sample textures (translator unit mask 0x2000 and 0x100). Next: send the texture bound to each unit (surface id, or the pixels) with the quad.
- Nothing reaches the panel yet.

## bd67: all three quads of the first pass drawn on the Mali, off screen [E, device]
- Kernel out-v352, root v72, no panic. Draw 1's texture arrived (194x237, RGBA8, Morton, 183912 bytes), draw 2's too (128x1 R8, linear). 3 of 3 drawn, GL error 0.
- Not verified: the centre of draw 1 reads black. For a white logo it should not; bd68 logs the texture's content and a character picture of the drawn area.
- Draw times 6 to 17 ms each with glFinish, first use only: no performance statement.

## bd68: draw 1's texture is empty [E, device]
- All 183912 bytes of draw 1's texture (194x237 RGBA8, LINEAR; the bd67 note saying Morton is wrong) arrived as zero, so the black quad is the input, not the replay. Draw 2's 128x1 table has content (104 non-zero bytes).
- agxRd returns 0 for an address it cannot resolve. bd69 reports for each texture whether the address resolves and to which kind of memory.

## bd69: the empty texture is caller memory that does not map [E, device]
- Draw 1's texture address (0x1008f0000) did not resolve; it is resource 90, 0x30000 bytes of caller memory (flags 0x80, cpu 0x104cd0000). Draw 2's table is a normal resource and resolves. No panic.
- Hypothesis [H]: the memory is read-only (a mapped image file), so wiring it for read and write fails. Patch 0325 now retries read-only and logs which it was (bd70).

## bd70: the logo texture arrives; the picture is slanted [E, device]
- Kernel out-v354: read-only mapping works for caller memory (several allocations from 0x30000 to 0x8dc000 bytes need it). No panic.
- Draw 1: 29364 of 45978 texels lit, centre pixel white after the draw, 29201 pixels of the quad not black. The character picture shows diagonal bands: the row length used (width * 4 = 776 bytes) is wrong. bd71 logs the texture record and measures the row length.
