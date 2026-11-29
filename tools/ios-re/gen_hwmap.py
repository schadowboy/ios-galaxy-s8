#!/usr/bin/env python3
"""Generate the evidence appendix of tools/gpu-isa/analysis/ios-hw-map.md (run in WSL).
Writes /root/work/re/reports/hwmap-evidence.md ; the hand-written summary table of the document is not generated.
Per hardware item: matching kexts (+ registered C++ classes, personalities), launchd daemons / mach services, userland
binaries linking the relevant frameworks, IOKit names userland asks for, entitlement keys and their holders.
"""
import sqlite3, re, json, collections, os

R = '/root/work/re'
con = sqlite3.connect(R + '/index.sqlite')

ITEMS = [
    ('dvfs', 'DVFS / idle / power management',
     dict(kext=r'PMGR|CLPC|PPM|PMP|SOCTuner|AppleT8015$|AppleARMPlatform|AppleARMPMU|SPMI|ApplePMP|IOPlatformPlugin|SlowAdaptive',
          daemon=r'powerd|thermalmonitord|powerlogd|dasd|clpc|PerfPowerServices|duetexpertd|powerdatad',
          lib=r'PowerLog|IOPMLib|PerformanceControl|CoreDuet$|PowerManagement|PerfPower',
          name=r'IOPMrootDomain|IOPMPowerSource|CLPC|PMGR|ApplePPM|AppleARMPE|IOPlatformPlugin|IOPMPowerState|IOPlatformSleepAction|PerformanceController|PowerStateChange|AppleSMC',
          ent=r'iokit\.powerlog|private\.iokit\.rootdomain|powerd|\.pmgr|clpc|private\.dvfs|hid\.system\.power|iokit\.systemwake|pmset')),
    ('thermal', 'Thermal sensors / throttling',
     dict(kext=r'TempSensor|TemperatureSensor|T8015PPM|AppleSMC$|ApplePMP|ThermalMonitor|ASIOKit',
          daemon=r'thermalmonitord|thermalmonitor|thermal',
          lib=r'Thermal|CoreBrightness$',
          name=r'Temp|Thermal|TMU|IOPlatformThermal|AppleARMThermal|thermal',
          ent=r'thermal|hid\.thermal')),
    ('ram', 'RAM / memory (jetsam, memorystatus, vm)',
     dict(kext=r'AppleARMPlatform|DART|SART|IODART', daemon=r'memorystatus|jetsam|vm_stat|launchd$', lib=r'^$', name=r'Memory|DRAM|dram', ent=r'memorystatus|jetsam|kernel\.memlimit|increased-memory|vm\.')),
    ('reboot', 'Shutdown / reboot / RTC / watchdog',
     dict(kext=r'Watchdog|AppleARMPlatform|AppleSMC$|AppleD2422PMU|DialogPMU|SPMI|RTC|IOReport|AppleARMPMU',
          daemon=r'watchdog|powerd|launchd$|backboardd|ReportCrash|sysdiagnose|hangtracerd|shutdown|reboot',
          lib=r'^$', name=r'IOWatchdog|IORTC|AppleRTC|IOPMrootDomain|WatchdogClient|PowerManagement|RealTimeClock|AppleSMC',
          ent=r'reboot|shutdown|private\.iokit\.rootdomain|watchdog|systemwake|rtc')),
    ('display', 'Display (IOMobileFramebuffer, scaler/CSC, DCP/DisplayPipe)',
     dict(kext=r'MobileDisp|MobileGraphics|AppleM2Scaler|SynopsysMIPIDSI|SummitLCD|AcornDisplay|AppleCLCD|IOAVFamily|IOHDCP|Mobile.*Disp|AppleH10|IOSurface$|DisplayPMU',
          daemon=r'backboardd|SpringBoard|mediaserverd|IOMFB|displayd|CoreBrightness|backlightd|ColorSync|cfprefsd$',
          lib=r'IOMobileFramebuffer|IOSurfaceAccelerator|IOSurface$|CoreDisplay|DisplayServices|ColorSync|DisplayPipe|CoreBrightness|IOMobileFB',
          name=r'IOMobileFramebuffer|AppleCLCD|Scaler|IOSurface|IOMFB|DisplayPipe|AppleM2Scaler|IODisplay|display|Dispay|AppleH10CLCD|AppleDisp',
          ent=r'IOMobileFramebuffer|iosurface|display|framebuffer|ioaccelerator|iosurfaceaccelerator')),
    ('backlight', 'Backlight / brightness / ALS / color',
     dict(kext=r'AcornDisplayPMU|Backlight|ALSColor|EmbeddedLightSensor|AppleALS|DialogPMU|SummitLCD|FAN53741|AppleAD81006|AppleAD5860|AppleS8000DWI',
          daemon=r'backboardd|CoreBrightness|backlightd|SpringBoard|corebrightnessd',
          lib=r'CoreBrightness|BacklightServices|BackBoardServices|ALS|IOMobileFramebuffer',
          name=r'IODisplayParameters|brightness|Backlight|backlight|ALS|AppleALS|IOLightSensor|ambient|lcd-backlight|IOMobileFramebuffer',
          ent=r'backlight|brightness|corebrightness|ALS|ambient')),
    ('touch', 'Touch / HID event system',
     dict(kext=r'Multitouch|HIDTransport|AOPTouch|IOHIDFamily|HIDEventDriver|TouchEEPROM|HIDKeyboard|AppleInputDeviceSupport|TopCase|TopCaseHID|AppleHIDTransport',
          daemon=r'backboardd|hidd|SpringBoard|mediaserverd|AssistiveTouch|hidtouchd|MultitouchHID',
          lib=r'IOKit$|IOHID|MultitouchSupport|BackBoardHIDEvent|HIDDisplay|AppleHIDTransport|ButtonResolver|MultitouchHID|HIDAnalytics|TouchDelivery|TouchRemote',
          name=r'IOHID|AppleMultitouch|Multitouch|AOPTouch|HIDEvent|AppleHIDTransport|AppleSPU|TouchAnalytics|AppleTopCase',
          ent=r'hid\.|iohid|multitouch|touch|digitizer|hidsystem|manager')),
    ('buttons', 'Buttons (power, volume, home, ringer)',
     dict(kext=r'M68Buttons|AppleTopCase|ButtonResolver|IOHIDFamily|AppleGameController|AppleHIDKeyboard|AppleEmbeddedKeys|SMC$|StockholmControl',
          daemon=r'backboardd|SpringBoard|hidd',
          lib=r'ButtonResolver|BackBoardHIDEventProcessors|BackBoardHIDEventFoundation',
          name=r'Button|AppleM68Buttons|AppleEmbeddedButtons|HIDKeyboard|Ringer|mute|home-button|power-button|AppleHIDButtons',
          ent=r'button|ringer|hid\.')),
    ('haptics', 'Haptics (Taptic engine)',
     dict(kext=r'Haptics|Actuator|AppleHapticsSupport|CallanActuator|AppleSPU',
          daemon=r'hapticd|backboardd|SpringBoard|mediaserverd|audiomxd|coreaudiod|AppleHaptics',
          lib=r'^Haptics$|CoreHaptics|AppleHaptics|AOPHaptics|AudioHapticsRender|libHaptic',
          name=r'Actuator|Haptic|AppleHapticsSupport|AppleActuator|Callan|AppleTapticEngine|AOPHaptics',
          ent=r'haptic|taptic|actuator|vibrat')),
    ('pmic', 'PMIC / battery gauge / charger',
     dict(kext=r'SmartBattery|Charger|C26|TriStar|IDBusCharger|PMU|SPMI|DialogPMU|D2422|WirelessCharger|FAN53741|ARMPMU|AppleSMC$|AccessoryManager|PowerSource|HDQ|BatteryManager',
          daemon=r'powerd|thermalmonitord|batteryintelligenced|powerdatad|AppleHDQ|ioupsd|PowerlogHelperd|powerlog|accessoryd|chargerd|batteryd',
          lib=r'PowerLog|IOPSLib|IOPowerSources|BatteryCenter|PowerUI|ChargeKit|BatteryUI|CoreRepair',
          name=r'IOPMPowerSource|AppleSmartBattery|AppleARMCharger|AppleRawCurrentCapacity|AppleRawExternalConnected|BatteryData|battery|Battery|Charger|ExternalConnected|IOAccessoryManager|AppleHDQGasGauge|AppleARMPMU|AppleD2422PMU|AppleTriStar',
          ent=r'battery|power-?source|powerlog|charger|iopowersources|tristar|accessory')),
    ('usb', 'USB device / host / OTG / accessory (lightning)',
     dict(kext=r'USB|OTG|Accessory|AppleEmbeddedUSB|AppleS5L8960XUSB|AppleT8011USB|TriStar|AppleUSBDeviceMux|IOUSB|Synopsys|IOAccessory',
          daemon=r'usbd|usbmuxd|lockdownd|accessoryd|configd|ptpd|IAP|iapd|MobileStorage|AppleUSBDeviceMux|com\.apple\.usb|atc|iaptransportd',
          lib=r'IOUSB|USBHost|MobileUSB|libusb|IOAccessoryManager|ExternalAccessory|AppleUSB|USBDeviceConfig|CoreAccessories',
          name=r'IOUSB|AppleUSB|USBDevice|AppleEmbeddedUSB|AppleSynopsysOTG|IOAccessory|USBHost|iAP|AppleUSBDeviceMux|AppleS5L8960XUSB|AppleT8011USB|AppleUSBHostPacketFilter',
          ent=r'usb|accessory|lockdown|mobile.?dev|mux')),
    ('wifi', 'Wi-Fi (IO80211 / BCMWLAN, wifid)',
     dict(kext=r'IO80211|BCMWLAN|OLYHAL|IOSkywalk|IONetworking|IOUserEthernet|AppleBCM|mDNSOffload|IOgPTP|AppleEmbeddedPCIE|IOTimeSync',
          daemon=r'wifid|wifip2pd|wifianalyticsd|WiFiFirmware|configd|mDNSResponder|MobileWiFi|wifivelocityd|ICE|IPConfiguration|bootpd|dhcp|networkd|nsurlsessiond|symptomsd|apsd',
          lib=r'CoreWiFi|MobileWiFi|WiFiPolicy|IO80211|WiFiVelocity|WiFiKit|NetworkExtension|SystemConfiguration|wifiFirmware|WiFiPeer|WiFiAnalytics|WiFiUsage|Apple80211|CoreWLAN|libwifi|IPConfiguration',
          name=r'IO80211|AppleBCMWLAN|wlan|IONetworkInterface|IOEthernet|IOSkywalk|en0|AppleOLYHAL|IOUserEthernet|IO80211Interface|IOInterfaceName|IO80211InterfaceRole|IO80211Controller|IO80211Family',
          ent=r'wifi|80211|wlan|network\.|nsurlsession|corewifi|private\.network')),
    ('bt', 'Bluetooth (bluetoothd, AppleBluetooth)',
     dict(kext=r'Bluetooth|BCMWLAN|AppleBTM|IOSerial|AppleOLYHAL|HIDTransport|AppleSerialShim|AppleOnboardSerial|AppleSamsungSerial|IOUserSerial',
          daemon=r'bluetoothd|BlueTool|BTServer|BTLEServer|bluetoothaudiod|sharingd|nearbyd|rapportd|findmydeviced|CoreBluetooth|BTMagic|bluetooth',
          lib=r'IOBluetooth|MobileBluetooth|CoreBluetooth|BluetoothManager|BTAudio|BTSession|BluetoothAudio|libBTPackets|BTAccessory|BTControl|BluetoothUI|Bluetooth',
          name=r'Bluetooth|BTServer|BTLEServer|AppleBluetooth|IOBluetooth|BlueTool|AppleOnboardSerial|BTUART|bluetooth|bluetooth-uart|btcoex',
          ent=r'bluetooth|corebluetooth|btcontrol|\.bt\.')),
    ('cellular', 'Cellular (CommCenter / baseband)',
     dict(kext=r'Baseband|BasebandPCI|ICE|MAV|AppleBaseband|IOUserEthernet|IOSkywalk|AppleEmbeddedPCIE|AppleSerialShim|AppleIPAppender|CoreCapture|corecapture|AppleAuthCP',
          daemon=r'CommCenter|CommCenterMobileHelper|CommCenterRootHelper|DMHelper|abm-helper|basebandd|cellularplan|CoreTelephony|AppleCSIM|CoreAuthentication|telephony|bbulpd|bbsd|CellularPlan|identityservicesd|IDSRemoteURL',
          lib=r'CoreTelephony|CommCenter|libTelephony|AppleBaseband|AppleCSI|TelephonyUtilities|ETLTelephony|libCommCenter|CellularPlan|libAppleBaseband|CoreTelephonyUtilities|libPDP|AppleCellular|libATCS|BasebandManager|libBBUpdater|libBasebandUpdater|libARI|libEUR|libQMI|libMAV|libICE',
          name=r'AppleBaseband|ICE|MAV|Baseband|baseband|AppleBasebandPCI|IOUserEthernet|pdp_ip|CoreTelephony|AppleBasebandPCIICE|AppleBasebandPCIMAV|ETLTelephony|AppleCSI|AppleSerial',
          ent=r'telephony|baseband|cellular|ctserver|commcenter|sim')),
    ('sd', 'SD card / external storage',
     dict(kext=r'USBCardReader|IOUSBMassStorage|IOStorageFamily|SCSI|AppleUSBCardReader|SDMMC|IONVMeFamily|AppleSDXC|MobileStorage|DiskImages',
          daemon=r'diskarbitrationd|mobile_storage_proxy|MobileStorageMounter|storagekitd|cryptexd|apfs_iosd|fseventsd|vsdbutil|fskitd|filecoordinationd',
          lib=r'DiskArbitration|MediaKit|StorageKit|CoreStorage|DiskImages|IOKit$|libpartition|MobileStorage|libdisk',
          name=r'IOMedia|IOBlockStorageDevice|AppleUSBCardReader|IOUSBMassStorage|SDXC|IOSCSI|IOPartitionScheme|IOStorage|IODisk|IOBlockStorage',
          ent=r'diskarbitration|storage|disk|filesystem|mount|sdcard|media')),
    ('audio', 'Audio (CoreAudio, codec, mikey, AOP)',
     dict(kext=r'Audio|MCA|Mikey|CS42L75|CS35L26|AOPAudio|IOAudio|AppleEmbeddedAudio|TopCase|SPU|AOPVoice|IISController|AppleSPUSphere|USBAudio|AppleAOP',
          daemon=r'mediaserverd|audiomxd|coreaudiod|audioaccessoryd|AppleAOP|corespeechd|CoreAudio|audio|AudioConverter|siriknowledged|assistantd|voiced',
          lib=r'CoreAudio|AudioToolbox|AudioCodecs|CoreMedia|MediaToolbox|AVFAudio|libAudioIPC|AudioSession|AudioPlugIn|AppleAOPAudio|AOP|AudioDSP|Voice',
          name=r'Audio|IOAudio|AppleMCA|AppleEmbeddedAudio|AppleAOPAudio|Mikey|codec|AppleCS42L75|AppleCS35L26|AppleUSBAudio|AOPVoice|AppleSPU|IOAudio2|AppleAudioClock',
          ent=r'audio|coremedia|speech|siri|microphone|record|voice')),
    ('sensors', 'Sensors / motion (accelerometer, gyro, compass, barometer, ALS, prox)',
     dict(kext=r'SPU|Prox|ALS|LightSensor|AOP|Motion|Accel|Gyro|Magnet|Barometer|AppleSPUSphere|AppleEmbeddedLightSensor|AppleProxDriver|Hall|MagSafe',
          daemon=r'CoreMotion|motion|sensorkitd|mobileassetd|locationd|SensorKit|accessibility\.motiontrackingd|hidd|mediaserverd|iokitd|backboardd|backlightd|AppleSPU|pedometer|healthd',
          lib=r'CoreMotion|MotionCore|Sensor|CMMotion|HIDAnalytics|SensorKit|ALS|ProximitySensor|AppleSPU|IOHIDLib',
          name=r'AppleSPU|Accel|Gyro|Magnet|Barometer|Proximity|AppleProxDriver|ALS|SPUSphere|AppleSPUHIDDevice|AppleSPUHIDDriver|AppleSPUUserClient|AppleEmbeddedLightSensor|IOHIDEventDriver',
          ent=r'motion|sensor|accelerometer|gyro|proximity|ambient|alwayson')),
    ('gps', 'GPS / location',
     dict(kext=r'EmbeddedGPS|AppleBasebandPCI|GPS|IOGPS',
          daemon=r'locationd|gpsd|apsd|fmflocatord|findmydeviced|routined|geod|CoreLocation|mobileassetd|nsurlsessiond',
          lib=r'CoreLocation|LocationSupport|GeoServices|CoreLocationProtobuf|libGPS|AppleGPS|LocationBundles|Location|GNSS',
          name=r'GPS|AppleEmbeddedGPS|IOGPS|Location|location|GNSS|gps',
          ent=r'location|gps|gnss|corelocation')),
    ('camera', 'Cameras / ISP',
     dict(kext=r'H10Camera|H10Pearl|Camera|ISP|AppleH10CameraInterface|AppleStockholm|ApplePearl|AppleJPEG|AppleAVE|AppleAVD|CoreCapture|IOAVFamily|AppleD5500|AppleIDV',
          daemon=r'cameracaptured|mediaserverd|avconferenced|coremediad|CMCapture|isp|AppleCamera|camerad|siriknowledged|AppleH10|CameraUI|assetsd|photoanalysisd|mediaanalysisd|AppleVideoDecoder|AVD',
          lib=r'CMCapture|CameraKit|AVFCapture|CoreMedia|CMImaging|CMPhoto|H10ISP|AppleH10|MediaToolbox|CoreCapture|AppleCV|AppleJPEG|AppleAVE|VideoToolbox|Espresso|ANE|AVCapture|CameraUI|IOKit$|AppleCVA|ISP|Camera',
          name=r'AppleH10CamIn|AppleH10|AppleH13CamIn|AppleH9CamIn|H10ISP|IOAVService|AppleJPEG|AppleAVE|AppleAVD|Camera|camera|isp|ISP|AppleD5500|AppleStockholm',
          ent=r'camera|isp|capture|media|video|photo|avconference|cmcapture')),
    ('nfc', 'NFC / secure element (Stockholm)',
     dict(kext=r'Stockholm|NFC|SecureElement|AppleSEP|IOBiometric|SEPManager',
          daemon=r'nfcd|nfcd|passd|seserviced|NFC|PassKit|SecureElement|seld|stockholm|NFTAG',
          lib=r'NearField|CoreNFC|NFC|SecureElement|libNFC|Stockholm|PassKit|NearFieldKit|NFHardwareManager|SEService|libSEService',
          name=r'Stockholm|NFC|nfc|SecureElement|AppleStockholmControl|AppleSEPManager|SE_|secure-element',
          ent=r'nfc|secure-element|secureelement|passkit|stockholm|payment')),
    ('biometric', 'Fingerprint / face / biometrics (Pearl, TrueDepth)',
     dict(kext=r'Pearl|SEP|Biometric|SEPCredentialManager|AppleSEPKeyStore|AppleMesa|TouchID|Pearl|SEPManager|Sphere|AppleCredentialManager|AppleAuthCP|AppleSEPCredential',
          daemon=r'biometrickitd|coreauthd|pearld|mesa|BiometricKit|AppleCredentialManagerDaemon|LocalAuthentication|securityd|trustd|keybagd|sepservice|cdpd|ctkd',
          lib=r'BiometricKit|LocalAuthentication|CoreAuth|Pearl|BiometricSupport|AppleCredentialManager|CoreRepair|SEP|libBiometric|Mesa|TouchID|FaceID|CryptoTokenKit|MechPasscode|SecurityFoundation|AuthenticationServices',
          name=r'Pearl|Mesa|Biometric|AppleSEP|AppleCredentialManager|AppleKeyStore|TouchID|FaceID|AppleSEPCredentialManager|AppleBiometric|SEPManager|AppleSEPKeyStore|AppleMobileFileIntegrity|AppleCredential',
          ent=r'biometric|pearl|coreauth|mesa|touchid|faceid|keystore|private\.applecredentialmanager|aks\.|keybag|authkit|localauth')),
    ('gpu', 'GPU (AGX / IOGPU / Metal)',
     dict(kext=r'AGX|IOGPU|IOAccelerator|RTBuddy|AGXFirmware|IOReportFamily|corecapture|CoreCapture',
          daemon=r'backboardd|SpringBoard|mediaserverd|MTLCompilerService|gpus|metal|MTLReplay|gputoolsd|ReportCrash|CoreCaptureDaemon|assetsd|ANE|gpuprocessd|apple\.GPU|cameracaptured',
          lib=r'^Metal$|MetalTools|IOGPU|IOAccelerator|GPUWrangler|MTLCompiler|AGXMetal|libAGX|GPUToolsCapture|QuartzCore|GPUTools|MetalKit|MetalPerformanceShaders|OpenGLES|GLEngine|GPURawCounter|GPUTools|MPS|libGPU|libMTL|MetalFX',
          name=r'AGX|IOGPU|IOAccelerator|IOAcceleratorES|IOAccelSharedUserClient|AGXAccelerator|Metal|GPU|gpu|IOAccel|IOGraphics|AGXDevice|AGXShared|AGXCommandQueue|AGXSharedUserClient',
          ent=r'iogpu|ioaccel|metal|agx|gpu|opengl|private\.gpu|ioaccelerator|iosurface|display|compute')),
    ('cpu', 'CPU / SoC platform (cores, interrupt, timers, PE)',
     dict(kext=r'AppleARMPlatform|AppleInterruptController|AppleT8015$|AppleA7IOP|IOCPU|AppleARMPE|GPIOICController|AppleS5L8920X|AppleS5L8960XNCO|AppleT8015SmartIO|AppleSamsung|S8000|AppleS5L8940XI2C',
          daemon=r'launchd$|kernel|powerd|thermalmonitord|watchdogd|perfdata|ktrace|symptomsd|diagnosticd|log|syslogd|logd',
          lib=r'^$', name=r'AppleARMPE|AppleARMIODevice|IOCPU|IOPlatformExpert|AppleInterruptController|IOService|AppleARM|AppleT8015|cpu|CPU|IOPlatformDevice|IOPlatformSerialNumber|AppleA7IOP|AppleS5L',
          ent=r'cpu|kernel\.|ktrace|proc_|perf|processor|task_policy|process-info|iokit\.')),
    ('storage', 'Storage (NAND/NVMe, ANS, Effaceable)',
     dict(kext=r'NVMe|Storage|ANS|Effaceable|AppleNANDConfigAccess|APFS|apfs|hfs|SART|DART|AppleDiskImages',
          daemon=r'apfs_iosd|storagekitd|NANDTaskScheduler|diskarbitrationd|hangreporter|fsck|syslogd|fseventsd|cryptexd|AppleNVMe|diskimagescontroller|MobileStorage',
          lib=r'APFS|DiskArbitration|NANDTaskScheduler|MediaKit|StorageKit|IOKit$|libpartition|FSKit|libfskit',
          name=r'AppleANS3NVMeController|AppleEmbeddedNVMeController|AppleAPFS|IOMedia|IOBlockStorage|AppleEffaceable|AppleNANDConfigAccess|NVMe|ANS|IONVMe|AppleAPFSContainer|AppleAPFSVolume|IOStorage|IOApplePartitionScheme',
          ent=r'apfs|disk|storage|nand|filesystem|fsevent|effaceable|mount')),
    ('security', 'Security / crypto (SEP, AKS, AMFI, FairPlay, Image4)',
     dict(kext=r'SEP|AppleMobileFileIntegrity|AppleImage4|CoreTrust|FairPlay|AppleSSE|AppleS8000AES|AppleEffaceable|AppleMobileApNonce|Sandbox|sandbox|AppleKeyStore|IOCryptoAccelerator|corecrypto|AppleFirmwareKit|AppleSEPCredentialManager|IOTextEncryption',
          daemon=r'amfid|securityd|trustd|keybagd|mobilekeybag|ctkd|seserviced|akd|apsd|coreauthd|cryptexd|mobileactivationd|fairplayd|adprivacyd|trustd|nsurlsessiond|biometrickitd|SecurityAgent|cloudkeychainproxy|keychain|sandboxd|taskgated|AppleMobileFileIntegrity|aksd|CircleJoinRequested|passd|lockdownd|mobile_installation_proxy',
          lib=r'Security$|MobileKeyBag|AppleKeyStore|AppleMobileFileIntegrity|libMobileGestalt|CoreTrust|FairPlay|AppleFSCompression|CryptoKit|Image4|libcorecrypto|CoreCrypto|libamfi|libmis|MobileActivation|libcrypto|TrustedPeers|AuthKit|SecureBackup|MSUDataAccessor|AppleSEP|SecurityFoundation|CryptoTokenKit|libsandbox|SecKeyProxy|libaks|AppleCredentialManager|ProtectedCloudStorage|libaks|libCTKD|libSEP',
          name=r'AppleKeyStore|AppleMobileFileIntegrity|AppleCredentialManager|AppleSEP|AppleImage4|IOSEP|AppleMobileApNonce|AppleEffaceable|FairPlay|AppleSSE|AppleS8000AES|IOCryptoAccelerator|AppleFirmwareKit|sandbox|AppleMobileFileIntegrityUserClient|AppleKeyStoreUserClient|AppleSEPManager',
          ent=r'security|keystore|aks|amfi|mobilefileintegrity|trust|sandbox|cs\.|task_for_pid|get-task-allow|platform-application|private\.fairplay|keybag|private\.mobileactivation|private\.corecrypto|private\.applecredentialmanager|image4|private\.uikit|cryptex|nonce|sep')),
]


def q(sql, args=()):
    return con.execute(sql, args).fetchall()


out = []
w = out.append
w('# Evidence appendix (generated by tools/ios-re/gen_hwmap.py; heuristic regex selection, verify with `re.sh`)')
w('')
kexts = q('SELECT bundle_id, exe_size FROM kexts')
cls = collections.defaultdict(set)
for b, c in q('SELECT bundle_id, class FROM kext_classes'):
    cls[b].add(c)
pers = collections.defaultdict(set)
for b, ic in q('SELECT bundle_id, ioclass FROM personalities'):
    if ic:
        pers[b].add(ic)
uclasses = collections.defaultdict(set)
for b, uc in q("SELECT bundle_id, userclient FROM personalities WHERE userclient IS NOT NULL"):
    uclasses[b].add(uc)
launchd = q('SELECT id,label,program FROM launchd')
ms = collections.defaultdict(list)
for lid, name in q('SELECT launchd,name FROM mach_services'):
    ms[lid].append(name)
all_ent = q('SELECT b.path, e.key FROM ents e JOIN binaries b ON b.id=e.bin')
names_rows = q("SELECT DISTINCT s FROM strs WHERE cat IN ('iokit-class','iokit-name?','userclient')")
refs = collections.defaultdict(set)
for path, s in q("SELECT path,s FROM v_strs WHERE cat IN ('iokit-class','iokit-name?','userclient')"):
    refs[s].add(path)
libs_rows = q('SELECT path, lib FROM v_libs')
binlib = collections.defaultdict(set)
for p, l in libs_rows:
    binlib[l.rsplit('/', 1)[-1]].add(p)

for key, title, pat in ITEMS:
    w('## %s' % title)
    w('')
    kp = re.compile(pat['kext'], re.I)
    ks = [(b, sz) for b, sz in kexts if kp.search(b) or any(kp.search(c) for c in cls[b] | pers[b])]
    w('**Kexts (%d)**: ' % len(ks) + '; '.join('%s [%s classes, %d personalities%s]' % (b.replace('com.apple.', ''), len(cls[b]), len(pers[b]), (', UC ' + ','.join(sorted(uclasses[b])[:3])) if uclasses[b] else '') for b, _ in ks[:40]))
    w('')
    dp = re.compile(pat['daemon'], re.I)
    ds = [(l, p, ms[i]) for i, l, p in launchd if p and (dp.search(p) or (l and dp.search(l)))]
    seen = set()
    rows = []
    for l, p, m in ds:
        if (l, p) in seen:
            continue
        seen.add((l, p))
        rows.append('%s (%s; %d mach services%s)' % (l, p.rsplit('/', 1)[-1], len(m), ': ' + ', '.join(m[:4]) if m else ''))
    w('**Launchd jobs (%d)**: ' % len(rows) + '; '.join(rows[:25]))
    w('')
    lp = re.compile(pat['lib'], re.I)
    ls = sorted((l, len(ps)) for l, ps in binlib.items() if lp.search(l) and pat['lib'] != '^$')
    w('**Libraries/frameworks by linkers (count of binaries linking)**: ' + ', '.join('%s (%d)' % x for x in sorted(ls, key=lambda x: -x[1])[:25]))
    w('')
    npat = re.compile(pat['name'])
    ns = [(s, len(p)) for s, p in refs.items() if npat.search(s)]
    w('**IOKit names/strings userland asks for (%d)**: ' % len(ns) + ', '.join('`%s` (%d)' % x for x in sorted(ns, key=lambda x: -x[1])[:40]))
    w('')
    ep = re.compile(pat['ent'], re.I)
    ec = collections.defaultdict(set)
    for p, k in all_ent:
        if ep.search(k):
            ec[k].add(p.rsplit('/', 1)[-1])
    w('**Entitlement keys (%d distinct)**: ' % len(ec) + '; '.join('%s -> %d (%s)' % (k, len(v), ','.join(sorted(v)[:4])) for k, v in sorted(ec.items(), key=lambda kv: -len(kv[1]))[:18]))
    w('')

open(R + '/reports/hwmap-evidence.md', 'w').write('\n'.join(out) + '\n')
print('ok', len(out))
