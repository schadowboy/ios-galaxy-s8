# HW item #2: Mongoose big cores, scheduler analysis (2026-11-29, unfinished)

AMP/edge config check: NOT ANSWERED. `cd /root/work/xnu-gpu` from wsl gave "Permission
denied", and no patch in xnu/patches mentions CONFIG_SCHED_EDGE, CONFIG_SCHED_CLUTCH or
__AMP__. So the A5XELTE kernel config is unknown. Until someone confirms it, assume the
cluster split alone does not give P/E placement.

Patch 0180 not written: mk-base.sh cannot see osfmk/arm64/machine_routines.c (missing from
the base tree), and the patched copy in xnu-gpu is unreadable (permission denied).
Patches touching it, in order: 0008, 0065, 0078, 0112, 0115, 0124, 0155. The change goes in
0155's block around `cpu->cluster_id = 0;` (0155 patch line ~393). With PE_parse_boot_argn
"s8amp" set, use cluster_id = Aff1 and cluster_type = Aff1==0 ? CLUSTER_TYPE_P : CLUSTER_TYPE_E.
Next step: get read access to a patched machine_routines.c, then follow the coordinator's
copy/diff/patch --dry-run procedure.

Status: ANALYSIS ONLY. No patch 0180-0184 was written (deadline 22:48, started 22:35).
Nothing here was built, applied or run on hardware.

## Current state (from patch 0155)
- 8 CPUs boot. Logical 0-3 = Mongoose (MPIDR 0-3), 4-7 = Cortex-A53 (MPIDR 0x100-0x103).
- ml_parse_cpu_topology forces `cpu->cluster_id = 0` for every CPU: one cluster, one pset.
  Both physical clusters keep their own cluster_offsets entries (cluster_phys_to_logical).
- Earlier attempt with two psets (Mongoose started late via startBig) panicked
  "Ticket lock pset0 unexpectedly owned": the scheduler recursed on pset0's lock when
  the first processor of the second, registered-but-not-started cluster came up.

## P vs E
- P = Mongoose (MIDR 0x534f0010, cluster Aff1=0), E = A53 (Aff1=1).
- Note logical order is P first. XNU AMP code (sched_amp / edge) assumes the boot
  cluster is listed first and is usually E; check `ml_get_boot_cluster_type` users.

## What two psets would need (plan for 0180+)
1. Device tree: `cluster-type` "P"/"E" per cpu node (ml_parse_cpu_topology reads it
   into cpu->cluster_type; default is SMP). Set by the loader (shim/dreamlte) only when
   a boot-arg (proposed `s8amp=1`) is given.
2. Topology: under `s8amp`, keep cluster_id = logical cluster per Aff1 (remove the
   forced 0), so topology_info.num_clusters = 2 and pset_create per cluster.
3. Start ordering: the panic came from registering the second cluster's processors
   before starting them. Under s8amp, all 8 must be started in the normal
   processor_start path (as 0155 does now for the single cluster), never "late".
4. Scheduler: kernel config must be built with the AMP/edge policy (CONFIG_SCHED_EDGE
   or sched_amp) for P/E preference to matter; with clutch-only, two psets just give
   per-cluster runqueues + load balancing (still useful: threads stay on a cluster).
5. Per-cluster perf controller / CLPC is absent: recommended-cores and thread QoS
   placement come only from sched_amp's static policy (bg/utility -> E, else P).

## Safe fallback (no second pset)
- Keep one pset; bias placement: logical 0-3 are first in the pset's cpu bitmap, so
  idle-CPU selection already tends to pick Mongoose. A gated change could steer
  THREAD_QOS_BACKGROUND/MAINTENANCE threads to 4-7 by setting per-thread affinity
  inside thread_set_qos (not written).
- DVFS for big cluster: lead's patch 0173 (s8dvfs_big), not part of this item.

## Errata / CPU family
- MIDR 0x534f0010 (implementer 'S' 0x53) is unknown to XNU's cpuid tables:
  cpuid_get_cpufamily returns CPUFAMILY_UNKNOWN. A gated patch could map it to a
  generic ARMv8 family; check what userland (sysctl hw.cpufamily) expects first.
- Known Mongoose M2 issues worth checking before enabling AMP: mismatched cache line
  size (CTR_EL0) between clusters (Mongoose vs A53) - XNU caches CTR once at boot;
  if they differ, dcache maintenance by line must use the minimum. Not verified.

## How to continue
- grep -l ml_parse_cpu_topology xnu/patches to find the patches touching
  osfmk/arm64/machine_routines.c, then mk-base.sh it, add `s8amp` PE_parse_boot_argn
  around the forced cluster_id=0, check with chk-patch3.sh, name 0180-s8amp-topology.
- 0181: loader DT cluster-type under the same boot-arg (s8x_02_*.c).
- Test order: boot with s8amp=0 (must be identical), then s8amp=1 with serial log.

## Lead's check, 2026-11-29 22:47: is the AMP scheduler compiled in? NO (checked read-only in WSL /root/work/xnu-gpu)
- osfmk/conf/files builds sched_amp.c / sched_amp_common.c only `#ifdef __AMP__` and `config_sched_multiq`; osfmk/arm/smp.h defines `__AMP__` as `__ARM_AMP__`.
- `__ARM_AMP__` is defined only in pexpert/pexpert/arm64/H13.h (Apple A13); board_config.h line 142 has an `#undef __ARM_AMP__` for other boards. config/MASTER lists CONFIG_SCHED_TRADITIONAL and CONFIG_SCHED_MULTIQ only (no clutch/edge).
- Conclusion: our A5XELTE kernel has NO P/E-aware scheduler. A second cluster_id/pset (boot-arg s8amp) would only split run queues under multiq and not prefer big cores, while risking the pset0 ticket-lock panic seen with patch 0155. Not worth doing as planned.
- Real options: (a) define __ARM_AMP__ for A5XELTE: large change (per-cluster cache line size handling in proc_reg.h, CLPC hooks, thread groups), high risk, later; (b) keep one pset (the scheduler already prefers low CPU numbers = big cores) and add a small policy that keeps BACKGROUND-QoS threads off CPUs 0-3 (processor bind/exclude), cheap and testable. Item #2 is otherwise DONE (cores run); remaining open: big-cluster DVFS (patch 0173).
