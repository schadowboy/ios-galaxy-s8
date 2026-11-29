# iOS 16.7.16 (20H392) offline RE index: `/root/work/re/index.sqlite`

The database lives in WSL only (`/root/work/re/index.sqlite`, about 0.7 GB). It is built from the user's own IPSW and the installed HFS+ root image by
the scripts in `tools/ios-re/` (this repo); no Apple binary, extracted file, database or decompiler output is in git. Rebuild with
`python3 -I tools/ios-re/build_index.py kext plist fs dsc final` (about 4 minutes), then `kext_classes.py` and `kext_tables.py`.

## Sources

| source | what | how obtained |
|---|---|---|
| `fs` | every Mach-O (>= 4 KiB, arm64 slice of fat files) under the installed root, 2817 files: 606 executables, 439 apps, 288 appex, 220 xpc, 1203 bundles/plugins, 31 dylibs, 24 frameworks, ... | `/root/work/ios16-phone-v34.img` mounted read-only at `/mnt/ios` (`mount -t hfsplus -o ro,loop,force`); files are only read in place |
| `dsc` | 2710 images of the dyld shared cache (2078 frameworks, 631 dylibs, dyld) | `ipsw dyld extract <dsc> --all -o /root/work/re/dsc-dylibs` (3.1 GB, 10 min) |
| `kext` | 228 prelinked kexts of the iPhone10,3 kernelcache (old-style prelinked kernelcache, not MH_FILESET, so `ipsw kernel extract` cannot split it; `tools/ios-re/kc_split.py` stitches a standalone Mach-O per kext from `__PRELINK_INFO` + the prelinked segments, 239 bundles in the info dictionary, 11 without executable) | `kc_split.py` |
| `kernel` | the kernelcache itself (one row; 5873 symbol names as exports; 120k strings) | `ipsw extract --kernel` |

Total: **5756 Mach-O binaries** (2817 + 2710 + 228 + 1 kernel).

## Tables

| table | columns | notes |
|---|---|---|
| `names` | id, name | interned symbol / class / selector names (3.4 M) |
| `binaries` | id, source, path, kind, size, uuid, minos, sdk, filetype, signed, nimports, nexports | `path` is the OS path (fs/dsc) or the bundle id (kext); `kind` = executable, daemon (executable that is a launchd Program), app, appex, xpc, bundle, dylib, framework, kext, kernel |
| `libs` | bin, lib, weak | LC_LOAD_DYLIB etc. |
| `imports` | bin, name, lib | imported symbol names with the dylib they bind to (1.4 M rows); kexts have none (prelinked) |
| `exports` | bin, name | exports trie / symbol table (1.1 M rows) |
| `objc_classes`, `objc_sels` | bin, name | `__objc_classname` / `__objc_methname` section contents (0.3 M classes, 4 M selectors) |
| `ents` | bin, key, value | entitlements from the embedded code signature (XML entitlement blob; 30296 rows); value is the plist value as JSON for arrays/dicts |
| `strs` | bin, cat, s | filtered strings, categories below |
| `launchd` | id, path, kind, label, program, args, runatload, keepalive, username, events, raw | 518 plists under /System/Library/{LaunchDaemons,LaunchAgents,NanoLaunch*} and /Library/*; `events` = LaunchEvents (notifyd/iokit matching triggers) |
| `mach_services` | launchd, name, label | 1664 MachServices names |
| `xpcservices` | path, bundle_id, exe, info | 605 `.xpc` / `.appex` Info.plist summaries |
| `kexts` | bundle_id, name, version, exe_addr, exe_size, path, has_exe | 239 rows from PRELINK_INFO |
| `kext_libs` | bundle_id, lib, version | OSBundleLibraries (kext dependencies) |
| `personalities` | id, bundle_id, pname, ioclass, provider, namematch, userclient, other | 830 IOKitPersonalities (IOClass, IOProviderClass, IONameMatch (JSON list when an array), IOUserClientClass, all other keys as JSON) |
| `bootargs` | name, where_, site | boot-arg names parsed by the kernel and kexts: call sites of `PE_parse_boot_argn("name", ...)` found by `bootargs.py` (2914 sites, 1081 distinct names; e.g. `-wdt-no-iokit`, `AppleSynopsysOTGDevice-debug`, `IOUSBDeviceController-configuration`, `abp-*` baseband PCIe, `acc-*` accessory) |
| `kext_classes` | bundle_id, class, site | C++ classes each kext registers (OSMetaClass constructor call sites, found by `kext_classes.py`; 2338 distinct classes, 6597 sites) |

Views (names resolved): `v_imports(path,name,lib)`, `v_exports(path,name)`, `v_sels`, `v_classes`, `v_ents(path,key,value)`, `v_strs(path,cat,s)`, `v_libs(path,lib)`.

### `strs.cat` values

| cat | meaning | how |
|---|---|---|
| `iokit-class` | userland string equal to a name in the kernelcache IOKit universe (personality IOClass/IOProviderClass/IOUserClientClass/IONameMatch values, kernel C++ classes, vendor-prefixed class strings of kexts) | only for binaries that import an IOKit lookup function (IOServiceMatching, IOServiceNameMatching, IOServiceGetMatchingService(s), IORegistryEntryFromPath, IOServiceAddMatchingNotification, IOBSDNameMatching, IORegistryEntry*CFProperty, IOServiceOpen, IOHIDManagerCreate, ...) |
| `iokit-name?` | IO/AGX/AMC/AppleH/AppleA-prefixed CamelCase string in such a binary that is not in the universe (candidate, noisier) | same gate |
| `userclient` | string ending in `UserClient` or `Client` | any binary; the `Client` suffix is noisy (ObjC class names), prefer `UserClient` |
| `sysctl` | `kern.|hw.|vm.|machdep.|debug.|net.|security.|vfs.|user.|ipc.` dotted names | any binary |
| `notif` | names ending in `Notification`/`NotificationName`, or `com.apple.*` strings ending in `.notification`, `.changed`, `.event`, containing `.notify` | any binary |
| `revdom` | all `com.apple.*` strings (includes mach service names, notify keys, entitlements strings) | any binary |
| `bootarg?` | lower-case `-flag` / `name=` strings in *userland* binaries referencing `boot-args` (noisy, 50 rows; the authoritative list for kernel/kexts is table `bootargs`) | non-kext |
| `str` | **all** C strings (3..120 chars) of every kext and of the kernelcache | kexts + kernel only (209 k + 120 k rows) |

Mach service names are authoritative only from `mach_services` (launchd plists); `revdom` is a superset.

## Queries (CLI `tools/ios-re/re.sh`, WSL)

```
re.sh find-symbol NAME          exports / imports / ObjC classes / selectors matching NAME (LIKE %NAME%)
re.sh who-imports _IOServiceMatching      binaries importing a symbol ('_' added automatically; % wildcards allowed)
re.sh who-exports IOSurfaceCreate
re.sh who-opens-iokit AppleSMC  userland strings + sandbox entitlements allowing the user-client class + kext personalities
re.sh class IOMobileFramebuffer / kext com.apple.driver.AppleSMC     personalities, user clients, kext dependencies
re.sh strings kern.memorystatus filtered strings (all cats) matching a pattern
re.sh ents com.apple.private.ppm  binaries holding entitlement keys matching (with values)
re.sh bin /usr/libexec/backboardd  libs + entitlements of a binary
re.sh libs backboardd / linkers IOMobileFramebuffer     linked libraries of a binary / binaries that link a library
re.sh mach com.apple.backboard  launchd jobs providing a mach service;   re.sh launchd thermalmonitord
re.sh bootargs wdt            boot-arg names parsed by kernel/kexts (PE_parse_boot_argn call sites)
re.sh sel setBrightness:        binaries defining the ObjC selector
re.sh sql 'select ... '         raw SQL (RE_LIMIT=1000 raises the 300-row cap)
```

Other generated artefacts (all under `/root/work/re/reports/`): `kext-tables.json` (external-method tables, `kext_tables.py`), `kext-classes.json`,
`kernel-syms.tsv` (kernelcache symbol map used by `annotate.py` to name kernel calls in decompiled kexts), `hwmap-evidence.md`.

## Known limits of the index

* Kexts are prelinked: no import/export symbol names (their kernel calls are resolved by address; `annotate.py` maps them to the 5873 kernelcache symbols). C++ class names come from `kext_classes`, not symbols.
* ObjC data is taken from the name sections, not parsed per class (no class-to-selector association).
* `iokit-*` strings are string-level evidence; swift-only or XPC-only clients are not covered.
* Entitlement values with DER-only blobs would be missed (all 30296 rows come from XML blobs; no signed system binary seen without one).
* Frameworks inside the dyld cache have no code signature (no entitlements); only on-disk Mach-O files carry them.
