/*
 * s8gfx_xlate.h: translate an A11 (G10) fragment program into GLSL ES 3.10, for running iOS shaders on the Mali.
 *
 * The output keeps the AGX register file as `uint r[64]` and performs every instruction the way the interpreter in
 * s8gfx_frag.h does (s8f_step_frag / s8f_run), so the two can be compared pixel by pixel (tests/xlate_test.c). What is
 * ASSUMED in the interpreter is therefore ASSUMED here too. Differences that remain: GLSL decides how f32 -> f16 rounds,
 * and texture coordinates are taken as normalized.
 *
 * Inputs of the generated shader:  `in vec4 s8_v0` (the interpolated varying), `uniform uint s8_uni[]` (the uniform
 * file, indexed by half-register index like s8f_ctx.uni), `uniform sampler2D s8_t<unit>`. Output: `s8_color`, which is
 * also the destination pixel (GL_EXT_shader_framebuffer_fetch) when the program loads the tile.
 */
#ifndef S8GFX_XLATE_H
#define S8GFX_XLATE_H

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "s8gfx_frag.h"

struct s8x_info {
	int uses_tile;                  /* reads the destination pixel */
	int uses_varying;
	unsigned nuni;                  /* highest uniform index used + 1 */
	uint64_t texmask;               /* texture units sampled */
	uint8_t fail_op;                /* first instruction that cannot be translated */
	unsigned fail_pc;
};

struct s8x_buf { char * p; size_t cap, len; int full; };

static inline void
s8x_put(struct s8x_buf * o, const char * fmt, ...)
{
	va_list ap;
	int n;

	if (o->full) {
		return;
	}
	va_start(ap, fmt);
	n = vsnprintf(o->p + o->len, o->cap - o->len, fmt, ap);
	va_end(ap);
	if (n < 0 || (size_t)n >= o->cap - o->len) {
		o->full = 1;
		return;
	}
	o->len += (size_t)n;
}

/* a 16-bit ALU source: half register or 8-bit minifloat immediate (s8f_h16src) */
static inline void
s8x_h16(char * s, size_t n, uint8_t v)
{
	if ((v >> 6) >= 2) {
		snprintf(s, n, "gh(%u)", v & 0x3f);
	} else {
		snprintf(s, n, "uintBitsToFloat(0x%08xu)", (unsigned)sf_minifloat(v));
	}
}

static inline void
s8x_f32reg(char * s, size_t n, uint8_t v)
{
	snprintf(s, n, "uintBitsToFloat(r[%u])", (v & 0x3f) >> 1);
}

static inline void
s8x_imm(char * s, size_t n, uint8_t v)
{
	snprintf(s, n, "uintBitsToFloat(0x%08xu)", (unsigned)sf_minifloat(v));
}

/* integer sources (s8f_s16 / s8f_s32): register when bits 7:6 are 10 or 11, else the byte itself */
static inline void
s8x_s16(char * s, size_t n, uint8_t v)
{
	if ((v >> 6) >= 2) {
		snprintf(s, n, "ghu(%u)", v & 0x3f);
	} else {
		snprintf(s, n, "%uu", v);
	}
}

static inline void
s8x_s32(char * s, size_t n, uint8_t v)
{
	if ((v >> 6) >= 2) {
		snprintf(s, n, "r[%u]", (v & 0x3f) >> 1);
	} else {
		snprintf(s, n, "%uu", v);
	}
}

/* translate one instruction; returns its length, 0 if it cannot be translated, -1 at the end marker */
static inline int
s8x_step(struct s8x_buf * o, struct s8x_info * info, const uint8_t * b, unsigned avail, unsigned * last_iter)
{
	const uint8_t op = b[0];
	const unsigned len = s8f_len(b, avail);
	char a[40], m[40], c[40];
	unsigned k;

	if (len == 0 || len > avail) {
		return 0;
	}
	switch (op) {
	case 0x08:
		return -1;
	case 0x38: case 0x48: case 0x58: case 0x75:             /* waits and pixel ordering: nothing to do for one fragment */
		return (int)len;
	case 0x51: {
		const int nch = (b[2] >> 6) ? (b[2] >> 6) : 4;
		const unsigned d = b[1] >> 2;

		*last_iter = d;
		info->uses_varying = 1;
		for (k = 0; k < (unsigned)nch; k++) {
			if (b[1] & 2) {
				s8x_put(o, "  r[%u] = floatBitsToUint(s8_v0[%u]);\n", (d / 2 + k) & 63, k);
			} else {
				s8x_put(o, "  sh(%u, s8_v0[%u]);\n", d + k, k);
			}
		}
		return (int)len;
	}
	case 0x79: case 0xf9:
		info->uses_tile = 1;
		if (op == 0x79 && b[6] == 0xfa && b[7] == 0xff) {
			for (k = 0; k < 4; k++) {
				s8x_put(o, "  r[%u] = floatBitsToUint(s8_color[%u]);\n", k, k);
			}
		} else {
			for (k = 0; k < 4; k++) {
				s8x_put(o, "  sh(%u, s8_color[%u]);\n", (b[1] >> 2) + k, k);
			}
		}
		return (int)len;
	case 0x21: {
		const unsigned mask = b[4] & 15, d = b[1] >> 2, unit = b[5] & 63, uv = (*last_iter / 2) & 63;
		unsigned j = 0;

		info->texmask |= 1ULL << unit;
		s8x_put(o, "  { vec4 t = texture(s8_t%u, vec2(uintBitsToFloat(r[%u]), uintBitsToFloat(r[%u])));\n", unit, uv, (uv + 1) & 63);
		for (k = 0; k < 4; k++) {
			if ((mask >> k) & 1) {
				if (b[9] & 0x10) {
					s8x_put(o, "    sh(%u, t[%u]);\n", d + j, k);
				} else {
					s8x_put(o, "    r[%u] = floatBitsToUint(t[%u]);\n", ((d >> 1) + j) & 63, k);
				}
				j++;
			}
		}
		s8x_put(o, "  }\n");
		return (int)len;
	}
	case 0xc6:
		snprintf(a, sizeof(a), "%sgh(%u)", (b[4] & 0x02) ? "-" : "", b[2] & 0x3f);
		s8x_h16(m, sizeof(m), b[3]);
		s8x_h16(c, sizeof(c), b[5]);
		s8x_put(o, "  sh(%u, %s * %s + %s);\n", b[1] >> 2, a, m, c);
		return (int)len;
	case 0x46: case 0x86:
		snprintf(a, sizeof(a), "%sgh(%u)", (b[4] & 0x02) ? "-" : "", b[2] & 0x3f);
		s8x_h16(m, sizeof(m), b[3]);
		s8x_put(o, "  sh(%u, %s %c %s);\n", b[1] >> 2, a, op == 0x46 ? '*' : '+', m);
		return (int)len;
	case 0xf6: case 0x76:
		snprintf(a, sizeof(a), "gh(%u)", b[2] & 0x3f);
		s8x_h16(m, sizeof(m), b[3]);
		s8x_put(o, "  sh(%u, (%s %c %s) ? %s : %s);\n", b[1] >> 2, a, op == 0x76 ? '<' : '>', m, a, m);
		return (int)len;
	case 0xfa: case 0x7a:                                   /* f32 max / min */
		s8x_f32reg(a, sizeof(a), b[2]);
		if (b[4] & 0x20) {
			s8x_f32reg(m, sizeof(m), b[3]);
		} else if ((b[3] >> 6) >= 2) {
			snprintf(m, sizeof(m), "gh(%u)", b[3] & 0x3f);
		} else {
			s8x_imm(m, sizeof(m), b[3]);
		}
		s8x_put(o, "  r[%u] = floatBitsToUint((%s %c %s) ? %s : %s);\n", (b[1] >> 3) & 63, a, op == 0x7a ? '<' : '>', m, a, m);
		return (int)len;
	case 0x1a: case 0x5a: case 0x9a: case 0xda:             /* f32 multiply (ASSUMED, as in the interpreter) */
		s8x_f32reg(a, sizeof(a), b[2]);
		if (b[3] >> 6) {
			s8x_f32reg(m, sizeof(m), b[3]);
		} else {
			s8x_imm(m, sizeof(m), b[3]);
		}
		s8x_put(o, "  r[%u] = floatBitsToUint(%s * %s);\n", (b[1] >> 3) & 63, a, m);
		return (int)len;
	case 0x16: case 0x56: case 0x96: case 0xd6: case 0x36: case 0xb6: {     /* f16 compare-select (ASSUMED) */
		static const char * const cond[8] = { "==", "<", ">", "==", "==", ">=", "<=", "==" };
		char x[40], y[40];

		snprintf(a, sizeof(a), "gh(%u)", b[2] & 0x3f);
		if (b[3] >> 6) {
			snprintf(m, sizeof(m), "gh(%u)", b[3] & 0x3f);
		} else {
			s8x_imm(m, sizeof(m), b[3]);
		}
		if (b[5] >> 6) {
			snprintf(x, sizeof(x), "ghu(%u)", b[5] & 0x3f);
		} else {
			snprintf(x, sizeof(x), "0x%04xu", (unsigned)sf_f2h(sf_minifloat(b[5])));
		}
		if (b[6] >> 6) {
			snprintf(y, sizeof(y), "ghu(%u)", b[6] & 0x3f);
		} else {
			snprintf(y, sizeof(y), "0x%04xu", (unsigned)sf_f2h(sf_minifloat(b[6])));
		}
		s8x_put(o, "  shu(%u, (%s %s %s) ? %s : %s);\n", b[1] >> 2, a, cond[b[7] >> 5], m, x, y);
		return (int)len;
	}
	case 0x0a:                                              /* unary: only rcp and sqrt are known */
		s8x_f32reg(a, sizeof(a), b[2]);
		if ((b[3] & 0x3f) == 0x04) {
			s8x_put(o, "  r[%u] = floatBitsToUint(1.0 / %s);\n", (b[1] >> 3) & 63, a);
		} else if ((b[3] & 0x3f) == 0x0c) {
			s8x_put(o, "  r[%u] = floatBitsToUint(sqrt(%s));\n", (b[1] >> 3) & 63, a);
		} else {
			return 0;
		}
		return (int)len;
	case 0x0e: case 0x4e:                                   /* integer add, 6 B */
		if (len != 6) {
			return 0;
		}
		if (b[4] & 15) {
			s8x_s32(a, sizeof(a), b[2]);
			s8x_s32(m, sizeof(m), b[3]);
			s8x_put(o, "  r[%u] = %s + %s;\n", (b[1] >> 3) & 63, a, m);
		} else {
			s8x_s16(a, sizeof(a), b[2]);
			s8x_s16(m, sizeof(m), b[3]);
			s8x_put(o, "  shu(%u, (%s + %s) & 0xffffu);\n", b[1] >> 2, a, m);
		}
		return (int)len;
	case 0x8e:                                              /* 16-bit multiply-add, 8 B */
		if (len != 8 || (b[4] & 15)) {
			return 0;
		}
		s8x_s16(a, sizeof(a), b[2]);
		s8x_s16(m, sizeof(m), b[3]);
		s8x_s16(c, sizeof(c), b[6]);
		s8x_put(o, "  shu(%u, (%s * %s + %s) & 0xffffu);\n", b[1] >> 2, a, m, c);
		return (int)len;
	case 0x7e: {                                            /* bit operation with a truth table in b4 >> 4 */
		const unsigned tt = b[4] >> 4;
		const int w32 = (b[4] & 15) != 0;
		char bb[48], expr[200];
		size_t used = 0;

		if (w32) {
			s8x_s32(a, sizeof(a), b[2]);
		} else {
			s8x_s16(a, sizeof(a), b[2]);
		}
		if ((b[3] >> 6) >= 2) {
			if (w32) {
				s8x_s32(bb, sizeof(bb), b[3]);
			} else {
				s8x_s16(bb, sizeof(bb), b[3]);
			}
		} else {
			uint32_t v = (uint32_t)b[3] | ((uint32_t)((b[5] >> 4) & 3) << 6);

			if (!w32) {
				v = (uint32_t)(uint16_t)(int16_t)(int8_t)v;     /* the 16-bit form sign-extends (ASSUMED) */
			}
			snprintf(bb, sizeof(bb), "0x%xu", v);
		}
		used += (size_t)snprintf(expr + used, sizeof(expr) - used, "0u");
		if (tt & 1) used += (size_t)snprintf(expr + used, sizeof(expr) - used, " | (~%s & ~%s)", a, bb);
		if (tt & 2) used += (size_t)snprintf(expr + used, sizeof(expr) - used, " | (%s & ~%s)", a, bb);
		if (tt & 4) used += (size_t)snprintf(expr + used, sizeof(expr) - used, " | (~%s & %s)", a, bb);
		if (tt & 8) used += (size_t)snprintf(expr + used, sizeof(expr) - used, " | (%s & %s)", a, bb);
		if (w32) {
			s8x_put(o, "  r[%u] = %s;\n", (b[1] >> 3) & 63, expr);
		} else {
			s8x_put(o, "  shu(%u, (%s) & 0xffffu);\n", b[1] >> 2, expr);
		}
		return (int)len;
	}
	case 0xa2: case 0xe2: {                                 /* get_sr (ASSUMED): 0x10 / 0x11 pixel x / y, 0x30 / 0x31 position in the 32x32 tile */
		const char axis = (b[2] & 1) ? 'y' : 'x';
		char v[48];

		if (b[2] == 0x10 || b[2] == 0x11) {
			snprintf(v, sizeof(v), "uint(gl_FragCoord.%c)", axis);
		} else if (b[2] == 0x30 || b[2] == 0x31) {
			snprintf(v, sizeof(v), "(uint(gl_FragCoord.%c) & 31u)", axis);
		} else {
			return 0;                                       /* sr 0, 1, 6, 8: meaning unknown */
		}
		if (op == 0xa2) {
			s8x_put(o, "  shu(%u, %s & 0xffffu);\n", b[1], v);
		} else {
			s8x_put(o, "  r[%u] = %s;\n", (b[1] >> 1) & 63, v);
		}
		return (int)len;
	}
	case 0xbe: {                                            /* conversions between integers and floats (32-bit modes only) */
		s8x_s32(a, sizeof(a), b[3]);
		switch (b[2] & 0x3f) {
		case 8:  s8x_put(o, "  r[%u] = uint(max(uintBitsToFloat(%s), 0.0));\n", (b[1] >> 3) & 63, a); break;
		case 9:  s8x_put(o, "  r[%u] = uint(int(uintBitsToFloat(%s)));\n", (b[1] >> 3) & 63, a); break;
		case 10: s8x_put(o, "  r[%u] = floatBitsToUint(float(%s));\n", (b[1] >> 3) & 63, a); break;
		case 11: s8x_put(o, "  r[%u] = floatBitsToUint(float(int(%s)));\n", (b[1] >> 3) & 63, a); break;
		default: return 0;
		}
		return (int)len;
	}
	case 0x4a: case 0x8a: {
		const unsigned d = ((b[1] - 1) / 8) & 63;

		if (!(b[4] & 0x04) && (b[2] & 0x3f) >= 4) {
			snprintf(a, sizeof(a), "gh(%u)", b[2] & 0x3f);
		} else {
			s8x_f32reg(a, sizeof(a), b[2]);
		}
		if (b[4] & 0x20) {
			s8x_f32reg(m, sizeof(m), b[3]);
		} else if ((b[3] >> 6) >= 2) {
			snprintf(m, sizeof(m), "gh(%u)", b[3] & 0x3f);
		} else {
			s8x_imm(m, sizeof(m), (uint8_t)(b[3] | (((b[5] >> 4) & 3) << 6)));
		}
		s8x_put(o, "  r[%u] = floatBitsToUint(%s%s %c %s);\n", d, (b[4] & 0x02) ? "-" : "", a, op == 0x4a ? '*' : '+', m);
		return (int)len;
	}
	case 0xca: {
		const unsigned d = ((b[1] - 1) / 8) & 63;

		s8x_f32reg(a, sizeof(a), b[2]);
		if (b[4] & 0x20) {
			s8x_f32reg(m, sizeof(m), b[3]);
		} else {
			s8x_imm(m, sizeof(m), (uint8_t)(b[3] | ((b[4] >> 6) << 6)));
		}
		if (b[6] & 0x04) {
			s8x_f32reg(c, sizeof(c), b[5]);
		} else {
			s8x_imm(c, sizeof(c), b[5]);
		}
		s8x_put(o, "  r[%u] = floatBitsToUint(%s%s * %s %c %s%s);\n", d, (b[7] & 0x10) ? "clamp(" : "(", a, m,
		    (b[7] & 0x80) ? '-' : '+', c, (b[7] & 0x10) ? ", 0.0, 1.0)" : ")");
		return (int)len;
	}
	case 0x52: case 0xd2:
		s8x_put(o, "  r[%u] = 0x%02x%02x%02x%02xu;\n", (b[1] / 2) & 63, b[5], b[4], b[3], b[2]);
		return (int)len;
	case 0x92: case 0x11: case 0x12:
		s8x_put(o, "  shu(%u, 0x%02x%02xu);\n", b[1], b[3], b[2]);
		return (int)len;
	case 0x02:
		s8x_put(o, "  shu(%u, ghu(%u));\n", b[1], b[2]);
		return (int)len;
	case 0x82:
		if ((unsigned)(b[2] & ~1) + 1 > info->nuni) {
			info->nuni = (unsigned)(b[2] & ~1) + 1;
		}
		s8x_put(o, "  shu(%u, (s8_uni[%u] >> %u) & 0xffffu);\n", b[1], b[2] & ~1u, (b[2] & 1) * 16u);
		return (int)len;
	case 0xc2: case 0x42:
		if ((unsigned)b[2] + 1 > info->nuni) {
			info->nuni = (unsigned)b[2] + 1;
		}
		s8x_put(o, "  r[%u] = s8_uni[%u];\n", (b[1] >> 1) & 63, b[2]);
		return (int)len;
	case 0x09: case 0x89: {
		/* b6 bit 1 selects the f32 registers (test scenes, `.. f2 ff`); otherwise the f16 halves (live compositor, `.. f0 ff`) */
		const unsigned mask = b[6] >> 4;
		const int full = op == 0x09 && (b[6] & 0x02) != 0;
		char ch[4][40];
		unsigned j = 0;

		for (k = 0; k < 4; k++) {
			if (full) {
				snprintf(ch[k], sizeof(ch[k]), "uintBitsToFloat(r[%u])", k);
			} else if ((mask >> k) & 1) {
				snprintf(ch[k], sizeof(ch[k]), "gh(%u)", j++);
			} else {
				snprintf(ch[k], sizeof(ch[k]), "%s", k == 3 ? "1.0" : "0.0");
			}
		}
		s8x_put(o, "  s8_color = vec4(%s, %s, %s, %s);\n", ch[0], ch[1], ch[2], ch[3]);
		return (int)len;
	}
	default:
		return 0;
	}
}

/* translate the program at p (its first instruction) into out; returns 1 on success */
static inline int
s8x_translate(const uint8_t * p, unsigned len, char * out, size_t cap, struct s8x_info * info)
{
	static const char helpers[] =
	    "uint r[64];\n"
	    "uint ghu(int i) { uint w = r[i >> 1]; return (i & 1) != 0 ? w >> 16 : w & 0xffffu; }\n"
	    "float gh(int i) { return unpackHalf2x16(ghu(i)).x; }\n"
	    "void shu(int i, uint v) { int k = i >> 1; r[k] = (i & 1) != 0 ? (r[k] & 0xffffu) | (v << 16) : (r[k] & 0xffff0000u) | v; }\n"
	    "void sh(int i, float f) { shu(i, packHalf2x16(vec2(f, 0.0)) & 0xffffu); }\n";
	static char body[32768];
	struct s8x_buf bo = { body, sizeof(body), 0, 0 };
	struct s8x_buf o = { out, cap, 0, 0 };
	unsigned pc = 0, last_iter = 0, u;
	int ended = 0;

	memset(info, 0, sizeof(*info));
	body[0] = 0;
	while (pc + 2 <= len) {
		const int n = s8x_step(&bo, info, p + pc, len - pc, &last_iter);

		if (n < 0) {
			ended = 1;
			break;
		}
		if (n == 0) {
			info->fail_op = p[pc];
			info->fail_pc = pc;
			return 0;
		}
		pc += (unsigned)n;
	}
	if (!ended || bo.full) {
		info->fail_pc = pc;
		return 0;
	}
	s8x_put(&o, "#version 310 es\n");
	if (info->uses_tile) {
		s8x_put(&o, "#extension GL_EXT_shader_framebuffer_fetch : require\n");
	}
	s8x_put(&o, "precision highp float;\nprecision highp int;\nprecision highp sampler2D;\n");
	s8x_put(&o, "in vec4 s8_v0;\n");
	if (info->nuni) {
		s8x_put(&o, "uniform uint s8_uni[%u];\n", info->nuni);
	}
	for (u = 0; u < 64; u++) {
		if ((info->texmask >> u) & 1) {
			s8x_put(&o, "uniform sampler2D s8_t%u;\n", u);
		}
	}
	s8x_put(&o, "layout(location = 0) %s vec4 s8_color;\n", info->uses_tile ? "inout" : "out");
	s8x_put(&o, "%svoid main() {\n  for (int i = 0; i < 64; i++) r[i] = 0u;\n%s}\n", helpers, body);
	return !o.full;
}

#endif /* S8GFX_XLATE_H */
