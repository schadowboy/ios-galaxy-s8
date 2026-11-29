# GPU route, kernel side: where the time goes and how to make it fast (analysis 2026-11-29)

This is a read-only analysis. Nothing was built, flashed or run. Each claim is marked **[E]** when it comes from code or logs
(the file:line is given) or **[I]** when it is inference or general ARM/Mali knowledge that has not been checked on this phone.

Sources:
- `S8Mali.new` = reconstructed current `iokit/Kernel/arm/S8Mali.cpp` (`C:\Users\Cankaya\.claude\jobs\7d1691f7\tmp\drv\S8Mali.new`).
  The `mali.c4.new` named in the task does not exist. `S8Mali.new` is the closest file.
- `drv.c` = `s8_mali_drv.c4.new` (the same folder), `SweetSurface.new` (the same folder).
- Logs: `C:\github\ios-s8\logs\sweetlog-gl40.txt` (kernel v195, patches up to 0171, `s8mali_lazy=1`).
- Userland shim: `userland/s8mali/s8mali_drm.c`.

## 0. Corrections to the premise

- **0xf0 and 0xf1 are not IOSurface. They are Mali SUBMIT (0x40) split by job slot.** [E] `s8mali_drm.c:186-187`:
  `stat_add(0xf0 + (requirements & 1))`. So 0xf0 is a vertex/tiler chain (JS1) and 0xf1 is a fragment chain (JS0).
  `0x100` is `IOConnectMapMemory64`, which maps a buffer into the process (`s8mali_drm.c:786-787`).
- The other selectors [E] (`S8Mali.new:88-99`):

  | Selector | Call |
  |---|---|
  | 0x09 | GEM_CLOSE |
  | 0x42 | CREATE_BO |
  | 0x45 | GET_BO_OFFSET |
  | 0x7d | WAIT (by job number) |
  | 0x7e | IOSurface import (patch 0163) |

- A typical swipe frame in gl40 [E] (`sweetlog-gl40.txt:2012`, `:2032`):

  | Call | Count | Total |
  |---|---|---|
  | 0xf0 | 3 | 17.4-17.8 ms |
  | 0xf1 | 3 | 19.6-19.9 ms |
  | 0x7e | 5 | 2.6 ms (one call about 2.37 ms) |
  | 0x9 | 1 | 0.2 ms |
  | 0x45 | 1 | 0.05 ms |
  | 0x7d | 1 | 0.06 ms |
  | 0x100 | 5 | 0.55 ms |

  That is about 40 ms of kernel time in an 82 ms frame. The "x46-62 per frame" in the task is not what the per-frame lines
  show. Those figures probably come from a multi-frame aggregate in the hook log.
- **The "other ~1 ms" per submit is the GPU job itself, not overhead.** [E] The JOBCLK lines show:
  - setup 11-18 us
  - tail 2-4 us
  - lock wait 0 us
  - CYCLE_COUNT/time = 546 MHz, so the GPU really is busy for the reported microseconds (`sweetlog-gl40.txt:2827-3101`, code
    `drv.c:1000-1033`).

  SUBMIT16 minus the sweeps equals the job time to within about 0.1 ms (for example 5967 - 4807 = 1160 us against a JOBCLK
  of 1136 us, `:2890-2891`).

## 1. The cache sweeps (5.0 ms of the 6.2 ms submit)

### 1a. Why they exist [E]
- The GPU is not coherent: `COHERENCY_FEATURES` reads 0x0 (`sweetlog-gl40.txt:572`), and the driver writes
  `COHERENCY_ENABLE=NONE` (`drv.c:358`). **ACE-Lite is not available**, so patch 0164's `s8mali_coh=1` can never take effect.
- Every program mapping is cacheable:
  - CREATE_BO memory: `clientMemoryForType` options 0 (`S8Mali.new:776`). It is kmem pages (`drv.c:176-234`), because the
    0133 write-combine IOBMD panicked through `vm_object_change_wimg_mode` on `kernel_object` (`drv.c:177-183`).
  - IOSurfaces from the normal create path: `kIOMapDefaultCache` (`SweetSurface.new:925`).
  - The kernel map of the surface uses the same mode (`SweetSurface.new:129`).
- The GPU page tables map everything inner-shareable WB (`MEMATTR_WB 0x88888888`, `drv.c:139`). JS_CONFIG asks for a GPU L2
  clean+invalidate at both the start and the end of each job (`JS_CONFIG_VAL (3<<8)|(3<<12)`, `drv.c:111`). The GPU side is
  therefore consistent. The CPU caches are the only issue.
- So yes: **with cacheable CPU mappings and no coherency, some maintenance is required**. What is not required is a sweep of
  *every listed byte* on *every* batch.
- The comment `kPanfrostSyncBO ... buffers are write-combined` (`S8Mali.new:97`) is stale. They are not write-combined.

### 1b. Cost model of the sweep (FlushPoC_DcacheRegion = DC CIVAC per 64-byte line) [E]
From the SUBMIT16 lines (sweep time / KB):

| Sweep | Cost |
|---|---|
| 4426 us / 20953 KB | 0.216 ms/MB |
| 7506 us / 31028 KB | 0.247 ms/MB |
| 5117 us / 31000 KB | 0.165 ms/MB |
| 417 us / 2230 KB | 0.19 ms/MB |

- **The cost is about 0.2 ms per MB, or about 13 ns per cache line, roughly 4-5 GB/s.**
- Per batch: about 20 buffers and about 20-23 MB, so about 4.5-5 ms.
- One full-screen 1440x2960 BGRA surface is 0x146c000 = 20.4 MB. On its own that is about **4.4 ms per sweep**.

### 1c. What is actually swept [E + I]
- gl40 already ran with `s8mali_lazy=1` (`gl-hook-status.md:138`). With lazy on, an IOSurface is swept *before* a job only when
  its seed moved or it is new (`S8Mali.new:687-701`). It is never swept after a job.
- **backboardd creates a new 1440x2960 surface for (almost) every frame** [E]:
  - `SWEET SURF: backboardd create id 52/54/64/74/76/84/86 1440x2960 ... size 21413888` (`sweetlog-gl40.txt:2014-2824`).
  - The SweetSurface create log is rate-limited, but the import step lines show a new Mali handle every frame: bo=93, 111,
    116, 117, 124, 127 (`:2833-2938`).
  - `SWEET FB: swap 20 layer 0 surface 82` (`:2816`) shows that the frame being swapped is the new surface.
  - Every new surface means:
    - `IOBufferMemoryDescriptor` + `bzero` of 20 MB by the CPU (`SweetSurface.new:916-923`). This is in IOSurfaceCreate and
      is not even counted in the Mali stats.
    - A fresh import: page by page, about 2.3-2.5 ms.
    - `seed_valid=false`, so **one full 20 MB sweep, about 4.4 ms**.
    - On the next frame, GEM_CLOSE of the previous surface, about 0.2 ms.
    - IOConnectMapMemory, about 0.1-0.2 ms.
- [I] The rest of the 23 MB average per batch is the Mesa CREATE_BO buffers listed in each submit (BO pool, textures, command
  and varying buffers) plus any surface whose seed moved. Which buffers they are is **not logged**. Patch 0172 adds only an
  aggregate of the "never mapped" bytes.
- [I] Because IOSurfaces are excluded from 0172's skip, **0172 cannot remove the 20 MB surface sweep**. The handoff's
  "submit well under 2 ms" for 0172 is probably optimistic. A realistic estimate is a saving of 0.3-1 ms per batch.

### 1d. Ways to remove or shrink the sweeps (gain = per submit unless noted)

| Option | What | Expected gain | Risk | Evidence |
|---|---|---|---|---|
| A | Stop the per-frame 20 MB surface churn: recycle surface memory and keep the Mali import cached across close/reopen (see section 3) | removes about 4.4 ms sweep + 2.3 ms import + 20 MB bzero (about 2-4 ms [I]) + close + map, so **about 9-11 ms per frame** | low-medium | churn [E], cost [E], bzero cost [I] |
| B | Non-cacheable (write-combined) user+kernel mappings for CREATE_BO buffers, which is what Linux panfrost does on non-coherent Mali (`map_wc = !coherent` in panfrost_gem.c, from memory [I]). Then they never need sweeping. Requires a VM object that is not `kernel_object` with a WIMG change. 0139 already allocates a fresh anonymous object (`drv.c:203-214`), so the 0133 panic cause no longer applies [I] | removes all non-surface sweep bytes, about 0.5-1.5 ms per batch [I] (3 MB at 0.2 ms/MB plus small BOs), **3-9 ms per frame** | medium: CPU *reads* of BOs become slow (Mesa reads back very little, [I]); must be tested on the phone | [I] |
| C | Per-page dirty tracking with the pmap modify bit: before the sweep, `pmap_is_modified(ppn)` for each page and DC CIVAC only the modified pages, then `pmap_clear_modify(ppn)` on those. A GPU-written, CPU-untouched render target then costs a check per page (5228 pages x ~50-100 ns = about 0.3-0.5 ms [I]) instead of 4.4 ms. Works for IOSurfaces without touching Apple userland | about 3.5-4 ms per surface sweep, roughly the same set as A when A is not done | medium: kernel-aperture writes (`bzero` at create) are not tracked, so the create path must clean once itself; `clear_modify` costs a TLB shootdown per dirtied page | [I] (XNU arm pmap emulates ref/mod in software via `pp_attr_table`, not checked in this tree) |
| D | Split the DC CIVAC range across the 4 Mongoose cores (cross-call). DC ops by VA are broadcast to PoC, so any core may do them | about 2-3x faster per sweep [I], for example 4.4 to 1.5-2 ms | low-medium (IPI cost about 10-20 us; memory bandwidth may bound it) | [I] |
| E | Above a size threshold (> ~3 MB), clean+invalidate the whole cache by set/way on all CPUs (Mongoose L2 2 MB + A53 L2 256 KB + L1s, [I]) | 5 ms to about 0.3-0.6 ms [I] | **high**: set/way is not architecturally safe with other cores running, and Linux removed it for this reason. Not recommended | [I] |
| F | 0166 lazy for every buffer: only "before" sweeps when the CPU wrote, "after" only when the CPU will read | already on for surfaces; for CREATE_BO this needs B or C to know "CPU wrote" | - | [E] |
| G | Clean-only (DC CVAC) before, invalidate-only (DC IVAC) after | probably small (the cost is per line, not per dirty line [I]) | low | [I] |

## 2. The non-sweep part of a submit [E]
- Lock wait 0 us. Setup 11-18 us, which includes `gpu_note_job` (`drv.c:991`). Tail 3 us (`drv.c:1062`). Polling loop
  overhead is negligible (`drv.c:1006-1014`).
- **Cores are not switched on and off per job.** `cores_on` runs only at bring-up and after a fault reset
  (`drv.c:386-390`, `:1054`). AS UPDATE is not per job either: only on map, unmap and reset (`drv.c:842-868`).
- **Clock:** the GPU runs at the busy rate of 546 MHz while swiping. APM confirms `busy -> 546000 kHz` (`:1724`), and JOBCLK
  measures 546 MHz from CYCLE_COUNT. [I] 546 MHz is the top G71 MP20 rate on the Exynos 8895, so there is no clock headroom.
  The DVFS thread drops to 260 MHz after 400 ms without a job (`drv.c:646-647`, `:742`). The first job after that pays one ACPM
  call (`setup 151 us` averaged over 16 jobs at `:1749`, so about 2.4 ms once [I]). Raising `GPU_IDLE_MS` to about 2000 removes
  that hitch at the start of a swipe. That gain is small and it costs idle power.
- So a "tiny" job of 1.15 ms is real GPU work: 600-850 kcycles at 546 MHz (`:2827-3013`).
  - [I] The cause is fragment work at 1440x2960 (4.3 Mpx per full-screen pass; several blended layers per frame at about
    10 Gpx/s peak is about 0.4 ms per layer). The kernel cannot make this cheaper.
  - The start+end GPU L2 flush in JS_CONFIG (`drv.c:111`) is the only per-job kernel cost on the GPU side. [I] It is probably
    tens of us. `s8mali_cfg=` (`drv.c:979-983`) lets you try END_FLUSH=0 for the vertex job of a pair. Low gain, test only.

## 3. Per-frame call overhead

**IOKit round-trip floor: about 30-65 us per call** [E] (0x45 does nothing but a table lookup and costs 31-65 us).

| Selector | Count/frame | Cost | Why | Fix in the kernel | Gain/frame |
|---|---|---|---|---|---|
| 0x7e IOSurface import | 5 (4 cheap, 1 new) | about 60-100 us per hit; **about 2.3-2.5 ms per new surface** | Mesa imports twice and the hook describes (`S8Mali.new:530-531`, `:565-575`). The new one maps 5228 pages one by one: `s8mali_kva_pa` = `pmap_find_phys` per page plus `s8mali_map_page`, which takes and releases `s8d_lock` **per page** (`S8Mali.new:610-623`, `drv.c:814-824`), so about 0.45 us per page | (a) recycle the surface/import (option A); (b) when a fresh import is unavoidable, take `s8d_lock` once for the whole loop and get PA runs from `memory->getPhysicalSegment` (contiguous runs) instead of per-page pmap lookups | (a) about 2.3 ms; (b) 2.3 to about 0.4 ms [I] |
| 0x9 GEM_CLOSE | 1 (sometimes 2-4) | 150-220 us (outlier 6 ms at `:1883`, [I] probably a non-surface BO: unwire + kmem_free + flush, `S8Mali.new:393-396`, `drv.c:236-249`) | unmap loop + table flush + AS UPDATE (`drv.c:855-868`) + IOSurface release | with A, the surface close disappears; batch several closes into one AS UPDATE | about 0.2 ms |
| 0x42 CREATE_BO | 0-3 | 0.1-0.8 ms, **outliers 21 ms** (`:1990`) | kmem_alloc + wire + bzero + FlushPoC of the whole BO (`drv.c:195-234`): a multi-MB BO costs bzero + 0.2 ms/MB flush | per-client free list of BOs by size: on GEM_CLOSE keep the pages and GPU VA, and on CREATE_BO of the same size give them back (zero only if the size class differs; same process, so no information leak) | removes p90 spikes (10-20 ms) |
| 0x45 GET_BO_OFFSET | 1 | 30-65 us | pure round trip | answer it in the shim from CREATE_BO's returned `offset` (libs8gl is ours, not Apple userland) | about 0.05 ms |
| 0x7d WAIT | 1 | usually 40-110 us, **3.3-3.6 ms outliers** (`:1754`, `:1990`) | [I] contention on `s8d_lock`, which `s8mali_gpu_wait` takes (`drv.c:1173-1181`) while another thread's SUBMIT holds it for the whole job poll (`drv.c:974-1063`) | read `g_done_seq` with an atomic load and no lock | removes the 3 ms outliers |
| 0x100 map into process | 3-5 | about 100-190 us each | `IOConnectMapMemory64` for each new BO or surface | with A and the BO pool, the existing mappings are reused | about 0.5 ms |
| 0xf0/0xf1 SUBMIT | 3+3 | 5-9 ms each | sections 1 and 2 | sections 1 and 4 | see the ranking |

**Why backboardd makes a new screen surface every frame.** [I] This is unverified, but it is the key open question. CoreAnimation
normally recycles its render targets once the display has released them. Likely stand-in gaps that make it allocate instead:
- the IOSurface use-count / "in use" answers;
- purgeable/volatile selectors that are "accepted and ignored" (`SweetSurface.new:1022-1026`);
- the IOMobileFramebuffer swap-complete or release notifications.

This is a kernel stand-in fix, not an Apple-userland change. A cheap check is to log, per swap, which surface ids the
framebuffer releases, and to log every IOSurface selector backboardd calls around a create.

## 4. CPU/GPU overlap [E + I]
- Today SUBMIT runs the job to its end. It busy-polls `JOB_INT_RAWSTAT` for up to 1.5 ms, holding `s8d_lock`
  (`drv.c:1006-1014`, `S8Mali.new:19`). backboardd's render thread is blocked for the job time: about 6-7 ms per frame
  (6 jobs x 1.15 ms) [E].
- An asynchronous design [I]:
  - SUBMIT does the "before" maintenance, writes `JS_COMMAND_NEXT`, records seq/slot and returns.
  - Completion comes from the Job IRQ (the Exynos 8895 G3D JOB/MMU/GPU SPIs; numbers **not checked**, take them from the
    Samsung DT) or from a kernel thread that polls with `thread_block` / 50 us deadlines.
  - The "after" maintenance moves to WAIT, WAIT_BO or the display's `s8mali_cpu_will_read` (`drv.c:1087-1094`).
  - Order: the fragment job of a pair must not start before its vertex/tiler job ends. The hardware slots run independently,
    so keep a 2-deep software queue: start JS0 from the JS1 completion. kbase does this through its dependency tracking.
  - `s8mali_gpu_wait` then really waits (`assert_wait` / `thread_wakeup` on seq).
- Expected gain: up to about 6-7 ms per frame, **only once the sweeps are gone**. While the sweeps dominate, the CPU spends
  most of the submit sweeping anyway. Risk: medium-high (IRQ plumbing, Mesa's assumptions about WAIT_BO, which the shim
  currently answers locally: `gl-hook-status.md:132`, so it would have to go back to the kernel).

## 5. Ranking by gain/risk

| # | Recommendation | Gain per frame (82 ms now) | Risk |
|---|---|---|---|
| 1 | **Kill the per-frame 20 MB surface churn**: find why backboardd allocates a new screen surface each frame and fix the stand-in answer; meanwhile, recycle same-size surface memory in SweetSurface and cache the Mali import by memory descriptor | **about 9-11 ms** (sweep 4.4 + import 2.3 + bzero ~2-4 + close/map 0.4) | low-medium |
| 2 | **Write-combined CREATE_BO memory (Linux panfrost model)**, so those buffers are never swept | **about 3-9 ms** (0.5-1.5 ms x 6 submits) | medium |
| 3 | **Cheaper import + lock-free WAIT**: one lock and PA runs in `surfaceBO`; atomic `g_done_seq` | about 2 ms + removes the 3 ms WAIT outliers | low |
| 4 | Page-dirty-tracked sweeps (pmap modify bit) for IOSurfaces | about 3-4 ms per surface sweep that is still needed after #1 | medium |
| 5 | Parallel sweep across the Mongoose cores | sweep time / 2-3 for whatever remains | low-medium |
| 6 | Kernel BO size-class pool (CREATE_BO/GEM_CLOSE) | removes 10-20 ms p90 spikes | low |
| 7 | Asynchronous SUBMIT with an IRQ- or thread-completed queue | up to about 6-7 ms once 1-2 are done | medium-high |
| 8 | 0172 skip-unmapped (already written) | about 0.3-1 ms per batch [I] | low |
| 9 | `GPU_IDLE_MS` 400 to 2000 | about 2 ms once per swipe start | low |
| - | ACE-Lite (0164) | **0: the GPU reports no coherency** | - |

Taken together, items 1+2+3 should bring the kernel's share from about 40 ms to about 10-15 ms per frame [I]. After that the job
time (about 7 ms) and the userland CPU work are what remain.

## 6. Patch sketches for the top 3

### 6.1 Surface churn (two parts)

**(a) Diagnose first (log only).**
- In `IOSurfaceRootUserClient::externalMethod` / `trapRelease` (SweetSurface), log `release id`, the creator pid and the time for
  screen-size surfaces.
- In SweetFramebuffer's swap path, log when the previous layer-0 surface is released or given back.

That shows whether CA frees each surface after its swap (a missing "no longer in use" or release notification) or never
reuses one.

**(b) SweetSurface memory recycling.**
- In SweetSurface create (`SweetSurface.new:912-929`), before `IOBufferMemoryDescriptor::inTaskWithOptions`:
  - take an IOBMD of exactly `allocSize` from a small free list (2-3 entries) kept by `SweetSurface::free()`
    (`SweetSurface.new:96-113`) instead of releasing it;
  - keep the `bzero` (contents of another process's frame) **but** also keep a per-IOBMD generation number.
- In `S8MaliUserClient::surfaceBO` (`S8Mali.new:569-575`), match a cached, retained-but-closed import by `ss->memory` (the
  IOBMD) instead of by `ss` pointer. Keep closed surface imports' GPU mappings in an LRU of 2-4 entries per client instead of
  calling `s8mali_unmap` in `freeBuffer` (`S8Mali.new:384-413`). This drops the 2.3 ms re-map.
- The bzero then leaves the zeroes dirty, so one clean is still needed. Do it at create time with
  `clean_dcache(kva, allocSize)` (as the pool path does at `SweetSurface.new:905-906`), so the first submit needs no sweep, or
  use C. Better still, if (a) shows CA reuses ids once releases are right, the bzero and the clean go away entirely.

### 6.2 Write-combined CREATE_BO
- In `s8mali_bo_alloc` (`drv.c:195-234`): after `kmem_alloc(KMA_PAGEABLE)` + wire, set the VM object's WIMG to `VM_WIMG_WCOMB`
  before the first user mapping. [I] The object is not `kernel_object` since 0139, so `vm_object_change_wimg_mode` no longer
  walks the shared kernel object. Re-map the kernel VA as WC as well (`pmap_set_cache_attributes` per page, or allocate with
  `kmem_alloc` + `KMA_` plus an explicit `pmap_enter` with `VM_WIMG_WCOMB`), so no cacheable alias remains.
- Keep the initial `bzero` + `FlushPoC_DcacheRegion` before the change.
- In `clientMemoryForType` (`S8Mali.new:776`): `*options = kIOMapWriteCombineCache`.
- In `syncAll` (`S8Mali.new:683-705`): skip buffers with `b->surface == NULL && b->wc`.
- In `freeBuffer`: no `s8mali_bo_sync` for WC buffers.
- Put it behind boot-arg `s8mali_wc=1`, default off. Test with the emulator freeze check, then on the phone. Watch for slow
  Mesa CPU reads: `panfrost_bo_wait` + readback paths, occlusion queries. Fall back to cacheable for BOs Mesa creates with
  read intent: no panfrost flag exists, so use a size heuristic, for example < 64 KB stays cacheable.

### 6.3 Cheaper import + lock-free WAIT
- New `drv.c` API `bool s8mali_map_range(uint64_t gpu, const uint64_t *pa_runs, ...)`, or simply
  `s8mali_map_pages(gpu, kva, size, pool)`: take `s8d_lock` once, loop `map_page()` (`drv.c:489-515`), then
  `flush_range_tables` + `as0_update` (folding in `s8mali_maps_done`), and release the lock.
- In `surfaceBO` (`S8Mali.new:610-630`), replace the per-page `s8mali_kva_pa` + `s8mali_map_page` with runs from
  `ss->memory->getPhysicalSegment(offset, &len, kIOMemoryMapperNone)`. Keep the `s8mali_pa_ok` check per run.
- In `s8mali_gpu_wait` (`drv.c:1173-1181`), replace the lock with
  `return seq <= __atomic_load_n(&g_done_seq, __ATOMIC_ACQUIRE);`. In `s8mali_gpu_submit`, store `g_done_seq` with release
  ordering (`drv.c:1061`).
- Expected: the new-surface import goes from 2.3 ms to about 0.3-0.5 ms [I], and the 3 ms WAIT outliers disappear.

## 7. Open measurements that would settle the [I] items
1. A per-buffer sweep log (handle, surface id, size, reason: new, seed moved, or CREATE_BO) for one frame. This tells which part
   of the 23 MB is the screen surface and which is the Mesa BOs.
2. The SweetSurface create/release timeline for backboardd's 1440x2960 surfaces during a swipe (why there is a new id per
   frame).
3. `pmap_is_modified` availability and cost in this XNU tree, for option C.
4. The G3D IRQ numbers from the dreamlte DT, for section 4.
