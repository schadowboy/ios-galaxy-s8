/*
 * xlate_test [-p] <program file>...: translate fragment programs with core/s8gfx_xlate.h, compile them with the host's OpenGL ES 3.1
 * (Mesa, surfaceless EGL), draw one pixel with random varyings / destination / uniforms / texel and compare with the interpreter
 * (core/s8gfx_frag.h). A file named f_<va>_<lead>_<blk> is a census dump: the start is found with s8f_start_image; any other file
 * starts at byte 0. -p prints the GLSL. Textures are 1x1, so coordinate handling and filtering are NOT covered.
 * Build: gcc -O1 -I../core xlate_test.c -lEGL -lGLESv2 -lm
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>

#include "s8gfx_sf.h"
#include "s8gfx_tex.h"

static f32b texel[4];
static void test_sample(const struct s8t_desc * d, const struct s8t_sampler * s, f32b u, f32b v, uint32_t (*rd)(void *, uint64_t), void * ctx, f32b * out)
{
	(void)d; (void)s; (void)u; (void)v; (void)rd; (void)ctx;
	memcpy(out, texel, sizeof(texel));
}
static uint32_t test_rd(void * ctx, uint64_t va) { (void)ctx; (void)va; return 0; }
#define s8t_sample test_sample
#include "s8gfx_frag.h"
#include "s8gfx_xlate.h"

static float rnd(void) { return (float)(rand() % 1001) / 1000.0f; }
static f32b bits(float f) { f32b b; memcpy(&b, &f, 4); return b; }
static float flt(f32b b) { float f; memcpy(&f, &b, 4); return f; }
static int unorm(float f) { if (!(f > 0)) return 0; if (f > 1) return 255; return (int)lrintf(f * 255.0f); }

static GLuint shader(GLenum kind, const char * src)
{
	GLuint s = glCreateShader(kind);
	GLint ok = 0;
	char log[2048];

	glShaderSource(s, 1, &src, NULL);
	glCompileShader(s);
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		glGetShaderInfoLog(s, sizeof(log), NULL, log);
		printf("compile error: %s\n", log);
		return 0;
	}
	return s;
}

static int gl_init(void)
{
	PFNEGLGETPLATFORMDISPLAYEXTPROC gpd = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
	static const EGLint ctx[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 1, EGL_NONE };
	EGLDisplay d = gpd ? gpd(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL) : EGL_NO_DISPLAY;
	EGLContext c;
	GLuint rb, fb;

	if (d == EGL_NO_DISPLAY || !eglInitialize(d, NULL, NULL) || !eglBindAPI(EGL_OPENGL_ES_API)) {
		return 0;
	}
	c = eglCreateContext(d, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ctx);
	if (c == EGL_NO_CONTEXT || !eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, c)) {
		return 0;
	}
	glGenRenderbuffers(1, &rb);
	glBindRenderbuffer(GL_RENDERBUFFER, rb);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 1, 1);
	glGenFramebuffers(1, &fb);
	glBindFramebuffer(GL_FRAMEBUFFER, fb);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
	glViewport(0, 0, 1, 1);
	return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

int main(int argc, char ** argv)
{
	static const char vs[] = "#version 310 es\nuniform vec4 var0;\nout vec4 s8_v0;\nvoid main() { vec2 p = vec2((gl_VertexID & 1) * 4 - 1, (gl_VertexID & 2) * 2 - 1); s8_v0 = var0; gl_Position = vec4(p, 0.0, 1.0); }\n";
	static uint8_t p[8192];
	static char glsl[65536];
	int print = 0, same = 0, differ = 0, untranslated = 0, nofb = 0;
	GLuint v;

	if (!gl_init()) {
		printf("no OpenGL ES 3.1 context\n");
		return 2;
	}
	printf("renderer: %s\n", (const char *)glGetString(GL_RENDERER));
	v = shader(GL_VERTEX_SHADER, vs);
	for (int a = 1; a < argc; a++) {
		const char * name = strrchr(argv[a], '/') ? strrchr(argv[a], '/') + 1 : argv[a];
		unsigned va = 0, lead = 0, blk = 0, len, start = 0, worst = 0;
		struct s8x_info info;
		GLuint fs, prog;
		GLint ok = 0;
		FILE * f;
		int bad = 0;

		if (strcmp(argv[a], "-p") == 0) {
			print = 1;
			continue;
		}
		if ((f = fopen(argv[a], "rb")) == NULL) {
			continue;
		}
		len = (unsigned)fread(p, 1, sizeof(p), f);
		fclose(f);
		if (sscanf(name, "f_%x_%x_%x", &va, &lead, &blk) == 3) {
			if (!s8f_start_image(p, len, blk == 0xffffffffu ? (unsigned)-1 : blk, lead, &start)) {
				start = lead;
			}
		}
		if (!s8x_translate(p + start, len - start, glsl, sizeof(glsl), &info)) {
			printf("%s: not translated (opcode %02x at %x)\n", name, info.fail_op, info.fail_pc);
			untranslated++;
			continue;
		}
		if (print) {
			printf("%s", glsl);
		}
		fs = shader(GL_FRAGMENT_SHADER, glsl);
		if (!fs) {
			nofb++;
			continue;
		}
		prog = glCreateProgram();
		glAttachShader(prog, v);
		glAttachShader(prog, fs);
		glLinkProgram(prog);
		glGetProgramiv(prog, GL_LINK_STATUS, &ok);
		if (!ok) {
			printf("%s: link failed\n", name);
			nofb++;
			continue;
		}
		glUseProgram(prog);
		srand(va + len);
		for (int round = 0; round < 64; round++) {
			static struct s8f_ctx c;
			float var[4], dst[4], tx[4];
			uint8_t d8[4], t8[4], px[4];
			uint32_t uni[S8F_NUNI];
			char n[24];

			for (int k = 0; k < 4; k++) {
				var[k] = rnd();
				d8[k] = (uint8_t)(rand() & 255);
				t8[k] = (uint8_t)(rand() & 255);
				dst[k] = d8[k] / 255.0f;
				tx[k] = t8[k] / 255.0f;
				texel[k] = bits(tx[k]);
			}
			for (unsigned k = 0; k < S8F_NUNI; k++) {
				float h = rnd();
				uni[k] = (uint32_t)sf_f2h(bits(h)) | ((uint32_t)sf_f2h(bits(rnd())) << 16);
			}
			memset(&c, 0, sizeof(c));
			c.varying = (const f32b *)var;
			c.tile = ((uint32_t)d8[0] << 16) | ((uint32_t)d8[1] << 8) | d8[2] | ((uint32_t)d8[3] << 24);
			c.has_tile = 1;
			c.ntex = 1;
			c.trd = test_rd;
			memcpy(c.uni, uni, sizeof(c.uni) < sizeof(uni) ? sizeof(c.uni) : sizeof(uni));
			if (!s8f_run(&c, p + start, len - start)) {
				printf("%s: interpreter stopped (opcode %02x)\n", name, c.unknown);
				bad = -1;
				break;
			}
			if (info.nuni) {
				glUniform1uiv(glGetUniformLocation(prog, "s8_uni[0]"), (GLsizei)info.nuni, uni);
			}
			glUniform4fv(glGetUniformLocation(prog, "var0"), 1, var);
			for (unsigned u = 0, slot = 0; u < 64; u++) {
				if ((info.texmask >> u) & 1) {
					GLuint t;

					glGenTextures(1, &t);
					glActiveTexture(GL_TEXTURE0 + slot);
					glBindTexture(GL_TEXTURE_2D, t);
					glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, t8);
					glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
					glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
					snprintf(n, sizeof(n), "s8_t%u", u);
					glUniform1i(glGetUniformLocation(prog, n), (GLint)slot++);
				}
			}
			glClearColor(dst[0], dst[1], dst[2], dst[3]);
			glClear(GL_COLOR_BUFFER_BIT);
			glDrawArrays(GL_TRIANGLES, 0, 3);
			glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
			for (int k = 0; k < 4; k++) {
				unsigned e = (unsigned)abs(unorm(flt(c.out[k])) - px[k]);

				if (e > worst) {
					worst = e;
				}
			}
		}
		if (bad < 0) {
			nofb++;
			continue;
		}
		printf("%s: tile %d, textures %llx, uniforms %u: largest difference %u of 255\n", name, info.uses_tile,
		    (unsigned long long)info.texmask, info.nuni, worst);
		if (worst <= 1) {
			same++;
		} else {
			differ++;
		}
	}
	printf("match %d, differ %d, not translated %d, not run %d\n", same, differ, untranslated, nofb);
	return differ || nofb;
}
