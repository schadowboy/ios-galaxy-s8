/*
 * s8gpud_gl.c: the drawing half of the helper daemon s8gpud (milestone 2, step 2). Mesa's OpenGL ES on the Mali through the same S8Mali shim as
 * s8gl_test.c (this file takes its setup from there: memory limit, libOSMesa.8.dylib via dlopen, the DRM table handed to Mesa with
 * s8_drm_set_ops, an ES 2.0 context on a framebuffer-object texture). One public job so far: s8gl_clear(): clear the texture to a colour,
 * glFinish, read one pixel back and say which colour it is, so the caller can compare it with what was asked for and time the draw.
 *
 * Library: $S8GL_LIB, else /usr/local/lib/s8mesa/libOSMesa.8.dylib. NOT built or run before 2026-12-07.
 */
#include <dlfcn.h>
#include <errno.h>
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define OSMESA_RGBA 0x1908
#define OSMESA_FORMAT 0x22
#define OSMESA_PROFILE 0x33
#define OSMESA_CONTEXT_MAJOR_VERSION 0x36
#define OSMESA_ES_PROFILE 0x38
#define GL_UNSIGNED_BYTE 0x1401
#define GL_RGBA 0x1908
#define GL_RENDERER 0x1f01
#define GL_NEAREST 0x2600
#define GL_TEXTURE_2D 0x0de1
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_FRAMEBUFFER_COMPLETE 0x8cd5
#define GL_COLOR_ATTACHMENT0 0x8ce0
#define GL_FRAMEBUFFER 0x8d40

#include "s8mali_drm.h"
#include "../mesa/overlay/src/s8-drm/s8_drm_ops.h"

/* the interpreter is the reference for s8gl_verify(); its texture sampling is replaced by "every texture is this one texel" */
#include "../../tools/gpu-isa/core/s8gfx_sf.h"
#include "../../tools/gpu-isa/core/s8gfx_tex.h"

static f32b verify_texel[4];

static void
verify_sample(const struct s8t_desc *d, const struct s8t_sampler *s, f32b u, f32b v, uint32_t (*rd)(void *, uint64_t), void *ctx, f32b *out)
{
	(void)d;
	(void)s;
	(void)u;
	(void)v;
	(void)rd;
	(void)ctx;
	memcpy(out, verify_texel, sizeof(verify_texel));
}

static uint32_t
verify_rd(void *ctx, uint64_t va)
{
	(void)ctx;
	(void)va;
	return 0;
}

#define s8t_sample verify_sample
#include "../../tools/gpu-isa/core/s8gfx_xlate.h"

extern void say(const char *fmt, ...); /* s8gpud.c */
extern int s8mali_wait_service(int seconds);
extern int memorystatus_control(uint32_t command, int32_t pid, uint32_t flags, void *buffer, size_t buffersize);
struct memlimit_props {
	int32_t active;
	uint32_t active_attr;
	int32_t inactive;
	uint32_t inactive_attr;
};
#define S8_MEMORYSTATUS_CMD_SET_MEMLIMIT_PROPERTIES 7

extern int drmCommandWrite(int fd, unsigned long index, const void *data, unsigned long size);
extern int drmCommandWriteRead(int fd, unsigned long index, void *data, unsigned long size);
extern int drmGetCap(int fd, uint64_t capability, uint64_t *value);
extern int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd);
extern int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle);
extern int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle);
extern int drmSyncobjDestroy(int fd, uint32_t handle);
extern int drmSyncobjReset(int fd, const uint32_t *handles, uint32_t count);
extern int drmSyncobjWait(int fd, uint32_t *handles, unsigned count, int64_t timeout_nsec, unsigned flags, uint32_t *first_signaled);
extern int drmSyncobjFDToHandle(int fd, int obj_fd, uint32_t *handle);
extern int drmSyncobjHandleToFD(int fd, uint32_t handle, int *obj_fd);
extern int drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file_fd);
extern int drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file_fd);
extern int drmSyncobjTimelineWait(int fd, uint32_t *handles, uint64_t *points, unsigned count, int64_t timeout_nsec, unsigned flags,
    uint32_t *first_signaled);
extern int drmSyncobjTransfer(int fd, uint32_t dst_handle, uint64_t dst_point, uint32_t src_handle, uint64_t src_point, uint32_t flags);

static void *shim_get_version(int fd) { return drmGetVersion(fd); }
static void shim_free_version(void *version) { drmFreeVersion(version); }
static int shim_surface(int fd, void *surface) { return s8mali_surface(fd, (struct s8mali_surface *)surface); }

static void
fill_ops(struct s8_drm_ops *o)
{
	memset(o, 0, sizeof(*o));
	o->size = sizeof(*o);
	o->OpenWithType = drmOpenWithType;
	o->Ioctl = drmIoctl;
	o->CommandWrite = drmCommandWrite;
	o->CommandWriteRead = drmCommandWriteRead;
	o->GetVersion = shim_get_version;
	o->FreeVersion = shim_free_version;
	o->GetCap = drmGetCap;
	o->CloseBufferHandle = drmCloseBufferHandle;
	o->PrimeHandleToFD = drmPrimeHandleToFD;
	o->PrimeFDToHandle = drmPrimeFDToHandle;
	o->SyncobjCreate = drmSyncobjCreate;
	o->SyncobjDestroy = drmSyncobjDestroy;
	o->SyncobjReset = drmSyncobjReset;
	o->SyncobjWait = drmSyncobjWait;
	o->SyncobjFDToHandle = drmSyncobjFDToHandle;
	o->SyncobjHandleToFD = drmSyncobjHandleToFD;
	o->SyncobjImportSyncFile = drmSyncobjImportSyncFile;
	o->SyncobjExportSyncFile = drmSyncobjExportSyncFile;
	o->SyncobjTimelineWait = drmSyncobjTimelineWait;
	o->SyncobjTransfer = drmSyncobjTransfer;
	o->Map = hakios_drm_map;
	o->Unmap = hakios_drm_unmap;
	o->Surface = shim_surface;
}

typedef void *OSMesaContext;
static OSMesaContext (*pCreateContextAttribs)(const int *attributes, OSMesaContext share);
static unsigned char (*pMakeCurrent)(OSMesaContext context, void *buffer, unsigned type, int width, int height);
static void *(*pGetProcAddress)(const char *name);

static const unsigned char *(*glGetString)(unsigned);
static unsigned (*glGetError)(void);
static void (*glGenTextures)(int, unsigned *);
static void (*glBindTexture)(unsigned, unsigned);
static void (*glTexImage2D)(unsigned, int, int, int, int, int, unsigned, unsigned, const void *);
static void (*glTexParameteri)(unsigned, unsigned, int);
static void (*glGenFramebuffers)(int, unsigned *);
static void (*glBindFramebuffer)(unsigned, unsigned);
static void (*glFramebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int);
static unsigned (*glCheckFramebufferStatus)(unsigned);
static void (*glViewport)(int, int, int, int);
static void (*glClearColor)(float, float, float, float);
static void (*glClear)(unsigned);
static void (*glFinish)(void);
static void (*glReadPixels)(int, int, int, int, unsigned, unsigned, void *);

#define LOAD(name)                                                      \
	do {                                                            \
		*(void **)&name = pGetProcAddress(#name);               \
		if (name == NULL) {                                     \
			say("S8GPUD: no GL function %s", #name);       \
			return 0;                                       \
		}                                                       \
	} while (0)

#define S8GL_SIZE 256

static int ready;
static unsigned main_fbo;

/*
 * Shader self-test: translate two small AGX fragment programs (hand-assembled for this test, not Apple's) with
 * tools/gpu-isa/core/s8gfx_xlate.h, run them on the Mali and compare one pixel. Program 1 stores constants; program 2 also
 * reads the destination pixel (GL_EXT_shader_framebuffer_fetch), which the compositor's blend shaders need.
 */
static void
shader_test(void)
{
	static const uint8_t constant[] = {
		0x92, 0x00, 0x00, 0x3c,                                 /* h0 = 1.0 */
		0x92, 0x01, 0x00, 0x38,                                 /* h1 = 0.5 */
		0x92, 0x02, 0x00, 0x34,                                 /* h2 = 0.25 */
		0x92, 0x03, 0x00, 0x3c,                                 /* h3 = 1.0 */
		0x09, 0x02, 0x00, 0x00, 0x00, 0x00, 0xf0, 0xff,         /* store h0..h3 */
		0x08, 0x01, 0x00, 0x00,
	};
	static const uint8_t halve_red[] = {
		0x79, 0x02, 0x00, 0x00, 0x00, 0x00, 0xf8, 0xff,         /* h0..h3 = destination */
		0x92, 0x04, 0x00, 0x38,                                 /* h4 = 0.5 */
		0x46, 0x00, 0xc0, 0xc4, 0x00, 0x00,                     /* h0 = h0 * h4 */
		0x09, 0x02, 0x00, 0x00, 0x00, 0x00, 0xf0, 0xff,
		0x08, 0x01, 0x00, 0x00,
	};
	static const char vs_text[] =
	    "#version 310 es\nout highp vec4 s8_v0;\nvoid main() { s8_v0 = vec4(0.0);\n"
	    "  gl_Position = vec4(float((gl_VertexID & 1) * 4 - 1), float((gl_VertexID & 2) * 2 - 1), 0.0, 1.0); }\n";
	static const struct { const char *name; const uint8_t *code; unsigned len; uint32_t clear, want; } t[2] = {
		{ "constant", constant, sizeof(constant), 0xff000000u, 0xff4080ffu },
		{ "destination read", halve_red, sizeof(halve_red), 0xff2864c8u, 0xff286464u },
	};
	static char glsl[16384];
	unsigned (*glCreateShader)(unsigned);
	void (*glShaderSource)(unsigned, int, const char *const *, const int *);
	void (*glCompileShader)(unsigned);
	void (*glGetShaderiv)(unsigned, unsigned, int *);
	void (*glGetShaderInfoLog)(unsigned, int, int *, char *);
	unsigned (*glCreateProgram)(void);
	void (*glAttachShader)(unsigned, unsigned);
	void (*glLinkProgram)(unsigned);
	void (*glGetProgramiv)(unsigned, unsigned, int *);
	void (*glUseProgram)(unsigned);
	void (*glDrawArrays)(unsigned, int, int);
	const char *version, *ext;

#define GET(name)                                                       \
	do {                                                            \
		*(void **)&name = pGetProcAddress(#name);               \
		if (name == NULL) {                                     \
			say("S8GPUD: shader test: no %s", #name);      \
			return;                                         \
		}                                                       \
	} while (0)
	GET(glCreateShader);
	GET(glShaderSource);
	GET(glCompileShader);
	GET(glGetShaderiv);
	GET(glGetShaderInfoLog);
	GET(glCreateProgram);
	GET(glAttachShader);
	GET(glLinkProgram);
	GET(glGetProgramiv);
	GET(glUseProgram);
	GET(glDrawArrays);
#undef GET
	version = (const char *)glGetString(0x1f02);            /* GL_VERSION */
	ext = (const char *)glGetString(0x1f03);                /* GL_EXTENSIONS */
	say("S8GPUD: shader test: %s, framebuffer fetch EXT %s, ARM %s", version != NULL ? version : "?",
	    ext != NULL && strstr(ext, "GL_EXT_shader_framebuffer_fetch") != NULL ? "yes" : "no",
	    ext != NULL && strstr(ext, "GL_ARM_shader_framebuffer_fetch") != NULL ? "yes" : "no");
	for (int i = 0; i < 2; i++) {
		const char *vs_src = vs_text, *fs_src = glsl;
		struct s8x_info info;
		unsigned vs, fs, prog;
		uint32_t px = 0;
		char log[200] = "";
		int vok = 0, fok = 0, linked = 0;

		if (!s8x_translate(t[i].code, t[i].len, glsl, sizeof(glsl), &info)) {
			say("S8GPUD: shader test %s: not translated, opcode %02x", t[i].name, info.fail_op);
			continue;
		}
		vs = glCreateShader(0x8b31);
		glShaderSource(vs, 1, &vs_src, NULL);
		glCompileShader(vs);
		glGetShaderiv(vs, 0x8b81, &vok);
		fs = glCreateShader(0x8b30);
		glShaderSource(fs, 1, &fs_src, NULL);
		glCompileShader(fs);
		glGetShaderiv(fs, 0x8b81, &fok);
		if (!vok || !fok) {
			glGetShaderInfoLog(vok ? fs : vs, sizeof(log) - 1, NULL, log);
			say("S8GPUD: shader test %s: compile vertex %d fragment %d: %s", t[i].name, vok, fok, log);
			continue;
		}
		prog = glCreateProgram();
		glAttachShader(prog, vs);
		glAttachShader(prog, fs);
		glLinkProgram(prog);
		glGetProgramiv(prog, 0x8b82, &linked);
		if (!linked) {
			say("S8GPUD: shader test %s: link failed", t[i].name);
			continue;
		}
		glClearColor((float)(t[i].clear & 0xff) / 255.0f, (float)((t[i].clear >> 8) & 0xff) / 255.0f,
		    (float)((t[i].clear >> 16) & 0xff) / 255.0f, (float)((t[i].clear >> 24) & 0xff) / 255.0f);
		glClear(GL_COLOR_BUFFER_BIT);
		glUseProgram(prog);
		glDrawArrays(4, 0, 3);                                  /* GL_TRIANGLES */
		glFinish();
		glReadPixels(S8GL_SIZE / 2, S8GL_SIZE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &px);
		glUseProgram(0);
		say("S8GPUD: shader test %s: wanted %08x got %08x, glError %#x", t[i].name, t[i].want, px, glGetError());
	}
}

/* 1: Mesa on the Mali is up and an FBO texture is bound; 0: say why not */
int
s8gl_start(void)
{
	static const int attributes[] = { OSMESA_FORMAT, OSMESA_RGBA, OSMESA_PROFILE, OSMESA_ES_PROFILE, OSMESA_CONTEXT_MAJOR_VERSION, 2, 0 };
	static unsigned char window[16 * 16 * 4];
	struct memlimit_props limit = { 1800, 0, 1800, 0 };
	const char *path = getenv("S8GL_LIB");
	unsigned texture = 0, framebuffer = 0;
	OSMesaContext context;
	void *lib;
	int (*set_ops)(const struct s8_drm_ops *);
	struct s8_drm_ops table;

	if (ready) {
		return 1;
	}
	say("S8GPUD: memory limit 1800 MB: rc %d", memorystatus_control(S8_MEMORYSTATUS_CMD_SET_MEMLIMIT_PROPERTIES, (int32_t)getpid(), 0, &limit,
	    sizeof(limit)));
	lib = dlopen(path != NULL ? path : "/usr/local/lib/s8mesa/libOSMesa.8.dylib", RTLD_NOW | RTLD_GLOBAL);
	if (lib == NULL) {
		say("S8GPUD: dlopen Mesa failed: %s", dlerror());
		return 0;
	}
	*(void **)&pCreateContextAttribs = dlsym(lib, "OSMesaCreateContextAttribs");
	*(void **)&pMakeCurrent = dlsym(lib, "OSMesaMakeCurrent");
	*(void **)&pGetProcAddress = dlsym(lib, "OSMesaGetProcAddress");
	*(void **)&set_ops = dlsym(lib, "s8_drm_set_ops");
	if (!pCreateContextAttribs || !pMakeCurrent || !pGetProcAddress || !set_ops) {
		say("S8GPUD: Mesa entry points missing");
		return 0;
	}
	fill_ops(&table);
	if (set_ops(&table) != 0) {
		say("S8GPUD: handing the DRM table to Mesa failed");
		return 0;
	}
	context = pCreateContextAttribs(attributes, NULL);
	if (context == NULL || !pMakeCurrent(context, window, GL_UNSIGNED_BYTE, 16, 16)) {
		say("S8GPUD: OpenGL ES context failed");
		return 0;
	}
	LOAD(glGetString);
	LOAD(glGetError);
	LOAD(glGenTextures);
	LOAD(glBindTexture);
	LOAD(glTexImage2D);
	LOAD(glTexParameteri);
	LOAD(glGenFramebuffers);
	LOAD(glBindFramebuffer);
	LOAD(glFramebufferTexture2D);
	LOAD(glCheckFramebufferStatus);
	LOAD(glViewport);
	LOAD(glClearColor);
	LOAD(glClear);
	LOAD(glFinish);
	LOAD(glReadPixels);
	{
		const char *r = (const char *)glGetString(GL_RENDERER);

		say("S8GPUD: renderer \"%s\" (%s)", r != NULL ? r : "?", r != NULL && strstr(r, "anfrost") != NULL ? "the Mali GPU" : "NOT the Mali");
	}
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, S8GL_SIZE, S8GL_SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		say("S8GPUD: framebuffer not complete");
		return 0;
	}
	glViewport(0, 0, S8GL_SIZE, S8GL_SIZE);
	main_fbo = framebuffer;
	ready = 1;
	say("S8GPUD: Mesa is up, %d x %d framebuffer texture", S8GL_SIZE, S8GL_SIZE);
	shader_test();
	return 1;
}

/* clear to rgba (bytes R, G, B, A in memory order = 0xAABBGGRR), wait for the GPU, read the centre pixel into *got. 1 or 0 */
int
s8gl_clear(uint32_t rgba, uint32_t *got)
{
	uint32_t px = 0;

	if (!ready) {
		return 0;
	}
	glClearColor((float)(rgba & 0xff) / 255.0f, (float)((rgba >> 8) & 0xff) / 255.0f, (float)((rgba >> 16) & 0xff) / 255.0f,
	    (float)((rgba >> 24) & 0xff) / 255.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glFinish();
	glReadPixels(S8GL_SIZE / 2, S8GL_SIZE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &px);
	if (px != rgba) {
		/* bd30: the very first clear read back 0. Read again, and from a corner, to tell a lost clear from a late one */
		uint32_t again = 0, corner = 0, later = 0, retry = 0;
		unsigned err = glGetError();

		glFinish();
		glReadPixels(S8GL_SIZE / 2, S8GL_SIZE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &again);
		glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &corner);
		usleep(30000);          /* a late write (cache or job completion ahead of the memory) would show up now */
		glReadPixels(S8GL_SIZE / 2, S8GL_SIZE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &later);
		/* the same clear once more: if that one lands, the first was dropped on the way (Mesa, kernel or GPU) */
		glClear(GL_COLOR_BUFFER_BIT);
		glFinish();
		glReadPixels(S8GL_SIZE / 2, S8GL_SIZE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &retry);
		say("S8GPUD: wanted %08x, first read %08x, second %08x, corner %08x, after 30 ms %08x, after a repeated clear %08x, glError %#x",
		    rgba, px, again, corner, later, retry, err);
	}
	*got = px;
	return 1;
}

/*
 * Open the IOSurface of a compositor render target as a texture (Mesa patch 0006: the "EGL image" is the surface ID), attach it to
 * a framebuffer and read the centre pixel. Read only: nothing is drawn into it, it belongs to the live compositor.
 */
void
s8gl_probe_surface(uint32_t id, unsigned width, unsigned height)
{
	void (*glEGLImageTargetTexture2DOES)(unsigned, void *);
	unsigned texture = 0, fbo = 0, status, e1, e2;
	uint32_t px = 0;

	*(void **)&glEGLImageTargetTexture2DOES = pGetProcAddress("glEGLImageTargetTexture2DOES");
	if (!ready || glEGLImageTargetTexture2DOES == NULL) {
		say("S8GPUD: surface %u: no glEGLImageTargetTexture2DOES", id);
		return;
	}
	{
		/* bd62/bd63: surfaces 5 and 6 are refused without a kernel message: ask the kernel to describe the surface first */
		struct s8mali_surface d;
		int rc, err;

		memset(&d, 0, sizeof(d));
		d.surface = id;
		rc = s8mali_surface(-1, &d);            /* sets handle = S8MALI_SURFACE_DESCRIBE itself: no buffer is made */
		err = errno;
		say("S8GPUD: surface %u describe: rc %d errno %d kr %#x size %llu row %u offset %u", id, rc, rc != 0 ? err : 0,
		    rc != 0 ? (unsigned)s8mali_last_kr() : 0u, (unsigned long long)d.size, d.row_bytes, d.offset);
	}
	(void)glGetError();
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, (void *)(uintptr_t)id);
	e1 = glGetError();
	glGenFramebuffers(1, &fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (e1 == 0 && status == GL_FRAMEBUFFER_COMPLETE) {
		glReadPixels((int)(width / 2), (int)(height / 2), 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &px);
	}
	e2 = glGetError();
	say("S8GPUD: surface %u (%ux%u): import error %#x, framebuffer %s, centre pixel %08x, read error %#x", id, width, height, e1,
	    status == GL_FRAMEBUFFER_COMPLETE ? "complete" : "NOT complete", px, e2);
	glBindFramebuffer(GL_FRAMEBUFFER, main_fbo);
}

static float
unit_random(uint32_t *state)
{
	*state = *state * 1103515245u + 12345u;
	return (float)((*state >> 8) % 1001u) / 1000.0f;
}

static int
to_unorm(f32b b)
{
	float f;

	memcpy(&f, &b, 4);
	return !(f > 0.0f) ? 0 : f > 1.0f ? 255 : (int)(f * 255.0f + 0.5f);
}

/*
 * Draw one captured compositor quad with its translated fragment program into an off-screen 1125x2436 RGBA8 buffer (nothing reaches the
 * screen). `v` = 6 vertices in draw order: x, y (pixels), 1/w, four varyings. Row 0 of the buffer is pixel row 0 of the compositor, so no
 * flip. The first call creates the buffer and clears it to a marker colour. A sampled unit takes texture (unit % ntex), the same rule as
 * the interpreter (not proven). Returns 1 if drawn.
 */
struct s8_rtex {                                /* the same declaration is in s8gpud.c */
	unsigned width, height;
	int linear;
	float *rgba;
};

int
s8gl_replay(int di, const float v[6][7], const uint32_t *uni, const uint8_t *code, unsigned len, unsigned lead, unsigned blk,
    const struct s8_rtex *tex, int ntex)
{
	static unsigned textures[16], ntextures;
	void (*glUniform1i)(int, int);
	void (*glActiveTexture)(unsigned);
	static const char vs_text[] =
	    "#version 310 es\nuniform highp vec4 pos[6];\nuniform highp vec4 var[6];\nout highp vec4 s8_v0;\nvoid main() {\n"
	    "  vec4 p = pos[gl_VertexID]; float w = p.z != 0.0 ? 1.0 / p.z : 1.0; s8_v0 = var[gl_VertexID];\n"
	    "  gl_Position = vec4((p.xy / vec2(1125.0, 2436.0) * 2.0 - 1.0) * w, 0.0, w); }\n";
	static char glsl[65536];
	static unsigned target, fbo;
	unsigned (*glCreateShader)(unsigned);
	void (*glShaderSource)(unsigned, int, const char *const *, const int *);
	void (*glCompileShader)(unsigned);
	unsigned (*glCreateProgram)(void);
	void (*glAttachShader)(unsigned, unsigned);
	void (*glLinkProgram)(unsigned);
	void (*glGetProgramiv)(unsigned, unsigned, int *);
	void (*glDeleteShader)(unsigned);
	void (*glDeleteProgram)(unsigned);
	void (*glUseProgram)(unsigned);
	void (*glDrawArrays)(unsigned, int, int);
	int (*glGetUniformLocation)(unsigned, const char *);
	void (*glUniform4fv)(int, int, const float *);
	void (*glUniform1uiv)(int, int, const uint32_t *);
	void (*glGenFramebuffers)(int, unsigned *);
	void (*glBindFramebuffer)(unsigned, unsigned);
	void (*glFramebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int);
	const char *vs_src = vs_text, *fs_src = glsl;
	struct s8x_info info;
	unsigned start = 0, vs, fs, program;
	float pos[6][4], var[6][4];
	uint8_t mid[4] = { 0 }, corner[4] = { 0 };
	uint64_t t0, us;
	mach_timebase_info_data_t tb;
	int linked = 0, mx, my;

#define GET(name)                                                       \
	do {                                                            \
		*(void **)&name = pGetProcAddress(#name);               \
		if (name == NULL) {                                     \
			say("S8GPUD: replay: no %s", #name);           \
			return 0;                                       \
		}                                                       \
	} while (0)
	GET(glCreateShader);
	GET(glShaderSource);
	GET(glCompileShader);
	GET(glCreateProgram);
	GET(glAttachShader);
	GET(glLinkProgram);
	GET(glGetProgramiv);
	GET(glDeleteShader);
	GET(glDeleteProgram);
	GET(glUseProgram);
	GET(glDrawArrays);
	GET(glGetUniformLocation);
	GET(glUniform4fv);
	GET(glUniform1uiv);
	GET(glGenFramebuffers);
	GET(glBindFramebuffer);
	GET(glFramebufferTexture2D);
	GET(glUniform1i);
	GET(glActiveTexture);
#undef GET
	if (lead >= len || !s8f_start_image(code, len, blk == 0xffffu ? (unsigned)-1 : blk, lead, &start)) {
		start = lead < len ? lead : 0;
	}
	if (!s8x_translate(code + start, len - start, glsl, sizeof(glsl), &info)) {
		say("S8GPUD: replay draw %d: program not translated (opcode %02x)", di, info.fail_op);
		return 0;
	}
	for (unsigned u = 0; u < 64; u++) {
		if (((info.texmask >> u) & 1) && (ntex == 0 || tex[u % (unsigned)ntex].rgba == NULL)) {
			say("S8GPUD: replay draw %d: needs textures %llx, got %d records, skipped", di, (unsigned long long)info.texmask, ntex);
			return 0;
		}
	}
	if (target == 0) {
		glGenTextures(1, &target);
		glBindTexture(GL_TEXTURE_2D, target);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1125, 2436, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		glGenFramebuffers(1, &fbo);
		glBindFramebuffer(0x8d40, fbo);
		glFramebufferTexture2D(0x8d40, 0x8ce0, GL_TEXTURE_2D, target, 0);
		glClearColor(1.0f, 0.0f, 1.0f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
	} else {
		glBindFramebuffer(0x8d40, fbo);
	}
	for (int i = 0; i < 6; i++) {
		pos[i][0] = v[i][0];
		pos[i][1] = v[i][1];
		pos[i][2] = v[i][2];
		pos[i][3] = 0.0f;
		memcpy(var[i], &v[i][3], sizeof(var[i]));
	}
	vs = glCreateShader(0x8b31);
	glShaderSource(vs, 1, &vs_src, NULL);
	glCompileShader(vs);
	fs = glCreateShader(0x8b30);
	glShaderSource(fs, 1, &fs_src, NULL);
	glCompileShader(fs);
	program = glCreateProgram();
	glAttachShader(program, vs);
	glAttachShader(program, fs);
	glLinkProgram(program);
	glGetProgramiv(program, 0x8b82, &linked);
	if (linked) {
		glUseProgram(program);
		glViewport(0, 0, 1125, 2436);
		glUniform4fv(glGetUniformLocation(program, "pos[0]"), 6, &pos[0][0]);
		glUniform4fv(glGetUniformLocation(program, "var[0]"), 6, &var[0][0]);
		if (info.nuni != 0) {
			glUniform1uiv(glGetUniformLocation(program, "s8_uni[0]"), (int)info.nuni, uni);
		}
		for (unsigned u = 0, slot = 0; u < 64 && slot < 4 && ntextures < 16; u++) {
			if ((info.texmask >> u) & 1) {
				const struct s8_rtex *t = &tex[u % (unsigned)ntex];
				char name[16];

				glGenTextures(1, &textures[ntextures]);
				glActiveTexture(0x84c0 + 1 + slot);
				glBindTexture(GL_TEXTURE_2D, textures[ntextures++]);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, t->linear ? 0x2601 : GL_NEAREST);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, t->linear ? 0x2601 : GL_NEAREST);
				glTexParameteri(GL_TEXTURE_2D, 0x2802, 0x812f); /* wrap s, t: clamp to edge */
				glTexParameteri(GL_TEXTURE_2D, 0x2803, 0x812f);
				glTexImage2D(GL_TEXTURE_2D, 0, 0x881a, (int)t->width, (int)t->height, 0, GL_RGBA, 0x1406, t->rgba);    /* RGBA16F from floats */
				snprintf(name, sizeof(name), "s8_t%u", u);
				glUniform1i(glGetUniformLocation(program, name), (int)(1 + slot));
				slot++;
			}
		}
		glActiveTexture(0x84c0);
		mach_timebase_info(&tb);
		t0 = mach_absolute_time();
		glDrawArrays(4, 0, 6);
		glFinish();
		us = (mach_absolute_time() - t0) * tb.numer / tb.denom / 1000;
		mx = (int)((v[0][0] + v[2][0]) / 2.0f);
		my = (int)((v[0][1] + v[2][1]) / 2.0f);
		if (mx >= 0 && mx < 1125 && my >= 0 && my < 2436) {
			glReadPixels(mx, my, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, mid);
		}
		glReadPixels(10, 10, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, corner);
		say("S8GPUD: replay draw %d: drawn in %llu us, uniforms %u, pixel (%d,%d) %02x%02x%02x%02x, pixel (10,10) %02x%02x%02x%02x, error %#x", di,
		    (unsigned long long)us, info.nuni, mx, my, mid[0], mid[1], mid[2], mid[3], corner[0], corner[1], corner[2], corner[3], glGetError());
		{       /* a small quad: show what was drawn as 32x24 characters (brightest of r, g, b), so the log carries the picture */
			float x0 = v[0][0], x1 = v[0][0], y0 = v[0][1], y1 = v[0][1];

			for (int i = 1; i < 6; i++) {
				x0 = v[i][0] < x0 ? v[i][0] : x0;
				x1 = v[i][0] > x1 ? v[i][0] : x1;
				y0 = v[i][1] < y0 ? v[i][1] : y0;
				y1 = v[i][1] > y1 ? v[i][1] : y1;
			}
			if (x0 >= 0 && y0 >= 0 && x1 <= 1125 && y1 <= 2436 && x1 - x0 >= 32 && y1 - y0 >= 24 && x1 - x0 <= 600 && y1 - y0 <= 600) {
				const int w = (int)(x1 - x0), ht = (int)(y1 - y0);
				uint8_t *area = malloc((size_t)w * (size_t)ht * 4);
				unsigned lit = 0;

				if (area != NULL) {
					glReadPixels((int)x0, (int)y0, w, ht, GL_RGBA, GL_UNSIGNED_BYTE, area);
					for (int k = 0; k < w * ht; k++) {
						lit += (area[4 * k] | area[4 * k + 1] | area[4 * k + 2]) != 0;
					}
					say("S8GPUD: replay draw %d area %dx%d: %u of %d pixels not black", di, w, ht, lit, w * ht);
					for (int row = 0; row < 24; row++) {
						char line[33];

						for (int col = 0; col < 32; col++) {
							const uint8_t *p = area + 4 * ((size_t)(row * ht / 24 + ht / 48) * w + (size_t)(col * w / 32 + w / 64));
							const int top = p[0] > p[1] ? (p[0] > p[2] ? p[0] : p[2]) : (p[1] > p[2] ? p[1] : p[2]);

							line[col] = " .:-=+*#%@"[top * 9 / 255];
						}
						line[32] = 0;
						say("S8GPUD: replay |%s|", line);
					}
					free(area);
				}
			}
		}
		glUseProgram(0);
	} else {
		say("S8GPUD: replay draw %d: link failed", di);
	}
	glDeleteProgram(program);
	glDeleteShader(vs);
	glDeleteShader(fs);
	glBindFramebuffer(0x8d40, main_fbo);
	glViewport(0, 0, S8GL_SIZE, S8GL_SIZE);
	return linked;
}

/*
 * One live fragment program: translate it, compile it on the Mali, draw one pixel with random inputs 16 times and compare with the
 * interpreter. Textures are one texel, so texture coordinates and filtering are not covered. Returns 0 match (difference <= 1 of 255),
 * 1 differ, 2 not translated, 3 not compiled, 4 the interpreter has no result.
 */
int
s8gl_verify(int n, const uint8_t *code, unsigned len, unsigned lead, unsigned blk)
{
	static const char vs_text[] =
	    "#version 310 es\nuniform highp vec4 var0;\nout highp vec4 s8_v0;\nvoid main() { s8_v0 = var0;\n"
	    "  gl_Position = vec4(float((gl_VertexID & 1) * 4 - 1), float((gl_VertexID & 2) * 2 - 1), 0.0, 1.0); }\n";
	static char glsl[65536];
	static struct s8f_ctx c;
	static unsigned textures[8];
	unsigned (*glCreateShader)(unsigned);
	void (*glShaderSource)(unsigned, int, const char *const *, const int *);
	void (*glCompileShader)(unsigned);
	void (*glGetShaderiv)(unsigned, unsigned, int *);
	void (*glGetShaderInfoLog)(unsigned, int, int *, char *);
	void (*glDeleteShader)(unsigned);
	unsigned (*glCreateProgram)(void);
	void (*glAttachShader)(unsigned, unsigned);
	void (*glLinkProgram)(unsigned);
	void (*glGetProgramiv)(unsigned, unsigned, int *);
	void (*glDeleteProgram)(unsigned);
	void (*glUseProgram)(unsigned);
	void (*glDrawArrays)(unsigned, int, int);
	int (*glGetUniformLocation)(unsigned, const char *);
	void (*glUniform1i)(int, int);
	void (*glUniform4fv)(int, int, const float *);
	void (*glUniform1uiv)(int, int, const uint32_t *);
	void (*glActiveTexture)(unsigned);
	const char *vs_src = vs_text, *fs_src = glsl;
	struct s8x_info info;
	unsigned start = 0, vs, fs, program, worst = 0;
	uint32_t state = 1u + (uint32_t)n;
	uint64_t t0, us;
	mach_timebase_info_data_t tb;
	char log[160] = "";
	int ok = 0, linked = 0, result = 0;

#define GET(name)                                                       \
	do {                                                            \
		*(void **)&name = pGetProcAddress(#name);               \
		if (name == NULL) {                                     \
			say("S8GPUD: verify: no %s", #name);           \
			return 3;                                       \
		}                                                       \
	} while (0)
	GET(glCreateShader);
	GET(glShaderSource);
	GET(glCompileShader);
	GET(glGetShaderiv);
	GET(glGetShaderInfoLog);
	GET(glDeleteShader);
	GET(glCreateProgram);
	GET(glAttachShader);
	GET(glLinkProgram);
	GET(glGetProgramiv);
	GET(glDeleteProgram);
	GET(glUseProgram);
	GET(glDrawArrays);
	GET(glGetUniformLocation);
	GET(glUniform1i);
	GET(glUniform4fv);
	GET(glUniform1uiv);
	GET(glActiveTexture);
#undef GET
	if (lead >= len || !s8f_start_image(code, len, blk == 0xffffu ? (unsigned)-1 : blk, lead, &start)) {
		start = lead < len ? lead : 0;
	}
	if (!s8x_translate(code + start, len - start, glsl, sizeof(glsl), &info)) {
		say("S8GPUD: program %d: not translated, opcode %02x at %#x", n, info.fail_op, info.fail_pc);
		return 2;
	}
	mach_timebase_info(&tb);
	t0 = mach_absolute_time();
	vs = glCreateShader(0x8b31);
	glShaderSource(vs, 1, &vs_src, NULL);
	glCompileShader(vs);
	fs = glCreateShader(0x8b30);
	glShaderSource(fs, 1, &fs_src, NULL);
	glCompileShader(fs);
	glGetShaderiv(fs, 0x8b81, &ok);
	program = glCreateProgram();
	glAttachShader(program, vs);
	glAttachShader(program, fs);
	glLinkProgram(program);
	glGetProgramiv(program, 0x8b82, &linked);
	us = (mach_absolute_time() - t0) * tb.numer / tb.denom / 1000;
	if (!ok || !linked) {
		glGetShaderInfoLog(fs, sizeof(log) - 1, NULL, log);
		say("S8GPUD: program %d: compile %d link %d: %s", n, ok, linked, log);
		result = 3;
		goto out;
	}
	glUseProgram(program);
	glViewport(0, 0, 1, 1);
	for (int round = 0; round < 16; round++) {
		float var[4], dst[4];
		uint8_t d8[4], t8[4], px[4];
		uint32_t uni[S8F_NUNI];
		char name[16];

		for (int k = 0; k < 4; k++) {
			float t;

			var[k] = unit_random(&state);
			d8[k] = (uint8_t)(unit_random(&state) * 255.0f);
			t8[k] = (uint8_t)(unit_random(&state) * 255.0f);
			dst[k] = (float)d8[k] / 255.0f;
			t = (float)t8[k] / 255.0f;
			memcpy(&verify_texel[k], &t, 4);
		}
		for (unsigned k = 0; k < S8F_NUNI; k++) {
			const float a = unit_random(&state), b = unit_random(&state);
			f32b fa, fb;

			memcpy(&fa, &a, 4);
			memcpy(&fb, &b, 4);
			uni[k] = (uint32_t)sf_f2h(fa) | ((uint32_t)sf_f2h(fb) << 16);
		}
		memset(&c, 0, sizeof(c));
		c.varying = (const f32b *)var;
		c.tile = ((uint32_t)d8[0] << 16) | ((uint32_t)d8[1] << 8) | d8[2] | ((uint32_t)d8[3] << 24);
		c.has_tile = 1;
		c.ntex = 1;
		c.trd = verify_rd;
		memcpy(c.uni, uni, sizeof(c.uni) < sizeof(uni) ? sizeof(c.uni) : sizeof(uni));
		if (!s8f_run(&c, code + start, len - start)) {
			result = 4;
			break;
		}
		if (info.nuni != 0) {
			glUniform1uiv(glGetUniformLocation(program, "s8_uni[0]"), (int)info.nuni, uni);
		}
		glUniform4fv(glGetUniformLocation(program, "var0"), 1, var);
		for (unsigned u = 0, slot = 0; u < 64 && slot < 8; u++) {
			if ((info.texmask >> u) & 1) {
				if (textures[slot] == 0) {
					glGenTextures(1, &textures[slot]);
				}
				glActiveTexture(0x84c0 + 1 + slot);             /* unit 0 keeps the framebuffer's texture */
				glBindTexture(GL_TEXTURE_2D, textures[slot]);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
				glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, t8);
				snprintf(name, sizeof(name), "s8_t%u", u);
				glUniform1i(glGetUniformLocation(program, name), (int)(1 + slot));
				slot++;
			}
		}
		glActiveTexture(0x84c0);
		glClearColor(dst[0], dst[1], dst[2], dst[3]);
		glClear(GL_COLOR_BUFFER_BIT);
		glDrawArrays(4, 0, 3);
		glFinish();
		glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
		for (int k = 0; k < 4; k++) {
			const int e = to_unorm(c.out[k]) - px[k];
			const unsigned a = (unsigned)(e < 0 ? -e : e);

			worst = a > worst ? a : worst;
		}
	}
	glUseProgram(0);
	glViewport(0, 0, S8GL_SIZE, S8GL_SIZE);
	if (result == 0 && worst > 1) {
		result = 1;
	}
	say("S8GPUD: program %d: translated, compiled in %llu us, tile %d textures %llx uniforms %u, largest difference %u of 255%s", n,
	    (unsigned long long)us, info.uses_tile, (unsigned long long)info.texmask, info.nuni, worst, result == 4 ? " (no reference)" : "");
out:
	glDeleteProgram(program);
	glDeleteShader(vs);
	glDeleteShader(fs);
	return result;
}
