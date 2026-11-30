/* Host test for shim/dreamlte/lz4dec.h: lz4dec_test <raw file> <lz4 block file>; decodes the block and compares it with the raw file.
 * Built with the loader's own flags minus -ffreestanding differences (see tools/lz4-selftest.sh). Exit 0 = identical. */
#include <stdio.h>
#include <stdlib.h>
#include "../shim/dreamlte/lz4dec.h"

static unsigned char *slurp(const char *path, unsigned long *n)
{
	FILE *f = fopen(path, "rb");
	unsigned char *b;

	if (!f) { perror(path); exit(2); }
	fseek(f, 0, SEEK_END);
	*n = (unsigned long)ftell(f);
	fseek(f, 0, SEEK_SET);
	b = malloc(*n ? *n : 1);
	if (fread(b, 1, *n, f) != *n) { perror("read"); exit(2); }
	fclose(f);
	return b;
}

int main(int argc, char **argv)
{
	unsigned long rn, cn;
	unsigned char *raw, *comp, *out;
	long r;

	if (argc != 3) { fprintf(stderr, "usage: %s raw lz4\n", argv[0]); return 2; }
	raw = slurp(argv[1], &rn);
	comp = slurp(argv[2], &cn);
	out = malloc(rn + 16);
	r = lz4_block_decode(out, rn, comp, cn);
	if (r != (long)rn) { printf("FAIL: decoded %ld bytes, expected %lu\n", r, rn); return 1; }
	for (unsigned long i = 0; i < rn; i++)
		if (out[i] != raw[i]) { printf("FAIL: first difference at byte %lu\n", i); return 1; }
	/* every truncation of the compressed data must be rejected or produce no more than the real data, never write outside out[] */
	for (unsigned long cut = 1; cut < 64 && cut < cn; cut++) {
		long t = lz4_block_decode(out, rn, comp, cn - cut);
		if (t > (long)rn) { printf("FAIL: truncated input wrote %ld bytes\n", t); return 1; }
	}
	printf("OK: %lu bytes identical (compressed %lu, %.1f%%)\n", rn, cn, 100.0 * (double)cn / (double)rn);
	return 0;
}
