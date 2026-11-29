/*
 * s8x_06_ram2.c - hardware item #6 (RAM): low-bank range table for a
 * future second XNU DRAM region.  NOT WIRED IN: no existing file includes
 * or calls this yet.  Default OFF: callers must only use it when the
 * boot-arg "s8ram2" is present.  UNTESTED (not built, not run).
 *
 * Source of the ranges: Samsung kernel tree (s8kernel-tgp-p)
 *   exynos8895-dreamlte_common.dtsi memory nodes:
 *     0x080000000 + 0x3C800000   (low bank part 1, ends 0xBC800000)
 *     0x0C0000000 + 0x40000000   (low bank part 2, ends 0x100000000)
 *     0x880000000 + 0x80000000   (high bank, used by XNU today)
 *   exynos8895-rmem.dtsi reserved-memory (no-map / firmware owned):
 *     0x80002000+0x2000, 0xB1000000+0x200000 (TIMA), 0xC0000000+0x10000,
 *     0xC0400000+0xE400000, 0xD0000000+0x1400000, 0xE3C00000+0x3800000,
 *     0xE7400000+0x3400000, 0xEA800000+0x400000 (abox), 0xF3400000+0x1800000,
 *     0xF4C00000+0x9000000, 0xFDC00000+0x2000000, 0xFFC00000+0x400000
 * Everything below is additionally kept 16 KiB aligned (XNU page size)
 * and leaves the first 1 MiB of the bank alone (S-Boot / loader / ramoops
 * area; the exact location of our own shim and S-Boot data in the low
 * bank is NOT verified - see tools/gpu-isa/analysis/hw-06-ram.md).
 */
#include <stdint.h>
#include <stddef.h>

struct s8x_ram_range {
	uint64_t base;
	uint64_t size;
};

/* Conservative hole-free free ranges (16K aligned), ascending. */
static const struct s8x_ram_range s8x_ram2_ranges[] = {
	{ 0x080100000UL, 0x30F00000UL },	/* 0x80100000..0xB1000000  783 MiB */
	{ 0x0B1200000UL, 0x0B600000UL },	/* 0xB1200000..0xBC800000  182 MiB */
	{ 0x0D1400000UL, 0x12800000UL },	/* 0xD1400000..0xE3C00000  296 MiB */
	{ 0x0EAC00000UL, 0x08800000UL },	/* 0xEAC00000..0xF3400000  136 MiB */
};
#define S8X_RAM2_NRANGES (sizeof(s8x_ram2_ranges) / sizeof(s8x_ram2_ranges[0]))

/* Minimal-risk first step: hand XNU only the largest single range. */
const struct s8x_ram_range *
s8x_ram2_primary(void)
{
	return &s8x_ram2_ranges[0];
}

size_t
s8x_ram2_count(void)
{
	return S8X_RAM2_NRANGES;
}

const struct s8x_ram_range *
s8x_ram2_get(size_t i)
{
	return i < S8X_RAM2_NRANGES ? &s8x_ram2_ranges[i] : NULL;
}

/*
 * Serialise as big list of <base,size> uint64 pairs for an ADT property
 * (proposed: /chosen/memory-map "s8-ram2" or /chosen "s8ram2-ranges").
 * Returns bytes written or 0 if buf too small.
 */
size_t
s8x_ram2_serialize(void *buf, size_t len)
{
	size_t need = S8X_RAM2_NRANGES * 2 * sizeof(uint64_t);
	uint64_t *o = buf;
	size_t i;

	if (len < need)
		return 0;
	for (i = 0; i < S8X_RAM2_NRANGES; i++) {
		o[2 * i] = s8x_ram2_ranges[i].base;
		o[2 * i + 1] = s8x_ram2_ranges[i].size;
	}
	return need;
}
