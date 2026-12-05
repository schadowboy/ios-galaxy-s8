# Hardware item #19: Bluetooth (BCM4361, HCI H4 over UART1)

Status 2026-11-29: stage-0 loader probe WRITTEN, compile-checked only (loader flags, -Werror, 0 ABS64 relocations, with and
without -DBT_HAVE_HCD). NOT run on hardware, NOT reviewed by a second person. Nothing in loader.c / build.sh was edited.

## 1. Facts (all [E] from Samsung ref/s8kernel-tgp-p unless marked)
- UART1 `uart@10830000`, SPI 389, FIFO 256, `samsung,separate-uart-clk`, clocks GATE_UART_BT + UART_BT, pins gpa4-1..4
  function 2 (RXD, TXD, CTS, RTS; order [I] from Linux uart pin convention), pinctrl bank gpa4 is in the ALIVE controller
  0x164B0000 + 0xA0 (pinctrl-exynos.c banks0).
- BT_EN (BT_REG_ON) gpj1-7, BT_WAKE gpj1-4 (both outputs, function 1), BT_HOST_WAKE gpa2-3 (input, 0xF = EINT).
  gpj1 is in the FSYS1 controller 0x11430000 +0 - the same bank Wi-Fi uses for WLAN_EN gpj1-3 / PERST gpj1-2. BT and Wi-Fi are
  two separate enable pins of one chip; the shared rails (VBAT/VDDIO) and the 32.768 kHz LPO clock are NOT enabled by the probe
  and are assumed to be what wifi_bringup already leaves on (the Wi-Fi firmware boots there, so they are). [I]
- Clocks (cmucal-sfr.c): PERIC1 CMU 0x10800000: UART_BT user mux PLL_CON0 +0x180 (SEL bit4, BUSY bit7), GOUT EXT_UCLK +0x207c,
  GOUT PCLK +0x2080 (CG_VAL bit21, MANUAL bit20, auto-gating bit28). With SEL = 0 the UART input is OSC 26 MHz, so the maximum
  usable baud rate is 1.625 M and 115200 / 460800 are reachable with UBRDIV/UFRACVAL; Linux runs 3 Mbaud from a faster CMU
  clock (CLKCMU_PERIC1_UART_BT mux 0x10c8 / div 0x18d0 in the top CMU, not touched by the probe).
- HCD files (local only, C:\github\ios-s8\firmware\samsung\bt\bcm4361B0_murata.hcd 134535 B, _semco.hcd 134635 B): records are
  `op_lo op_hi len data...` with no H4 byte; the first record is 0xfc4c Write_RAM (`4c fc 46 00 ...`). Which of the two files is
  right depends on the module (murata vs semco; the Wi-Fi nvram/CIS of the phone says which) - try murata first, a wrong one
  still boots usually but is a guess [G].

## 2. What the probe does (tools/bt-probe/bt_probe.c, entry `int bt_probe(kv, out, flush, stage)`)
btprobe=1: open clock gates, mux pins, BT_EN low 50 ms then high + BT_WAKE high, 150 ms settle, UART 115200 8N1 polled, FIFOs
off, no flow control; HCI_Reset (`01 03 0c 00`), expects `04 0e 04 01 03 0c 00`; one retry after 500 ms.
btprobe=2: + Read_Local_Version (prints manufacturer, expect 15 = Broadcom, lmp subversion), Read_BD_ADDR (printed raw: do not
commit the log line), then repeats HCI_Reset with RTS/CTS auto flow control on (falls back to none if no answer).
btprobe=3 (needs -DBT_HAVE_HCD): Download_Minidriver 0xfc2e, all records of the .hcd up to 0xfc4e Launch_RAM (each must give
Command Complete status 0), 250 ms restart wait, HCI_Reset, Read_Local_Version again.
btprobe=4: + Update_UART_Baud_Rate 0xfc18 to 460800, host baud changed after the Command Complete, HCI_Reset at the new baud.
All paths end by driving BT_EN/BT_WAKE low again (XNU powers it itself later).
Safety: every wait is bounded by cntpct (tx 50 ms, rx per-byte timeout, 64-packet cap, FIFO flush cap 4096); the only MMIO
touched are CMU PERIC1 (always readable), the two always-powered pin controllers, and the UART AFTER its two gates were opened.
It never touches PMU, PCIe, or any PHY.
Main unverified points (any can make step 1 time out; the log prints enough to bisect): (a) UCON clock select bits [11:10]
(`BT_UCON_CLKSEL`, default 3 = separate UART clock; try 0x400/0x800/0 via -D), (b) whether SEL=0 really means OSC for this
UART mux (the touch probe comment says so for USI13), (c) gpa4 pin order, (d) the BT_REG_ON low pulse length, (e) LPO clock.
If `BT: GPJ1CON` shows bits 19:16 / 31:28 = 1 but HOST_WAKE/rx never reacts, suspect (e) first.

## 3. Hook-in for the loader (NOT applied; loader.c is untouched)
Placement: directly after the `wifiprobe=` block (loader.c ~line 573), because Wi-Fi bring-up leaves rails on. Do not run
btprobe together with wifiprobe>=3 in the first test (both use gpj1; the probe does read-modify-write so it is safe, but one
variable at a time).
```c
	/* btprobe=N: BCM4361 Bluetooth stage-0 probe (tools/bt-probe/bt_probe.c; default off) */
	{
		extern int bt_probe(void (*)(const char *, uint64_t), void (*)(const char *), void (*)(void), unsigned);
		for (int i = 0; i + 8 < BOOT_LINE_LENGTH && p->cmdline[i]; i++) {
			const char *k = "btprobe=";
			int m = 0;
			while (k[m] && p->cmdline[i + m] == k[m])
				m++;
			if (k[m] || (i && p->cmdline[i - 1] != ' '))
				continue;
			char d = p->cmdline[i + 8];
			if (d >= '1' && d <= '4')
				bt_probe(kv, out, gpu0_flush, (unsigned)(d - '0'));
			break;
		}
	}
```
Build (shim/dreamlte/build.sh, same pattern as the other probes; copy or reference the file):
`$CC $CFLAGS -I. -c ../../tools/bt-probe/bt_probe.c -o out/bt_probe.o` and add `out/bt_probe.o` to `objs=`. Stage 3/4 additionally
`-DBT_HAVE_HCD` and a blob file like wifi_fw.S, e.g. `bt_fw.S` (never commit the .hcd):
```
	.section .rodata
	.balign 4
	.global bt_hcd
	.global bt_hcd_end
bt_hcd:
	.incbin "fw/bt.hcd"
bt_hcd_end:
```
with `fw/bt.hcd` = a local copy of bcm4361B0_murata.hcd (fw/ is the loader's git-ignored blob dir used for wifi_fw.bin), assembled by
`$CC $CFLAGS -I. -c bt_fw.S -o out/bt_fw.o` and added to `objs=`. Mind the 16 MiB payload limit (+134 KB).
Test order: btprobe=1 alone; read the `BT:` lines in the log. Expected good result: `HCI_Reset status = 0`.

## 4. Kernel / XNU plan (short; [I] unless noted, from connectivity-plan.md section 2 and ios-hw-map.md)
bluetoothd/BlueTool talk to a tty `/dev/uart.bluetooth` + `/dev/cu.bluetooth` [E], published by the iOS serial stack from ADT
`/arm-io/uart1` + child `bluetooth` (compatible `bluetooth,n88`) matched by `AppleBluetooth` (BTReset). No IOBluetooth user
client is needed. Our ADT has no uart1/bluetooth node and AppleSamsungSerial needs closed IOSerialFamily, so:
1. Patch 0225: add ADT nodes `uart1` (reg 0x10830000, interrupt 389, clocks) and `uart1/bluetooth` with the GPIO props (BT_EN, BT_WAKE,
   HOST_WAKE) in the loader's ADT builder (or the KernelConfigTables stand-in path).
2. Patch 0226: built-in Exynos UART tty driver in the kernel (IOSerialFamily-free: a small IOService publishing a BSD tty via
   `devfs`/`IOSerialBSDClient`-equivalent, polled/IRQ, baud via termios incl. 460800/3 Mbaud once the CMU divider is set,
   RTS/CTS AFC), plus the `bluetooth` provider that powers BT_EN and asserts BT_WAKE.
3. Firmware: BlueTool has no BCM4361 entry [E] and only downloads known chips. Cheapest route: our own early-init in the kernel (or
   the loader, stage 3 above) loads the Samsung .hcd so the chip is already running patched firmware, then BlueTool is left to
   deal with an unknown chip (needs a binary patch of its chip table or a tiny shim daemon answering the init) - decide only
   after btprobe=3 works. No Apple userland modification before the logo; test scaffolding only, removable (memory rule).
4. Patches 0227-0229 reserved (host-wake interrupt, LPM/sleep, baud-rate upgrade).
Verified so far: only that bt_probe.c compiles with the loader flags. Nothing about the hardware behaviour is verified.

## 2026-11-30 RESULTS ON THE PHONE (gl77, gl78b; logs loader-gl76/77/78b.txt)
- gl76 (btprobe=2): chip silent (no byte). CAUSE: the probe left the UART's RTS inactive (UMCON 0). A BCM chip powers up with its own flow
  control on and stays silent until it sees our RTS asserted. Fix: UMCON bit0 = 1 in every case (committed). gl77: HCI_Reset answered at once,
  Read_Local_Version: HCI version 8 (BT 5.0), manufacturer 15 (Broadcom), lmp subversion 0x411a, BD_ADDR = aa:aa:aa:aa:aa:aa (ROM default,
  the real one comes from the patch/NVRAM), HCI_Reset with RTS/CTS auto flow control also answered.
- gl78b (btprobe=3): Samsung SEMCO patch RAM (bcm4361B0_semco.hcd, 134635 B, local firmware, never committed) = 551 records, ALL status 0,
  Launch_RAM, restart, HCI_Reset and Read_Local_Version answered afterwards. So stages 1-3 are proven; stage 4 (460800 baud) not run.
- Loader changes this needed: bt_fw.S (the .hcd in .data), build.sh -DBT_HAVE_HCD, start.S ADRP+ADD for the end-of-image symbols (the image
  passed 1 MiB, ADR range), btprobe accepts 1-4. Run it only with fw/bt_fw.hcd present in the loader tree.
- NEXT (kernel side, section 4 above): ADT nodes uart1 + uart1/bluetooth (BT_EN/BT_WAKE/HOST_WAKE), a built-in Exynos UART tty driver
  publishing /dev/uart.bluetooth, the BT_EN/BT_WAKE provider, and firmware load before BlueTool sees the chip (the loader can leave the chip
  patched). The iOS side has not been looked at on the phone yet (BlueTool/bluetoothd chip table for an unknown chip).

## 2026-11-30 later: the kernel tty works (gl79, gl80; patches 0216, 0217; loader btprobe=5)
- 0216: bsd/dev/a5xelte_touch.c now also contains a BSD tty driver for UART1 (0x10830000, polled RX thread every 2 ms): /dev/uart.bluetooth (minor 0)
  and /dev/cu.bluetooth (minor 1), cdevsw major assigned dynamically (19 in the runs), created 6 s after boot with boot-arg s8bt=1; s8bt=2 logs the
  first 64 bytes each way; s8bt=3 (0217) runs a self-test. Loader btprobe=5 downloads the patch RAM and leaves the chip powered, UART 115200, RTS asserted.
- gl80 self-test PASS: the kernel (as its own client) open()ed the device, write()ed 01 03 0c 00 (HCI_Reset), read() 04 0e 04 01 03 0c 00, close()d.
  Param (termios) path ran too: 115200, cflag CS8|CREAD|CLOCAL.
- iOS side: NO Bluetooth job (bluetoothd, BlueTool, BTServer.*) is in launchd's cache (/System/Library/xpc/launchd.plist, 243 jobs), although the
  plists exist in /System/Library/LaunchDaemons (bluetoothd RunAtLoad). So no iOS process has opened the device yet. Adding them to the cache is a
  root edit (tools/job-add.py is the pattern) - waiting for the user's decision (it enables Apple's own daemons, no binary change).
- Limits: polled RX; 460800 baud and up (BlueTool upgrades to 3 Mbaud on real devices) need the UART interrupt (SPI 389) and a faster UART clock.

## 2026-12-03: Apple's Bluetooth jobs restored to launchd's cache (user approved) and first boot (bt1)
- tools/root-bt-jobs.sh (mode add/remove): 243 -> 251 cache jobs (bluetoothd, BlueTool, BTServer.le/avrcp/map/pbap, bluetoothuserd, bluetoothuiservice),
  taken verbatim from /System/Library/LaunchDaemons (_PanicOnCrash renamed like every job of this port). The phone's root is now v52
  (base /root/work/ios16-phone-v52.img, images/ios16-root-v52.json); backup of the old cache: images/launchd-before-v52.plist.
- bt1 (kernel with 0251, loader btprobe=5, s8bt=2): iOS starts bluetoothd (12 execs in 180 s, bluetoothuserd once): it keeps exiting (no signal
  crash logged), BlueTool is not started, nothing is read or written on /dev/uart.bluetooth. Next: why it exits: kernel trace of exit status and of the
  files / IOKit services bluetoothd looks for (it may need the ADT uart1/bluetooth nodes or an IOKit service instead of just the tty).
- Gotcha for root edits: run the manifest only after the loop device has finished writing back (sync + wait), else chunk 0 is hashed stale (the flash
  script refused it). "fsck -n" says "Volume header needs minor repair" on the known good base too; trust the repair pass's "appears to be OK".

## Battery #15 (patch 0251, bt1): real gauge values reach iOS: 25.5 C, full 2881 mAh / design 2967 mAh, time to empty 1077 min, cycles register 0.79
(published as 0); one failed sample right at the end of the run, before the reset.

## bt3 trace (0252: s8nctrace=2 sweetiolog=bluetoothd): why bluetoothd exits
- It asks IOKit for IONameMatch "marconi-bt" and "bluetooth", both "none", and exits with status 0 (14 lives in 180 s). The boot argument line is cut at
  ~608 characters: put trace switches early.
- 0253: iokit/Kernel/arm/S8Bluetooth.cpp publishes a service named "bluetooth" (compatible bluetooth,n88) when the UART tty is set up; it only logs user
  client and property requests. Next: trace what bluetoothd does with it.
- bt4 (0253): bluetoothd now finds "bluetooth" and still exits 0 right after. Its startup (decompile usr_sbin_bluetoothd, entry @1000266bc,
  FUN_100027920): reads CFData "local-mac-address" from the entry (IORegistryEntrySearchCFProperty, IODeviceTree); all zero -> errx(0, "No bluetooth on
  this device"). Then: /dev/cu.bluetooth or /dev/uart.bluetooth must exist. 0254 adds a locally administered stand-in address (02:53:38:42:54:01).
- bt5 (0254): the address check passes (first life exit 0, 13 later lives exit 1). The daemon now looks up /dev/cu.bluetooth, opens AppleKeyStore, reads
  IODeviceTree:/product, opens its LE device databases, then exits 1 without ever opening the serial port. Which of its exit paths: unknown. 0255 logs what
  the daemon writes to stdout/stderr (S8ERR lines, s8nctrace=2).
- bt6 (0255): stderr shows no message for the exit-1 lives (the printed lines are only the address check, "Got local-mac-address"). So it is not an errx;
  the daemon logs the reason to os_log only. 0256 prints the user call chain at such an exit (S8EXITBT).
- bt7 (0256): the exit-1 chain is entry+0x5cc -> FUN_100429030 -> ... -> FUN_100599048+0x39c -> FUN_100487df8 (error handler, exit 1). The step before it
  (FUN_100594fac) reads the local identity keys from the keychain, creates missing ones and stores them. Right before each of the exits the kernel log has
  "SWEET AKS: securityd sel 10 ... 2/32 out 1/40 -> 0xe00002c7": aks_wrap_key unsupported in the AppleKeyStore stand-in, so no keychain item can be saved
  (system-wide, not only Bluetooth).
- 0257: selectors 10/11 implemented (RFC 3394, host test 39 checks including the RFC 4.6 vector). The wrapping key is a constant in the kernel: keychain
  contents are not protected on this port.
- bt8 (0257) VERIFIED on the phone: securityd wrap (sel 10) and unwrap (sel 11) return 0, and bluetoothd stays up: "com.apple.server.bluetooth: Server
  attached, going into msg loop." (one earlier life exits 0 before the registry entry is published). It starts BlueTool, which exits 1 five times with
  "Device not open yet, use 'device' to open it." Nothing opens /dev/uart.bluetooth yet. iOS may now hold keychain items wrapped with the constant key;
  an older kernel (gl73) cannot unwrap them (it could not wrap or unwrap anything before either).
- bt9 (sweetiolog=BlueTool): BlueTool looks up "marconi-bt" (none), "bluetooth" (found), IODeviceTree:/product, and waits on IOProviderClass
  AppleOLYHAL (5 lookups per run, never found), then exits. Next: decompile BlueTool.
- BlueTool decompiled (usr_sbin_BlueTool). Daemon mode (-R) runs: "device -D", "hci reset", "bcm -s ...", "quit".
  * Transport = CFData "transport-encoding" of the "marconi-bt" else "bluetooth" entry. bluetoothd's switch names the values: 0 USB, 1 H4, 2 H4DS,
    3 H4BC, 4 H5, 5 BCSP, 6 APPLEBT, 7 PCIE. Without the property BlueTool took the PCIe path (waits on AppleOLYHAL, opens nothing, "Device not open yet").
  * H4/UART path: "device -D" opens a PF_SYSTEM stream socket to the kernel control "com.apple.uart.bluetooth" (env BT_UART overrides the name), not a
    tty; line settings are TIOCGETA/TIOCSETA as SYSPROTO_CONTROL socket options (72-byte termios, c_cflag 0x38b00, 115200 by default);
    "device -D -S" takes the speed from "transport-speed" (must be >= 115712 >> 9 test, else 2400000).
- 0258: that kernel control (one client, polled UART, bytes go to it instead of the tty while connected) and transport-encoding=1, transport-speed=115200.
- bt10 (0258): control registered, "transport-encoding" present in the built kernel, but no connect; BlueTool still "Device not open yet" and then its
  watchdog ("BT BlueTool Stuck", FUN_100043430, _exit(1)) ends it. 0259 traces socket / CTLIOCGINFO / connect by the Bluetooth tools (S8CTL).
- bt11 (0259): no S8CTL line at all: BlueTool never creates a PF_SYSTEM control socket. The earlier "device -D then hci reset" reading rested on one
  stack frame and is wrong: frame 1 is the watchdog exit (FUN_100043430 "BT BlueTool Stuck", 30 s). BlueTool serves XPC requests (RunBuiltinScript
  boot/init/deepsleep, RunCommand). Order in the log: reads marconi-bt/bluetooth, "Device not open yet", then 5x waits on AppleOLYHAL, watchdog.
  0260 prints BlueTool's call chain at the "Device not open" message.
- bt12 (0260): chain at "Device not open": XPC RunBuiltinScript (FUN_100041e28) -> script runner FUN_100015fa4 -> chip identification FUN_100040e98 (HCI
  read, no device yet: harmless, gives "ALL") -> next FUN_1000401a8 asks MGCopyAnswer(WifiVendor). libMobileGestalt reads CFString "vendor-id" from a
  service of class AppleOLYHAL and waits for it 5 times; BlueTool's 30 s watchdog fires first.
- 0261: kernel publishes AppleOLYHAL with vendor-id "Semco" (BlueTool's names: Murata/V=m, USI/V=u, Mitsumi/V=i, Semco/V=s, TDK/V=t, Taiyo/V=y).
- bt13 (0261): AppleOLYHAL found, BlueTool is no longer killed by its watchdog (one life), but still "Device not open"; bluetoothd then exits 1.
- BlueTool's firmware list (FUN_100014af8, 221 entries): key = product hash + chip + vendor. iPhone-class BCM4357B1 entries exist only for MUR / USI, so
  vendor "Semco" (-> "SMC") matched nothing. The boot function (e.g. FUN_100029c00) runs: device -D, wake on, power off, power on, hci reset,
  bcm -b 1500000, bcm -W, device -s 115200, bcm -B/-A/-N/-Q/-x/-s, quit.
- 0262: vendor-id "Murata"; the serial control reassembles H4 commands, logs them (S8HCI) and answers baud change (fc18) and patch download
  (fc2e/fc4c/fc4e) itself; the line stays at 115200 whatever iOS asks for.
- bt14 (0262): iOS talks to the chip. BlueTool connects the kernel control; HCI Reset and Read Local Version are answered by the BCM4361
  (04 0e 0c 01 01 10 00 09 71 01 09 0f 00 1a 41: HCI 9, manufacturer 0x000f, LMP subversion 0x411a). fc18 / fc2e answered by the kernel. Then
  "bcm -W returned -1": the firmware for -W is looked up by chip name (from the subversion; 0x411a -> "BCM", no entry) -> nothing to download.
- 0263: the kernel reports subversion 0x420e (BCM4357B1) in that one answer; the download records (fc4c) are answered by the kernel and counted.
- bt15 (0263): BlueTool's whole boot script runs. 835 patch records kept from the chip; Write BD_ADDR (fc01), Write Local Name (0c13), fd98 and
  fc27 (sleep mode) all answered with status 0 by the BCM4361. Then bluetoothd aborts, "Bluetooth fatal error - crashing { reason=1201 }": its
  serial driver (POSIX, FUN_100066bdc) connects "com.apple.uart.sk.bluetooth" and drives it as a Skywalk channel (setsockopt
  IOAOSSKYSETCHANNELSPEC 0x800c5414, 12 bytes; getsockopt IOAOSSKYGETCHANNELUUID 0x40105412, 16 bytes; then os_channel). Transport H4 comes
  from our transport-encoding; the classic control is used only with BT_HCI_TRANSPORT="H4:POSIX:com.apple.uart.bluetooth,115200".
- Skywalk is compiled into this kernel, so the proper stand-in (sk control + a nexus the daemon opens) is possible. 0264 is a temporary,
  boot-arg gated (s8btposix=1) test aid that sets that variable for bluetoothd, only to see what comes after the port is open.
- bt16 (0264, s8btposix=1): bluetoothd opens com.apple.uart.bluetooth and initialises the whole stack on the BCM4361, no crash until the 180 s reset:
  ~78 commands, all answered with status 0 except fd4e twice (status 01, unknown command). Read BD_ADDR returns the stand-in address written by
  BlueTool. Ends with LE Set Scan Parameters (passive) + LE Set Scan Enable, both status 0. NO LE advertising report was seen afterwards: radio
  reception unproven.
- Next: the proper port stand-in (kernel control com.apple.uart.sk.bluetooth + a Skywalk nexus: setsockopt 0x800c5414 {slot 1024, tx 63, rx 63},
  getsockopt 0x40105412 returns the nexus instance uuid, then os_channel_create(uuid, port 0), kqueue on the channel fd).
- 0265: Skywalk form of the port (tools/bt-probe/s8_bt_skywalk.c): control com.apple.uart.sk.bluetooth + a kernel pipe nexus (anonymous, 64 slots,
  2 KiB buffers; slots filled to 1024) wired to the same HCI code as the classic control. The 0264 test aid is removed again. Not yet run.
- bt17 (0265) PASS on the phone: bluetoothd connects com.apple.uart.sk.bluetooth (spec 1024 / 63 / 63), opens the nexus channel and initialises the
  chip through it: 79 commands, 79 replies, only fd4e (twice) fails with status 01 (unknown command). It enables / disables / re-enables LE passive
  scan. No crash or panic until the 180 s reset. This is without the 0264 test aid.
  Open: (a) NO advertising report or other event was ever received, so radio reception is unproven (suspects: iPhone RF / coexistence tables sent
  by fd98 / fce2 / fce9; WLAN side of the combo chip); (b) TIOCGETA / TIOCSETA arrive on the sk control too and return ENOPROTOOPT (harmless so far);
  (c) not tested together with Wi-Fi (s8wifi) in one boot; (d) line stays at 115200 baud, polled.
- both1 (kernel out-v265, Wi-Fi s8wifi=6 + Bluetooth s8bt=2 in one boot): both work together: en0 gets its address and passes ~2000 frames each way
  in 110 s (rx drops ~15 %, the known queue limit), bluetoothd runs its Skywalk channel, no panic.
- btl1 (loader btprobe=6, listens with only Samsung's patch RAM): LE scan 8 s -> 141 advertising report events. The radio, antenna path and patch
  receive. The silence in bt16 / bt17 therefore comes from what happens after: iOS's own commands (vendor tables) or the way the kernel serves them.
  (Classic inquiry: Inquiry_Complete only, no results; nothing nearby may have been discoverable.)
- btk1 / btk2 (boot-arg s8hcikeep): keeping fce9 / fce2 with a plain reply makes bluetoothd exit (they return data); keeping fd98 + fc27 alone
  does not restore reception (scan on for many seconds, no advertising event). 0272 adds a kernel radio test before iOS and after its setup.
- btt1 (0272, s8bttest=1): the kernel's radio test heard 83 LE meta events in 8 s before iOS opened the port and 0 after iOS's setup and scan.
  Kernel and hardware receive; the state iOS leaves the chip in does not.
- full1 (0275/0276, s8btfull=1 s8logenv=bluetoothd,BlueTool,wifid): complete HCI capture and iOS's own logs. BlueTool reports no calibration
  data, sends a 210-byte regulatory power table (fd98) and sleep mode (fc27); bluetoothd then sends Apple vendor commands (fce9, fce2, fd47,
  fd48, fd4e, fd1b).
- rpl1 / rpl2 (loader btprobe=7: replay of the 87 commands iOS sends, listening after each; rpl1 lost its results to the patch download's log
  lines): CAUSE FOUND. Exactly one command ends reception: fce9 with the 14-byte parameters 05 00 00 00 00 00 00 00 02 04 00 00 00 00
  (steps 69 and 82). Advertising reports stop completely (also with a longer second look) and return after an HCI_Reset. The other 85 commands
  leave reception intact. Fix (0277): the kernel answers fce9 05 00 itself with the chip's reply (04 0e 06 01 e9 fc 00 05 00). Not yet verified
  inside iOS.
- full2 (kernel 1693908 with 0277, iOS boot with full logs): VERIFIED IN THE LOG inside iOS. The filter command was held back 3 times; advertising
  reports reach bluetoothd during its own scans ("Scanning stopped successfully. 7 Advertising Events, 0 dropped pkts"), it looks up 12 distinct
  device addresses, no panic. Not yet seen: the Settings Bluetooth page, classic inquiry, pairing, connecting.
- Settings hid its Bluetooth row: libMobileGestalt's "bluetooth" capability needs six non-zero bytes in IODeviceTree:/chosen
  mac-address-bluetooth0, else local-mac-address of a "bluetooth" service. The device tree now carries the former (image side, no kernel change);
  not yet seen on the phone (hand3: touch was dead).
- hand3, touch dead: the touch controller reported 32 or more queued events (screen touched during boot); the driver skipped the read but still
  walked past its 32-entry buffer, parsed stack memory as contacts and left one down for good. Fixed in 0285 (compile-checked, not built).
- hand2: after the Wi-Fi password prompt opened, Settings' main thread logged nothing more and ignored taps; cause unknown (stack sampling is set
  up in the hand3 image).
- btv295 (2026-12-05, kernel out-v295, unattended 180 s, s8btfull=1, logs of bluetoothd and BlueTool): re-verified inside iOS on the current kernel.
  Both ports published, bluetoothd drives the chip (HCI log), its scans report advertising events (several per scan), no bluetoothd or BlueTool
  crash, no "Bluetooth fatal", no panic. Still not seen: the Settings Bluetooth page used by hand, classic inquiry, pairing, connecting.
- btv295 also shows Bluetooth being switched off from the Settings app (session com.apple.Preferences, "turning power off") about two minutes in,
  i.e. the phone was used by hand during that boot. The setting persists: j296a / j296b start with Bluetooth off (power state 0, no scans).
  This is not a difference between the kernels. It also shows the Settings switch reaching bluetoothd.
