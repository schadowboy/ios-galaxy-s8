/* SPDX-License-Identifier: GPL-2.0-only
 *
 * LZ4 block decoder for the loader (no libc). The loader runs with the MMU off: every data access is Device memory, so only byte accesses
 * here (unaligned multi-byte accesses would fault; the loader is built with -mstrict-align, so the compiler does not merge them either).
 *
 * Why: the kernel payload must stay below 16 MiB (ramdisk window 0x89000000..0x8a000000, the device tree lives behind it). tools/mkpayload.py --lz4
 * stores each kernel segment as [u64 raw size][LZ4 block] with bit 63 of the segment's file_size set; the loader unpacks them into XNU's RAM.
 * Format: https://github.com/lz4/lz4/blob/dev/doc/lz4_Block_format.md (raw block, no frame header).
 *
 * Returns the number of bytes written to dst, or -1 for malformed or oversized input (every length is checked against both buffers).
 */
#ifndef S8_LZ4DEC_H
#define S8_LZ4DEC_H

#include <stdint.h>

static long lz4_block_decode(uint8_t *dst, unsigned long dst_cap, const uint8_t *src, unsigned long src_len)
{
	const uint8_t *ip = src, *iend = src + src_len;
	uint8_t *op = dst, *oend = dst + dst_cap;

	while (ip < iend) {
		unsigned token = *ip++;
		unsigned long lit = token >> 4;

		if (lit == 15) {
			unsigned b;

			do {
				if (ip >= iend)
					return -1;
				b = *ip++;
				lit += b;
			} while (b == 255);
		}
		if (lit > (unsigned long)(iend - ip) || lit > (unsigned long)(oend - op))
			return -1;
		for (unsigned long i = 0; i < lit; i++)
			*op++ = *ip++;
		if (ip >= iend)
			break;			/* the last sequence carries literals only */
		if (iend - ip < 2)
			return -1;
		unsigned long off = (unsigned long)ip[0] | ((unsigned long)ip[1] << 8);

		ip += 2;
		if (off == 0 || off > (unsigned long)(op - dst))
			return -1;
		unsigned long ml = token & 15;

		if (ml == 15) {
			unsigned b;

			do {
				if (ip >= iend)
					return -1;
				b = *ip++;
				ml += b;
			} while (b == 255);
		}
		ml += 4;
		if (ml > (unsigned long)(oend - op))
			return -1;
		const uint8_t *m = op - off;

		for (unsigned long i = 0; i < ml; i++)	/* byte by byte: the match may overlap its own output */
			*op++ = *m++;
	}
	return (long)(op - dst);
}

#endif
