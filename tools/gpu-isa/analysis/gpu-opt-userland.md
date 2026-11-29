# GPU route, userland side: where a frame goes and how to make it faster

Read-only analysis, 2026-11-29. Sources are the hook (`userland/hook/eagl_s8.c`, `gl_osmesa_s8.c`), the DRM shim
(`userland/s8mali/s8mali_drm.c`), Mesa patch 0006, `userland/mesa/build-mesa.sh` and the logs `sweetlog-gl39/40.txt` and
`hookfiles27/hook_log.txt`. Nothing was built or run. **E** = evidence (file:line or log line). **I** = inference.
Each finding is tagged with what happens to it once the hook is gone:
(a) hook-only, it goes away with the hook; (b) Mesa/shim, it carries over to a hook-free design; (c) belongs in the kernel or driver.

## 0. Correction first: the kernel call counts cover 20 frames, not one

- **E** `eagl_s8.c:1526-1530`: `s8mali_stats()` prints and clears the counters only when `e->frames <= 40 || e->frames % 20 == 0`.
  So the line "kernel calls this frame" after frame 40 adds up **20 frames**. The label is misleading.
- **E** gl40 frame 440: `0x9 x30, 0x42 x4, 0x45 x20, 0x7d x20, 0x7e x100 52024us, 0xf0 x43 358822us, 0xf1 x43 401871us`.
  Divided by 20, **one frame** costs:

| selector | per frame | ms/frame | what it is |
|---|---|---|---|
| 0xf0 SUBMIT, vertex/tiler (`s8mali_drm.c:186-187`) | 2.2-3.1 | **17.9** | one submit per batch |
| 0xf1 SUBMIT, fragment | 2.2-3.1 | **20.1** | one submit per batch |
| 0x7e surface (describe + import) | 5 | 2.6 | about 1 surface import per frame |
| 0x9 GEM_CLOSE | 1-1.5 | 0.2 | |
| 0x42 CREATE_BO | 0.1-0.7 | 0.03-0.15 (a 22 ms outlier in gl40 frame 8) | |
| 0x45 GET_BO_OFFSET, 0x7d WAIT | 1 each | 0.05 each | |

  So **submits are ~38 ms of the ~45-60 ms hook frame** (gl40 frames 440-480 report 43-62 ms). Imports cost ~2.6 ms, not 50.
  That fits the profile: about 55% in mach_msg is mostly the two SUBMITs per batch. The kernel times one submit at 3.2-5.5 ms
  (`SUBMIT16`: e.g. "3990 us ... cache sweeps 3334 us in 1 calls, 26 buffers, 14052 KB"). Cache sweeps are 80-85% of each submit.
- **I** That makes the number of submits per frame (about 5) multiplied by the bytes swept per submit the real lever.
  The import path comes second.

## 1. Surface imports (0x7e) and BO churn

**Why 5 × 0x7e per import (E):**
1. The hook asks for a describe: `gl_osmesa_s8.c:411` `s8mali_surface()` (handle = DESCRIBE, `s8mali_drm.c:718`).
2. Mesa patch 0006 asks for a describe: `osmesa_surface_resource` → `s8_drm_surface` (patch line 126).
3. The import itself: `drmPrimeFDToHandle` (`s8mali_drm.c:700`).
4. pan_kmod asks for a describe to learn the size: patch lines 157-158, in place of `lseek`.
5. **I** The fifth is most likely a second describe or a lookup on the overlay `s8_drm_surface` path (`overlay/src/s8-drm`).
   A trace with `glprof` would confirm it.

Three of the five are the same DESCRIBE of the same surface ID.

**Why about one import per frame (E):** gl40 says "IOSurface textures: 20 in use ... in 5 s: 98 new, 98 deleted". At ~12 fps that is
~1.6 new textures per frame. CA deletes and re-creates a texture for a recurring surface, and that is the in-place render target
("1 drawn in place"). `gl_osmesa_s8.c:382-384` already notes that re-targeting frees the old BO and makes the kernel "unmap and
re-enter 16 MB of pages". The matching GEM_CLOSE (0x9 ~1.5/frame) comes from that.

**Mesa BO cache (E/I):** CREATE_BO is only 0.1-0.7 per frame, so Mesa's panfrost BO cache works through the shim.
The shim answers MADVISE `retained = 1` locally (`s8mali_drm.c:359-362`). For Mesa that means "the pages are still there",
which is true because the kernel never purges. So the cache reuses BOs correctly. The only downside is memory: the kernel
never reclaims cached BOs (c, low priority). Imported surface BOs are never cached by Mesa. This is by design, because
`panfrost_bo_unreference` closes imported handles.

**Recommendations**
- **R3 (b), shim:** a surface cache keyed by IOSurface ID.
  - Remember the DESCRIBE result per ID, so calls 2-4 become memory lookups.
  - Defer GEM_CLOSE of a surface BO: keep the kernel handle, refcounted, in an LRU of about 32 entries.
    When `drmPrimeFDToHandle(id)` comes again, hand back the same handle with no kernel call.
  - Invalidate an entry when the surface is released. The kernel would have to say so, or use the IOSurface use count (c-assist),
    because IDs are reused.
  - Gain **~2.5 ms/frame** plus the kernel-side unmap/re-enter cost per churned texture, which is not in these counters.
    Risk is low to medium: a stale ID would map the wrong memory, so the entry should be validated with a describe generation counter.
- (a) The hook's own describe (`gl_osmesa_s8.c:411`) is only a pre-check. It can be dropped, because a failure in Mesa already returns GL_INVALID_VALUE.
  Gain ~0.5 ms/frame.

## 2. Batching: why about 2.5 batches (about 5 submits) per frame

- **E** Panfrost on Bifrost sends one batch as two SUBMITs, vertex/tiler then fragment (`s8mali_drm.c:186`, split by `requirements & 1`).
  In idle frames gl40 shows `0xf0 x1 / 0xf1 x1` (one batch). In swipe frames it shows ~2.2-3.1 of each.
- **I** The extra batches come from CA render passes: offscreen layers (group opacity, masks, the wallpaper/dock passes) that are
  rendered and then sampled. Panfrost keeps one batch per framebuffer and flushes a batch when a later draw samples its target
  (`panfrost_flush_writer`). It flushes everything on `glFlush`/`glFinish`. The hook forwards those 1:1 (`eagl_s8.c:2133-2160`,
  then `frame_end`). `glFinishObjectAPPLE` becomes a full glFinish (`eagl_s8.c:2165-2173`).
  With sharing on, `frame_end` also calls `hook_gl_surface_wait` → `glFinish` for in-place targets (`eagl_s8.c:1478-1486`,
  `gl_osmesa_s8.c:455-475`). `target_to_surface` uses `glReadPixels` only for non-shared targets (`eagl_s8.c:1123-1135`),
  and it is 0 in the swipe logs ("0 pictures copied out").
- **GL calls that force a flush in this stack (I, from Mesa 25 panfrost behaviour):**
  - glFlush, glFinish, glFinishObjectAPPLE (hook)
  - glReadPixels
  - glTexImage2D/glTexSubImage2D into a texture an unflushed batch still reads or writes (transfer_map → flush writer/readers)
  - sampling a texture another batch renders to
  - glBindFramebuffer switches, only when a later dependency arises
  - fences
- Merging inside GL cannot remove the render passes CA needs. It can remove the **per-submit fixed cost and repeated sweeps**:
  - **R1 (b+c), shim + kernel:** a deferred, merged submit.
    - The shim queues SUBMIT requests and does not call the kernel.
    - It returns a provisional job number at once. This is safe because the kernel runs jobs synchronously today.
    - It sends the whole queue in **one** new kernel selector "SUBMIT_LIST" at the first of: syncobj wait, WAIT_BO,
      `s8mali_wait_seq`, mmap of a queued BO, or frame end (the glFinish in `hook_gl_surface_wait`).
    - The kernel sweeps the **union** of BO handles once, runs the chains in order, and sweeps the shared targets once at the end.
    - Gain: about 5 submits × (~0.6 ms fixed cost + ~5 ms sweeps of mostly the same BOs) become 1 call with one sweep.
      Expected **~20-25 ms/frame** (38 → ~12-15). Even pairing each batch's vertex+fragment into one call removes ~half the
      sweeps: **~15 ms/frame**, with less risk.
    - Risk is medium. WAIT_BO is answered locally today as "done" (`s8mali_drm.c:369-372`). With deferral it **must** flush the queue first.
      The same holds for every CPU map/transfer of a queued BO.
  - Smaller (c): fewer bytes per sweep. Patch 0172 `s8mali_skipunmapped` skips BOs no process mapped. The shim already knows
    which BOs were mapped (`hakios_drm_map`, 0x100), so it could pass a per-handle "CPU touched since last submit" bit.
    That removes the sweeps of tiler heap, scratch and shader BOs. Gain **5-15 ms/frame** depending on the mix. This overlaps with R1.

## 3. `surface_changed` (hook checksum)

- **E** `eagl_s8.c:983-1010`: reads the whole surface (`bytes_per_row × (h-1) + w × bpp`) 8 bytes at a time with a multiply-xorshift hash.
  - It runs once per frame per image (`looked`).
  - After 120 unchanged looks it runs only every 8th frame (STILL_LOOKS/STILL_EVERY, lines 980-996).
  - It is called from `my_glBindTexture` for non-shared images (lines 1999-2000): copied images whose seed did not move, and
    wrapped-unpainted targets. It is also called at 2783 and 2847.
  - For a full-screen 1440×2960 BGRA surface that is **17 MB read per look**. At ~1 GB/s of effective uncached-ish
    reading on a 4K-page IOSurface mapping, that is several ms. This fits the 4-9% (~3-7 ms of an 82 ms frame).
- **R4 (a):** take the IOSurface seed first. Keep the checksum only for surfaces whose writers are known not to bump the seed
  (this is what the comment at lines 975-978 is about), and sample it: hash 1 row in 16 plus the first and last row, or hash
  only the CA-damaged rect. With sharing on, shared images skip it already (line 1999). The real fix is to share more surfaces
  (alpha-first and inverted ones are refused today, lines 951-953), because sharing removes both the check and the copy.
  Gain **3-6 ms/frame** of CPU, risk low. It goes away with the hook. A hook-free design never needs it, because the GPU reads the surface memory itself.
- The kernel-visible seed (0x0c in the surface state page) could be read without an IOSurface call. It has the same blind spot
  as `IOSurfaceGetSeed`: a writer that does not lock does not bump it. Real dirty tracking would need write-protecting the pages
  in the kernel (c), which is too costly here.

## 4. Uploads, readback, conversions, shaders

- **E** `surface_to_texture` (`eagl_s8.c:1013-1100`): for alpha-first or inverted images it makes a full CPU copy per refill
  (`calloc` + per-pixel swizzle, lines 1042-1061). Then `glTexImage2D` (line 1091) re-specifies the texture every time, which
  reallocates the BO and forces a flush if the texture is in use.
  - Panfrost then tiles on the CPU (`panfrost_access_tiled_image_generic` appears in the glprof samples).
  - A debug scan of every 4-byte upload runs for the first 40 uploads (lines 1063-1086). It is harmless after start-up.
- **R5:**
  - (a) Use `glTexSubImage2D` when the size and format are unchanged. This avoids BO reallocation and the flush of a
    still-referenced texture.
  - (b) Make shared/imported surfaces and small often-refilled textures linear, so there is no CPU tiling (panfrost picks
    linear for imported resources already).
  - Gain is small in the swipe: "0-1 textures refilled (0-15 KB)" per frame, so under 1 ms. It matters on start-up and wallpaper
    frames (gl40 frame 13: 14 MB refilled, 136 ms).
- glReadPixels: 0 per frame in the swipe ("0 pictures copied out"). There is nothing to gain while sharing is on.
- Shaders: **E** `build-mesa.sh` OPTS has `-Dshader-cache=disabled`. Panfrost still keeps its in-memory per-CSO variant caches,
  so a shader compiles once per process (`bi_compute_liveness_ssa` is 0.0% in the steady-state samples). **R6 (b):** a disk
  cache would only remove the first-use stalls after each backboardd start (tens of ms per new CA shader, I).
  Enable `-Dshader-cache=enabled` with `MESA_SHADER_CACHE_DIR` on a writable path. Low priority, low risk.

## 5. Mesa/panfrost knobs on Bifrost G71

- **Build (E):** `--buildtype=release` (meson: -O3, NDEBUG), with cross flags limited to `-arch arm64` (`ios-arm64.cross`). There is no LTO and no `-mcpu`.
  Mesa is ~1% of samples, so `-Db_lto=true` or `-mcpu=cortex-a73`-class tuning is worth **<0.5 ms**. NEON is the arm64 baseline anyway.
- **AFBC:** the shim reports AFBC_FEATURES = 0, which Mesa 25.0.7 reads as "supported" (s8mali-abi.md, line 39). AFBC does not help
  linear shared IOSurfaces, which the display reads. **I** It could cut bandwidth for internal offscreen passes, but it is unproven on G71.
  Test `PAN_MESA_DEBUG=noafbc` against the default as a correctness check first.
- **Transaction elimination / CRC:** Bifrost CRC needs extra buffers that are swept too. Leave it off unless R1/0172 make sweeps cheap.
- **Tiler heap:** panfrost sizes it per device (a fixed 64 MB-class heap BO). **I** It is in every submit's BO list, so it is swept on
  every submit if the kernel sweeps it. Excluding the heap (and other GPU-only BOs: tiler, polygon list, scratch) from sweeps is the
  same 0172/R1 lever (c).
- **Useful debug flags for measuring, not for shipping:** `PAN_MESA_DEBUG=perf` (logs flush reasons), `sync` (only for debugging),
  `linear`, `noafbc`. **R7:** run one swipe with `PAN_MESA_DEBUG=perf` to log the actual flush reasons and confirm section 2's inference.
- Job chain merging: panfrost already chains all vertex/tiler jobs of a batch into one chain. Merging across batches is R1.

## 6. Threading / overlap

- **E** The kernel runs jobs synchronously inside SUBMIT (`gl_osmesa_s8.c:448-453`). The GPU job is only ~1.15 ms. The ~5 ms is CPU cache
  maintenance on the **calling** thread.
- **R2 (b, plus c later):** an asynchronous submit thread in the shim.
  - `submit()` (`s8mali_drm.c:302-320`) pushes the request to a worker thread and returns a job number at once. The worker does the IOKit call.
  - `wait_buffer`, syncobj waits and `s8mali_wait_seq` block on that job number.
  - backboardd's render thread then runs frame N+1's CA work and Mesa command building on one core while the sweeps and job of
    frame N run on another (8 cores are up).
  - Gain: frame time drops from about CPU + submits to about max(CPU, submits). With ~38 ms submits and ~20-45 ms of other work,
    expect **~15-25 ms/frame**. Combined with R1 the submit side shrinks so far that CPU work decides the frame time.
  - Risk is medium. WAIT_BO and any CPU map of a pending BO must wait, which today returns at once (`s8mali_drm.c:369`).
    The hook's `frame_end` already waits before display (`hook_gl_surface_wait`).
  - In the end the kernel should do this itself (an S8Mali job queue + IRQ completion, c). The shim worker is the stepping stone and goes away then.

## Ranking (gain/risk)

| # | change | where | tag | gain ms/frame | risk |
|---|---|---|---|---|---|
| R1 | merged/deferred submit (at least vertex+fragment pair, then whole frame), one union sweep | shim + new kernel selector | b+c | 15-25 | med |
| R2 | async submit worker thread (overlap frame N GPU/sweeps with N+1 CPU) | shim | b (later c) | 15-25 (overlaps R1) | med |
| 0172+ | sweep only BOs the CPU touched (shim passes per-BO dirty bit) | kernel + shim | c+b | 5-15 | low-med |
| R4 | `surface_changed` seed-first + sampled hash; share more formats | hook | a | 3-6 | low |
| R3 | surface describe/handle cache by IOSurface ID, deferred GEM_CLOSE | shim | b | ~2.5 | low-med |
| R7 | `PAN_MESA_DEBUG=perf` run to log flush reasons | measurement | - | enables R1 tuning | none |
| R5 | glTexSubImage2D refills, linear small textures | hook / Mesa | a/b | <1 (startup: large) | low |
| R6 | on-disk shader cache | Mesa build | b | cold start only | low |
| - | LTO / -mcpu | Mesa build | b | <0.5 | low |

## Patch sketches for the top 3

**R1, merged submit (shim `s8mali_drm.c`, kernel `S8Mali.cpp`):**
- In `submit()` (line 302): if a `merge` boot-arg/env is on, copy `*request` plus its `bo_handles` and `in_syncs` arrays into a
  static queue (max 16). Set `request->jc` to its original value and the returned seq to `next_seq++`. Return 0 with no kernel call.
- Add `flush_queue()`. It builds `struct s8mali_submit_list { u32 count; struct drm_panfrost_submit subs[]; u32 handles[] }` and calls
  a new selector (e.g. 0x80, kernel side: one `syncAll` over the deduplicated handle set, run the chains in order, signal seqs).
  It falls back to looping over the old 0x40 if the kernel answers ENOSYS.
- Call `flush_queue()` at the start of these:
  - `wait_buffer`
  - the local WAIT_BO fast path (line 369, **must change**)
  - `drmSyncobjWait` / `s8mali_wait_seq`
  - `hakios_drm_map`
  - the MMAP_BO fast path (line 364)
  - and from `hook_gl_surface_wait`, via the existing glFinish → syncobj wait.
- Do the pair-only variant first: queue the vertex submit (`requirements & 1 == 0`) and send it together with the following fragment submit.

**R2, async submit worker (shim):**
- `submit()` enqueues to a ring buffer guarded by `lock` + `pthread_cond`. A worker started at `drmOpen` time dequeues, calls `call(0x40, ...)`,
  stores the kernel's seq in `done_seq` and broadcasts.
- `s8mali_last_seq()` returns the enqueued seq. `s8mali_wait_seq(seq)`, `wait_buffer`, syncobj waits and the WAIT_BO/MMAP fast paths
  wait until `done_seq >= seq` (for WAIT_BO: until the last queued job that lists that handle).
- The `stat_add` timing moves to the worker.

**R4, surface_changed (hook `eagl_s8.c:983`):**
- Return early when `IOSurfaceGetSeed(surface) != image->seed`, because the change is already known.
- Otherwise hash a sample: for `y` in 0, h-1, and every 16th row, hash `width*bpp` bytes of that row, so a full-screen
  surface costs ~1 MB instead of 17 MB.
- Add an image flag `seed_reliable`, learned when a change is seen together with a seed move. After N such cases, rely on the seed alone.
- Separately, relax `surface_shared` (lines 951-953) for `alpha_first`, using a swizzled sampler view in Mesa patch 0006
  (PIPE_FORMAT_A8R8G8B8 / swizzle), so those images are shared, not copied and checksummed.

## Open checks (cheap, before coding)
1. Fix the log label or print per 20 frames explicitly (`eagl_s8.c:1530`), so later readers do not repeat the ×20 mistake.
2. Run one swipe with `PAN_MESA_DEBUG=perf` to log the real flush reasons.
3. In SUBMIT16, log which BOs dominate the swept KB (heap? targets?) per selector 0xf0 vs 0xf1. This decides between R1 pairing and 0172.
