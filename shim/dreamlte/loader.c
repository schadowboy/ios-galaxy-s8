/* SPDX-License-Identifier: GPL-2.0-only
 * Galaxy S8 (SM-G950F, Exynos 8895) XNU loader.
 *
 * S-Boot hands us the BOOT ramdisk as /chosen/linux,initrd-{start,end}; it
 * holds a tools/mkpayload.py "SWEETXNU" v1 container (Mach-O segments, ADT,
 * boot-args). We copy it into the kernel-managed RAM window the ADT names
 * (the 2 GiB bank at 0x880000000, free of firmware carve-outs), build
 * boot_args and jump to XNU's physical entry with the MMU off, as
 * shim/a5xelte/xnu_boot.c does on the Galaxy A5.
 *
 * Every step is drawn on the S-Boot framebuffer and appended to TWRP's
 * ramoops console zone, so after a forced reboot into TWRP the log is in
 * /sys/fs/pstore/console-ramoops-0 (tools/dreamlte-log-pull.ps1).
 */
#include <stdint.h>
void idle_probe(void (*kv)(const char *, uint64_t), void (*out)(const char *), void (*flush)(void), unsigned mode, uint64_t mpidr);
#include "../fdt.h"
#include "../font.h"
#include "ufs_probe.h"
#include "smp_probe.h"
#include "touch_probe.h"
#include "pmic.h"
#include "display_probe.h"
#include "mngs_clk.h"
#include "acpm.h"
#include "gpu0.h"
#include "lz4dec.h"

#define UFS_PROBE_DMA		0x8f0000000UL	/* high bank, outside XNU's window */

/* ---- board facts (s8-probe v2-v7, live DT, /proc/iomem) ---- */
#define FB_BASE			0xcc000000UL	/* s3cfb.bootloaderfb */
#define FB_W			1440
#define FB_H			2960
#define FB_STRIDE		(FB_W * 4)
#define DECON_TRIG		0x12860070UL	/* DECON_F HW_SW_TRIG_CONTROL */
#define DECON_TRIG_UNMASK	0x1281U		/* uniLoader dreamlte */
#define RAMOOPS_CONSOLE		0x92080000UL	/* TWRP ramoops console zone */
#define RAMOOPS_CONSOLE_SIZE	0x80000UL
#define PRZ_SIG			0x43474244U	/* "DBGC" */
#define XNU_MARKER_PHYS		0x920ff000UL	/* A5_ENTRY_MARKER_PHYS in 0124 */
#define LOW_RAM_BASE		0x80000000UL	/* initrd must be in the low bank */
#define LOW_RAM_END		0xbc800000UL
#define XNU_RAM_BASE		0x880000000UL	/* 2 GiB high bank */
#define XNU_RAM_END		0x900000000UL
#define PAGE_SIZE		4096UL
#define BOOT_LINE_LENGTH	608

/* ---- persistent log ----
 * The same text goes to two ramoops zones with separate headers: the
 * console zone (/sys/fs/pstore/console-ramoops-0) and the pmsg zone
 * (pmsg-ramoops-0). A forced reboot flips a few RAM bits; when one flips a
 * zone header, TWRP drops that zone ("found existing invalid buffer", seen on
 * the first XNU boot), the other copy usually survives. */
struct prz {
	uint32_t sig, start, size;
	uint8_t data[];
};
#define RAMOOPS_PMSG		0x92180000UL	/* after dump, console, ftrace */
static volatile struct prz *const prz = (volatile struct prz *)RAMOOPS_CONSOLE;
static volatile struct prz *const prz2 = (volatile struct prz *)RAMOOPS_PMSG;
#define PRZ_DATA_MAX	(RAMOOPS_CONSOLE_SIZE - 12)
static uint32_t log_len, log2_len;

static void prz_put(volatile struct prz *z, uint32_t *len, char c)
{
	if (*len >= PRZ_DATA_MAX)
		return;
	z->data[(*len)++] = (uint8_t)c;
	z->start = *len;
	z->size = *len;
}

/* console zone only: used for the XNU marker padding */
static void log_ch1(char c)
{
	prz_put(prz, &log_len, c);
}

static void log_ch(char c)
{
	prz_put(prz, &log_len, c);
	prz_put(prz2, &log2_len, c);
}

/* ---- screen console ---- */
static volatile uint32_t *const fb = (volatile uint32_t *)FB_BASE;
#define SCALE	3
#define CELL_W	(8 * SCALE)
#define CELL_H	(16 * SCALE + 6)
#define COLS	((FB_W - 48) / CELL_W)
#define ROWS	((FB_H - 160) / CELL_H)
static int row, col;
static uint32_t fg = 0xffffffffU;

static void fill(int x0, int y0, int w, int h, uint32_t c)
{
	for (int y = y0; y < y0 + h && y < FB_H; y++)
		for (int x = x0; x < x0 + w && x < FB_W; x++)
			fb[y * (FB_STRIDE / 4) + x] = c;
}

static void scr_ch(char c)
{
	if (c == '\n' || col >= COLS) {
		col = 0;
		row = (row + 1) % ROWS;
		fill(0, 120 + row * CELL_H, FB_W, CELL_H, 0xff000000U);
		if (c == '\n')
			return;
	}
	if (c < 0x20 || c > 0x7e)
		c = '?';
	const unsigned char *g = font8x16[c - 0x20];
	int x0 = 24 + col * CELL_W, y0 = 120 + row * CELL_H;
	for (int gy = 0; gy < 16; gy++)
		for (int gx = 0; gx < 8; gx++)
			fill(x0 + gx * SCALE, y0 + gy * SCALE, SCALE, SCALE,
			     (g[gy] & (0x80 >> gx)) ? fg : 0xff000000U);
	col++;
}

static void out(const char *s)
{
	while (*s) {
		log_ch(*s);
		scr_ch(*s++);
	}
}

static void hex(uint64_t v)
{
	static const char digits[] = "0123456789abcdef";
	char b[19] = "0x";
	int n = 2, started = 0;
	for (int i = 60; i >= 0; i -= 4) {
		int d = (v >> i) & 0xf;
		if (d || started || i == 0) {
			b[n++] = digits[d];
			started = 1;
		}
	}
	b[n] = 0;
	out(b);
}

static void kv(const char *k, uint64_t v)
{
	out(k);
	out("=");
	hex(v);
	out(" ");
}

/* ---- payload (tools/mkpayload.py v1) ---- */
struct payload_seg {
	uint64_t vmaddr, vmsize, file_off, file_size;
};
struct payload {
	char magic[8];
	uint32_t version, nsegs;
	uint64_t virt_base, entry_va, adt_off, adt_size, kernel_end;
	uint64_t phys_base, mem_size;
	char cmdline[BOOT_LINE_LENGTH];
	struct payload_seg segs[];
};
struct boot_video {
	uint64_t v_baseAddr, v_display, v_rowBytes, v_width, v_height, v_depth;
};
struct boot_args {
	uint16_t Revision, Version;
	uint64_t virtBase, physBase, memSize, topOfKernelData;
	struct boot_video Video;
	uint32_t machineType;
	uint64_t deviceTreeP;
	uint32_t deviceTreeLength;
	char CommandLine[BOOT_LINE_LENGTH];
	uint64_t bootFlags, memSizeActual;
};
_Static_assert(__builtin_offsetof(struct payload, segs) == 0x2a8, "payload layout");
_Static_assert(__builtin_offsetof(struct boot_args, CommandLine) == 108, "boot_args layout");
_Static_assert(sizeof(struct boot_args) == 736, "boot_args size");

uint64_t dl_boot_args;	/* read by start.S */

/* MMU off: everything is Device memory, keep accesses naturally aligned. */
static void copy(uintptr_t dst, uintptr_t src, uint64_t n)
{
	if (!((dst | src) & 7)) {
		for (; n >= 8; n -= 8, dst += 8, src += 8)
			*(volatile uint64_t *)dst = *(volatile uint64_t *)src;
	}
	for (; n; n--, dst++, src++)
		*(volatile uint8_t *)dst = *(volatile uint8_t *)src;
}

static void zero(uintptr_t dst, uint64_t n)
{
	for (; n && (dst & 7); n--, dst++)
		*(volatile uint8_t *)dst = 0;
	for (; n >= 8; n -= 8, dst += 8)
		*(volatile uint64_t *)dst = 0;
	for (; n; n--, dst++)
		*(volatile uint8_t *)dst = 0;
}

static void clean(uintptr_t start, uintptr_t end)
{
	uint64_t ctr;
	__asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
	uintptr_t line = 4UL << ((ctr >> 16) & 0xf);
	for (uintptr_t p = start & ~(line - 1); p < end; p += line)
		__asm__ volatile("dc civac, %0" : : "r"(p) : "memory");
	__asm__ volatile("dsb sy" ::: "memory");
}

static int magic_ok(const volatile char *m)
{
	const char *want = "SWEETXNU";
	for (int i = 0; i < 8; i++)
		if (m[i] != want[i])
			return 0;
	return 1;
}

static uint64_t fail(const char *why)
{
	fg = 0xffff4040U;
	out("FAIL: ");
	out(why);
	out("\nHold POWER+VOL DOWN, then POWER+BIXBY+VOL UP -> TWRP\n");
	return 0;
}

/* Leave an 8-byte hole at XNU_MARKER_PHYS inside the pstore text. XNU's
 * start_first_cpu stores "XNUELTE1" there (0124 A5_ENTRY_MARKER_PHYS). */
static void reserve_marker(void)
{
	uint32_t at = (uint32_t)(XNU_MARKER_PHYS - (RAMOOPS_CONSOLE + 12));
	const char *tag = "\nXNU entry marker: [";
	uint32_t tag_len = 0;
	while (tag[tag_len])
		tag_len++;
	while (log_len < at - tag_len)
		log_ch1(log_len % 128 == 127 ? '\n' : ' ');
	for (uint32_t i = 0; i < tag_len; i++)
		log_ch1(tag[i]);
	for (int i = 0; i < 8; i++)
		log_ch1('-');
	log_ch1(']');
	log_ch1('\n');
}

/* Days since 1970-01-01 of a proleptic Gregorian date (Howard Hinnant). */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
	y -= m <= 2;
	int64_t era = (y >= 0 ? y : y - 399) / 400;
	unsigned yoe = (unsigned)(y - era * 400);
	unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + (int64_t)doe - 719468;
}

/* XNU's platform expert has no clock on the S8 (iOS showed 1969). Pass the
 * PMIC RTC as "s8rtc=" = UTC seconds at system-counter zero; the kernel
 * adds the counter (patch 0124, PEGetUTCTimeOfDay). RTC bytes from 0x04:
 * msec, sec, min, hour, weekday mask, day, month, year-2000 (boot 26). */
static void rtc_bootarg(volatile struct boot_args *ba, uint64_t raw)
{
	unsigned sec = (raw >> 8) & 0x7f, min = (raw >> 16) & 0x7f;
	unsigned hour = (raw >> 24) & 0x1f, day = (raw >> 40) & 0x1f;
	unsigned mon = (raw >> 48) & 0x0f, year = 2000 + ((raw >> 56) & 0x7f);
	if (sec > 59 || min > 59 || hour > 23 || !day || !mon || mon > 12 || year < 2024)
		return;
	int64_t t = days_from_civil(year, mon, day) * 86400 + hour * 3600 + min * 60 + sec;
	uint64_t cnt;
	__asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(cnt));
	t -= (int64_t)(cnt / 26000000);
	kv("rtc unix", (uint64_t)t);
	out("\n");
	char num[24];
	int n = 0;
	do {
		num[n++] = (char)('0' + t % 10);
		t /= 10;
	} while (t && n < 20);
	int at = 0;
	while (at < BOOT_LINE_LENGTH && ba->CommandLine[at])
		at++;
	const char *key = " s8rtc=";
	if (at + 7 + n >= BOOT_LINE_LENGTH)
		return;
	for (int i = 0; key[i]; i++)
		ba->CommandLine[at++] = key[i];
	while (n)
		ba->CommandLine[at++] = num[--n];
	ba->CommandLine[at] = 0;
}

uint64_t dl_main(uintptr_t dtb, uint64_t el, uint64_t sctlr)
{
	*(volatile uint32_t *)DECON_TRIG = DECON_TRIG_UNMASK;
	prz->sig = PRZ_SIG;
	prz->start = prz->size = 0;
	prz2->sig = PRZ_SIG;
	prz2->start = prz2->size = 0;
	fill(0, 0, FB_W, FB_H, 0xff000000U);
	fg = 0xffffff00U;
	out("S8LOADER BEGIN  (ios-s8 dreamlte XNU loader)\n");
	fg = 0xffffffffU;
	kv("EL", el);
	kv("SCTLR", sctlr);
	kv("DTB", dtb);
	out("\n");
	if (el != 1)
		return fail("not entered at EL1");

	uint64_t rd_start, rd_end;
	if (!fdt_chosen_u64(dtb, "linux,initrd-start", &rd_start) ||
	    !fdt_chosen_u64(dtb, "linux,initrd-end", &rd_end))
		return fail("no initrd in /chosen");
	kv("initrd", rd_start);
	kv("end", rd_end);
	out("\n");
	if (rd_start < LOW_RAM_BASE || rd_end > LOW_RAM_END || rd_end <= rd_start)
		return fail("initrd outside low RAM");

	const volatile struct payload *p = (const volatile struct payload *)rd_start;
	uint64_t length = rd_end - rd_start;
	if (length < sizeof(struct payload) || !magic_ok(p->magic) || p->version != 1)
		return fail("initrd is not a SWEETXNU v1 payload");
	uint64_t nsegs = p->nsegs;
	kv("segs", nsegs);
	kv("virt", p->virt_base);
	kv("entry", p->entry_va);
	out("\n");
	kv("phys", p->phys_base);
	kv("mem", p->mem_size);
	kv("adt", p->adt_size);
	out("\n");
	if (!nsegs || nsegs > 32 ||
	    __builtin_offsetof(struct payload, segs) + nsegs * sizeof(struct payload_seg) > length ||
	    p->adt_off > length || p->adt_size > length - p->adt_off)
		return fail("bad payload header");
	if (p->phys_base < XNU_RAM_BASE || p->phys_base >= XNU_RAM_END || !p->mem_size ||
	    p->mem_size > XNU_RAM_END - p->phys_base ||
	    p->entry_va < p->virt_base || p->kernel_end < p->virt_base)
		return fail("payload RAM outside the 0x880000000 bank");
	uintptr_t mem_end = p->phys_base + p->mem_size;
	uintptr_t kernel_end = p->phys_base + (p->kernel_end - p->virt_base);
	if (kernel_end >= mem_end)
		return fail("kernel larger than RAM window");

	/* iBoot hands XNU zeroed RAM; S-Boot leaves the previous OS's data
	 * (TWRP's Linux after `adb reboot`, partly decayed after a forced
	 * reboot). XNU 6 hung right after its version line, in
	 * vm_mem_bootstrap, depending on how the phone was rebooted. */
	out("zeroing XNU RAM...\n");
	zero(p->phys_base, p->mem_size);
	out("zeroed\n");

	for (uint64_t i = 0; i < nsegs; i++) {
		const volatile struct payload_seg *s = &p->segs[i];
		/* bit 63 of file_size: the segment is stored as [u64 raw size][LZ4 block] (tools/mkpayload.py --lz4, shim/dreamlte/lz4dec.h):
		 * the payload window is 16 MiB (device tree behind it), packed kernels leave room for more drivers */
		uint64_t fsz = s->file_size & ~(1ULL << 63);
		int packed = (s->file_size >> 63) != 0;
		if (s->vmaddr < p->virt_base || (!packed && fsz > s->vmsize) ||
		    s->file_off > length || fsz > length - s->file_off ||
		    s->vmsize > p->mem_size || s->vmaddr - p->virt_base > p->mem_size - s->vmsize)
			return fail("bad segment");
		uintptr_t dst = p->phys_base + (s->vmaddr - p->virt_base);
		if (packed) {
			const uint8_t *blob = (const uint8_t *)(rd_start + s->file_off);
			uint64_t raw = 0;

			if (fsz < 9)
				return fail("bad packed segment");
			for (int b = 7; b >= 0; b--)
				raw = (raw << 8) | blob[b];
			if (raw > s->vmsize)
				return fail("packed segment larger than its memory");
			if (lz4_block_decode((uint8_t *)dst, raw, blob + 8, fsz - 8) != (long)raw)
				return fail("LZ4 decode of a kernel segment failed");
			zero(dst + raw, s->vmsize - raw);
		} else {
			copy(dst, rd_start + s->file_off, fsz);
			zero(dst + fsz, s->vmsize - fsz);
		}
		clean(dst, dst + s->vmsize);
		out("seg ");
		hex(i);
		out(" -> ");
		hex(dst);
		out(" ");
		hex(s->vmsize);
		out("\n");
	}

	uintptr_t adt_pa = kernel_end;
	uintptr_t ba_pa = (adt_pa + p->adt_size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
	if (ba_pa + PAGE_SIZE > mem_end)
		return fail("no room for ADT/boot_args");
	copy(adt_pa, rd_start + p->adt_off, p->adt_size);
	zero(ba_pa, PAGE_SIZE);
	volatile struct boot_args *ba = (volatile struct boot_args *)ba_pa;
	ba->Revision = 2;
	ba->Version = 2;
	ba->virtBase = p->virt_base;
	ba->physBase = p->phys_base;
	ba->memSize = p->mem_size;
	ba->topOfKernelData = ba_pa + PAGE_SIZE;
	ba->deviceTreeP = p->virt_base + (adt_pa - p->phys_base);
	ba->deviceTreeLength = (uint32_t)p->adt_size;
	for (int i = 0; i < BOOT_LINE_LENGTH; i++)
		ba->CommandLine[i] = p->cmdline[i];
	ba->memSizeActual = p->mem_size;
	clean(adt_pa, ba_pa + PAGE_SIZE);

	uintptr_t entry_pa = p->phys_base + (p->entry_va - p->virt_base);
	if (entry_pa >= kernel_end)
		return fail("entry outside kernel");
	dl_boot_args = ba_pa;
	kv("adt_pa", adt_pa);
	kv("boot_args", ba_pa);
	out("\n");
	kv("entry_pa", entry_pa);
	out("\ncmdline: ");
	for (int i = 0; i < BOOT_LINE_LENGTH && p->cmdline[i]; i++) {
		char c[2] = { p->cmdline[i], 0 };
		out(c);
	}
	out("\n");
	ufs_probe(kv, out, UFS_PROBE_DMA);
	rtc_bootarg(ba, pmic_init(kv, out));
	clean(ba_pa, ba_pa + PAGE_SIZE);
	touch_probe(kv, out);
	battery_probe(kv, out);
	display_probe(kv, out);
	mngs_clk_dump(kv, out, "before");
	pmic_rails(kv, out, "before acpm");
	acpm_dump(kv, out);
	acpm_plugins_dump(kv, out);
	{
		uint32_t lb[4] = { (1u << 23) | (3u << 26), 0, 0, 0 };	/* ACPM framework loopback test on channel 4 */
		int lbrc = acpm_send(4, lb, 150);
		out("ACPM loopback ch4\n");
		kv("rc", (uint64_t)(int64_t)lbrc);
		kv("r0", lb[0]);
		kv("r1", lb[1]);
		kv("r2", lb[2]);
		kv("r3", lb[3]);
		out("\n");
	}
	uint32_t a53_mhz = 0;	/* boot-arg a53freq=<MHz> from the payload cmdline */
	for (int i = 0; i + 9 < BOOT_LINE_LENGTH && p->cmdline[i]; i++) {
		const char *k = "a53freq=";
		int m = 0;
		while (k[m] && p->cmdline[i + m] == k[m])
			m++;
		if (k[m] || (i && p->cmdline[i - 1] != ' '))
			continue;
		for (int d = i + 8; d < BOOT_LINE_LENGTH && p->cmdline[d] >= '0' && p->cmdline[d] <= '9'; d++)
			a53_mhz = a53_mhz * 10 + (uint32_t)(p->cmdline[d] - '0');
		if (a53_mhz > 3000)
			a53_mhz = 0;
		break;
	}
	kv("a53freq arg MHz", a53_mhz);
	out("\n");
	int dvfsch_set = 0;	/* boot-arg dvfsch=<n>: DVFS channel override (absent = unchanged behaviour) */
	for (int i = 0; i + 8 < BOOT_LINE_LENGTH && p->cmdline[i]; i++) {
		const char *k = "dvfsch=";
		int m = 0;
		while (k[m] && p->cmdline[i + m] == k[m])
			m++;
		if (k[m] || (i && p->cmdline[i - 1] != ' '))
			continue;
		uint32_t v = 0;
		int d = i + 7;
		while (d < BOOT_LINE_LENGTH && p->cmdline[d] >= '0' && p->cmdline[d] <= '9')
			v = v * 10 + (uint32_t)(p->cmdline[d++] - '0');
		if (d > i + 7 && v < 16) {
			acpm_set_dvfs_channel(v);
			dvfsch_set = 1;
		}
		break;
	}
	int arc = acpm_attach_dvfs(kv, out);
	kv("attach rc", (uint64_t)(int64_t)arc);
	out("\n");
	acpm_plugins_dump(kv, out);
	acpm_log_dump(kv, out);
	if (dvfsch_set && !arc)
		acpm_ch0_experiment(kv, out, gpu0_flush);
	if (!arc) {
		acpm_fvmap_dump(kv, out);
		if (!a53_mhz)
			acpm_dvfs_rate(kv, out, ACPM_DVFS_IDX_CPUCL1, 1690000);
	}
	pmic_rails(kv, out, "after dvfs req");
	acpm_log_dump(kv, out);
	{
		uint32_t mngs_mhz = 0;	/* boot-arg mngsfreq=<MHz> (needs dvfsch=0); absent = no change */
		for (int i = 0; i + 10 < BOOT_LINE_LENGTH && p->cmdline[i]; i++) {
			const char *k = "mngsfreq=";
			int m = 0;
			while (k[m] && p->cmdline[i + m] == k[m])
				m++;
			if (k[m] || (i && p->cmdline[i - 1] != ' '))
				continue;
			for (int d = i + 9; d < BOOT_LINE_LENGTH && p->cmdline[d] >= '0' && p->cmdline[d] <= '9'; d++)
				mngs_mhz = mngs_mhz * 10 + (uint32_t)(p->cmdline[d] - '0');
			if (mngs_mhz > 3000)
				mngs_mhz = 0;
			break;
		}
		if (mngs_mhz && !arc)
			(void)mngs_set_freq(kv, out, mngs_mhz, gpu0_flush);
		else if (mngs_mhz)
			out("MNGS: DVFS plugin not attached, unchanged\n");
	}
	mngs_clk_dump(kv, out, "after acpm");
	gpu0_flush();
	uint32_t mexp = 0;	/* boot-arg mngsexp=<1|2|3>: Mongoose bring-up experiments; absent = no change */
	for (int i = 0; i + 9 < BOOT_LINE_LENGTH && p->cmdline[i]; i++) {
		const char *k = "mngsexp=";
		int m = 0;
		while (k[m] && p->cmdline[i + m] == k[m])
			m++;
		if (k[m] || (i && p->cmdline[i - 1] != ' '))
			continue;
		for (int d = i + 8; d < BOOT_LINE_LENGTH && p->cmdline[d] >= '0' && p->cmdline[d] <= '9'; d++)
			mexp = mexp * 10 + (uint32_t)(p->cmdline[d] - '0');
		if (mexp > 10)
			mexp = 0;
		break;
	}
	if (mexp) {
		kv("MEXP: mngsexp", mexp);
		gpu0_flush();
	}
	if (mexp == 1)
		mngs_exp1(kv, out, gpu0_flush);
	mngs_probe_x(kv, out, gpu0_flush, mexp);
	gpu0_flush();
	mngs_clk_dump(kv, out, "after");
	pmic_rails(kv, out, "after probe");
	if (mexp)
		mngs_exp_restore(kv, out, gpu0_flush);
	{	/* hw #4: idleprobe=1|2 (s8x_04_idleprobe.c), default off */
		unsigned ip = 0;
		for (int i = 0; i + 11 < BOOT_LINE_LENGTH && p->cmdline[i]; i++) {
			const char *k = "idleprobe=";
			int m = 0;
			while (k[m] && p->cmdline[i + m] == k[m])
				m++;
			if (k[m] || (i && p->cmdline[i - 1] != ' '))
				continue;
			ip = p->cmdline[i + 10] == '1' ? 1 : p->cmdline[i + 10] == '2' ? 2 : p->cmdline[i + 10] == '3' ? 3 : 0;
			break;
		}
		if (ip) {
			idle_probe(kv, out, gpu0_flush, ip, 0x101);
			gpu0_flush();
		}
	}
	if (a53_mhz && !arc)
		(void)a53_set_freq(kv, out, a53_mhz);	/* A53FREQ: lines; never leaves a half state */
	else if (a53_mhz)
		out("A53FREQ: DVFS plugin not attached, unchanged\n");
	{
		int lrc = ufs_write_log((const void *)prz->data, log_len);
		kv("LOG flushed to USERDATA rc", (uint64_t)(int64_t)lrc);
		out("\n");
	}
	/* wifiprobe=1: read-only dump of the Wi-Fi PCIe link state (smp_probe.c wifi_probe; default off, no change) */
	{
		int wp = 0;
		extern void wifi_probe(void (*)(const char *, uint64_t), void (*)(const char *), void (*)(void));
		extern void wifi_bringup(void (*)(const char *, uint64_t), void (*)(const char *), void (*)(void), unsigned);
		for (int i = 0; i + 11 < BOOT_LINE_LENGTH && p->cmdline[i]; i++) {
			const char *k = "wifiprobe=";
			int m = 0;
			while (k[m] && p->cmdline[i + m] == k[m])
				m++;
			if (k[m] || (i && p->cmdline[i - 1] != ' '))
				continue;
			wp = p->cmdline[i + 10] >= '1' && p->cmdline[i + 10] <= '9' ? p->cmdline[i + 10] - '0' : 0;
			if (wp && p->cmdline[i + 11] >= '0' && p->cmdline[i + 11] <= '9')	/* two digits: wifiprobe=10 (W3a) */
				wp = wp * 10 + (p->cmdline[i + 11] - '0');
			break;
		}
		if (wp == 1)
			wifi_probe(kv, out, gpu0_flush);
		else if (wp == 2)
			wifi_bringup(kv, out, gpu0_flush, (unsigned)wp);
		else if (wp >= 3) {
			extern void wifi_link(void (*)(const char *, uint64_t), void (*)(const char *), void (*)(void), unsigned);
			wifi_link(kv, out, gpu0_flush, (unsigned)wp);
			if (wp >= 8) {
				/* The kernel's Wi-Fi stage 3 (boot-arg s8wifi=3) needs the CLM blob, which is proprietary and cannot be in the git-built kernel:
				 * leave a copy right after the loader's DMA region: u32 length at 0x8c020000, the bytes behind it. */
				extern const unsigned char wifi_clm[], wifi_clm_end[];
				volatile unsigned char *dst = (volatile unsigned char *)0x8c020000UL;
				unsigned long n = (unsigned long)(wifi_clm_end - wifi_clm);

				dst[0] = (unsigned char)n;
				dst[1] = (unsigned char)(n >> 8);
				dst[2] = (unsigned char)(n >> 16);
				dst[3] = (unsigned char)(n >> 24);
				for (unsigned long i = 0; i < n; i++)
					dst[4 + i] = wifi_clm[i];
				kv("wifi: CLM blob left for the kernel at 0x8c020000, bytes", n);
			}
			if (wp == 9 || wp == 10 || wp == 11) {	/* W2a (tools/wifi-w2/W2-PLAN.md): stage 8 above left the firmware running; MSGBUF: MAC + version */
				extern void wifi_w2(void (*)(const char *, uint64_t), void (*)(const char *), void (*)(void));
				extern void wifi_w3(void (*)(const char *, uint64_t), void (*)(const char *), void (*)(void));
				extern void wifi_w4(void (*)(const char *, uint64_t), void (*)(const char *), void (*)(void), const char *);
				wifi_w2(kv, out, gpu0_flush);
				if (wp >= 10)	/* W3a (tools/wifi-w2/W3-PLAN.md): radio up + scan */
					wifi_w3(kv, out, gpu0_flush);
				if (wp == 11)	/* W4 (tools/wifi-w2/PROGRESS-W4.md): WPA2-PSK join with wifissid=/wifipsk= from the boot line */
					wifi_w4(kv, out, gpu0_flush, (const char *)p->cmdline);
			}
		}
	}
	/* btprobe=N: BCM4361 Bluetooth stage-0 probe (tools/bt-probe/bt_probe.c, report tools/gpu-isa/analysis/hw-19-bluetooth.md; default off) */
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
			if (d >= '1' && d <= '7')	/* 3-7 download the patch RAM (bt_fw.S, local firmware); 5 leaves the chip powered for the kernel; 6 listens; 7 replays captured commands */
				(void)bt_probe(kv, out, gpu0_flush, (unsigned)(d - '0'));
			break;
		}
	}
	/* gpuprobe=1: Stage 0 GPU identity probe (default off, no behaviour change) */
	{
		int gp = 0;
		for (int i = 0; i + 9 < BOOT_LINE_LENGTH && p->cmdline[i]; i++) {
			const char *k = "gpuprobe=";
			int m = 0;
			while (k[m] && p->cmdline[i + m] == k[m])
				m++;
			if (k[m] || (i && p->cmdline[i - 1] != ' '))
				continue;
			gp = p->cmdline[i + 9] == '1';
			break;
		}
		if (gp)
			gpu0_probe(kv, out, gpu0_flush);
	}
	/* hapticprobe=N: one vibration pulse via MAX77865 + PWM1 (tools/haptic/HAPTIC-PLAN.md; default off).
	 * 1 = 150 ms full strength, 2 = 300 ms full strength, 3 = 150 ms half strength. */
	{
		int hv = 0;
		extern void haptic_pulse(void (*)(const char *, uint64_t), void (*)(const char *), void (*)(void),
					 unsigned, unsigned);
		for (int i = 0; i + 12 < BOOT_LINE_LENGTH && p->cmdline[i]; i++) {
			const char *k = "hapticprobe=";
			int m = 0;
			while (k[m] && p->cmdline[i + m] == k[m])
				m++;
			if (k[m] || (i && p->cmdline[i - 1] != ' '))
				continue;
			hv = p->cmdline[i + 12] >= '1' && p->cmdline[i + 12] <= '3' ? p->cmdline[i + 12] - '0' : 0;
			break;
		}
		if (hv)
			haptic_pulse(kv, out, gpu0_flush, hv == 2 ? 300 : 150, hv == 3 ? 5000 : 10000);
	}
	/* smp_probe(kv, out) proved the PMU power-up (boot 19); it leaves the
	 * probed cores' PMU power on, which hid the 0 -> 0xF edge XNU needs. */
	(void)smp_probe;
	fg = 0xff40ff40U;
	out("\nJUMP TO XNU\n");
	reserve_marker();
	clean(RAMOOPS_CONSOLE, RAMOOPS_CONSOLE + RAMOOPS_CONSOLE_SIZE);
	clean(RAMOOPS_PMSG, RAMOOPS_PMSG + RAMOOPS_CONSOLE_SIZE);
	(void)ufs_write_log((const void *)prz->data, log_len);
	/* s8bigboot=1: hand XNU to Mongoose core 0 (kernel boot CPU = MPIDR 0); this A53 then powers itself off (start.S). */
	{
		int bb = 0;
		for (int i = 0; i + 11 < BOOT_LINE_LENGTH && p->cmdline[i]; i++) {
			const char *k = "s8bigboot=";
			int m = 0;
			while (k[m] && p->cmdline[i + m] == k[m])
				m++;
			if (k[m] || (i && p->cmdline[i - 1] != ' '))
				continue;
			bb = p->cmdline[i + 10] == '1';
			break;
		}
		if (bb) {
			extern int mongoose_handoff(uint64_t, uint64_t, void (*)(const char *, uint64_t), void (*)(const char *), void (*)(void));
			if (mongoose_handoff(entry_pa, dl_boot_args, kv, out, gpu0_flush) == 0)
				return 0;
			out("MONGOOSE BOOT: CPU_ON failed, booting on this core\n");
			gpu0_flush();
		}
	}
	return entry_pa;
}

/* GPU0: flush the whole log to USERDATA before each risky step */
void gpu0_flush(void)
{
	(void)ufs_write_log((const void *)prz->data, log_len);
}

/* Reset into TWRP recovery: Samsung INFORM2/INFORM3 + PMU SWRESET recipe.
 * Only used on fatal paths. PMU base as in smp_probe.c. */
#define S8_PMU_BASE		0x16480000UL
static void s8_reset_recovery(void)
{
	__asm__ volatile("dsb sy" ::: "memory");
	*(volatile uint32_t *)(S8_PMU_BASE + 0x808) = 0x12345678U;	/* INFORM2 */
	*(volatile uint32_t *)(S8_PMU_BASE + 0x80c) = 0x12345674U;	/* INFORM3 'recovery' */
	__asm__ volatile("dsb sy" ::: "memory");
	*(volatile uint32_t *)(S8_PMU_BASE + 0x400) = 1;		/* SWRESET */
	__asm__ volatile("dsb sy" ::: "memory");
	for (;;)
		__asm__ volatile("wfe");
}

void dl_exception(uint64_t slot)
{
	uint64_t esr, elr, far;
	__asm__ volatile("mrs %0, esr_el1" : "=r"(esr));
	__asm__ volatile("mrs %0, elr_el1" : "=r"(elr));
	__asm__ volatile("mrs %0, far_el1" : "=r"(far));
	fg = 0xffff4040U;
	out("\nLOADER EXCEPTION ");
	kv("slot", slot);
	kv("ESR", esr);
	kv("ELR", elr);
	kv("FAR", far);
	out("\nS8RECOV: resetting to recovery\n");
	/* push the ramoops copies of this log out of the caches first */
	clean(RAMOOPS_CONSOLE, RAMOOPS_CONSOLE + RAMOOPS_CONSOLE_SIZE);
	clean(RAMOOPS_PMSG, RAMOOPS_PMSG + RAMOOPS_CONSOLE_SIZE);
	s8_reset_recovery();
}

/* gcc may emit calls for struct copies; keep the image self-contained. */
void *memset(void *d, int c, unsigned long n)
{
	unsigned char *q = d;
	while (n--)
		*q++ = (unsigned char)c;
	return d;
}

void *memcpy(void *d, const void *s, unsigned long n)
{
	unsigned char *q = d;
	const unsigned char *r = s;
	while (n--)
		*q++ = *r++;
	return d;
}
