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
