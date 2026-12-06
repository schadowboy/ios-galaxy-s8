/*
 * s8x_04_idleprobe.c - hardware item #4 (idle power), loader-side PSCI CPU_SUSPEND probe.
 * Boot-arg gated (idleprobe=1: standby only, idleprobe=2: standby then core power-down). Default off.
 * UNTESTED: written without hardware; not built in the loader yet (needs the hook in loader.c and the Makefile entry).
 *
 * Safety:
 *  - the boot core NEVER suspends: CPU_SUSPEND is only issued by the secondary that runs idle_entry below.
 *  - no PMU access at all (in particular nothing in PMU+0x800..0x83c, INFORM0-15).
 *  - every wait has a timeout; a secondary that never returns stays parked, the boot core goes on.
 *  - a failed CPU_SUSPEND returns an error code in x0 which the stub stores and then parks (WFE loop).
 *  - target MPIDR must be a core no other probe/handoff uses in this boot (default 0x101: A53 core 1).
 *    Do NOT combine with s8bigboot=1 / mngsexp in the same boot.
 *
 * Block layout (one 64-byte line, cleaned by the secondary, invalidated by the boot core):
 *   [0] stage: 1 entered, 2 after standby SMC, 3 after power-down SMC
 *   [1] rc of CPU_SUSPEND(0x0)          (standby, no context loss)
 *   [2] rc of CPU_SUSPEND(0x00010000)   (core power-down, resumes at idle_resume)
 *   [3] 0x52 ('R') written by idle_resume (warm-boot path alive), [4] x0 (context id) seen there
 */
#include <stdint.h>

#define PSCI_CPU_ON	0xc4000003UL
#define PSCI_AFF_INFO	0xc4000004UL
#define TIMER_HZ	26000000UL

volatile uint64_t idle_blk[8] __attribute__((aligned(64)));
volatile uint64_t idle_mode __attribute__((aligned(64)));
extern char idle_entry[];

/* Runs on the secondary, MMU and caches off, position-independent. */
__asm__(
"	.text\n"
"	.balign 8\n"
"	.globl idle_entry\n"
"idle_entry:\n"
/* adrp+add, not adr: the loader is larger than the 1 MiB reach of adr (build error on 2026-12-06) */
"	adrp	x19, idle_blk\n"
"	add	x19, x19, :lo12:idle_blk\n"
"	adrp	x20, idle_mode\n"
"	add	x20, x20, :lo12:idle_mode\n"
"	ldr	x20, [x20]\n"
"	mov	x9, #1\n"
"	str	x9, [x19]\n"
"	dc	civac, x19\n"
"	dsb	sy\n"
"	cmp	x20, #3\n"			/* mode 3: skip the standby step, go straight to the core power-down */
"	b.eq	idle_pd\n"
	/* 1. standby (power_state 0): no context loss, returns in place on wake or error */
"	movz	x0, #0x0001\n"
"	movk	x0, #0xc400, lsl #16\n"
"	mov	x1, #0\n"
"	adr	x2, idle_resume\n"
"	mov	x3, x19\n"
"	smc	#0\n"
"	str	x0, [x19, #8]\n"
"	mov	x9, #2\n"
"	str	x9, [x19]\n"
"	dc	civac, x19\n"
"	dsb	sy\n"
"	cmp	x20, #2\n"
"	b.ne	idle_park\n"
	/* 2. core power-down (power_state 0x10000, as Linux exynos8895 C2) */
"idle_pd:\n"
"	movz	x0, #0x0001\n"
"	movk	x0, #0xc400, lsl #16\n"
"	movz	x1, #0x1, lsl #16\n"
"	adr	x2, idle_resume\n"
"	mov	x3, x19\n"
"	smc	#0\n"
"	str	x0, [x19, #16]\n"
"	mov	x9, #3\n"
"	str	x9, [x19]\n"
"	dc	civac, x19\n"
"	dsb	sy\n"
"idle_park:\n"
"	wfe\n"
"	b	idle_park\n"
	/* warm-boot entry after a real power-down: x0 = context id */
"	.balign 8\n"
"idle_resume:\n"
"	adrp	x19, idle_blk\n"
"	add	x19, x19, :lo12:idle_blk\n"
"	str	x0, [x19, #32]\n"
"	mov	x9, #0x52\n"
"	str	x9, [x19, #24]\n"
"	dc	civac, x19\n"
"	dsb	sy\n"
"	b	idle_park\n"
);

static uint64_t ip_ticks(void)
{
	uint64_t v;
	__asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(v));
	return v;
}

static int64_t ip_smc(uint64_t fn, uint64_t a1, uint64_t a2, uint64_t a3)
{
	register uint64_t x0 __asm__("x0") = fn;
	register uint64_t x1 __asm__("x1") = a1;
	register uint64_t x2 __asm__("x2") = a2;
	register uint64_t x3 __asm__("x3") = a3;
	__asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) : :
			 "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13",
			 "x14", "x15", "x16", "x17", "memory");
	return (int64_t)x0;
}

static void ip_inv(void)
{
	__asm__ volatile("dc civac, %0; dsb sy" :: "r"(&idle_blk[0]) : "memory");
}

/* wait until idle_blk[slot] reaches val (or nonzero if val == 0); 1 = seen */
static int ip_wait(unsigned slot, uint64_t val, unsigned ms)
{
	uint64_t end = ip_ticks() + TIMER_HZ / 1000 * ms;
	while (ip_ticks() < end) {
		ip_inv();
		uint64_t v = idle_blk[slot];
		if (val ? v >= val : v != 0)
			return 1;
	}
	return 0;
}

/* mode: 1 standby only, 2 standby + power-down. mpidr: target secondary (never the boot core). */
void idle_probe(void (*kv)(const char *, uint64_t), void (*out)(const char *), void (*flush)(void),
		unsigned mode, uint64_t mpidr);
void idle_probe(void (*kv)(const char *, uint64_t), void (*out)(const char *), void (*flush)(void),
		unsigned mode, uint64_t mpidr)
{
	uint64_t self;
	__asm__ volatile("mrs %0, mpidr_el1" : "=r"(self));
	self &= 0xffffUL;
	if (mode < 1 || mode > 3) {
		out("IDLE: bad mode, skipped\n");
		return;
	}
	if ((mpidr & 0xffffUL) == self) {
		kv("IDLE: refused, target is the boot core", self);
		return;
	}
	for (unsigned i = 0; i < 8; i++)
		idle_blk[i] = 0;
	idle_mode = mode;
	__asm__ volatile("dc civac, %0; dc civac, %1; dsb sy; ic ialluis; dsb sy; isb"
			 :: "r"(&idle_blk[0]), "r"(&idle_mode) : "memory");
	kv("IDLE: mode", mode);
	kv("IDLE: boot mpidr", self);
	kv("IDLE: target mpidr", mpidr);
	kv("IDLE: AFF_INFO before", (uint64_t)ip_smc(PSCI_AFF_INFO, mpidr, 0, 0));
	flush();

	int64_t rc = ip_smc(PSCI_CPU_ON, mpidr, (uintptr_t)idle_entry, 0);
	kv("IDLE: CPU_ON rc", (uint64_t)rc);
	flush();
	if (rc) {
		out("IDLE: CPU_ON failed, probe stopped\n");
		return;
	}
	if (!ip_wait(0, 1, 200)) {
		out("IDLE: secondary never entered stub\n");
		flush();
		return;
	}
	out(mode == 3 ? "IDLE: stage1 entered, power-down SMC issued (mode 3)\n" : "IDLE: stage1 entered, standby SMC issued\n");
	flush();
	if (mode == 3) {
		/* no wake source: the core either comes back with an error rc, restarts at idle_resume, or stays down */
		if (ip_wait(0, 3, 500))
			kv("IDLE: powerdown rc (returned in place)", idle_blk[2]);
		else
			out("IDLE: powerdown SMC did not return in place (core is down or parked)\n");
		ip_wait(3, 0, 500);
		ip_inv();
		kv("IDLE: resume marker", idle_blk[3]);
		kv("IDLE: resume ctx (x0)", idle_blk[4]);
		kv("IDLE: AFF_INFO after", (uint64_t)ip_smc(PSCI_AFF_INFO, mpidr, 0, 0));
		out("IDLE: done\n");
		flush();
		return;
	}
	/* standby only returns on a wake event; no IRQ is routed to it here, so a timeout is a valid result */
	if (ip_wait(0, 2, 500)) {
		kv("IDLE: standby rc", idle_blk[1]);
	} else {
		out("IDLE: standby did not return in 500 ms (core in WFI-standby, no wake source); stop\n");
		kv("IDLE: AFF_INFO now", (uint64_t)ip_smc(PSCI_AFF_INFO, mpidr, 0, 0));
		flush();
		return;
	}
	flush();
	if (mode == 2) {
		if (ip_wait(0, 3, 500))
			kv("IDLE: powerdown rc (returned in place)", idle_blk[2]);
		else
			out("IDLE: powerdown did not return in place\n");
		ip_wait(3, 0, 500);
		ip_inv();
		kv("IDLE: resume marker", idle_blk[3]);
		kv("IDLE: resume ctx (x0)", idle_blk[4]);
		kv("IDLE: AFF_INFO after", (uint64_t)ip_smc(PSCI_AFF_INFO, mpidr, 0, 0));
	}
	out("IDLE: done (secondary parked in WFE)\n");
	flush();
}
