/*
 * s8gpud: the helper daemon of the hook-free GPU path (option C of analysis/hook-free-path.md, design in
 * analysis/helper-daemon-c-design.md). Milestone 2, step 1: only the ring. It opens the S8Mali service, makes one buffer, maps it,
 * registers it as the kernel's work ring (selector 0x78 of kernel patch 0317), then consumes entries (selector 0x79 sleeps in the
 * kernel until the producer has pushed one). With the kernel boot-arg s8ringtest=<n> the kernel pushes n synthetic "clear to colour"
 * entries; this program checks that they arrive in order and complete, and logs the result. Drawing into the target surface comes next.
 *
 *   s8gpud [IDLE_SECONDS]     leave after that many seconds without an entry once one has arrived (default 20; 0: stay forever)
 *
 * Log: /var/mobile/s8gpud.log (else /tmp/s8gpud.log), and the same lines into the kernel log through selector 0x70.
 * "S8GPUD: <what>" lines; the last one is "S8GPUD: ring test PASS" or "S8GPUD: ring test FAIL ...". NOT built or run yet (2026-12-07).
 */
#include <errno.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "s8mali_drm.h"

#define SEL_LOG 0x70
#define SEL_RING_REG 0x78
#define SEL_RING_WAIT 0x79
#define RING_BYTES 131072u
#define RING_SLOTS 1024u                        /* the kernel's limit; one shader program takes up to 74 entries (kind 4) */
#define RING_HDR 64u
#define RING_ENT 64u

/* fragment programs of the live compositor, reassembled from kind-4 entries (patch 0325) */
#define NPROG 64
#define PROGMAX 2048u
static struct {
	uint32_t total, got, lead, blk;
	int done;
	uint8_t code[PROGMAX];
} prog[NPROG];
static int prog_count[5];                       /* match, differ, not translated, not compiled, no reference */

/* render-target surfaces of the compositor's passes (kind 5), each probed once */
#define NSURF 8
static struct { uint32_t id, width, height; int done; } surf[NSURF];
static int nsurf;
static unsigned quad_ok, quad_bad;              /* kind-6 vertices */
#define NQUAD 8
static struct {                                 /* the quads of the first pass 0, for the off-screen replay */
	float v[6][7];                          /* x, y, 1/w, four varyings */
	uint32_t uni[256];                      /* fragment uniform file (kind 7) */
	unsigned have;                          /* bit per vertex received */
	int prog;                               /* program number, -1 until the uniforms arrive */
	int locked;
} quad[NQUAD];
static int replayed;
struct s8_rtex {                                /* one decoded texture for the replay; the same declaration is in s8gpud_gl.c */
	unsigned width, height;
	int linear;                             /* filtering */
	float *rgba;                            /* width * height * 4, NULL when the texture is not complete */
};
int s8gl_replay(int di, const float v[6][7], const uint32_t *uni, const uint8_t *code, unsigned len, unsigned lead, unsigned blk,
    const struct s8_rtex *tex, int ntex);

#include "../../tools/gpu-isa/core/s8gfx_sf.h"
#include "../../tools/gpu-isa/core/s8gfx_tex.h"

static struct {                                 /* patch 0325 kinds 8 and 9: the raw textures of the first pass's quads */
	uint32_t w6[6], len, got, hh, hw, hW, smp[2];
	uint8_t *data;
} rawtex[NQUAD][2];

void say(const char *fmt, ...);                 /* below */

struct texmem {
	const uint8_t *p;
	uint32_t len;
};

static uint32_t
texmem_rd(void *ctx, uint64_t va)
{
	const struct texmem *m = ctx;
	uint32_t w = 0;

	if (va < m->len) {
		memcpy(&w, m->p + va, m->len - va < 4 ? (size_t)(m->len - va) : 4);
	}
	return w;
}

/* decode one received texture to RGBA floats, with the kernel executor's rule for the A8 mask textures (their size is in a header) */
static void
decode_tex(int di, int i, struct s8_rtex *out)
{
	struct s8t_desc d;
	struct s8t_sampler smp, nearest;
	struct texmem m = { rawtex[di][i].data, rawtex[di][i].len };
	const int ok = s8t_desc_decode(&d, rawtex[di][i].w6);

	memset(out, 0, sizeof(*out));
	if (m.p == NULL || m.len == 0 || rawtex[di][i].got < m.len) {
		say("S8GPUD: replay draw %d texture %d: record %08x %08x %08x, %u of %u bytes, not usable", di, i, rawtex[di][i].w6[0],
		    rawtex[di][i].w6[1], rawtex[di][i].w6[2], rawtex[di][i].got, m.len);
		return;
	}
	if ((rawtex[di][i].w6[0] & 0xffff) == 0x8002) {
		const uint32_t hw = rawtex[di][i].hw, hh = rawtex[di][i].hh, hW = rawtex[di][i].hW;
		const uint32_t tw = hW >= hw && hW <= 4096 ? hW : hw;
		uint32_t stride = (tw + 31) & ~31u;

		if (ok == 0 && d.width > stride && d.width <= 4096) {
			stride = d.width;
		}
		s8t_desc_make(&d, 0, tw, hh, S8T_FMT_A8, S8T_LAYOUT_LINEAR, stride);
	} else if (ok != 0) {
		return;
	}
	d.va = 0;
	/*
	 * bd70: draw 1's picture comes out slanted, so its rows are longer than width * 4. Measure the row length: the candidate whose
	 * neighbouring rows differ least (alpha bytes). The record words are logged to find the field that carries it.
	 */
	if (d.layout == S8T_LAYOUT_LINEAR && s8t_bpp(d.fmt) == 4 && d.height > 8 && d.width != 0 && d.width <= 4096) {
		uint32_t best = d.pitch, tight_score = 0, best_score = 0xffffffffu;

		for (uint32_t p = d.width * 4; p <= d.width * 4 + 256; p += 4) {
			uint64_t sum = 0;
			uint32_t rows = 0;

			for (uint32_t y = 1; y < d.height && (uint64_t)y * p + d.width * 4 <= m.len; y++, rows++) {
				for (uint32_t x = 0; x < d.width; x++) {
					sum += (uint64_t)abs((int)m.p[(size_t)y * p + 4 * x + 3] - (int)m.p[(size_t)(y - 1) * p + 4 * x + 3]);
				}
			}
			if (rows != 0) {
				const uint32_t score = (uint32_t)(sum / rows);

				tight_score = p == d.width * 4 ? score : tight_score;
				if (score < best_score) {
					best_score = score;
					best = p;
				}
			}
		}
		say("S8GPUD: replay draw %d texture %d record %08x %08x %08x %08x %08x %08x: row bytes tight %u (difference %u), best %u (%u)", di, i,
		    rawtex[di][i].w6[0], rawtex[di][i].w6[1], rawtex[di][i].w6[2], rawtex[di][i].w6[3], rawtex[di][i].w6[4], rawtex[di][i].w6[5],
		    d.width * 4, tight_score, best, best_score);
		d.pitch = best;
	}
	if (d.width == 0 || d.height == 0 || d.width > 4096 || d.height > 4096 || d.width * d.height > 1024u * 1024u) {
		return;
	}
	out->rgba = malloc((size_t)d.width * d.height * 4 * sizeof(float));
	if (out->rgba == NULL) {
		return;
	}
	s8t_sampler_decode(&smp, rawtex[di][i].smp);
	nearest = smp;
	nearest.mag_linear = nearest.min_linear = 0;
	for (uint32_t y = 0; y < d.height; y++) {
		for (uint32_t x = 0; x < d.width; x++) {
			const float u = ((float)x + 0.5f) / (float)d.width, v = ((float)y + 0.5f) / (float)d.height;
			f32b ub, vb, px[4];

			memcpy(&ub, &u, 4);
			memcpy(&vb, &v, 4);
			s8t_sample(&d, &nearest, ub, vb, texmem_rd, &m, px);
			memcpy(out->rgba + 4 * ((size_t)y * d.width + x), px, sizeof(px));
		}
	}
	out->width = d.width;
	out->height = d.height;
	out->linear = smp.mag_linear;
	{       /* what is in it: non-zero source bytes, and per channel how many texels are above zero and the largest value */
		unsigned bytes = 0, lit[4] = { 0 };
		float most[4] = { 0 };

		for (uint32_t i2 = 0; i2 < m.len; i2++) {
			bytes += m.p[i2] != 0;
		}
		for (size_t t = 0; t < (size_t)d.width * d.height; t++) {
			for (int k = 0; k < 4; k++) {
				const float f = out->rgba[4 * t + k];

				lit[k] += f > 0.0f;
				most[k] = f > most[k] ? f : most[k];
			}
		}
		say("S8GPUD: replay draw %d texture %d content: %u non-zero bytes; texels above 0 r %u g %u b %u a %u; max %.2f %.2f %.2f %.2f", di, i,
		    bytes, lit[0], lit[1], lit[2], lit[3], most[0], most[1], most[2], most[3]);
	}
	say("S8GPUD: replay draw %d texture %d: %ux%u format %u layout %u, %u bytes, %s", di, i, d.width, d.height, d.fmt, d.layout, m.len,
	    smp.mag_linear ? "linear" : "nearest");
}

struct mali_ring {
	uint32_t handle, slots;
	uint64_t head;
	uint32_t tail, timeout_ms;
};
struct ring_hdr {
	uint32_t magic, slots;
	volatile uint32_t head;
	volatile uint32_t tail;
	uint32_t pad[12];
};
struct ring_ent {
	uint64_t seq;
	uint64_t ts;            /* mach_absolute_time() at the kernel's push */
	uint32_t kind, rgba, surface, width, height;
	uint32_t pad[7];
};

static FILE *logf;
static int gfd = -1;

int s8gl_start(void);                           /* s8gpud_gl.c */
void s8ram_start(void);                         /* s8gpud_ram.c */
int s8gl_clear(uint32_t rgba, uint32_t *got);
int s8gl_verify(int n, const uint8_t *code, unsigned len, unsigned lead, unsigned blk);
void s8gl_probe_surface(uint32_t id, unsigned width, unsigned height);

void
say(const char *fmt, ...)
{
	char line[240];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(line, sizeof(line) - 2, fmt, ap);
	va_end(ap);
	strlcat(line, "\n", sizeof(line));
	if (logf != NULL) {
		fputs(line, logf);
		fflush(logf);
	}
	if (gfd >= 0) {
		char text[240];

		memset(text, 0, sizeof(text));
		memcpy(text, line, strlen(line) < sizeof(text) - 1 ? strlen(line) : sizeof(text) - 1);
		drmIoctl(gfd, _IOWR('d', SEL_LOG, char[240]), text);
	}
}

int
main(int argc, char **argv)
{
	const long idle_limit = argc > 1 ? atol(argv[1]) : 20;
	struct drm_panfrost_create_bo c;
	struct mali_ring rq;
	struct ring_hdr *h;
	uint32_t tail = 0, seen = 0, bad = 0;
	uint64_t want = 1, lat_n = 0, lat_sum = 0, lat_max = 0, lat_min = ~0ULL, lat_bin[7] = { 0, 0, 0, 0, 0, 0, 0 };
	uint64_t draw_n = 0, draw_sum = 0, draw_max = 0, draw_min = ~0ULL, draw_bad = 0;
	uint64_t pass_n = 0, pass_draws = 0, pass_vs = 0, pass_fs = 0, pass_unk = 0, pass_max = 0;
	int gl_ok = 0;
	uint64_t draw3_n = 0;
	uint32_t fs_h[256], vs_h[256];
	int nfs = 0, nvs = 0;
	mach_timebase_info_data_t tb;
	time_t last = time(NULL), started = time(NULL);

	mach_timebase_info(&tb);
	/* the compositor-side helper must not be throttled like a background job: bd27 showed entries waiting hundreds of ms */
	pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
	logf = fopen("/var/mobile/s8gpud.log", "a");
	if (logf == NULL) {
		logf = fopen("/tmp/s8gpud.log", "a");
	}
	if (!s8mali_wait_service(30)) {
		say("S8GPUD: no S8Mali service");
		return 1;
	}
	gfd = drmOpenWithType("panfrost", NULL, 0);
	if (gfd < 0) {
		say("S8GPUD: open failed errno=%d kr=%#x", errno, (unsigned)s8mali_last_kr());
		return 1;
	}
	memset(&c, 0, sizeof(c));
	c.size = RING_BYTES;
	c.flags = PANFROST_BO_NOEXEC;
	if (drmIoctl(gfd, DRM_IOCTL_PANFROST_CREATE_BO, &c) != 0 || c.handle == 0) {
		say("S8GPUD: CREATE_BO failed errno=%d", errno);
		return 1;
	}
	h = hakios_drm_map(gfd, c.handle, RING_BYTES);
	if (h == (void *)-1) {
		say("S8GPUD: map failed kr=%#x", (unsigned)s8mali_last_kr());
		return 1;
	}
	memset(&rq, 0, sizeof(rq));
	rq.handle = c.handle;
	rq.slots = RING_SLOTS;
	if (drmIoctl(gfd, _IOWR('d', SEL_RING_REG, struct mali_ring), &rq) != 0) {
		say("S8GPUD: ring register failed errno=%d", errno);
		return 1;
	}
	say("S8GPUD: ring registered, handle %u, magic %#x slots %u", c.handle, h->magic, h->slots);
	{
		const uint64_t g0 = mach_absolute_time();

		gl_ok = s8gl_start();
		s8ram_start();
		say("S8GPUD: Mesa start %s after %llu ms", gl_ok ? "ok" : "FAILED", (unsigned long long)((mach_absolute_time() - g0) * tb.numer / tb.denom / 1000000));
	}
	for (int i = 0; i < NQUAD; i++) {
		quad[i].prog = -1;
	}
	for (;;) {
		memset(&rq, 0, sizeof(rq));
		rq.tail = tail;
		rq.timeout_ms = 2000;
		if (drmIoctl(gfd, _IOWR('d', SEL_RING_WAIT, struct mali_ring), &rq) != 0) {
			say("S8GPUD: ring wait failed errno=%d", errno);
			return 1;
		}
		while (tail != h->head) {
			const struct ring_ent *e = (const struct ring_ent *)((const char *)h + RING_HDR + (size_t)(tail & (RING_SLOTS - 1)) * RING_ENT);

			if (e->kind == 3) {     /* patch 0325: one draw of a real pass, with the hashes of its programs (census, nothing is drawn) */
				const uint32_t *w = (const uint32_t *)e;        /* w[5] pass, w[6] draw, w[7] count, w[8] prim, w[9] kind, w[10] blend, w[11] fs hash, w[12] vs hash, w[13] flags, w[14..15] vp x */
				int f, v;

				draw3_n++;
				for (f = 0; f < nfs && fs_h[f] != w[11]; f++) {
				}
				if (f == nfs && nfs < 256) {
					fs_h[nfs++] = w[11];
				}
				for (v = 0; v < nvs && vs_h[v] != w[12]; v++) {
				}
				if (v == nvs && nvs < 256) {
					vs_h[nvs++] = w[12];
				}
				if (draw3_n <= 40) {
					say("S8GPUD: draw %llu: pass %u draw %u count %u prim %#x kind %u blend %u fs %08x vs %08x flags %#x vp %08x %08x",
					    (unsigned long long)draw3_n, w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15]);
				}
				tail++;
				h->tail = tail;
				seen++;
				last = time(NULL);
				continue;
			}
			if (e->kind == 4) {     /* patch 0325: 28 bytes of a fragment program: w[5] number, w[6] offset, w[7] total, w[8] lead | blk << 16 */
				const uint32_t *w = (const uint32_t *)e;
				const uint32_t n = w[5], off = w[6], total = w[7];

				if (n < NPROG && total <= PROGMAX && off < total) {
					const uint32_t len = total - off < 28 ? total - off : 28;

					memcpy(prog[n].code + off, &w[9], len);
					prog[n].total = total;
					prog[n].lead = w[8] & 0xffff;
					prog[n].blk = w[8] >> 16;
					prog[n].got += len;
				}
				tail++;
				h->tail = tail;
				seen++;
				last = time(NULL);
				continue;
			}
			if (e->kind == 5) {     /* patch 0325: the IOSurface behind a pass's target: w[5] id, w[6] width, w[7] height */
				const uint32_t *w = (const uint32_t *)e;
				int i;

				for (i = 0; i < nsurf && surf[i].id != w[5]; i++) {
				}
				if (i == nsurf && nsurf < NSURF) {
					surf[i].id = w[5];
					surf[i].width = w[6];
					surf[i].height = w[7];
					nsurf++;
				}
				tail++;
				h->tail = tail;
				seen++;
				last = time(NULL);
				continue;
			}
			if (e->kind == 6) {     /* patch 0325: one vertex of a quad draw after the vertex program: w[5] pass, w[6] draw, w[7] vertex | count << 8, w[8] nvar | 0x100, w[9..11] x y 1/w, w[12..15] varyings */
				const uint32_t *w = (const uint32_t *)e;
				float f[7];

				memcpy(f, &w[9], sizeof(f));
				if (w[8] == 0xffffu) {
					quad_bad++;
				} else {
					quad_ok++;
				}
				/* keep the first pass 0 for the replay: `locked` is set once its uniforms have started and a later pass comes along */
				if (w[5] == 0 && w[6] < NQUAD && !quad[w[6]].locked && quad[w[6]].prog < 0 && (w[7] >> 8) == 6 && (w[7] & 0xff) < 6 && w[8] != 0xffffu) {
					memcpy(quad[w[6]].v[w[7] & 0xff], f, sizeof(f));
					quad[w[6]].have |= 1u << (w[7] & 0xff);
				}
				if (quad_ok + quad_bad <= 36) {
					say("S8GPUD: vertex pass %u draw %u %u/%u: nvar %u pos %.1f %.1f iw %.3f var %.3f %.3f %.3f %.3f (ok %u failed %u)", w[5], w[6],
					    w[7] & 0xff, w[7] >> 8, w[8] == 0xffffu ? 99u : (w[8] & 0xff), f[0], f[1], f[2], f[3], f[4], f[5], f[6], quad_ok, quad_bad);
				}
				tail++;
				h->tail = tail;
				seen++;
				last = time(NULL);
				continue;
			}
			if (e->kind == 7) {     /* patch 0325: fragment uniforms of a quad draw: w[5] pass, w[6] draw, w[7] first index, w[8] program number, w[9..15] words */
				const uint32_t *w = (const uint32_t *)e;

				if (w[5] == 0 && w[6] < NQUAD) {
					if (w[7] == 0 && quad[w[6]].prog >= 0) {
						quad[w[6]].locked = 1;
					}
					if (!quad[w[6]].locked && w[8] < NPROG) {
						quad[w[6]].prog = (int)w[8];
						for (uint32_t j = 0; j < 7 && w[7] + j < 256; j++) {
							quad[w[6]].uni[w[7] + j] = w[9 + j];
						}
					}
				}
				tail++;
				h->tail = tail;
				seen++;
				last = time(NULL);
				continue;
			}
			if (e->kind == 8 || e->kind == 9) {     /* patch 0325: a quad's texture: w[5] draw, w[6] index; 8: w[7] part (record / header), 9: w[7] offset */
				const uint32_t *w = (const uint32_t *)e;

				if (w[5] < NQUAD && w[6] < 2) {
					if (e->kind == 8 && w[7] == 0) {
						memcpy(rawtex[w[5]][w[6]].w6, &w[9], 24);
						if (rawtex[w[5]][w[6]].data == NULL && w[15] != 0 && w[15] <= 512u * 1024u) {
							rawtex[w[5]][w[6]].data = calloc(1, w[15]);
							rawtex[w[5]][w[6]].len = w[15];
						}
					} else if (e->kind == 8) {
						rawtex[w[5]][w[6]].hh = w[9];
						rawtex[w[5]][w[6]].hw = w[10];
						rawtex[w[5]][w[6]].hW = w[11];
						rawtex[w[5]][w[6]].smp[0] = w[12];
						rawtex[w[5]][w[6]].smp[1] = w[13];
						say("S8GPUD: texture of draw %u: address %08x, memory kind %u (surface %u), %u bytes readable", w[5], w[8], w[14] & 0xff,
						    w[14] >> 8, w[15]);
					} else if (rawtex[w[5]][w[6]].data != NULL && w[7] < rawtex[w[5]][w[6]].len) {
						const uint32_t left = rawtex[w[5]][w[6]].len - w[7], n = left < 28 ? left : 28;

						memcpy(rawtex[w[5]][w[6]].data + w[7], &w[9], n);
						rawtex[w[5]][w[6]].got += n;
					}
				}
				tail++;
				h->tail = tail;
				seen++;
				last = time(NULL);
				continue;
			}
			if (e->kind == 2) {     /* patch 0320: one decoded render pass of the AGX stand-in (decode only: nothing is drawn yet) */
				const uint32_t *w = (const uint32_t *)e;        /* e[5] draws, e[6] target lo, e[7] width, e[8] height, e[9] pass, e[10] passes, e[11] vs ok, e[12] fs ok, e[13] target flags, e[14] unknown words, e[15] target hi */

				pass_n++;
				pass_draws += w[5];
				pass_vs += w[11];
				pass_fs += w[12];
				pass_unk += w[14];
				pass_max = w[5] > pass_max ? w[5] : pass_max;
				if (pass_n <= 24) {
					say("S8GPUD: pass %llu: %ux%u target %08x%08x flags %u, pass %u of %u, draws %u (vs bytes %u, fs bytes %u), unknown words %u",
					    (unsigned long long)e->seq, w[7], w[8], w[15], w[6], w[13], w[9], w[10], w[5], w[11], w[12], w[14]);
				}
				tail++;
				h->tail = tail;
				seen++;
				last = time(NULL);
				continue;
			}
			if (e->seq != want || e->kind != 1) {
				bad++;
				say("S8GPUD: entry %u wrong: seq %llu (wanted %llu) kind %u", tail, (unsigned long long)e->seq, (unsigned long long)want, e->kind);
			}
			if (e->ts != 0) {       /* push to consume, microseconds, same clock as the kernel's stamp */
				const uint64_t d = (mach_absolute_time() - e->ts) * tb.numer / tb.denom / 1000;

				lat_n++;
				lat_sum += d;
				lat_max = d > lat_max ? d : lat_max;
				lat_min = d < lat_min ? d : lat_min;
				lat_bin[d < 100 ? 0 : d < 500 ? 1 : d < 1000 ? 2 : d < 2000 ? 3 : d < 5000 ? 4 : d < 20000 ? 5 : 6]++;
			}
			if (gl_ok && e->kind == 1) {    /* draw: clear to the colour, read a pixel back, time it */
				const uint64_t g0 = mach_absolute_time();
				uint32_t got = 0;

				if (s8gl_clear(e->rgba, &got)) {
					const uint64_t d = (mach_absolute_time() - g0) * tb.numer / tb.denom / 1000;

					draw_n++;
					draw_sum += d;
					draw_max = d > draw_max ? d : draw_max;
					draw_min = d < draw_min ? d : draw_min;
					if (got != e->rgba) {
						draw_bad++;
						if (draw_bad <= 5) {
							say("S8GPUD: entry %llu drew %08x, wanted %08x", (unsigned long long)e->seq, got, e->rgba);
						}
					}
				}
			}
			want = e->seq + 1;
			tail++;
			h->tail = tail;
			seen++;
			last = time(NULL);
		}
		for (int i = 0; gl_ok && i < nsurf; i++) {
			if (!surf[i].done) {
				surf[i].done = 1;
				s8gl_probe_surface(surf[i].id, surf[i].width, surf[i].height);
				break;
			}
		}
		/* with the ring drained: translate, compile and check at most one complete program, so the ring is looked at again soon */
		for (int n = 0; gl_ok && n < NPROG; n++) {
			if (!prog[n].done && prog[n].total != 0 && prog[n].got >= prog[n].total) {
				const int r = s8gl_verify(n, prog[n].code, prog[n].total, prog[n].lead, prog[n].blk);

				prog[n].done = 1;
				if (r >= 0 && r < 5) {
					prog_count[r]++;
				}
				say("S8GPUD: programs so far: %d match, %d differ, %d not translated, %d not compiled, %d without reference",
				    prog_count[0], prog_count[1], prog_count[2], prog_count[3], prog_count[4]);
				break;
			}
		}
		/* once, when the first pass's draws and their programs are complete: draw them in order into an off-screen buffer */
		if (gl_ok && !replayed && quad[0].have == 0x3f && quad[0].prog >= 0 && prog[quad[0].prog].done && (quad[0].locked || time(NULL) - last >= 3)) {       /* time() counts whole seconds: bd71 drew mid-transfer with >= 1 */
			unsigned done = 0, total = 0;

			replayed = 1;
			for (int i = 0; i < NQUAD; i++) {
				const int n = quad[i].prog;

				if (quad[i].have == 0x3f && n >= 0 && prog[n].total != 0 && prog[n].got >= prog[n].total) {
					total++;
					struct s8_rtex tex[2];
					int ntex = 0;

					memset(tex, 0, sizeof(tex));
					while (ntex < 2 && rawtex[i][ntex].w6[0] != 0) {
						decode_tex(i, ntex, &tex[ntex]);
						ntex++;
					}
					done += (unsigned)s8gl_replay(i, quad[i].v, quad[i].uni, prog[n].code, prog[n].total, prog[n].lead, prog[n].blk, tex, ntex);
					free(tex[0].rgba);
					free(tex[1].rgba);
				}
			}
			say("S8GPUD: replay of the first pass: %u of %u quads drawn off screen", done, total);
		}
		if (seen > 0 && idle_limit > 0 && time(NULL) - last >= idle_limit) {
			break;
		}
		if (seen == 0 && time(NULL) - started >= 120) { /* no producer (no kernel boot-arg s8ringtest): do not stay around */
			say("S8GPUD: no entry in 120 s, leaving");
			return 0;
		}
	}
	say("S8GPUD: consumed %u entries, %u wrong, last seq %llu", seen, bad, (unsigned long long)(want - 1));
	say("S8GPUD: push to consume %llu entries: min %llu avg %llu max %llu us; <100us %llu <500 %llu <1ms %llu <2ms %llu <5ms %llu <20ms %llu more %llu",
	    (unsigned long long)lat_n, (unsigned long long)(lat_n ? lat_min : 0), (unsigned long long)(lat_n ? lat_sum / lat_n : 0),
	    (unsigned long long)lat_max, (unsigned long long)lat_bin[0], (unsigned long long)lat_bin[1], (unsigned long long)lat_bin[2],
	    (unsigned long long)lat_bin[3], (unsigned long long)lat_bin[4], (unsigned long long)lat_bin[5], (unsigned long long)lat_bin[6]);
	say("S8GPUD: decoded passes %llu: %llu draws (most in one pass %llu), vertex program bytes mapped for %llu, fragment for %llu, unknown stream words %llu",
	    (unsigned long long)pass_n, (unsigned long long)pass_draws, (unsigned long long)pass_max, (unsigned long long)pass_vs,
	    (unsigned long long)pass_fs, (unsigned long long)pass_unk);
	say("S8GPUD: draw census: %llu draws, %d distinct fragment programs, %d distinct vertex programs (hash of the first 64 bytes)",
	    (unsigned long long)draw3_n, nfs, nvs);
	say("S8GPUD: draws %llu, wrong pixel %llu: clear+finish+readback min %llu avg %llu max %llu us", (unsigned long long)draw_n, (unsigned long long)draw_bad,
	    (unsigned long long)(draw_n ? draw_min : 0), (unsigned long long)(draw_n ? draw_sum / draw_n : 0), (unsigned long long)draw_max);
	say(seen > 0 && bad == 0 ? "S8GPUD: ring test PASS" : "S8GPUD: ring test FAIL");
	say(gl_ok && draw_n == seen && draw_bad == 0 ? "S8GPUD: draw test PASS" : "S8GPUD: draw test FAIL");
	return seen > 0 && bad == 0 ? 0 : 1;
}
