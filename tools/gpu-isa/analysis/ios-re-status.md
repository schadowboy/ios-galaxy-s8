# iOS 16.7.16 (20H392) offline RE workspace: status (2026-11-29)

Everything lives in WSL under `/root/work/re/` (outside git, 15 GiB RAM machine, disk use of the workspace about 5.3 GB). Scripts: `tools/ios-re/` (repo; `/root/work/re/tools` is a symlink to
them). Documents: `ios-re-index.md` (schema + CLI), `ios-iokit-map.md` (IOKit class map, 1552 lines), `ios-hw-map.md` (hardware map, the main product), this file.

## What exists

| path under /root/work/re | size | content | time to build |
|---|---|---|---|
| `kernel/20H392__iPhone10,3_6/kernelcache.release.iPhone10,3_6` | 49 MB | decompressed kernelcache (old prelinked style, not MH_FILESET) | seconds |
| `kexts/*.kext` + `kexts/kexts.json` | 49 MB | 228 standalone Mach-O kexts stitched from the prelinked image (`kc_split.py`) + PRELINK_INFO of 239 bundles | 3 s |
| `dsc-dylibs/` | 3.1 GB | 2710 dylibs of the dyld shared cache (`ipsw dyld extract --all`) | ~10-25 min |
| `index.sqlite` | 660 MB | index of **5756 Mach-O** (2817 root + 2710 dsc + 228 kexts + kernel): libs, 1.4 M imports, 1.1 M exports, ObjC classes/selectors, 30296 entitlement rows, filtered strings, 518 launchd plists / 1664 mach services, 605 xpc/appex, 830 kext personalities, 6597 kext class registrations (2338 classes), 2914 boot-arg call sites (1081 names) | fs 100 s, dsc 110 s, kext 3 s, plist 10 s |
| `reports/` | 1.5 MB | `kext-tables.json` (125 external-method tables in 61 kexts), `kext-classes.json`, `kernel-syms.tsv` (5873 symbols), `bootargs.tsv`, `hwmap-evidence.md` | seconds |
| `ghidra/proj` (+`bins/`, `ghidra/done/`) | 1.1 GB + 115 MB | Ghidra 12.2 project `re` with 63 analysed programs (imported copies in `bins/`) | see below |
| `decomp/<name>/{decomp.c,functions.txt,STATUS.txt}` | 179 MB | full C for 62 programs: **162 246 functions found, 141 567 decompiled** | kexts 20-90 s each, userland 1.5-35 min each |
| `logs/` | small | batch log `decomp-batch.log`, ghidra logs in `ghidra/logs/` | |

Tools installed: JDK 25 (`openjdk-25-jdk-headless`; Ghidra 12.2 needs 25, JDK 21 is also present), Ghidra 12.2 in `/opt/ghidra`, `lief` (pip), `sqlite3`, `ipsw` 3.1.745 (pre-existing).

## Decompiled in full (STATUS.txt per directory; `tools/ios-re/decomp_stats.sh` prints the table)

* 46 kexts: AppleM2ScalerCSCDriver, IOSurface, IOMobileGraphicsFamily, AppleMobileDispH10P, AppleSMC, AppleARMPMU, ApplePMGR, AppleT8015PMGR, AppleT8015CLPCv3, AppleT8015PPM, ApplePMP,
  AppleARMPlatform, AppleARMWatchdogTimer, AppleSPMI, AppleEmbeddedTempSensor, AppleTemperatureSensor, AppleSmartBatteryManagerEmbedded, AppleC26Charger, AppleTriStar, AppleHapticsSupportCallan,
  AppleActuatorDriver, AppleM68Buttons, AppleMultitouchSPI, AppleHIDTransportSPI, IOHIDFamily, IO80211Family, AppleBCMWLANCore, AppleBCMWLANBusInterfacePCIe, AppleBluetooth(+Debug),
  IOUSBHostFamily, IOUSBDeviceFamily, AppleEmbeddedUSB(Host), AppleS5L8960XUSB, AppleSynopsysOTGDevice, AppleEmbeddedAudio, IOAudio2Family, IOAudioCodecs, AppleMCA2-T8015, AppleAOPAudio,
  AppleCS42L75Audio, AGXG10P, IOGPUFamily, AppleBasebandPCI. Kext functions are unnamed (`FUN_<addr>`, kexts have no symbols); calls into the kernel are renamed `KSYM_<symbol>` by `annotate.py`.
* 16 userland programs: IOKit, IOMobileFramebuffer, IOSurfaceAccelerator, IOGPU, QuartzCore, BackBoardServices, SpringBoard (private framework, 22589 functions) and the SpringBoard app stub,
  backboardd, launchd, powerd, thermalmonitord, configd, wifid, bluetoothd (33349 functions), mediaserverd (only 225 functions: the real code is in dyld-cache frameworks), CommCenter.
  Ghidra's *Decompiler Switch Analysis*, *Decompiler Parameter ID* and *Aggressive Instruction Finder* were switched off (`SetAnalysisOpts.java`) for the userland runs after the first attempt
  looped for 13 min; analysis timeout 900 s per file (the earlier IOKit run used 1500 s and hit it). Consequences: switch tables are less well recovered; a few big programs may have been
  analysed only partially. `decompiled < functions` because thunks/externals are skipped; 9 functions failed in total.

## NOT done

| item | state | how to resume (WSL as root; mount first: `/root/load-hfsplus.sh; mkdir -p /mnt/ios; mount -t hfsplus -o ro,loop,force /root/work/ios16-phone-v34.img /mnt/ios`) |
|---|---|---|
| locationd decompile | stopped by the wrap-up request during analysis; partial output removed | `bash /root/work/re/tools/decomp.sh --all 1800 /usr/libexec/locationd` |
| kernelcache decompile (IOPMrootDomain etc. live here) | never started | `bash /root/work/re/tools/decomp.sh --all 3000 kernelcache` (50 MB image; expect 15 min analysis cap + up to 50 min decompile; kernel symbols give real names) |
| IOSurface.framework decompile | imported earlier (analysis was interrupted once, first run killed), not decompiled | `bash /root/work/re/tools/decomp.sh --all 900 /System/Library/Frameworks/IOSurface.framework/IOSurface` |
| everything else in the OS (all other 5 700 Mach-Os) | indexed only; decompiled **on demand** | `bash /root/work/re/tools/decomp.sh <path|basename|kext id> <symbol|0xaddr>` imports + analyses on first use (minutes), then prints the C for one function; `--all` dumps the whole binary |
| remaining queue | the original priority list | `bash /root/work/re/tools/decomp_batch.sh` (skips nothing: edit `tools/ios-re/decomp_priority.txt` to the missing entries first) |
| index gaps | kexts have no import names; ObjC class-to-selector association missing; `iokit-*` strings are heuristic; Swift/XPC-only clients not covered; no DER-only entitlements seen; userland sysctl/notification/boot-arg strings are regex based (kernel/kext boot-args are exact) | see `ios-re-index.md` |
| hardware map | per-item "behaviour when absent" is **inferred** in many rows; selector tables are heuristic (false positives possible); property keys for most services still to be read from decompiled code | use `decomp.sh` on the daemon named in the row |

Rebuild index from scratch: `python3 -I tools/ios-re/build_index.py kext plist fs dsc final; python3 -I tools/ios-re/kext_classes.py; python3 -I tools/ios-re/kext_tables.py; python3 -I tools/ios-re/bootargs.py; python3 -I tools/ios-re/gen_iokit_map.py; python3 -I tools/ios-re/gen_hwmap.py`
(`kernel-syms.tsv` is created by `annotate.py` on first use; `kext_classes.py` needs it). Query with `bash /root/work/re/tools/re.sh --help`.
Gotchas met: Python 3.14 needs the `__main__` guard for multiprocessing; scripts rewritten from Windows must be LF; call the WSL tools with `MSYS_NO_PATHCONV=1`; the root image mount was lost once
(re-mount before `build_index.py fs`, otherwise the fs rows are deleted and not rebuilt); Ghidra headless takes its heap from `GHIDRA_HEADLESS_MAXMEM` (set to 6G in `decomp.sh`), never run two jobs (flock enforces it).

## Time used

Extraction: kexts 3 s, dsc 10-25 min; index builds about 4 min total; Ghidra: kexts 46 programs about 30 min total; userland about 4.5 h wall time (IOKit 26 min, QuartzCore 25 min, CommCenter 35 min,
SpringBoard framework ~20 min, bluetoothd 28 min, others 1-8 min).

## Top findings so far (details and evidence in `ios-hw-map.md` / `ios-iokit-map.md`)

1. thermalmonitord asks for 14 hardware services none of which our kernel has (AppleCLPC, ApplePPM, ApplePMGR, ApplePMP/PMPThermal, AppleSMC+SensorDispatcher, AppleDieTempController, AppleVTempDispatcher, AppleHDQGasGaugeHID, AppleC26Charger, AppleOrionManager, AppleARMBacklight, AGXAccelerator) and the `AppleARMPerformanceControllerDVDFactor1-*` properties.
2. AppleSMC (class AppleSMC/AppleSMCClient, 7-entry table, `com.apple.private.applesmc.user-access`) is opened by 14 binaries; we have none.
3. AppleCLPC (9 tables) and ApplePPM (40-entry table) user clients are the throttle channel (`com.apple.private.ppm.superclient`: thermalmonitord, powerd, SpringBoard, aggregated, PerfPowerServices).
4. Battery: 50 binaries read IOPMPowerSource; exact names needed: AppleSmartBattery, AppleARMPMUPowerSource, AppleRaw{CurrentCapacity,MaxCapacity,ExternalConnected,BatteryVoltage}; SweetBattery must match.
5. AppleARMBacklight (`IONameMatch backlight`) + IODisplayParameters: backlight control is absent.
6. USB device mode is first a class-name problem: IOUSBDeviceController/IOUSBDeviceInterface/AppleUSBDeviceMux/AppleUSBEthernetDevice + IOAccessoryManager (21 binaries); lockdownd/configd depend on it.
7. Wi-Fi: Skywalk-era interface (IOSkywalkEthernetInterface), `wlan`, IO80211Controller/Interface and about 120 IO80211Interface* properties; wifid references 100 distinct names.
8. Bluetooth: bluetoothd matches a service named `bluetooth` (24 binaries) over AppleOnboardSerial/AppleBluetoothModule entitlements, not an IOBluetooth user client (inferred).
9. Cellular: CommCenter needs AppleBasebandPCI user clients (entitlements in 7 binaries) that the Shannon modem cannot supply; plan a fake/absent baseband.
10. AppleCredentialManager (19 binaries, coreauthd/SpringBoard/Preferences) and AppleMobileApNonce/AppleImage4 (9 each) are the missing SEP-side classes (AppleKeyStore and AMFI are done).
11. AppleJPEGDriverUserClient is sandbox-allowed to 42 binaries; no stand-in (software fallback inferred, verify in ImageIO).
12. Sensors: AppleSPU (57 classes, 33 personalities) feeds CoreMotion/locationd/backboardd proximity; absent.
13. Display: IOMobileFramebufferUserClient has 59+15+4 external methods; swap-time ambient/EDR/brightness-limit/twilight selectors and IODisplayParameters not covered; IOMFB_bics/FDR launchd jobs exist.
14. Audio: CoreAudio needs AppleEmbeddedAudio/IOAudio2 properties; the absent HAL device explains the mediaserverd spin (inferred).
15. PMU boot properties (IOPMUBootErrorClear, IOPMUBootUPOCounter, IOPMUBootLPMCtrl, IOPMUBootLPMFWOK, IOPMUPrimary on AppleDialogSPMIPMU) are read by powerd, thermalmonitord, bluetoothd, nfcd, DumpPanic.

Also: the sandbox entitlements list the user-client classes each process may open (IOSurfaceRootUserClient 103 binaries, AGXDeviceUserClient 79, RootDomainUserClient 58, IOMobileFramebufferUserClient 45, AppleJPEGDriverUserClient 42, ...) and
the personalities' `IONameMatch` values (`dietempctl,t8015`, `clpc,t8015`, `smc-tempsensor`, `backlight`, `disp0,t8015`, `scaler,s5l8960x`) show which device-tree node names Apple-style matching expects.
