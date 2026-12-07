# Hardware item #4: idle power (deep idle / C2), status 2026-11-29

Today the cores only run WFI. Plan source: C:\github\ios-s8\analysis\deep-idle-plan.md.

## What exists

1. `shim/dreamlte/s8x_04_idleprobe.c` (NEW, loader side). Checked: compiles with `aarch64-linux-gnu-gcc -c -O2 -ffreestanding -Wall` and gives no warnings. NOT linked into the loader, NOT run on hardware.
   - `idle_probe(kv, out, flush, mode, mpidr)`. Mode 1 runs CPU_SUSPEND(power_state 0, standby). Mode 2 runs that, then CPU_SUSPEND(0x00010000, core power-down) with entry = `idle_resume`.
   - The boot core starts the target with PSCI CPU_ON at `idle_entry`. The target core issues the suspend itself. Each rc and stage goes into one cache line (`idle_blk`); the boot core invalidates that line and polls it, with timeouts of 200/500 ms.
   - `idle_resume` is the physical, position-independent warm-boot stub. It stores marker 0x52 and the x0 context id, then parks in WFE.
   - Safety:
     - It refuses if the target is the boot core.
     - It does no PMU access, so it never touches INFORM0-15 / PMU+0x800..0x83c.
     - An error rc is stored and the core parks.
     - A secondary that never returns stays parked, and the boot core continues.
   - Known limit: standby (mode 1) has no wake source routed. A 500 ms timeout ("standby did not return") is therefore an expected, valid result: it shows EL3 accepted the call and the core is sitting in WFI. If that happens, mode 2 is not reached. To test power-down anyway, a future variant should skip the standby step or send an SGI.
   - Do not combine it with `s8bigboot=1`/`mngsexp` in the same boot, because those use secondaries.

2. Hook-in for loader.c (not applied; place it after the mngsexp block, e.g. after `mngs_exp_restore`). Also add `s8x_04_idleprobe.c` to the loader's source list in the Makefile.
```c
void idle_probe(void (*kv)(const char *, uint64_t), void (*out)(const char *), void (*flush)(void),
		unsigned mode, uint64_t mpidr);
...
	{
		unsigned ip = 0;
		for (int i = 0; i + 11 < BOOT_LINE_LENGTH && p->cmdline[i]; i++) {
			const char *k = "idleprobe=";
			int m = 0;
			while (k[m] && p->cmdline[i + m] == k[m])
				m++;
			if (k[m] || (i && p->cmdline[i - 1] != ' '))
				continue;
			char c = p->cmdline[i + 10];
			ip = (c == '1') ? 1 : (c == '2') ? 2 : 0;
			break;
		}
		if (ip) {
			idle_probe(kv, out, gpu0_flush, ip, 0x101);	/* A53 core 1, never the boot core */
			gpu0_flush();
		}
	}
```
   Check before the first run: is MPIDR 0x101 actually a free A53 secondary in this boot? The big-cores work shows the boot core is in the A53 cluster (Aff1=1). The probe logs `IDLE: boot mpidr` and refuses if the target is the boot core.

## MCT wake source: design (no patch written, deadline)

Evidence comes from ref/s8kernel-tgp-p:
- drivers/clocksource/exynos_mct.c
- exynos8895.dtsi:603-631

Hardware facts:
- MCT is at 0x10040000 (size 0x800), with clocks OSCCLK + GATE_MCT. The DT marks it `use-clockevent-only`.
- The global counter G_CNT_L is at +0x100, G_TCON at +0x240 and G_INT_ENB at +0x248.
- The local timer n block is at +0x300 + 0x100*n. Its registers are:
  - TCNTB +0x00
  - ICNTB +0x08
  - ICNTO +0x0C
  - TCON +0x20 (bit0 TIMER_START, bit1 INT_START, bit2 INTERVAL_MODE)
  - INT_CSTAT +0x30 (write 1 to clear)
  - INT_ENB +0x34
  - WSTAT +0x40 (bit0 TCNTB, bit1 ICNTB, bit3 TCON write done; write 1 to clear)
- Interrupt map: MCT irq 0-3 are the global comparators (GIC SPI 455-458). Local timer n uses irq 4+n = **GIC SPI 459+n** (cpu 0..7).

Programming, per exynos_mct.c set_next_event/stop:
1. Stop: clear TCON bits 0-2.
2. Write ICNTB = cycles | (1<<31) (manual update).
3. Write INT_ENB = 1.
4. Write TCON |= INT_START | TIMER_START.
5. Wait for WSTAT after each write, then clear it.

The ISR writes INT_CSTAT = 1. The OSCCLK is 26 MHz, but the local tick divider (TCNTB) must be confirmed from exynos_mct.c before computing cycles.

XNU patch plan (0185-0189, all default off behind `s8mct=1`):
- 0185 `s8_mct.c`:
  - map 0x10040000;
  - start the global timer (G_TCON bit8) only if it is not already running;
  - for each cpu (cpu_number -> local timer index), provide arm/stop helpers;
  - route SPI 459+n to that core in the GIC (GICD_IROUTER / ITARGETSR) and enable it;
  - give the handler a clear-only body.
- 0186: hook into the platform idle path. Before a deep idle, arm the MCT local timer with the deadline of the next CNTP event. On wake, stop it and re-arm CNTP. Plain WFI is unchanged.
- 0187+: only after the loader probe shows a working resume. Add the CPU_SUSPEND path with a per-core context save and an XNU resume stub, as listed in deep-idle-plan.md section 3.

## Verified / not verified
- Verified: the probe C file compiles for aarch64 (freestanding, -Wall clean); I reviewed it by hand.
- NOT verified:
  - the loader link/build with the hook;
  - any hardware behaviour;
  - the PSCI power_state encoding 0x10000 on this EL3;
  - whether MPIDR 0x101 is free;
  - the MCT tick divider;
  - the MCT patch, which is not written (no 0185-0189 files exist).

## Update 22:42: what was added after the design

- **`xnu/patches/0185-s8-mct-wake-source.patch`** (new) adds two things:
  - `osfmk/kern/s8_mct.c`, plus its line in `osfmk/conf/files`.
  - Boot-arg `s8mct`:
    - 0/absent (default): nothing happens.
    - 1: log-only. It maps 0x10040000 and reads G_CNT_L twice, about 10 ms of mach_absolute_time apart, to derive the MCT counter rate. The MCT has no version register. It also reads G_CNT_U, G_TCON and G_INT_ENB, and the local timer 0-7 TCNTB/ICNTB/TCON/INT_ENB/CSTAT. It writes nothing.
    - 2: additionally enables `s8_mct_arm(n, cycles)` / `s8_mct_stop(n)`. Nothing calls these yet.
  - It runs via `STARTUP(EARLY_BOOT, STARTUP_RANK_LAST)`, so no existing XNU file needs a call site.
  - How it was checked: `osfmk/conf/files` is a base-tree file. I copied it read-only from /root/work/xnu-gpu (as root) into tmp\hw04\a, edited the copy, generated the diff with `diff -u` using labels, and ran `patch -p1 --dry-run` on a second copy: it applies cleanly.
  - NOT compiled: there are no XNU headers in my sandbox. Things to check at the first build: `STARTUP` usage and `<kern/startup.h>`; `kprintf` and `mach_absolute_time` declarations; and that `ml_io_map` is available at EARLY_BOOT.
- **0186/0187 are not written.** That is the idle-path hook (arm the MCT before a deep idle, stop it on wake, route SPI 459+n per core in the GIC) and CPU_SUSPEND. Both need existing files and the probe result first.
- **`shim/dreamlte/s8x_04_loader_hook.diff`** (new, not applied) adds the prototype after the first `#include`, and the `idleprobe=` parser plus call after `mngs_exp_restore`. Checked: `patch -p1 --dry-run` against a copy of the current loader.c applies cleanly. The Makefile still needs `s8x_04_idleprobe.c` added; that change is not in this diff.

## How to continue
1. Apply the hook plus the Makefile entry and build the loader.
2. Boot once with `idleprobe=1`, then with `idleprobe=2`, and read the `IDLE:` lines.
3. Then write 0185 from the design above, using mk-base.sh / chk-patch3.sh.

## 2026-12-06 evening: loader probe run on the phone (boot idle1c, kernel with 0308), result and change of plan

- The loader probe (idleprobe=1, target MPIDR 0x101, boot MPIDR 0x100) printed: `AFF_INFO before = 0xffffffff`, `CPU_ON rc = 0x0`, `secondary never entered stub`. [E: measured; the lines reached the kernel log through patch 0308's LOADER: dump of the loader's ramoops console zone.]
- Same as smp_probe.c v3-v6 found earlier: PSCI CPU_ON returns 0 on this firmware and never starts a core, and AFFINITY_INFO is NOT_SUPPORTED (-1). So the loader probe cannot reach a core; the idle result is neither positive nor negative. [E] for the three lines, [G] for the reading.
- New plan: patch 0309 issues PSCI_VERSION, PSCI_FEATURES(CPU_SUSPEND / CPU_OFF) and CPU_SUSPEND(power_state 0, standby) from the kernel on a core that is already running (boot-arg s8idleprobe=<cpu>, thread bound to that cpu, interrupts masked, wake = the next tick). Core power-down (0x10000) and its resume stub only after standby is seen to work.
- Also found: the Mac build silently skips a patch that does not apply ("Skipping patch ... already upstream, previously applied, or malformed"). 0308 was skipped once because its osfmk/conf/files context lacked the 0307 line. After each push, grep the build log for "Skipping patch" with the new patch numbers (waitbuild309.sh does this).

## 2026-12-06 night: kernel-side probe (patch 0309, boot ip1, cpu 7): PSCI is not available here

- From a running kernel core (cpu 7) the SMCs returned: PSCI_VERSION 0xffffffff, PSCI_FEATURES(CPU_SUSPEND) 0xffffffff, PSCI_FEATURES(CPU_OFF) 0xffffffff. [E: measured, log sweetlog-ip1.txt.] 0xffffffff is PSCI NOT_SUPPORTED (-1) as a 32 bit value; the loader probe saw the same for AFFINITY_INFO and CPU_ON never started a core. So EL3 on this phone does not answer the standard PSCI function ids (0x84000000 range) in the world the kernel runs in. [G: it may use other ids, or only answer Linux-style calls after the CPUMAP SMCs mngsexp=7 describes.]
- The five CPU_SUSPEND(standby) calls that follow printed nothing: the first one did not return within the 5 minutes of the boot (core 7 with interrupts masked), the rest of the system kept running. [E] for "no S8IDLE standby line", [G] for "the call hung that core".
- Consequence: CPU_SUSPEND-based deep idle is closed on this firmware as written. The remaining route is the PMU sequence the stock kernel uses itself (pmucal cpu_off, deep-idle-plan.md section 2), i.e. writing CPUn_CONFIGURATION / LOCAL_PWR_CFG ourselves with a resume entry through the PMU, which is a larger and riskier piece (cores can be lost until the next power cycle). Not started. Idle stays WFI-only (clock gated by the core on WFI).
- Do not rerun s8idleprobe: it can hang the probed core.

## 2026-12-07 reading: what the PMU route would be (no phone run, source only)

- Samsung's per-core power-off (samsung-src/drivers/soc/samsung/cal-if/exynos8895/pmucal_cpu_exynos8895.h): ONE write per core, `CLUSTERc_CPUn_CONFIGURATION` (PMU 0x16480000 + 0x2000 + (cluster*4+n)*0x80) low 4 bits := 0, then read `..._STATUS` (+4) until its low 4 bits are 0. Power-on is the same register := 0xF (the sequence the loader's smp_probe/start path already uses for secondaries). [E: lines 3-80 of the header]
- So the realistic "deep idle" here is core hotplug through the PMU, not PSCI suspend: an idle core is taken down with CONFIGURATION := 0 after the kernel has parked it (WFI with its state saved by the kernel's cpu offline path), and brought back with := 0xF through the same warm start the kernel already uses for secondary cores (cold start at the reset vector, then XNU's secondary entry). [G: untested; the kernel's secondary start path and its handling of a core that was started once and is started again are not yet read.]
- Cost of that route: a wake takes a full core power-up (milliseconds), so it only pays for long idle periods, and XNU's idle loop would have to offline/online cores (cpu_halt / processor_start style), which the scheduler does not expect at idle. Risk: a core that does not come back stays gone until a power cycle.
- Not started. Needed first: read how the kernel starts a secondary today (the loader's mailbox for the A53s and the Mongoose path), then a boot-arg-gated test that offlines ONE little core for a few seconds from the kernel and brings it back, logging the STATUS register and the wake latency.

## 2026-12-07 CORRECTION of the two entries above ("PSCI is not answered", "closed")

- The kernel's own secondary start (SweetCPU::startCPU, patch 0155) DOES use plain PSCI CPU_ON, and it works for the Mongoose cores once the GIC distributor is enabled (GICD_CTLR |= 1; GICD_CTLR was 0 in the loader, which is why every loader CPU_ON returned 0 and started nothing). So "CPU_ON never starts a core" was a loader artefact, not a firmware limit. PSCI_VERSION/PSCI_FEATURES returning -1 only says those two calls are not implemented; it does not say CPU_SUSPEND is absent. [E: patch 0155 lines 326-342 and its comment.]
- The ip1 "hang" has a simpler reading: an idle XNU core has no timer armed, so a standby with interrupts masked and no wake event sleeps for ever. Patch 0309 is changed to arm the decrementer (ml_set_decrementer(48000), about 2 ms) before each CPU_SUSPEND(0). [G until the next boot shows the rc and the time inside the call.]
- So deep idle through PSCI is NOT closed; it is untested. Next boot: ip2 = kernel with this change, s8idleprobe=7.

## 2026-12-07 ip3 (kernel with the PMU watcher): EL3 does not power the core off, the standby just does not wake on the timer

- Before the call (early, secondaries not yet started): PMU CPUn_CONFIGURATION/STATUS: cpu0 0x8000000f / 0x7000f, cpu4 0x8000000f / 0x2007000f (powered), cpu1-3 and cpu5-7 0x80000000 / 0x104c0000 (off). [E: S8IDLE lines, log sweetlog-ip3.txt]
- 20.5 s later, with the probe thread inside CPU_SUSPEND(power_state 0) on cpu 7, and for the 8 s the watcher looked: cpu7 CONFIGURATION 0x8000000f, STATUS 0x1007000f, unchanged. So the core stays powered (nibble 0xF); STATUS bit 28 is set where a running core shows none (cpu0) and cpu4 shows bit 29: probably standby-WFI indicators. [E for the values, G for the bit meaning]
- The decrementer armed for 2 ms (ip2) did not wake it, and the call never returned in the whole boot (cpu 7 reads 100 % busy in S8SCHED from 30 s on). [E]
- Next in 0309: the watcher sends an IPI (SIGPnop) to cpu 7 after 3 s. If the call then returns, IPI wake works and the timer wake is what is missing (the MCT wake source plan, 0185); if not, EL3's standby needs another wake source.

## 2026-12-07 ip4 (IPI wake): CPU_SUSPEND from the kernel is a dead end here, evidence now complete

- With the probe thread inside CPU_SUSPEND(power_state 0) on cpu 7: decrementer armed (ip2/ip3/ip4), PMU status watched for 8 s (core stays powered, CONFIGURATION 0xF, STATUS 0x1007000f, unchanged) and an IPI (SIGPnop, cpu_signal rc 0) sent 3 s into the watch (ip4): the call never returned in the whole boot (cpu 7 shows 100 % busy in S8SCHED from 30 s on). [E: logs sweetlog-ip2/ip3/ip4.txt]
- So neither a timer nor an IPI wakes a core that issued CPU_SUSPEND to this EL3; the core is lost until the next reset (the rest of the system keeps running on 7 cores, no panic). [E for the observation, G for the cause: EL3 presumably parks the core in a standby that only a secure/group-0 event or its own sequence ends.]
- Closed: PSCI CPU_SUSPEND as a deep idle route. Do NOT run s8idleprobe again except to test a new wake idea (it costs the probed core until the next reboot).
- Open, not started: the PMU hotplug route (CONFIGURATION := 0 for an idle core, := 0xF to bring it back through the kernel's normal secondary start), see the previous entry. Wake takes a full core power-up.

## 2026-12-07 hp1: XNU refuses processor_exit on this configuration

- Boot hp1 (kernel with 0310 as first written, s8hotplug=6): `processor_exit rc 46` (KERN_NOT_SUPPORTED) after 0 us, PMU cpu6 still CONFIGURATION 0x8000000f STATUS 0x7000f. [E: S8HOT lines, sweetlog-hp1.txt]
- Cause: processor_shutdown() asks ml_cpu_can_exit() (osfmk/arm/cpu_common.c), which returns false unless HAS_CLUSTER && USE_APPLEARMSMP (Apple silicon), which this A5XELTE/DREAMLTE build is not. [E: source]
- 0310 now lets ml_cpu_can_exit() return true for non-boot cores while boot-arg s8hotplug is set (flag s8_hotplug_allowed, set by s8_hotplug.c). Next boot hp2: does the shutdown path (machine_processor_shutdown -> the platform halt, PSCI CPU_OFF) complete, what does the PMU show, and does processor_start bring the core back. A core that does not come back stays off until the reboot.

## 2026-12-07 hp2: the offline path reached the platform stub, which panics

- hp2 (0310 with ml_cpu_can_exit allowed): `S8PANIC: A5XELTE CPU: CPU quiesce is not implemented @SweetCPU.cpp:495`, cpu 2 (mpidr 0x102), kernel_task. So processor_exit(6) got through the scheduler side and called SweetCPU::quiesceCPU(), which is still the stub from patch 0018/0101. [E: sweetlog-hp2.txt] The boot ended in the panic reset (132 s), no harm.
- 0310 now implements quiesceCPU for the test: with s8hotplug set it issues PSCI CPU_OFF (0x84000002) and parks in WFE; without the boot-arg the panic stays. Next boot hp3: does the core go off (PMU), and does processor_start (SweetCPU::startCPU: CPU_ON + PMU power-up) bring it back, with timings.

## 2026-12-07 hp3: CPU_OFF path hangs in cpu_exit_wait (no sleep token)

- hp3 (0310 with quiesceCPU doing PSCI CPU_OFF): no panic, but the S8HOT thread never got past `processor_exit`; the line after "before exit" never printed, and the scheduler showed cpu 6 at 0 % busy from 50 s on while the other seven cores stayed loaded. So cpu 6 did go away (CPU_OFF accepted) while the shutdown caller waits forever in cpu_exit_wait(). [E: S8HOT and S8SCHED lines, sweetlog-hp3.txt] The PMU register of cpu 6 was not read after the exit because the thread was stuck.
- Cause: without USE_APPLEARMSMP polling hardware, cpu_exit_wait() waits for the core's cpu_sleep_token == ARM_CPU_ON_SLEEP_PATH, which arm_sleep sets; the stub did not. 0310 now sets the token and cleans its line before CPU_OFF (s8_hotplug_quiesce in s8_hotplug.c, called from SweetCPU::quiesceCPU). Next boot hp4.

## 2026-12-07 hp4: processor_exit works, the core stays powered, restart panics

- hp4 (sleep token set before CPU_OFF): `processor_exit rc 0 after 817 us`, state 0 (OFF_LINE). PMU cpu6 after the exit: CONFIGURATION 0x8000000f (still on), STATUS 0x1007000f (bit 28 set, same standby value as the CPU_SUSPEND probes), unchanged after 3 s. So PSCI CPU_OFF only parks the core in standby; the PMU power stays. [E: S8HOT lines, sweetlog-hp4.txt]
- Then processor_start panicked: `A5XELTE CPU: cpu=6 unsupported restart @SweetCPU.cpp:397` (startCPU refuses a core whose `initialized` flag is set). [E: S8PANIC]
- 0310 now (a) lets startCPU restart an offlined core under s8hotplug (clears `initialized`) and (b) cuts the PMU power of the offline core (CONFIGURATION low nibble 0, the pmucal route) and reads CONFIGURATION/STATUS 10 ms and 1 s later before restarting. Next boot hp5: does the PMU actually power the A53 off (that is the deep idle step), and does CPU_ON plus the PMU 0->F edge bring it back into XNU.

## 2026-12-07 hp5: an A53 core can be powered off through the PMU and CPU_ON brings it back

- hp5 on cpu 6 (A53, mpidr 0x102), sequence: processor_exit (rc 0, 2240 us) -> PSCI CPU_OFF leaves PMU CONFIGURATION 0x8000000f / STATUS 0x1007000f (standby, still powered) -> our PMU write `CONFIGURATION &= ~0xf` gives CONFIGURATION 0x80000000 / STATUS 0x104c0000 after 10 ms and after 1 s: the core is powered off (low status nibble 0). [E: S8HOT lines, sweetlog-hp5.txt] This is the first real power-down of a core on this phone; CPU_SUSPEND never achieved it.
- processor_start rc 0 after 602 us, state START, and the core ran XNU code again (CPU_ON + PMU 0 -> F edge worked): it panicked in `SweetCPU::initCPU(boot=false)`, "resume is not implemented" (@SweetCPU.cpp:329), because the restart looks like a resume to XNU. [E: S8PANIC]
- 0310 now lets initCPU take the boot path for the restarted core under s8hotplug. Next boot hp6: the three rounds complete (exit, power-off, start), core usable again (S8SCHED busy for cpu 6 after the restart), wake latency measured. If it works the remaining step for deep idle is policy (idle thread calling processor_exit on idle little cores and restart on demand), with the power saved still to be measured.

## 2026-12-07 hp6: core hotplug works end to end (three rounds on cpu 6)

- Each round: processor_exit rc 0 (3121 / 321 / 229 us, state OFF_LINE) -> PSCI CPU_OFF parks the core (CONFIGURATION 0x8000000f, STATUS 0x1007000f) -> PMU `CONFIGURATION &= ~0xf` powers it off (0x80000000 / 0x104c0000, stable 1 s later) -> processor_start rc 0 (624 / 197 / 697 us) -> 500 ms later CONFIGURATION 0x8000000f STATUS 0x7000f and processor state RUNNING (6). No panic, `came alive` printed for the restarts, and cpu 6 then carried normal load (S8SCHED 82-100 % busy) next to the other seven cores. [E: S8HOT, S8SCHED lines, sweetlog-hp6.txt]
- This is the deep-idle mechanism: a core can really be powered off and returned to XNU, cost about 0.2-0.7 ms for the start call plus the CPU_ON path. Not measured: the power saved (no usable current reading yet), the time until the restarted core runs its first thread, and what the scheduler does with the offline core under real load.
- Next: policy patch (0311): when the little cluster is idle for a while take idle A53s offline (never cpu 4, the boot-mailbox core, never the last awake little core), bring them back when runnable load appears, log every transition as S8IDLE:, measure with the S8SCHED sampler.

## 2026-12-07 ci1: core idle policy (0311) works functionally on the phone

- Boot ci1 (kernel out-v320 = patches to 0311, `s8coreidle=1500`, 242 s, no panic): cpu 7, 6 and 5 each went offline after 1500-1600 ms idle (exit 212-218 us, PMU CONFIGURATION 0x80000000 STATUS 0x104c0000 = powered off), came back when all online cores were busy (start 573-912 us, state RUNNING 1 ms later), and the cycle repeated: 6 exits, 6 starts in total, offline spans 350 ms to 6050 ms, one exit took 10 ms. [E: S8IDLE lines, sweetlog-ci1.txt] After the first minute the test load kept every core busy, so the policy stayed at 8 online as designed. Per summary lines cpu6 5 s and cpu7 8 s offline in total.
- Functionality is shown (offline, power-off, online under load, no stalls or panics). Not measured on purpose (user 2026-12-07): the power saved and QoL numbers wait until the other systems are online. Mongoose cores are not part of the policy (A53 5-7 only; cpu 4 stays online as the loader's parked core).
- Pending: put `s8coreidle=1500` into the built-in defaults (0308 list) with the next kernel change.

## 2026-12-07 bd1: Mongoose cpu 3 hotplug (kernel out-v322, `s8hotplug=3`)
- processor_exit rc 0 after 651 us; PSCI CPU_OFF parks the core (CONFIGURATION 0x8000000f STATUS 0x1007000f); the PMU write `CONFIGURATION &= ~0xf` that powers an A53 off is IGNORED by the Mongoose (CONFIGURATION stays 0x8000000f, STATUS 0x1007100f then 0x7100f). The restart (done by the idle policy thread by mistake) took 519 us for the call but the core needed 0.5-1 s to reach RUNNING (state 2 after 500 ms), against 1 ms for an A53. [E: S8HOT/S8IDLE lines, sweetlog-bd1.txt]
- Decision: Mongoose cores stay out of the idle policy (no real power-off, slow restart). `s8coreidle_big` (0314) stays off. The policy now only starts the cores it took offline itself (the bug is fixed in the next bundle).

## 2026-12-07 later: idle policy against a policy-off control (bd10 vs bd11, bursty load, t = 100 s)
- Busy phase wake latency (late by <0.2/<1/<3/<10/<30 ms/more): policy on 387/5000/7214/497/149/62 of 13309 sleeps, max 335822 us; policy off (s8coreidle=0) 456/4876/7167/560/158/69 of 13286, max 311853 us. 98.2 % within 10 ms in both; the distributions are the same. [E: S8BURST lines, sweetlog-bd10.txt / bd11.txt] The policy costs no measurable wake latency; it took 5 cores offline and back in 100 s because the iOS boot keeps the cores busy, cpu7 offline 5 s in all.

## 2026-12-07 wake latency controls (kernel out-v325, bursty busy phase at t = 100 s; late <10 / <30 ms / more of ~12.5-13.3k sleeps)
- bd12 1983 MiB, policy on: 10484 within 10 ms (84 %), 501, 131, max 354 ms. bd13 1094 MiB, policy on: 10685 (85 %), 353, 130, max 285 ms. bd14 1983 MiB, policy off: 12065 (91 %), 194, 60, max 326 ms. Earlier on out-v324: bd10 policy on 98 % (149/62 in the tails), bd11 policy off 98 %. [E]
- So the extra RAM is NOT the cause (bd13 is as bad with 1094 MiB). With the policy on the 10-30 ms and >30 ms tails are 2-3x those with it off in three of four pairs, but bd10 (policy on) was clean, so run to run spread is large and the earlier "no measurable cost" statement is withdrawn: the policy may add late wakes, unproven. Needs repeats (3+ boots per setting) before tuning; the lever if it is real is s8coreidle (longer idle before offlining).

## 2026-12-07 repeats bd15-bd18 (out-v325, 1983 MiB): the policy is not the cause, the boots differ
- Busy phase within 10 ms / 10-30 ms / over 30 ms: bd15 policy on 98 %/106/73; bd16 off 85 %/450/177; bd17 on 85 %/351/161; bd18 off 85 %/462/152. Over all ten boots the busy phase is bimodal per boot: "good" (~98 %: bd4-7, bd10, bd11, bd15) and "bad" (~85 %: bd12, bd13, bd16-bd18), with policy on and off in both groups. Conclusion: the idle policy does not cost wake latency (the 2026-12-07 withdrawal above is itself withdrawn); the spread comes from the boot (what iOS runs during the 20 s busy phase, probably daemon activity), not from policy or RAM. [E]
- Open: what differs between a good and a bad boot (compare S8SCHED / load around t = 60-100 s); not a hardware item, parked.
