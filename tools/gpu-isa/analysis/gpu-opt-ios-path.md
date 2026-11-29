# How the real iOS 16.7 GL render path uses IOSurfaces and where our stand-ins cost more (static analysis, 2026-11-29)

Read-only analysis. Nothing was built or run on the phone. No Ghidra job was started. Sources: the already-decompiled
`/root/work/re/decomp/System_Library_Frameworks_QuartzCore.framework_QuartzCore` (5350 functions found, 4121 decompiled. Many
vtable-only functions are absent, see "Gaps"), `..._IOMobileFramebuffer`, `strings` of the extracted dsc QuartzCore, and our own
sources: `xnu/patches/0046,0068,0153,0163,0166,0172`, `userland/s8mali/s8mali_drm.c`, `userland/hook/eagl_s8.c`, `gl_osmesa_s8.c`.
Addresses are unslid dsc addresses (QuartzCore 0x188..., IOMobileFramebuffer 0x1af2...).
Labels: **[S]** seen in decompiled code or in our sources, **[I]** inferred, **[?]** not determined.

## 0. Summary

1. **0xf0 and 0xf1 are not IOKit selectors.** They are statistics labels of our own shim: `s8mali_drm.c:185-187` books every
   SUBMIT (selector 0x40) under `0xf0 + (requirements & 1)`. So 0xf0 = vertex/tiler chains and 0xf1 = fragment chains, both through
   S8Mali selector 0x40 [S]. "46-62 x 0xf0/0xf1 per frame at 6-7 ms" and "4.6 submits per frame" cannot both be per-frame numbers
   (46 x 6.5 ms = 300 ms > the 82 ms frame). The `s8mali_stats()` line covers "every selector used since the last call", so the 46-62
   are most likely counts per log interval, not per frame [I]. Fix the unit before you plan with it (section 6, M1).
2. QuartzCore's GLES path caches per image and per render surface. A `CA::OGL::GLESImage` keeps its wrapped surface (+0x20), its
   GL texture names (+0x40, count +0x48) and a version (+0x10). `texImageIOSurface:` / `attachImage:` are issued **only when the
   GLESImage has no texture yet** [S, section 1]. Offscreen surfaces go back to a free list with a 4 or 40 frame lifetime
   (`Context::release_surface` 0x18834e12c) [S]. Async IOSurfaces have a 2-entry reuse cache (`CA::OGL::create_iosurface`
   0x1883cc40c) [S]. In steady state, real CA re-imports almost nothing per frame. It only does a lock/unlock pair for an image
   whose data version changed (`retain_iosurface` 0x1883c460c / `update_iosurface` 0x1883c4b04) [S].
3. So the ~100 imports (0x7e) and the 20-30 CREATE_BO/GEM_CLOSE per frame do not come from CA's own design. The likely sources are
   our side: Mesa importing again on every `glEGLImageTargetTexture2DOES`, GEM_CLOSE when a texture is re-targeted, and
   `hook_gl_surface_texture` issuing DESCRIBE + import per call. A CA image-cache eviction cycle is less likely [I]. Each import maps
   the whole surface page by page (4096 PTEs for a 16 MB surface, `S8MaliUserClient::surfaceBO`, 0163) [S]. This is the cheapest
   large win, and it can be done **purely in our kernel** (rank 1).
4. Cache sweeps (5 ms of every 6.2 ms submit) are needed only because the G71 has no coherency (COHERENCY_FEATURES = 0, gl-hook-status).
   IOSurface's lock/unlock traps (our `trapLock`/`trapUnlock`, 0046) already mark exactly when the CPU starts and stops writing a
   surface. Doing the maintenance at those points (clean on write-unlock, invalidate on lock after a GPU write), not per submit,
   is kernel-only (rank 2).
5. The single saturated core is not caused by CA busy-waiting. `swap_wait_timeout` (0x18853c088) does poll `IOMobileFramebufferSwapWait`
   with `usleep(100)` [S], but our SwapWait (IOMFB selector 6) returns success at once (0046, `case kSweetFBSwapWait: break`) [S], so
   CA never loops. The core is saturated because S8Mali runs every job **synchronously inside SUBMIT on the caller's thread**, with
   the sweeps on the same core (s8mali-abi.md: "Jobs finish inside SUBMIT") [S]. Making SUBMIT asynchronous moves the sweeps and the
   job wait to another core (kernel + our shim, rank 3).
6. Display and GPU properties that steer CA's strategy (section 3) offer little here. Compression and CIF10 already resolve to plain
   BGRA. CA's `CA_*` environment switches would change Apple userland configuration, which is not allowed in the final product.

## 1. QuartzCore's GLES render path, per frame (evidence)

### 1.1 Image layers (textures sampled from IOSurfaces)

| step | function (address) | what it does [S] | per frame? |
|---|---|---|---|
| bind | `CA::OGL::Context::bind_image` (0x188327344) -> `lookup_image_` (0x188336e28) | finds the cached `CA::OGL::Image` for a `Render::Texture` | every draw, no kernel call |
| retain | `GLESContext::retain_image` (0x188408794) | for a Render::Image (type 0x18): if the GLESImage already has a wrapped surface (+0x20), calls `Image::update_iosurface(surface)` and returns. Only the first time does it call `Image::retain_iosurface()` and `WindowServer::IOSurface::wrap_buffer(display, surf, 0, 1)` (0x1883552a0) and store the result at +0x20. For a Render::Surface (type '5') it retains the IOSurface (`CFRetain`) once and wraps it once | wrap once per image; afterwards cached |
| create | `Render::Image::retain_iosurface` (0x1883c460c) | cached in the image at +0x80. On a version change (+0x88 != +0x24) it only does `IOSurfaceLock(s,0)` + `IOSurfaceUnlock(s,0)`. On first use: `IOSurfaceWrapClientImage` (IOSurfaceRoot sel 6) or `IOSurfaceCreate` with `IOSurfaceAddress` (sel 0), see ca-image-surfaces.md | create once; lock+unlock per content change |
| wrap | `WindowServer::IOSurface::wrap_buffer` (0x1883552a0) | reads width/height/pixel format/ID, per plane bytes-per-element and element width, the EDR factor, and one `IOSurfaceGetBulkAttachments` (0x70 bytes, the `+0x71` flag from the colour attachment). These are framework calls: Get* read the client-side shared state page, bulk attachments may be a kernel call [I] | once per image |
| attach | `GLESContext::attach_surface_texture` (0x1884088e4) | picks the GL format per FourCC (BGRA -> 0x80e1/0x1908/0x1401, A008 -> 0x1906, L008 -> 0x1909, 'RGhA'/'RGfA' only if context flags +0x824 bits 11/13, 420f/420v planar as two planes), then per plane `update_texture_plane` (0x1884085f8) + `-[EAGLContext texImageIOSurface:target:internalFormat:width:height:format:type:plane:invert:]`. If it cannot give a plain texture, it uses `-[EAGLContext attachImage:toCoreSurface:invertedRender:]`. `update_texture_plane` creates the GL name with glGenTextures only when +0x48 (texture count) is below the plane index, sets the clamp/linear parameters once, and increments +0x48 | **once per GLESImage**, because the texture names persist at +0x40 |
| CPU images | `GLESContext::update_image` (0x188407f70) | glTexImage2D/glTexSubImage2D (slots 0x12e/0x134) when the image has no IOSurface; stores the image version at +0x10. Re-uploads only when the version moved | per content change |
| delete | `GLESContext::delete_image` (0x1884069c4) | glDeleteTextures, `Surface::unref` of +0x20/+0x28 | on cache eviction only |

So the real CA issues **no per-frame IOSurface create/lookup/wrap for unchanged layers**, and no per-frame texImageIOSurface [S].
The per-frame kernel traffic of real CA in this path is IOSurface lock/unlock traps (2 and 3) for images whose content version
moved [S], plus the GPU driver's own submit/fence traffic [?] (AGX userland is not decompiled).

### 1.2 Render targets and offscreen passes

- `Context::push_surface` (0x1883116d4) / `pop_surface` (0x1882de5e4) switch the current render surface. `release_surface`
  (0x18834e12c) decrements a use count. At 0 it does not free: it sets a lifetime of **4** (or **0x28 = 40** when flag 0x1000 of
  +0x43 is set) and links the surface into the free list at `Context+0x50` [S]. `Context::collect` (0x1882d742c) ages caches: the
  tile cache is aged by `time - 5.0 s` and a second list by `+60.0 s` [S]. So offscreen surfaces of a steady animation are reused
  across frames [S]. Because the GLESContext surface-creation virtual is not in the decompiled set, it is [?] whether a reused
  surface is attached again each time.
- `CA::OGL::create_iosurface` (0x1883cc40c), used for async surfaces: a **2-slot cache** (`surface_cache`, under
  `surface_cache_lock`) matched by width, height and alloc size. On a miss it releases the cached one through
  `release_iosurface` (0x18837a15c: asynchronous, on a dispatch queue plus `AsynchronousDispatcher::renderer`) and creates
  `create_iosurface_with_pixel_format(fmt, w, h, 10, size, name)` with fmt = 'BGRA', or 'w30r'/'b3a8' only if `CADeviceUseCIF10`,
  or 'RGhA' for the half-float flag [S].
- Display buffers: `IOMFBDisplay::allocate_buffer` (0x18837881c), `finish_update_` (0x1882ed310) advance a page ring at
  `+0x358`/`+0x35c` of `param_1[0x6c]` pages (1, 2 or 3) [S]. The display surfaces are created once and reused [S].

### 1.3 Kernel-visible calls per frame in the real path, and the matching selectors

| call | user client / selector or trap | real CA frequency [S/I] | our port today [S from logs/sources] |
|---|---|---|---|
| IOSurfaceCreate / WrapClientImage | IOSurfaceRootUserClient sel 0 / 6 | first use of an image only | same (0157/0169) |
| IOSurfaceLookup / LookupFromPort | sel 4 / 34 (35 = create port) | when a client's surface arrives in a commit | same; 0068 answers "already yours" without remapping |
| IOSurfaceLock / Unlock | **traps** 2 / 3 (0, 1 = use count, 4/5 = release) | per changed image (pair), CPU backing-store draws | plus the hook: `surface_to_texture` lock per refill, `IOSurfaceLock(s,0)` seed bumps per drawn target (eagl_s8.c:1113, 1123) |
| limits (alignment) | sel 13 | once (`init_alignment` dispatch_once in `is_iosurface_aligned` 0x188350ebc / `retain_iosurface`) [I: the globals 0x1e1df5f88/0x1e1df5f90 are the address/row alignment] | answers 63/63 (64-byte masks) |
| IOMFB SwapBegin / SwapEnd / SwapWait | IOMobileFramebufferUserClient sel 4 / 5 (struct 0x46c) / 6 (`_kern_SwapBegin` 0x1af223708, `_kern_SwapEnd` 0x1af223530, `_kern_SwapWait` 0x1af223648) | 1 begin + 1 end per frame. SwapWait from `can_update_` (0x1882be944) per page check, flags 0x80000001 / 0x80000000, inside `swap_wait_timeout` polling with `usleep(100)` | SwapWait returns 0 at once (0046) |
| scaler | IOSurfaceAcceleratorClient sel 1 (struct 0x170) | SpringBoard snapshots / CA copy_surface (`IOMFBDisplay::copy_surface` 0x1883286e4) | 0167 CPU stand-in |
| GPU | AGX: [?] (no AGX userland decompiled) | async submit plus fences (real AGX is IO-coherent, so no cache sweeps) [I] | S8Mali 0x40 SUBMIT synchronous with sweeps; 0x42 CREATE_BO; 0x09 GEM_CLOSE; 0x7e surface BO |

No IOSurfaceRootUserClient selector is numbered 0xf0/0xf1 (0046 handles 0, 4, 6, 13, 34, 35; 0165 logs 5, 9, 20, 21, 27, 40, 41) [S].

## 2. Where our stand-ins do more work than the real path

### 2.1 The surface import (S8Mali 0x7e)
- [S] `surfaceBO` (0163): per new handle it does `sweet_surface_copy` (global lookup), `s8mali_va_alloc`, then **one
  `s8mali_kva_pa` + `s8mali_map_page` per 4 KiB** (4096 iterations for 1440x2960 BGRA = 17 MB), then `s8mali_maps_done`. It
  dedupes only while this client still holds a handle to the same surface (`fBuffers[i].surface == ss`).
- [S] `hook_gl_surface_texture` calls 0x7e twice per texture (DESCRIBE, then Mesa's import, which itself asks twice: the second
  call is deduped in the kernel). [S] gl_osmesa_s8.c:383 notes that "re-targeting a texture frees the old BO, which makes the
  kernel unmap and re-enter 16 MB of pages".
- [I] With CA attaching once per GLESImage (1.1), ~100 imports per frame mean texture re-targets or new GLESImages every frame on
  our side. The usual candidates are Mesa `resource_from_handle` per EGLImage call plus GEM_CLOSE on unbind, or the hook's image
  table. This is the clearest case of "our stand-in does more than needed": the real IOSurface->AGX mapping is created once per
  surface and kept (IOSurface keeps the GPU mapping with the surface) [I].

### 2.2 BO create/close (0x42 / 0x09), 20-30 per frame
- [I] Part of these are the closes of imported BOs (2.1). Mesa's panfrost BO cache serves CREATE_BO from userland, so kernel
  creates point at cache misses (transient pools, sizes that do not repeat). Each kernel create allocates pages and maps them
  page by page, like the import.

### 2.3 Cache sweeps per submit (5.0 of 6.2 ms)
- [S] 0161/0162/0166 sweep the listed BOs by kernel VA around jobs. 0172 (written, not built) skips never-mapped non-surface BOs.
- [S] IOSurface CPU writes in CA are bracketed by lock/unlock: `retain_iosurface` (lock 0/unlock 0 after create and on every version
  change), and CG drawing into backing stores goes through `IOSurfaceDrawable` (0x188371020) / `_CAGetCachedCGIOSurfaceContext`
  (0x188314d70) [S name / I that they lock]. Our `trapUnlock` already bumps the seed on a non-read-only unlock (0046) [S], so the
  kernel knows when the CPU has finished writing a surface.
- [S/caveat] The hook (eagl_s8.c:975) notes that "not everybody who draws says so: often no seed moves", meaning some writers do
  not lock. That is the risk of lock-driven cache maintenance (2.4 rank 2).

### 2.4 Return values that could make CA do less work (checked)

| property / answer | where CA reads it [S] | our value [S] | effect of a different value |
|---|---|---|---|
| address / row alignment (sel 13 limits) | `is_iosurface_aligned` 0x188350ebc, `retain_iosurface` (`data % align` / `rowbytes % align`, else returns NULL = no surface -> CPU upload path) | 64/64 (masks 63) | [I] a smaller alignment (e.g. 16 or 4) lets more images (e.g. rowbytes 776 = 194 x 4) become surfaces instead of glTexImage uploads. But Mesa then refuses such pitches (the 0x501 seen for pitch 776), so it is a wash until Mesa's import takes any 16-byte-aligned pitch. **Low gain** |
| use count (traps 0/1) | IOSurface.framework bookkeeping | counted | no CA cache depends on it [?] |
| seed | `IOSurfaceGetSeed` is used by the hook (eagl_s8.c:1999). CA uses its own image version (+0x24/+0x88), not the seed [S] | bumped on write-unlock | nothing to gain in CA. The hook's checksum (4-9% of the render thread) exists because writers do not bump the seed |
| pixel format / CIF10 | `create_iosurface` picks 'w30r'/'b3a8' only if `CADeviceUseCIF10` [S] | 0156 maps them to BGRA | already the cheap path |
| compression | strings `CAEnableIOSurfaceCompression`, `CAEnableFramebufferCompression`, `IOMFBMaxCompressedSizeInBytes`, `fourcc_compressed_of_type` (0x1882da078) [S] | none reported | Apple's compressed FourCCs are AGX/DCP formats. Mali AFBC cannot be expressed through them. **No gain**; keep compression off |
| purgeable / volatile | `Shmem::set_volatile` (0x1882f8408), `Display::purge_surfaces` (0x1882d5e68) | not modelled | memory pressure only, not frame time |
| bulk attachments (+0x71 flag in `wrap_buffer`) | `IOSurfaceGetBulkAttachments` | 0157/0165 fixed the crash | [?] whether the flag changes blending. No speed effect seen |

## 3. Strategy decisions taken from GPU and display service properties

Evidence [S] (strings and decompiled names): `AGXAccelerator`, `IOAcceleratorES`, `IOGPUDeviceCreate`,
`IOGPUDeviceSetDisplayParams` (`getIOGPUDeviceSetDisplayParamsSymbolLoc` 0x1882ed78c), "AGX vsync hints will track display %u with
%u Hz", `DisplayPipePlaneBaseAlignment`, `DisplayPipeStrideRequirements`, `IOMFBMaxSrcPixels`, `IOMFBScalingLimits`,
`IOMFBSupportsICC`, `IOMFBDisplayRefresh`, `IOSurfaceAcceleratorCapabilities*` (Max/Min source/dest sizes, up/downscale),
`IOMFBDisplay::service_int_property` (0x1882f0914), `use_assembly_surface` (0x1882e7fb0), detached-layer code
(`invalidate_detached_layer`, `swap_set_layer` 0x18843f1a8 = 4 hardware layers), `IOMFBFlipBook`, `CADeviceUseVBL`
(`can_update_`: VBL -> plain SwapWait, else `swap_wait_timeout`), `page_flipping_disabled`, `_CAIOSurfaceIsAcceleratable`
(0x188339c90: formats mask 0xa0006660a, <= 2048 px always, up to `iosurface_max_width/height`, `gpu_access_override`).

Inference, ranked by use:
- **Page count / flip ring** (`param_1[0x6c]`): with 2-3 pages and an immediate SwapWait, CA never stalls on display buffers. It
  is already fine; do not make SwapWait blocking.
- **Detached layers / hardware planes** (`swap_set_layer`, 4 layers, our SwapEnd copies each layer on the CPU or flips one
  full-screen surface with sweetfb_flip): CA can hand a full-screen surface to a plane and skip composing it on the GPU. Our 4-layer
  CPU copy makes that route more expensive, not cheaper. Gain [?], and it needs the matching AppleCLCD/DCP properties.
- `IOSurfaceAcceleratorCapabilities*`: answering realistic limits through 0167 keeps CA's scaler work bounded. It is a snapshot
  path, not the swipe path.
- `CA_*` environment / defaults (`CA_DISABLE_DIRTY_REGIONS`, `CA_FORCE_DOUBLE_BUFFERING`, `CA_DISABLE_BACKDROP_CACHE`,
  `CA_OFFSCREEN_LIMIT`, `CA_VSYNC_OFF`, ...): these would steer the strategy directly, but setting them for backboardd changes Apple
  userland configuration. **Not allowed in the final product** (test-only at most).

## 4. The one saturated core

- [S] `CA::Render::Server::start` (0x188470950) creates one server thread (`x_thread_create(server_thread)`). `render_for_time`
  (0x1884f4df0) runs the frame on it. The other threads are `AsynchronousDispatcher` (0x188303040: Metal-only async renderer) and the
  `release_iosurface` dispatch queue. So composition is **single-threaded by design** [S].
- [S] The waits it can do: `swap_wait_timeout` (`usleep(100)` loop on SwapWait) and `Render::Fence::BatchWaitLock` (client
  transaction fences, used 3 times in `render_for_time`). Ours answers SwapWait at once, so no polling happens [S].
- [S, gl-hook-status 2026-11-29] The render thread is ~75% running: ~55% inside `mach_msg2_trap` (IOKit calls into our stand-ins) and
  11% IOKit traps. The time is spent **in the kernel on the caller's core**: synchronous jobs, sweeps, page-by-page import mapping.
  On real hardware the AGX driver returns from submit at once and the GPU runs in parallel [I].
- [I] Vsync/CADisplayLink is not the limit at 82 ms per frame. The 60 Hz timer (0046/0153 absolute deadlines) only matters again
  below 16 ms.

## 5. Recommendations, ranked by gain/risk

| # | change | where | allowed? | gain (estimate, [I]) | risk |
|---|---|---|---|---|---|
| 1 | **Persistent surface->GPU mapping**: keep each IOSurface's GPU VA mapping cached in the S8Mali client (or globally, keyed by SweetSurface*) after GEM_CLOSE. Re-import = handle lookup, O(1). Free it on surface free or VA pressure. Also cache DESCRIBE | kernel (S8Mali 0163) | yes | the import share of the frame: up to ~40-50 ms of 82 if the 100/frame figure holds; at least the GEM_CLOSE unmaps | low: the surface is retained anyway; watch VA exhaustion (4 GiB) |
| 2 | **Lock-driven cache maintenance for IOSurface BOs**: per surface flags `cpu_dirty` (set on create/wrap/aliased create and on a non-read-only unlock trap; cleared by a clean) and `gpu_wrote` (set after a fragment job lists it; cleared by an invalidate). Clean before a job only if `cpu_dirty`. Invalidate on the next lock trap (or before the SwapEnd CPU copy / when the CPU maps it), not after every job | kernel (0046 traps + 0162/0166 sync) | yes | most of the 5 ms sweep per submit, ~20 ms per frame | medium: writers that never lock (eagl_s8.c:975 note). Keep the current sweep for surfaces seen written without a lock (seed did not move but the hook saw changes) or behind a boot-arg, as 0166/0172 do |
| 3 | **Asynchronous SUBMIT**: queue the job; a kernel thread (another core) does clean -> job -> invalidate; SUBMIT returns at once; 0x7d WAIT / WAIT_BO block on the job number. **The shim's local WAIT_BO fast path (585f9bc) must then go back to the kernel** | kernel S8Mali + our shim | yes (both ours) | the render thread stops paying ~28 ms per frame of submit; sweeps move off the saturated core; Mesa overlaps CPU work with the GPU | medium-high: ordering between batches, IOSurface readers (SwapEnd copy / flip) must wait for the last job on that surface, which is what `hook_gl_surface_wait` is for |
| 4 | Recycle freed CREATE_BO pages and GPU VA by size class in the kernel (no page-by-page map on reuse) | kernel | yes | a few ms per frame (20-30 creates) | low |
| 5 | `trapLock`/`trapUnlock`: replace the linear `fRefs` scan under `fLock` (`sweet_surface_held`, 0046) with an id hash | kernel | yes | small (part of the 11% trap time) | low |
| 6 | sel 13 alignment 16 instead of 64, together with a Mesa import that takes 16-byte pitches | kernel + Mesa | yes | fewer glTexImage copies of small images (icons/labels) | low-medium (Mesa tiling assumptions) |
| 7 | `CA_*` switches (dirty regions, offscreen limit) | Apple userland config | **no** (test only) | unknown | n/a |
| 8 | Hook: drop `surface_changed` checksum for surfaces the kernel reports CPU-clean (via the rank 2 flags) | hook (test-only) | test-only | 4-9% of the render thread | low |

### 5.1 Sketch, rank 1 (persistent surface mapping)
```
struct s8mali_surfmap { SweetSurface *ss; uint64_t va, size; uint32_t refs; uint64_t last_use; };  // global table, IOLock
surfaceBO(r):
  ss = sweet_surface_copy(id); if (!ss) NotFound
  if DESCRIBE: fill geometry from cached entry or ss; release; return          // no new work
  m = surfmap_find(ss) ?: surfmap_create(ss)   // creation = today's va_alloc + per-page map loop, once per surface lifetime
  b = new handle; b->memory = ss->memory (retain); b->surface = ss; b->address = m->va; b->shared_map = m; m->refs++
freeBuffer(b) [GEM_CLOSE]:
  if b->shared_map: m->refs--; m->last_use = now; do NOT unmap      // keep the PTEs
SweetSurface free hook (or a VA-pressure sweep of entries with refs == 0 and an old last_use): s8mali_unmap(m->va, m->size); free m
```
Add to the existing SUBMIT16 line: imports per second, imports served from the map cache, unmaps.

### 5.2 Sketch, rank 2 (lock-driven maintenance)
```
SweetSurface gets: atomic flags CPU_DIRTY, GPU_WROTE
create / wrap / aliased create      -> CPU_DIRTY
trapUnlock(options without ReadOnly) -> CPU_DIRTY                   (already the seed bump site)
trapLock(any):  if GPU_WROTE { invalidate(kva, size); clear GPU_WROTE }
S8Mali submit, per listed BO that is an IOSurface:
  before the vertex job: if CPU_DIRTY { clean(kva, size); clear CPU_DIRTY }
  after the fragment job: set GPU_WROTE (no sweep)
SweetFramebuffer SwapEnd CPU copy / clientMemoryForType map: if GPU_WROTE { invalidate; clear }
boot-arg s8mali_locksync=1 (default off); keep 0166 as the fallback
```
Non-surface BOs (Mesa command streams, varyings, the tiler heap) are written by the CPU through mappings without locks, so they keep
today's 0166/0172 rules.

### 5.3 Sketch, rank 3 (asynchronous SUBMIT)
```
SUBMIT: validate, take refs on the BOs, enqueue {jc, bos, slot}, out.jc = ++seq; return            (caller's thread: microseconds)
worker thread (bound away from the backboardd core if possible): pre-sync -> start job -> wait for IRQ -> post-sync
                                                                  -> done_seq = seq; wakeup(&done_seq)
0x7d WAIT(seq, timeout) / WAIT_BO(handle): sleep until done_seq >= the last job using it (per BO last_seq)
shim: WAIT_BO and SYNC_BO go to the kernel again (remove the 585f9bc local answer for WAIT_BO)
IOSurface consumers: SwapEnd / flip / trapLock wait for that surface's last_seq
```

## 6. What to measure first (cheap, no Apple code touched)
- M1: in `s8mali_stats()` print the number of frames (glframes) per line, so the per-frame counts of 0x7e, 0x42, 0x09 and 0xf0/0xf1
  are real per-frame numbers.
- M2: in the kernel 0x7e path log (rate-limited) the surface id and whether the handle was new. A histogram per id shows whether the
  same surfaces are re-imported every frame (rank 1 then removes it) or new surfaces appear (then look at CA image churn).
- M3: hook_log already counts `texImageIOSurface`/`attachImage`. Divide by frames: near 0 per frame in steady swiping means CA
  caches as section 1 shows and the churn is Mesa/hook-side.

## 7. Gaps
- About 1229 QuartzCore functions were not decompiled, including `init_alignment`, `init_gpu_access`, the GLESContext
  surface-creation virtuals, and the EAGL server present path. The surface-reuse claims for render targets therefore rest on
  `release_surface`/`collect`, not on the creation function.
- AGX/IOGPU userland submit and fence behaviour was not read (IOGPU is decompiled but not examined here; Metal/AGX userland is
  not decompiled). "Real AGX submits asynchronously and is coherent" is [I].
- The per-frame numbers in the task statement (100 imports, 46-62 0xf0/0xf1) were not re-measured. See 0. and 6.
