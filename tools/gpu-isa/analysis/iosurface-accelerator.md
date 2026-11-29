# IOSurfaceAccelerator (AppleM2ScalerCSCDriver) on iOS 16.7.16 (20H392, arm64): what userland asks of the kernel

Date: 2026-11-29. Static analysis only (nothing was run on the phone). Sources: the user's own IPSW (iPhone10,3 / 10,6 16.7.16 20H392): the dyld shared cache
(extracted with `ipsw extract --dyld`, scratch under /root/work/ipsw in WSL, never in git) and the iPhone10,3 kernelcache
(/root/work/analysis/kc, the same decompressed image the other kext analyses use). Addresses below are unslid cache addresses (userland) and
kernelcache VM addresses (kernel). Method: llvm-objdump of the extracted dylibs, `ipsw dyld disass/a2s`, and the repo's kdis.py/kc.py for the kext.
Evidence is labelled: [S] seen in disassembly, [I] inferred, [?] not determined.

## 0. Summary (the facts that matter)

1. Userland finds the service with `IOServiceMatching("AppleM2ScalerCSCDriver")` (a CLASS-name match, not a name match) + `IOServiceGetMatchingService(kIOMasterPortDefault)`, then
   `IOServiceOpen(service, mach_task_self(), type 0, &conn)`. [S] IOSurfaceAcceleratorCreate @ 0x1d3c21b64. (Type != 0 only with the `Sharpener` option, which then matches
   `AppleSRSDriver` instead; QuartzCore never uses it.)
2. The kernel user client is `IOSurfaceAcceleratorClient`, created by AppleM2ScalerCSCDriver. It uses the LEGACY `IOExternalMethod` table through
   `getTargetAndMethodForIndex` (not `externalMethod`/dispatch): 10 entries (selector 0..9), table at 0xfffffff006db8578, stride 0x30; index > 9 returns NULL. [S]
3. Only 4 userland entry points are used by QuartzCore (qc.sym): `Create`, `GetRunLoopSource`, `SetCustomFilter`, `TransformSurface`. They use only
   `IOConnectCallStructMethod` (selectors 1 and 4) and `IOConnectSetNotificationPort` (type 0). `IOConnectCallScalarMethod` appears only in GetID (5),
   ConfigurePerformanceStats (7), AbortTransfers (2), AbortCaptures (3).
4. TransformSurface = selector 1, `IOConnectCallStructMethod(conn, 1, in, 0x170, NULL, NULL)`: ONE input struct of exactly 0x170 bytes, no output (kernel rejects any other size
   with 0xe00002c2). The struct carries the surface IDs (not ports), the rectangles, a 64 bit flag word and an optional async completion. Layout in section 3.
5. The kernel must WRITE the destination surface itself (the call is "blit src to dst"); userland does nothing with the pixels afterwards. There is no output struct.
6. Surfaces are passed as IOSurface IDs (`IOSurfaceGetID`, two u32 at struct +0/+4). The real driver resolves them through IOSurfaceRoot (stored at driver+0x98) in
   `getIOSurfaceFromID`. Our equivalent: `sweet_surface_copy(id)` + `SweetSurface::kernelAddress()`.
7. Synchronous when the completion callback field (struct +8) is 0, asynchronous otherwise. Async completion = a normal IOKit async result message to the port registered with
   `IOConnectSetNotificationPort(conn, 0, port, 0)` (kernel stores the port at client+0x100); the callback is called as `cb(refcon, IOReturn result, arg0)` with arg0 = struct +0x18.
   `SkipAsyncCallback` (flag 0x400) suppresses the message.
8. Failure behaviour of QuartzCore: `copy_iosurface` (the main caller) treats a failed Create as "scaler unavailable" and returns false without crashing; only the HDR
   tonemap/film-grain path (`HDRProcessorInternal`) calls `x_log_crash` + abort when Create fails. A TransformSurface error is passed to the completion callback and
   makes `copy_iosurface` return false (caller falls back). So the stand-in must at least make Create succeed; returning errors is safe, returning success without writing pixels is not.
9. IORegistry properties userland reads from the service: only `PerformanceStats` (GetStatistics) and `IOSurfaceAcceleratorCapabilitiesDict` (GetHistogram, searched on the IOService plane,
   key `kSurfaceAcceleratorCapabilitiesHistogramValues`). QuartzCore reads none of them.
10. IMPORTANT CAVEAT for the "icons are zero" diagnosis: in QuartzCore the accelerator is called from exactly three places, none of which obviously fills the icon
   surfaces (section 4). Before betting on this stand-in as the icon fix, log selector 1 hits (section 6, step 0).

## 1. Service lookup, open, user client class

### 1.1 Userland (IOSurfaceAccelerator.framework, text 0x1d3c219ac..0x1d3c2340c, 0x1a60 bytes; 149 symbols)

`IOSurfaceAcceleratorCreate(CFAllocatorRef, CFDictionaryRef options, IOSurfaceAcceleratorRef *out)` @ 0x1d3c21b64 [S]:

```
*out = 0;  obj = _CFRuntimeCreateInstance(0, typeID, 0x20 extra bytes)
if (options && CFDictionaryGetValue(options, @"Sharpener")) { type = srs_getStrength(options) | 0xb00000; name = "AppleSRSDriver"; obj[0x2c] = 1; }
else { type = 0; name = "AppleM2ScalerCSCDriver"; }
svc = IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching(name));
if (!svc) { fprintf(stderr, "IOServiceMatchingfailed for: %s\n", name); ret = 0xe00002c0 /*kIOReturnNoDevice*/; }
else ret = IOServiceOpen(svc, mach_task_self(), type, &conn);        // obj[0x20]=svc, obj[0x24]=conn
if (ret) { CFRelease(obj); return ret; }      // *out stays 0
*out = obj; return 0;
```

Object layout (0x20 bytes after the CF header): +0x10 IONotificationPort*, +0x18 CFRunLoopSource*, +0x20 service port, +0x24 connection, +0x28 cached accelerator ID,
+0x2c sharpener flag. QuartzCore calls it as `IOSurfaceAcceleratorCreate(NULL, NULL, &slot)`: type 0, class "AppleM2ScalerCSCDriver".
Because it is `IOServiceMatching(className)`, the stand-in must be an IOService whose OSMetaClass (or a superclass) is registered under the name `AppleM2ScalerCSCDriver`
(the existing IOCoreSurfaceRoot stand-in is found by IOServiceNameMatching instead, so it is not a pattern to copy for the match key).
No other property or matching key is used. Apple's personality (kernelcache prelink info): `IOClass=AppleM2ScalerCSCDriver, IOProviderClass=AppleARMIODevice, IONameMatch=[scaler,s5l8960x scaler,s5l8720x scaler,t7000]`.
The provider type is irrelevant for userland.

`IOSurfaceAcceleratorGetRunLoopSource` @ 0x1d3c22dc4 [S]: lazily `IONotificationPortCreate(kIOMasterPortDefault)` (obj+0x10), `IOConnectSetNotificationPort(conn, 0, IONotificationPortGetMachPort(port), 0)`,
`IONotificationPortGetRunLoopSource` (obj+0x18). Always notification type 0, refcon 0. QuartzCore adds the source to the current run loop in NSDefaultRunLoopMode once.

`IOSurfaceAcceleratorGetServiceObject(accel, &service, &conn)` returns obj+0x20/+0x24 (MobileIcons uses it once to learn the ports).

### 1.2 Kernel (kernelcache, kext header 0xfffffff004ef8180: holds AppleM2ScalerCSC*, IOSurfaceAcceleratorClient, the SRS code)

- Client creation helper at 0xfffffff005b2d52c: allocates 0x140 bytes (class `IOSurfaceAcceleratorClient`), `initClient(driver, isKernelClient=0)` (0xfffffff005b2cfb0), stores the task at +0x110,
  then calls vtable slot 0x550 = `initWithTask(task, secID, type, props)` which is the INHERITED IOUserClient implementation: no type validation, no entitlement check [S].
  `initClient` creates an IOCommandGate and per-client buffers; client+0x138 = "kernel client" flag [S].
- Methods that userland may not call on a kernel client (+0x138 != 0) bail out with a log; for user clients the flag is 0.
- `registerNotificationPort(port, type, ref)` (0xfffffff005b2d388): `client+0x100 = port; client+0x108 = ref; return 0`. The type is ignored. [S]
- `getTargetAndMethodForIndex` (0xfffffff005b2d2fc): `if (index > 9) return NULL; *target = this; return &table[index]` with table = 0xfffffff006db8578, 0x30 byte entries. [S]

## 2. Selector table (legacy IOExternalMethod, entry = {object, fn, adj, flags, count0, count1})

flags 3 = kIOUCStructIStructO (count0 = input struct bytes, count1 = output struct bytes), 0 = kIOUCScalarIScalarO (count0 = scalars in, count1 = scalars out). 0xffffffff = variable.

| Sel | Kernel fn | Method | IOKit kind, sizes | Userland caller | Needed? |
|-----|-----------|--------|-------------------|-----------------|---------|
| 0 | 0x5b2e0ec | capture surface | StructI, var in / 0 out | `IOSurfaceAcceleratorCaptureSurface` sends 0x40 bytes | no: this kernel returns 0xe00002c7 (kIOReturnUnsupported) |
| 1 | 0x5b2da48 -> 0x5b2d654 | `user_transform_surface` | StructI 0x170 in, 0 out | `TransformSurface`/`TransferSurface`/`BlitSurface` | YES |
| 2 | 0x5b2e0f8 | abort transfers | scalar 0/0 | `AbortTransfers` | no: returns 0xe00002c7 |
| 3 | 0x5b2e104 | abort captures | scalar 0/0 | `AbortCaptures` | no: returns 0xe00002c7 |
| 4 | 0x5b2dde4 | `user_set_filter` (custom scaling filter) | StructI 0x20 in | `SetCustomFilter`, `SetFilterCoefficients` | accept (QuartzCore calls it when scale != 1 and its flag 0x2000) |
| 5 | 0x5b2dda4 | `user_get_iosurfaceaccelerator_id` | scalar 0 in / 1 out | `GetID` (cached after first success) | return a non-zero ID |
| 6 | 0x5b2de5c | `user_get_profiler_database` | StructI 8 | none in this framework | no |
| 7 | 0x5b2de3c | `user_configure_performance_stats(u32)` | scalar 1 in / 0 out | `ConfigurePerformanceStats` | accept |
| 8 | 0x5b2e0a4 | `user_kernel_tests` | StructI 0xfa8 (first u32 <= 0x3e8) | `KernelTests` | no |
| 9 | 0x5b2df58 | `user_get_histogram` | StructI 8 (a user pointer to a buffer) | `GetHistogram` (reads the capabilities dict first) | no |

Userland call forms (verified in the disassembly of the framework):
- sel 1: `w0=conn, w1=1, x2=struct, w3=0x170, x4=0, x5=0` (`IOConnectCallStructMethod`, so no output at all). (Sharpener variant: 0x58 bytes in AND out; unused.)
- sel 4: `w1=4, struct 0x20, no output`. Struct = `{u32 a0,a1,a2,a3,a4,a5; u64 coefficientPtr}` (prepareCustomFilter @ 0x1d3c22b64 rejects any zero argument with 0xe00002c2).
- sel 5: `IOConnectCallScalarMethod(conn, 5, NULL, 0, out[1], &outCnt=1)`; on error the cached ID stays 0.
- sel 7: `IOConnectCallScalarMethod(conn, 7, &arg, 1, NULL, NULL)`.
- sel 0: struct 0x40 `{u64 0; u32 surfaceID; ...rect fields}` after range checks; sel 9: 8 byte struct (a user pointer).
- Every call returns the IOReturn straight to the caller; there is no retry logic anywhere.

Error codes seen: 0xe00002c2 bad argument, 0xe00002c0 no device, 0xe00002bc general error, 0xe00002bd no memory, 0xe00002c7 unsupported.

## 3. TransformSurface in detail

### 3.1 User API (IOSurfaceAcceleratorTransformSurface @ 0x1d3c219cc)

```
IOReturn IOSurfaceAcceleratorTransformSurface(
    IOSurfaceAcceleratorRef accel,            // x0
    IOSurfaceRef source,                      // x1  -> struct +0x00 (IOSurfaceGetID)
    IOSurfaceRef destination,                 // x2  -> struct +0x04
    CFDictionaryRef options,                  // x3  (may be NULL)
    IOSurfaceAcceleratorTransformRectangles *rects,   // x4  (may be NULL), 0x30 bytes
    IOSurfaceAcceleratorCompletion *completion);      // x5  (may be NULL), 0x18 bytes
```
(`TransferSurface`/`BlitSurface` convert simple rects to the same struct: srcX/srcY as `x<<16`, sizes as `w<<16`. The `*WithSwap` variants return 0 without doing anything.)
If either surface or accel is NULL: returns 0xe00002c2 ("Missing transform buffer reference").

### 3.2 The 0x170 byte request (what selector 1 receives)

Offsets from the struct start; unlisted bytes are zero. [S] from `_prepareTransformBuffersAndOptions` (0x1d3c21d28), `_prepareTransformRectangles`, `_convertToTransform`.

| Offset | Size | Field |
|--------|------|-------|
| 0x00 | u32 | source IOSurface ID |
| 0x04 | u32 | destination IOSurface ID |
| 0x08 | u64 | completion callback (user VA) or 0 = synchronous (the kernel tests `[struct+8] != 0` to choose the async path) |
| 0x10 | u64 | completion refcon (first argument of the callback) |
| 0x18 | u64 | completion refCon2 (delivered as the callback's third argument; kernel stores it in the async context at +0x40) |
| 0x20 | u64 | flags (below) |
| 0x28 | u64,u64 | source X, source Y, 16.16 fixed point (from rects +0x00/+0x08) |
| 0x38 | u64,u64 | source width, height, 16.16 fixed point (from rects +0x10/+0x18) |
| 0x48 | 0x10 | zero (never written by the framework) |
| 0x58 | s32 x4 | destination X, Y, width, height in pixels (from rects +0x20..+0x2c) |
| 0x68 | u32 | AlphaOverride value (valid when flag 0x40000) |
| 0x6c..0x88 | u32 x8 | BorderFill: +0x6c Y, +0x70 X, +0x74 Height, +0x78 Width, +0x7c Alpha, +0x80 GreenCb, +0x84 RedY, +0x88 BlueCr (flag 0x10000000) |
| 0x8c | u16 x4 | WriteOnlyMode alpha, red/luma, green/Cb, blue/Cr (flag bit 48) |
| 0x9c | u32 | HistogramBinMode; +0xa0 offsetX, +0xa4 offsetY, +0xa8 width, +0xac height; +0xb0 u32[] pixel bins (flag 0x20000000) |
| 0xd0 | 4 x 0x28 | "IOSurfaceAcceleratorCommApi" blobs (ASE/HCU/HDR API data; type/size/data at +0xd0.. and +0xe0..), only when that option is present |

The BorderFill field order is read from the stores at 0x1d3c2216c..0x1d3c221b4; QuartzCore never sets any of it.

The rectangles are copied verbatim from the caller's `IOSurfaceAcceleratorTransformRectangles` (0x30 bytes): `{u64 srcX, srcY, srcW, srcH (16.16 fixed); s32 dstX, dstY, dstW, dstH}`.
QuartzCore builds exactly this (copy_iosurface: `srcW = IOSurfaceGetWidth(src) << 16`, aspect-fit centred destination rectangle with `dstW = floor(scale*srcW + 0.5)`).
The rects are optional: a NULL rect leaves source and destination rectangles all zero, which the kernel must treat as "whole surface" [I].

Flag word (struct +0x20) as built by prepareTransformBuffersAndOptions:

| Bit(s) | Meaning | Source |
|--------|---------|--------|
| 0..2 | transform = flip/rotate code (CA uses `flags & 7`; a value whose bits above bit 1 have two or more bits set is rejected) | option `Transform` (CFNumber) |
| 6 (0x40) | custom filter in use | `CustomFilter` bool |
| 7 (0x80) | nearest-neighbour filter | `NearestFilter` bool |
| 8 (0x100) | opt out of blit clip | `OptOutBlitClip` |
| 9 (0x200) | lock in scaler | `LockInScaler` |
| 10 (0x400) | skip async callback (kernel sends no completion message) | `SkipAsyncCallback` |
| 12 (0x1000) | FixUpscaling; also set when the colour-space attachment of the destination is missing | |
| 13..14 | dither control (0..3); default 1 (0x2000) when the option is absent or options == NULL | `DitherControl` |
| 15.. (<<15) | colour-space code 1..6 | derived from `IOSurfaceCopyValue(dst, ...)` or the bulk attachments byte |
| 18 (0x40000) | alpha override | `AlphaOverride` (value at +0x68) |
| 28 (0x10000000) | border fill | `BorderFill*` |
| 29 | histogram | `HistogramBinMode` |
| 30 (0x40000000) | zero fill the destination | `ZeroFill` |
| 31 | disable pseudo-linear scaling | `DisablePseudoLinearScaling` |
| 32 / 33 | pixel averaging / edge mirroring | `PixelAveraging`, `EdgeMirroring` |
| 35 (<<35) | unwire surface | `UnwireSurface` |
| 36.. (<<36) | colour remap mode 0..4 | `ColorRemapMode` |
| 39 / 40 / 41 / 42 | directional scaling / HDR / enhance / noise estimation | respective Enable keys |
| 43..47 | read-only, HTPC large headers, VRA scaling, no-power early bail, high priority | |
| 48 / 49 | write-only mode / film grain | |
| 51 | reduced-precision fractional offsets | |

The Sharpener (SRS) option and the `IOSurfaceAcceleratorCommApi` array are never used by QuartzCore's calls and can be ignored by the stand-in.

### 3.3 Options dictionary QuartzCore actually passes

`CA::WindowServer::IOSurface::copy_iosurface` (0x18832aa6c) builds with `CFDictionaryCreate` (cached per flag combination in the display object, 4 slots at +0x128):
- `Transform` = `flags & 7`
- `NearestFilter` = true if its flags bit 9 (0x200), else false
- `ColorRemapMode` (`kDisplayColorRemapModeKey`) = its argument 3
- if its flags bit 12 (0x1000): `EnhanceEnable`, `NoiseEstimationEnable`, `DirectionalScalingEnable` = true
- if scale != 1.0 and its flags bit 13: `CustomFilter` = true, and just before the transform it calls `IOSurfaceAcceleratorSetCustomFilter(accel, a1..a6, table)` (selector 4) with a coefficient table it keeps in a static buffer (a CPU stand-in can ignore the table).
The HDR processor (`HDRProcessorInternal::tonemap_surface_internal` ~0x188467338, `create_surface_with_forward_dm` ~0x188465594) uses film grain / CommApi options; not covered.

### 3.4 Completion mechanism [S]

Sync (struct +8 == 0): the kernel runs the request to completion inside the call (0x5b2d664 -> driver 0x5b403e0 under the client's command gate) and returns the result as the IOReturn of the call.

Async (struct +8 != 0), kernel path at 0x5b2d74c: allocates a request context from a zone and initialises the async reference with `(wakePort = client+0x100, callback = struct+8, refcon = struct+0x10, task = client+0x110)`,
stores `ctx+0x40 = struct+0x18` and `ctx+0x48 = (flags >> 10) & 1` (SkipAsyncCallback); the completion (0x5b2d8b8) does `if (!ctx->skip) sendAsyncResult64(asyncRef, result, &ctx->arg, 1)`. The call itself returns success immediately (or the error when queuing fails).
User side: the message arrives on the notification port created by GetRunLoopSource; the standard IOKit run-loop source handler (`IODispatchCalloutFromMessage`) invokes `callback(refcon, result, arg0)`. QuartzCore's callbacks are
`CA::WindowServer::transfer_complete` (does nothing, 0x1884b8aec) and `scaler_stats_transfer_complete(void *refcon, int result, void *ctx)` @ 0x1884b8a5c (releases the statistics object).
QuartzCore also protects itself: in sync mode (its flag 0x800 set, completion NULL) it calls the completion itself; in async mode it calls it itself only when TransformSurface returned an error. So a stand-in may
(a) finish synchronously and still send the async message when a callback was given (recommended), or (b) finish synchronously and omit the message when `flags & 0x400`. Not sending the message at all only leaks the small
completion object in QuartzCore (nothing waits for it) [I].

## 4. Who calls it, and with which surfaces

QuartzCore (qc.sym; call sites found via the cache stub islands 0x18dbcc508/514/520/52c = Create/GetRunLoopSource/SetCustomFilter/TransformSurface):

| Call site | Function | Calls |
|-----------|----------|-------|
| 0x18832ab4c, 0x18832aef0, 0x18832af08, 0x18832b0d4, 0x18832b2fc | `CA::WindowServer::IOSurface::copy_iosurface(IOSurface*, flags, w3, Rect*, ScalerStatistics*, float scale)` | Create (lazy, once per display object, stored at display+0xe8; failure -> return false), GetRunLoopSource (async), SetCustomFilter, TransformSurface(src = the given IOSurface, dst = display surface via vtable +0x98) |
| 0x1884090c4 | `CA::OGL::GLESContext::attach_surface_texture` | Create only (GL mode): lazily creates the accelerator; failure -> no copy |
| 0x1884654a8, 0x188465594 | `CA::HDRProcessorInternal::create_surface_with_forward_dm` | Create + TransformSurface (film grain) |
| 0x188466700.., 0x188467338 | `CA::HDRProcessorInternal::tonemap_surface_internal` | Create + TransformSurface; failure of Create = `x_log_crash("Failed to create IOSurfaceAccelerator: 0x%X")` + abort |

Other images in the cache that import the framework (ipsw dyld imports): ImageIO, AppleJPEG (`plugin_iosaccelerator_create/resize`, 0x1d3bec33c.. = hardware JPEG decode + rescale, Create + TransformSurface with 16.16 rects built from 20 bit fixed point),
VideoToolbox (Create, TransferSurface, TransformSurface, SetCustomFilter, GetHistogram), CoreRE, WebCore, Vision, MediaAnalysis, CMCapture, MobileIcons (Create + GetServiceObject only, one-shot block `__use_scaler_for_statistics`), etc.
ImageIO lists Create+TransformSurface as imports but I could not find its call site (section 7).

Surface characteristics at the QuartzCore call sites: source and destination must have the same `IOSurfaceGetProtectionOptions`; src = full surface (`srcW = width<<16`), dst = aspect-fit centred rect on the CA display/IOMFB surface
('BGRA' 4 byte, bpr = width*4 in our system). copy_iosurface also special-cases compressed fourccs (list at ~0x18832b0f4..0x18832b3e0: even-pixel rounding of the rect for 420-like/compressed sources).
No client shared memory or ASTC buffer is handed to the kernel: BOTH ends are IOSurface IDs, so the kernel needs only an ID -> memory lookup.

## 5. How the kernel finds the surfaces and what the real driver supports

- `AppleM2ScalerCSCDriver::getIOSurfaceFromID(DestinationOrSource, M2ScalerCSCRequest*)` (0xfffffff005b40a4c): per request it caches `request->surface[side]`; looks it up through the IOSurfaceRoot object kept at driver+0x98
  (stub call at 0xfffffff005b700c4, presumably `IOSurfaceRoot::lookupSurface(id, ...)` [I]); NULL -> logs and returns 0xe00002c2; then `getPreparedMemoryDescriptor`/`prepareAndMapBuffers` wire the surface memory (`prepare`, DMA map for the engine). The format comes from the IOSurface's pixel format + plane info.
- The real driver validates formats against the capability names it publishes (strings `IOSurfaceAcceleratorFormatIn*/Out*` in the kext, e.g. RGB565, ARGB1555, ARGB8888, RGBA8888, PMARGB8888, LumaOnly L008..L016, 2Planes 420/422/444 (8 and 10 bit), Interleaved422, 1PlaneYonly, ARGB2101010) and errors out on the rest.
- Apple's personality has no `IOUserClientClass`: the driver creates the client itself (helper 0xfffffff005b2d52c).
- Pixel format 0 (the 192x192 surfaces from the icon investigation) is not in that list; a real M2Scaler would probably reject it, and I found no user of format 0 at the accelerator call sites. [?]

## 6. Minimal stand-in plan (kernel side)

Step 0 (cheap, before writing the copy engine): register the classes below with every selector logged (SweetSurface pattern, log once per selector with in/out sizes) and look at what, if anything, hits selector 1 on the phone while the home screen draws.
If selector 1 is never called for the icon surfaces, the accelerator is not the icon fix (caveat 10, section 7).

Classes (built into XNU like IOCoreSurfaceRoot; `registerService()` from the platform start so IOServiceGetMatchingService finds it):
1. `AppleM2ScalerCSCDriver : IOService` (OSDefineMetaClassAndStructors with exactly this name so `IOServiceMatching("AppleM2ScalerCSCDriver")` matches). Optionally publish `IOSurfaceAcceleratorCapabilitiesDict` (dict with `kSurfaceAcceleratorCapabilitiesHistogramValues` = 0) and
   `PerformanceStats` (empty dict); nothing in QuartzCore needs them. Override `newUserClient(task, secID, type, props, handler)` to return an `IOSurfaceAcceleratorClient` for type 0 (other types: kIOReturnUnsupported so the Sharpener path fails cleanly).
2. `IOSurfaceAcceleratorClient : IOUserClient`:
   - `registerNotificationPort(port, type, ref)`: remember the port (and ref).
   - Either `getTargetAndMethodForIndex` with a 10 entry legacy table as above, or (simpler, matches the existing stand-ins) override `externalMethod(selector, args, ...)` and switch on the selector; `IOConnectCallStructMethod` arrives with `args->structureInput/structureInputSize`.
   - sel 1: validate `structureInputSize == 0x170`; CPU transform (below); return the IOReturn. If `struct[+8] != 0`: after the work, unless `flags & 0x400`, `setAsyncReference64(ref, fWakePort, cb, refcon)` and `sendAsyncResult64(ref, result, {struct[+0x18]}, 1)`; return success from the call.
   - sel 4 (custom filter): accept, return 0. sel 5: `scalarOutput[0]` = constant non-zero ID, return 0. sel 7: return 0. sel 0, 2, 3, 6, 8, 9: return `kIOReturnUnsupported` (0xe00002c7), which is what Apple's kernel returns for 0/2/3.
   - Unknown selector >= 10: return kIOReturnBadArgument/UnsupportedMethod, never panic.
3. CPU transform for sel 1 (kernel only, `sweet_surface_copy(id)` + `SweetSurface::kernelAddress()` for both surfaces, honouring each surface's pixelFormat, bytesPerRow, planes):
   - rects: src x,y,w,h are 16.16 (shift right 16 for pixels; keep the fraction only if you want sub-pixel bilinear); dst rect in pixels; all-zero rect = whole surface; clamp to the surface bounds.
   - minimum: 4 byte formats ('BGRA' <-> 'BGRA' and format 0 with bytesPerElement 4) copy, nearest and bilinear/box scaling, `Transform` flip/rotate bits (0..2), `ZeroFill` (bit 30: clear the destination rect), `BorderFill`, `AlphaOverride`, `ReadOnly` (bit 43: do not write).
   - next: 'RGBA' <-> 'BGRA' swizzle, RGB565, L008, biplanar 420 ('420v'/'420f'), 'ARGB2101010' if they show up in the log; colour-space code (bits 15..) can be ignored initially (identity).
   - ignore but do not fail on: CustomFilter coefficients, Sharpener, CommApi blobs, histogram, film grain, HDR, colour remap, dither.
   - cache maintenance: clean the destination (and invalidate the source) if the surface memory is mapped cacheable in user tasks; `SweetSurface` already tracks `cacheMode`.
4. Do not crash the caller: userland frees the object and propagates any error, so every failure path may return an IOReturn; the one hard requirement is that Create (match + open type 0) succeeds, otherwise the HDR path of QuartzCore aborts backboardd.

## 7. Not determined / open

- Whether the accelerator is on the icon path at all. QuartzCore's call sites copy display/HDR surfaces; none creates or fills layer-content surfaces. The 192x192 pixel-format-0 surfaces may be filled by another process
  (SpringBoard / IconServices via ImageIO + AppleJPEG hardware decode, or the GPU) or may be zero for another reason (cross-process mapping coherence of SweetSurface memory, missing AppleJPEG/ASTC decode). This report cannot tell; the run-time log in step 0 can.
- ImageIO's call site(s) of Create/TransformSurface (imported but no direct call site found in the extracted image) and the exact option dictionaries used by VideoToolbox/WebCore.
- The exact bytes of the async completion message (standard IOKit `OSAsyncReference64` completion; none captured) and whether any consumer relies on `args[0]`.
- Meaning of struct +0x48..+0x57 (never written by the framework), the exact meaning of flag bit 12 (set for `FixUpscaling` and when the colour-space attachment is missing), and the numeric `Transform` codes (0..7) = flip/rotate combinations (CA passes `flags & 7`).
- The real driver's behaviour for unsupported formats (error per case), per-format layout validation, rect bounds checks, whether srcW/srcH == 0 is accepted, how `UnwireSurface` is honoured.
- IOSurfaceRoot selectors 0x0c (BindAccel: 3 scalars surface id / accelerator id / plane, no output), 0x24-0x26 and 0x2d (marked "IOSurfaceAccelerator" in NOTES) were not analysed here; the existing SweetSurface default branch accepts them.
- The AppleSRSDriver (sharpener) client (type `strength | 0xb00000`, struct 0x58 in/out): not analysed, nothing in QuartzCore uses it.

## Appendix: evidence index (unslid cache / kernelcache addresses)

- IOSurfaceAccelerator.framework: Create 0x1d3c21b64, TransformSurface 0x1d3c219cc, BlitSurface 0x1d3c219ac, TransferSurface 0x1d3c21cb8, GetRunLoopSource 0x1d3c22dc4, SetCustomFilter 0x1d3c22af0, GetID 0x1d3c22d20, GetServiceObject 0x1d3c22c5c,
  `_prepareTransformBuffersAndOptions` 0x1d3c21d28, `_transformSurface` 0x1d3c22878 (struct method, sel 1, 0x170), `_prepareTransformRectangles` 0x1d3c22be0, GetHistogram 0x1d3c232a8, CaptureSurface 0x1d3c22f60.
- QuartzCore: `copy_iosurface` 0x18832aa6c, `scaler_stats_transfer_complete` 0x1884b8a5c, default completion `transfer_complete` 0x1884b8aec (`ret`).
- Cache stub islands (QuartzCore): Create 0x18dbcc508, GetRunLoopSource 0x18dbcc514, SetCustomFilter 0x18dbcc520, TransformSurface 0x18dbcc52c.
- Kernelcache kext @ 0xfffffff004ef8180: IOSurfaceAcceleratorClient method-name strings at 0xfffffff004f1da62..0xfffffff004f1e636;
  code: selector table 0xfffffff006db8578, sel 1 0xfffffff005b2da48 (size check 0x170 at 0x5b2da60), dispatcher 0x5b2d654 (sync 0x5b2d664, async 0x5b2d74c, completion 0x5b2d8b8), registerNotificationPort 0x5b2d388,
  getTargetAndMethodForIndex 0x5b2d2fc, client creation 0x5b2d52c, driver transform entry 0x5b403e0, getIOSurfaceFromID 0x5b40a4c.
- Existing stand-in for context: xnu/patches/0046-sweet-iosurface-iomfb.patch (SweetSurface, `sweet_surface_copy`, IOCoreSurfaceRoot), 0156-s8-surface-wide-format.patch.
