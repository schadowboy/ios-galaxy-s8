# Who creates and fills the "pixel format 0, 8 keys" IOSurfaces in backboardd's QuartzCore (iOS 16.7.16 / 20H392, arm64)

Date: 2026-11-29. Static analysis only (nothing was run on the phone). Sources: the user's own IPSW (iPhone10,3 / 10,6 16.7.16 20H392) dyld shared cache,
QuartzCore and IOSurface extracted with `ipsw` / disassembled with llvm-objdump (scratch under /root/work/ipsw/dl and /root/work/scr in WSL, never in git).
Addresses are unslid cache addresses. Evidence is labelled: [S] seen in disassembly, [I] inferred, [?] not determined.
QuartzCore stub islands (0x18dbc....) were resolved by decoding the `adrp/add/br` stubs and matching the target against the IOSurface / IOKit symbol tables.

## 0. Summary

1. The creator is **`CA::Render::Image::retain_iosurface() const`** (QuartzCore, 0x1883c460c..0x1883c4b04). [S]
   It is called by the renderers when an image layer (`CA::Render::Image`, render object type 0x18) is turned into a texture:
   `CA::OGL::GLESContext::retain_image` (0x188408794, call at 0x18840889c), `CA::OGL::MetalContext::retain_image` (0x1882ee608, call 0x1882ee7c0) and
   `CA::OGL::SWContext::image_surface` (0x188444294, call 0x1884442fc). The GLES path then wraps the surface (`CA::WindowServer::IOSurface::wrap_buffer`) and
   `GLESContext::attach_surface_texture` (0x1884088e4) issues `-[EAGLContext texImageIOSurface:...]` (call at 0x188408e58).
2. **The surface is NOT meant to get its pixels from a fill step. It is a wrapper around memory that already holds the image.** The create dictionary carries
   `kIOSurfaceClientAddress` (string value "IOSurfaceAddress") = the address of the image data in backboardd's own address space. The 7 + 1 keys are
   Width, Height, PixelFormat (value 0 here), BytesPerElement, BytesPerRow, AllocSize, ClientAddress, and the 8th key `IOSurfaceName` is added by the IOSurface framework itself
   (`__iosCreateNamedProperties`). [S] So the real kernel makes the surface alias the caller's pages (zero copy); the pixels were put there by whoever wrote that memory (SpringBoard / the
   client, through a mach shared memory object that backboardd mapped with vm_map when it decoded the commit).
3. **Our stand-in almost certainly ignores `IOSurfaceAddress` and allocates fresh zeroed memory. That is the bug.** It explains every observation:
   all zero, never changes, exactly one write-unlock (seed 1) = the `IOSurfaceLock(0)` / `IOSurfaceUnlock(0)` pair that `retain_iosurface` itself performs right after creation. [S]
   The same image data goes through `IOSurfaceWrapClientImage` (selector 6) when the image format has a FourCC (glyph masks 'A008', 'BGRA' ...), and that is the path that already works
   (commit 0168 shares the caller's memory). Only image formats WITHOUT a FourCC take the Create+ClientAddress path.
4. Nothing in this path fills the surface later: no CPU write, no GPU render, no accelerator call, no fence. The only calls after the create are lock(0)/unlock(0) (cache maintenance + seed bump).
5. None of the "accept and ignore" selectors (5, 9, 13, 20, 21, 27, 34, 35, 40, 41) is involved in these surfaces (section 5).
6. Fix: in the kernel stand-in, `create` (selector 0) must honour `IOSurfaceAddress` (and `IOSurfaceAddressRanges` / `IOSurfaceAddressOffset` if present): back the surface with the
   caller's task memory [addr, addr+AllocSize) exactly as selector 6 / 0168 does for WrapClientImage, and report `clientAddress` = that address in the create reply (section 7).

## 1. The creator: `CA::Render::Image::retain_iosurface()`

Object fields used (CA::Render::Image, inferred from this function, `data_size()` 0x18831bf40, `decode` 0x1882e4644, `set_shmem` 0x1882f5464) [S/I]:
`+0x10/+0x14` width/height, `+0x24` data version counter, `+0x58` pointer to the pixel data, `+0x70` the `CA::Render::Shmem*` the data came from, `+0x80` cached `IOSurfaceRef`,
`+0x88` data version the surface was last synchronised to, `+0x90` image format byte (CA internal enum), `+0x91` mip level count, `+0x98` rowbytes[level 0].

Flow (all [S] from the disassembly at the addresses given):

```
retain_iosurface(img):
  lock(global image mutex)                                      0x1883c4648
  s = img->+0x80
  if s exists: if img->+0x88 != img->+0x24 { IOSurfaceLock(s,0,0); IOSurfaceUnlock(s,0,0); img->+0x88 = img->+0x24 }   0x1883c4670/0x1883c4684
               CFRetain(s); return s
  fmt = img->+0x90 ; jump table @0x1883c4a78 (formats 1..0x23):
        format -> FourCC for 1,3 ('BGRA'), 5 ('L555'), 6 ('4a0w'?), 7, 8, 9 ('A008'), 10, 13/17, 14, 18, 33, 34, 35 ...  => w23 = 0, fourcc known
        formats 2, 4, 11, 12, 15, 16, 19..32 (and anything > 0x23) => FourCC 0, PixelFormat 0, w23 = 1          0x1883c46f8
  data = img->+0x58 ; rowbytes = img->+0x98
  if (data % align_addr != 0 || rowbytes % align_rowbytes != 0) return NULL       (globals 0x1e1df5f88 / 0x1e1df5f90, see 3.)   0x1883c47b8..0x1883c47d8
  if fourcc known (w23 == 0):
        s = IOSurfaceWrapClientImage(width, height, fourcc, rowbytes, data_size(), data)      stub 0x18dbcc760, call 0x1883c4878   -> kernel selector 6
  else:
        dict = { kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfacePixelFormat(=0), kIOSurfaceBytesPerElement(from table @0x18855eff0 indexed by format, =4 for 2/11/12/15/16),
                 kIOSurfaceBytesPerRow(=rowbytes, 64 bit), kIOSurfaceAllocSize(=img->data_size(), 64 bit), kIOSurfaceClientAddress(= data pointer, 64 bit) }
                 (CFDictionaryCreate(..., count = 7) at 0x1883c49ec; an 8th key/value, kIOSurfaceOffset = 0, is prepared but not counted)
        s = IOSurfaceCreate(dict)                                                              stub 0x18dbcc568, call 0x1883c4a10
        img->+0x80 = s
        IOSurfaceLock(s, 0, NULL); IOSurfaceUnlock(s, 0, NULL)                                 0x1883c4a2c / 0x1883c4a40   <- the ONLY "write" ever done
        img->+0x88 = img->+0x24
  unlock mutex; return s
```

Key resolution (GOT slots at 0x1dacbb7c0, 5c8, 640, 4b0, 4b8, 480, 528, 620 resolved through the cache to the IOSurface data symbols) [S]:
`kIOSurfaceWidth`, `kIOSurfaceHeight`, `kIOSurfacePixelFormat`, `kIOSurfaceBytesPerElement`, `kIOSurfaceBytesPerRow`, `kIOSurfaceAllocSize`, `kIOSurfaceClientAddress`, `kIOSurfaceOffset`.
The string values in IOSurface are "IOSurfaceAddress" (ClientAddress), "IOSurfaceOffset", "IOSurfaceAddressRanges", "IOSurfaceAddressOffset", "IOSurfaceName", ...

The 8th key seen by the kernel is `IOSurfaceName`: `_IOSurfaceCreate` (0x1a3980ed4) calls `__iosCreateNamedProperties(props, return address)`, which copies the dictionary and, if no name is
present, sets `kIOSurfaceName` to a string built from the path of the image containing the return address (`strlen` + `stringWithFileSystemRepresentation:length:` + `lastPathComponent`, 0x1a398a42c..0x1a398a4b8). [S for the call, I for "path of the caller's image"]
That gives exactly 7 CA keys + Name = 8 keys. With PixelFormat present but 0 this also matches "pixel format 0".

Why the observed sizes fit: width/height come from the image, `BytesPerRow` is the image's own rowbytes (CA pads them; 192x192 -> 768, 180x179 -> 720, 1105x1160 -> 4448 = 4420 rounded up to 32), AllocSize is
`Image::data_size()` (sum of rowbytes[level] x height[level] over the mip levels), i.e. the surface is exactly as big as the image data, not a page-rounded fresh allocation. [S for the formulas]

### 1.1 Where the data pointer comes from [S for the decode, I for the sharing]

`CA::Render::Image::decode` (0x1882e4644) either
- decodes a `CA::Render::Shmem` object (`Decoder::decode_object(type 0x31)`) and calls `Image::new_image(..., Shmem*, ...)` (0x1882e48b0), or
- takes inline message data (`Decoder::decode_data_async`) and calls the other `new_image` overload with the data pointer.
`Shmem::decode` (0x18836e21c) receives a mach port + size and maps it with `Shmem::new_shmem(port, size, ...)` (0x18834bd50, a `vm_map`-style call, error text "Failed to map %ld bytes with port = %u,
protection = %u"). So for the icons the pixels live in memory that SpringBoard (the client) wrote and backboardd mapped (page aligned, so the alignment check in `retain_iosurface` passes).
Inline (malloc'd) data is not page aligned and makes `retain_iosurface` return NULL (no surface) [I from the alignment check].
The CPU renderer never calls `retain_iosurface`; it reads `Image +0x58` directly, which is why icons are correct without GL.

## 2. How the pixels get into the surface

| Path | Condition | Who fills | Kernel contract |
|------|-----------|-----------|-----------------|
| A. `IOSurfaceWrapClientImage` (selector 6) | image format has a FourCC (1,3,5..10,13,14,17,18,33..35) | nobody, the surface wraps the image memory | wrap; this works on our system (glyph masks, 'A008') |
| B. `IOSurfaceCreate` + `kIOSurfaceClientAddress` (selector 0 with "IOSurfaceAddress") | image format without FourCC (2,4,11,12,15,16,19..32), e.g. the 4 byte icon bitmaps | nobody, the surface must alias the memory at the given address | **our stand-in allocates zero memory instead: the bug** |

- CPU write after lock (decode / memcpy / vImage / CGBitmapContext): not in this function. [S]
- GPU write (attachImage / Metal / GL): none; the surface is only a texture source. [S: the only GL call that uses it is `texImageIOSurface`.]
- `IOSurfaceAcceleratorTransformSurface`: not used here. [S: the only accelerator callers in QuartzCore are display / HDR copies, see iosurface-accelerator.md]
- Hardware decoders (AppleJPEG / ImageIO): not involved in backboardd for this class; the decode already happened in the client. [I]
- Copy from the client at create time: no copy is made by userland, so the kernel is expected to alias. [S for "no copy in userland", I for "kernel aliases"]
- "Exactly one lock + unlock(write), then nothing, seed 1, all zeros" is precisely path B on a kernel that does not alias: create (seed 0) -> `IOSurfaceLock(0)` / `IOSurfaceUnlock(0)` (seed 1) -> texImageIOSurface.
  On a real kernel the same sequence would show the icon pixels because the surface memory IS the shared image memory.

Later re-sync: when CA bumps `Image +0x24` (volatile / replaced data) `retain_iosurface` (and `Image::update_iosurface`, 0x1883c4b04, called from `GLESContext::retain_image` at 0x188408890) repeat
`IOSurfaceLock(0)` + `IOSurfaceUnlock(0)` so the seed changes and the GPU driver re-reads the pages. No data movement by userland.
Note `IOSurfaceLock/Unlock` are IOKit fast traps (`IOConnectTrap3`, trap index 2 and 3), not `externalMethod` calls.

## 3. Synchronisation (item 3)

Everything is synchronous in the render thread: `GLESContext::retain_image` -> `retain_iosurface` (create, lock, unlock) -> `wrap_buffer` -> `attach_surface_texture` -> `texImageIOSurface`.
There is no other queue, fence, purgeable protocol or seed wait in this path. [S] A copy made at texImageIOSurface time sees whatever the surface memory contains at that moment; with a correct aliasing
kernel that is the full image (it was complete when the commit was decoded). If a kernel implementation copies instead of aliasing, it must copy at create time and again at every unlock (seed bump).
The alignment globals (0x1e1df5f88 address, 0x1e1df5f90 rowbytes) are filled once by `init_alignment` (CADeviceInfo.cpp, 0x1883713b4) from a property of the `AGXAccelerator` IORegistry service
(`IOServiceMatching("AGXAccelerator")`, `IORegistryEntryCreateCFProperty`, then `CFNumberGetValue`; asserts ImageBytes >= NeededImageBytes). Surfaces ARE being created on our system, so this either succeeded or
fell back to the static defaults. [S for the code, ? for the actual values on our system]

## 4. Other IOSurface creators in QuartzCore (for completeness, NOT the icon class)

| Function | Address | Create call | Pixels come from |
|----------|---------|-------------|------------------|
| `CA::SurfaceUtil::CAIOSurfaceCreate` | 0x188320750 (create 0x18832468c) | big dictionary with PixelFormat, plane dicts, cache mode etc. | GPU / CPU drawing by the caller (drawables, display buffers) |
| unnamed routine inside the `create_cgimage_from_iosurface` neighbourhood (an `initWithCoder:`-style decode) | 0x1883c212c | properties dictionary decoded from an archive | `IOSurfaceLock`, `memcpy(IOSurfaceGetBaseAddress, NSData bytes, min(len, allocsize))`, `IOSurfaceUnlock` (0x1883c21c4..0x1883c21f8) |
| `CA::FB` asset decode (`decode_texture_assets<Render::Surface,...>`) | 0x188498304.. (create 0x188498528) | `CFDictionary` from the commit | lock, memcpy of the shipped data, unlock (0x18849856c..0x18849861c) |

These carry a real pixel format and fill by CPU memcpy; they are not the class described in the task (no ClientAddress, pixel format != 0).

## 5. Kernel selectors the IOSurface framework uses (mapping of the "accept and ignore" list)

From the IOSurface.framework disassembly (every `IOConnectCallMethod` / `IOConnectTrapN` with the selector immediate):

| Sel | Function | Used by the icon path? | If answered with an empty success |
|-----|----------|------------------------|-----------------------------------|
| 0 | `IOSurfaceClientCreateChild` (create; input = IOCFSerialize'd property dict, output struct 0xa68 bytes) | YES | must honour IOSurfaceAddress |
| trap 2 / 3 | `IOSurfaceClientLock` / `Unlock` (IOConnectTrap3) | yes (once each) | must bump the seed on unlock(write) |
| trap 0 / 1 | Increment / DecrementUseCountForCategory (IOConnectTrap2) | maybe (refcounting by GL/CA) | harmless |
| 5 | `IOSurfaceClientSetYCbCrMatrix` | no | harmless |
| 6 | `IOSurfaceClientWrapClientImage` | path A only | implemented (0168) |
| 7 | `IOSurfaceClientWrapClientMemory` | not in QuartzCore's image path | n/a |
| 9 | `IOSurfaceClientSetValue` (set property by key; used for name / colorspace / attachments) | possibly | harmless for pixels |
| 13 (0xd) | `__iosConnectInitalize` (connection setup, global info) | yes at startup | harmless unless it returns limits the framework needs |
| 20 (0x14) | `IOSurfaceClientSetPurgeable` (called from `CA::Render::set_iosurface_volatile` and friends) | for volatile surfaces | harmless for pixels; if "purged" were reported the CONTENTS would be considered lost |
| 21 (0x15) | `IOSurfaceClientSetOwnership` | no | harmless |
| 27 (0x1b) | `IOSurfaceClientSetBulkAttachments` | colour space / attachments | harmless for pixels |
| 34 (0x22) | `IOSurfaceClientLookupFromMachPort` | cross process surfaces only | not used by path B |
| 35 (0x23) | `IOSurfaceClientCreateMachPortWithOptions` | cross process surfaces only | not used by path B |
| 40 / 41 (0x28/0x29) | `IOSurfaceSharedEventAdd/RemoveEventListener` | no | harmless |

None of these can supply or lose the pixels of a ClientAddress surface. The only selector that decides whether the surface has pixels is **create (0)** (plus the lock/unlock traps for coherency).
Trap index 5 shown by the script for "Release/Lookup" was a stale-register artefact of my scan and is not claimed.

## 6. What the user client sees on create (what to inspect in our log) [I]

`IOSurfaceClientCreateChild` (0x1a398107c) serialises the dictionary with `IOCFSerialize`, calls `IOConnectCallMethod(conn, 0, ..., in = serialized data, out = 0xa68 byte struct)` and then builds the client object
from that struct (`__ioSurfaceClientCreateWithLockResult`, 0x1a3980bc8, memcpy of 0xa68-0x... bytes). The output struct begins with `clientAddress` (u64), `surfaceID`, `pixelFormat`, ... `allocSize`
(layout visible in the framework's type encoding string). `IOSurfaceGetBaseAddress` returns that `clientAddress` (adjusted by the plane offsets). So for a ClientAddress surface the kernel's reply must carry
the SAME address the client passed in; any other value makes userland read/write a different mapping.

## 7. Recommendation

Kernel IOSurface stand-in:
1. In `create` (selector 0), parse `IOSurfaceAddress` (kIOSurfaceClientAddress, 64 bit). When present (and `AllocSize` > 0): do not allocate; build the surface on the calling task's memory
   [addr + IOSurfaceAddressOffset, + AllocSize) exactly like the WrapClientImage implementation of commit 0168 (same code path: IOMemoryDescriptor over the task's range, kernel mapping of the same pages), keep
   the task reference, and return that address as `clientAddress` in the 0xa68 reply. Also handle `IOSurfaceAddressRanges` (array of {address,size}) if it ever appears (QuartzCore does not use it).
2. If aliasing is not possible with the existing helper, fall back to a copy at create time plus a re-copy on every unlock-with-write and on `IOSurfaceClientLookup`; but aliasing is the right model because
   the pages are a shared mapping and CA relies on seed bumps only for cache coherency.
3. Keep BytesPerRow / BytesPerElement / Width / Height exactly as given (do NOT re-align or recompute them) so the aliased layout matches the data; PixelFormat 0 must stay accepted.
4. Leave lock/unlock as is (unlock(write) bumps the seed); optionally log "client-address surface, id, addr, size" once so the fix is visible in the log.

Hook-only fallback (if the kernel cannot be changed): interpose `IOSurfaceCreate` in backboardd, remember {surfaceID -> IOSurfaceAddress, AllocSize, bpr} and in the hook's `texImageIOSurface`
upload from that user address instead of from the surface base. This works because the data is in backboardd's own address space.

Expected check after the fix: the same surfaces (192x192 bpr 768, 1105x1160 bpr 4448, ...) should show non-zero bytes at texImageIOSurface time with seed 1.

## 8. Not determined

- Real kernel behaviour: the aliasing contract of `IOSurfaceAddress` is inferred from the userland protocol (no copy, ClientAddress in the dictionary, same logic as WrapClientImage); the Apple kext was not read here. [I]
- Which CA image format number the icons use. Formats 2, 4, 11, 12, 15, 16 and 19..32 have no FourCC in the jump table; BytesPerElement 4 from the table at 0x18855eff0 narrows it to 2, 11, 12, 15, 16 (and several of 19..32);
  the name of each format enum value was not recovered. [?]
- The exact origin of the shared memory in SpringBoard (CGImage backing store / `CA::Render::Shmem` created by `new_bitmap`) and whether it is a true shared mapping or a copy made at map time. Either way the
  data is in backboardd's address space at create time. [?]
- Values of the alignment globals on our system and the registry property read from `AGXAccelerator` (the property name string was not decoded). [?]
- Whether the `kIOSurfaceOffset` (8th prepared but uncounted entry) is ever sent: the `CFDictionaryCreate` count is 7, so it is not. [S]
- The meaning of the traps 0/1 (use count) beyond their names, and the full layout of the 0xa68 byte create reply. [?]
