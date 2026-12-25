/*
 * gpu.h - RAM load, bandwidth and error check on the GPU (GLES 3.1 compute)
 *
 * SPDX-License-Identifier: GPL-2.0
 *
 * The Mali moves far more data per watt than the CPU cores. Dispatches are kept
 * at 32 MB, a few milliseconds each: the driver kills long jobs. Every work
 * group reports in, so work that was killed can't pass as clean memory.
 */
#include <EGL/egl.h>
#include <GLES3/gl31.h>

#define GBUF	((size_t)64 << 20)	/* one buffer */
#define GPART	((size_t)32 << 20)	/* one dispatch */
#define GMAX	8
#define GGROUPS	(GPART / 64 / 64)	/* 64 invocations of 64 bytes */

static GLuint g_buf[GMAX], g_res, g_read, g_write, g_copy, g_test;
static int g_n;
static char g_name[64];

struct gres { GLuint bad, done, sink, at, pad[4], want[4], got[4]; };

#define G_HEAD \
	"#version 310 es\n" \
	"precision highp float; precision highp int;\n" \
	"layout(local_size_x = 64) in;\n" \
	"layout(std430, binding = 0) buffer A { uvec4 a[]; };\n" \
	"layout(std430, binding = 2) buffer R { uint bad, done, sink, at; uvec4 pad, want, got; };\n" \
	"layout(location = 0) uniform uint base;\n" \
	"#define I (base + gl_GlobalInvocationID.x * 4u)\n" \
	"#define DONE if (gl_LocalInvocationIndex == 0u) atomicAdd(done, 1u)\n"

static const char G_READ[] = G_HEAD
	"void main() { uint i = I;\n"
	" uvec4 s = a[i] | a[i + 1u] | a[i + 2u] | a[i + 3u];\n"
	" if (s == uvec4(1u, 2u, 3u, 5u)) atomicAdd(sink, 1u);\n"
	" DONE; }\n";
static const char G_WRITE[] = G_HEAD
	"void main() { uint i = I; uvec4 v = uvec4(base);\n"
	" a[i] = v; a[i + 1u] = v; a[i + 2u] = v; a[i + 3u] = v;\n"
	" DONE; }\n";
static const char G_COPY[] = G_HEAD
	"layout(std430, binding = 1) buffer B { uvec4 b[]; };\n"
	"void main() { uint i = I;\n"
	" b[i] = a[i]; b[i + 1u] = a[i + 1u]; b[i + 2u] = a[i + 2u]; b[i + 3u] = a[i + 3u];\n"
	" DONE; }\n";
/* check the old pattern and leave the next one, so reads and writes mix */
static const char G_TEST[] = G_HEAD
	"layout(location = 1) uniform uvec2 was;\n"	/* kind, seed */
	"layout(location = 2) uniform uvec2 next;\n"
	"layout(location = 3) uniform uint check;\n"
	"uvec4 pat(uvec2 k, uint i) {\n"
	" if (k.x < 2u) {\n"	/* address noise, then its inverse */
	"  uvec4 h = (uvec4(0u, 1u, 2u, 3u) + i * 4u + k.y) * 0x9E3779B1u;\n"
	"  h ^= h >> 15u;\n"
	"  return k.x == 0u ? h : ~h;\n"
	" }\n"
	" if (k.x == 2u) return uvec4(0xffff0000u);\n"	/* every pin flips on every beat */
	" return uvec4(1u, 0u, 1u, 0u) << ((i + k.y) & 31u);\n"
	"}\n"
	"void one(uint i) {\n"
	" uvec4 g = a[i], w = pat(was, i);\n"
	" a[i] = pat(next, i);\n"
	" if (check != 0u && g != w && atomicAdd(bad, 1u) == 0u) { at = i; want = w; got = g; }\n"
	"}\n"
	"void main() { uint i = I; one(i); one(i + 1u); one(i + 2u); one(i + 3u); DONE; }\n";

static GLuint g_program(const char *src)
{
	GLuint p = glCreateShaderProgramv(GL_COMPUTE_SHADER, 1, &src);
	GLint ok = 0;
	glGetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok) {
		char log[1024] = "";
		glGetProgramInfoLog(p, sizeof log, NULL, log);
		say("GPU program: %s\n", log);
		return 0;
	}
	return p;
}

/* returns 0, or the name of the step that failed */
static const char *gpu_open(int count)
{
	static const EGLint want[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
				       EGL_RENDERABLE_TYPE, 0x40 /* ES3 */, EGL_NONE };
	static const EGLint size[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
	static const EGLint ver[] = { 0x3098, 3, 0x30FB, 1, EGL_NONE };
	EGLConfig c;
	EGLint n = 0;
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);

	if (d == EGL_NO_DISPLAY || !eglInitialize(d, NULL, NULL))
		return "display";
	eglBindAPI(EGL_OPENGL_ES_API);
	if (!eglChooseConfig(d, want, &c, 1, &n) || n < 1)
		return "config";
	EGLSurface s = eglCreatePbufferSurface(d, c, size);
	EGLContext x = eglCreateContext(d, c, EGL_NO_CONTEXT, ver);
	if (s == EGL_NO_SURFACE || x == EGL_NO_CONTEXT || !eglMakeCurrent(d, s, s, x))
		return "context";
	snprintf(g_name, sizeof g_name, "%s", (const char *)glGetString(GL_RENDERER));
	if (!(g_read = g_program(G_READ)) || !(g_write = g_program(G_WRITE)) ||
	    !(g_copy = g_program(G_COPY)) || !(g_test = g_program(G_TEST)))
		return "program";
	glGenBuffers(1, &g_res);
	glBindBuffer(GL_SHADER_STORAGE_BUFFER, g_res);
	glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(struct gres), NULL, GL_DYNAMIC_READ);
	g_n = count > GMAX ? GMAX : count & ~1;
	glGenBuffers(g_n, g_buf);
	for (int i = 0; i < g_n; i++) {
		glBindBuffer(GL_SHADER_STORAGE_BUFFER, g_buf[i]);
		glBufferData(GL_SHADER_STORAGE_BUFFER, GBUF, NULL, GL_DYNAMIC_COPY);
	}
	return glGetError() ? "memory" : NULL;
}

static void g_run(GLuint prog, int b)
{
	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, g_buf[b]);
	for (size_t o = 0; o < GBUF; o += GPART) {
		glProgramUniform1ui(prog, 0, o / 16);
		glDispatchCompute(GGROUPS, 1, 1);
	}
}

static void g_begin(GLuint prog)
{
	struct gres z = { 0 };
	glBindBuffer(GL_SHADER_STORAGE_BUFFER, g_res);
	glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof z, &z);
	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, g_res);
	glUseProgram(prog);
}

/* waits for the GPU; -1 if it didn't do all of the work */
static int g_end(int parts, struct gres *r)
{
	glMemoryBarrier(GL_ALL_BARRIER_BITS);
	glFinish();
	glBindBuffer(GL_SHADER_STORAGE_BUFFER, g_res);
	void *m = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, sizeof *r, GL_MAP_READ_BIT);
	if (!m)
		return -1;
	memcpy(r, m, sizeof *r);
	glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
	return glGetError() || r->done != parts * GGROUPS ? -1 : 0;
}

/* GB/s for read, write, copy; -1 on a GPU fault */
static double gpu_bandwidth(int kind, double secs)
{
	GLuint prog = kind == 0 ? g_read : kind == 1 ? g_write : g_copy;
	struct gres r;
	int parts = 0;
	double t0, t;

	g_begin(prog);
	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, g_buf[1]);
	g_run(prog, 0);		/* wakes the GPU, not timed */
	parts += GBUF / GPART;
	glFinish();
	uint64_t bytes = 0;
	phase = 1;
	t0 = now();
	do {
		for (int k = 0; k < 2; k++)
			for (int i = 0; i < g_n; i++) {
				if (kind == 2)
					glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, g_buf[(i + 1) % g_n]);
				g_run(prog, i);
				glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
				parts += GBUF / GPART;
				bytes += GBUF * (kind == 2 ? 2 : 1);
			}
		glFinish();
		t = now();
	} while (t - t0 < secs);
	phase = 2;
	return g_end(parts, &r) ? -1 : bytes / (t - t0) / 1e9;
}

/* the check doesn't say which buffer it was, so: where that block is in each of them */
static void g_where(uint32_t block)
{
	say("  Pages it can be:");
	for (int i = 0; i < g_n; i++) {
		glBindBuffer(GL_SHADER_STORAGE_BUFFER, g_buf[i]);
		volatile char *m = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, block * 16UL & ~4095UL, 4096, GL_MAP_READ_BIT);
		if (!m)
			continue;
		(void)*m;
		say(" %05llx", (unsigned long long)phys((const void *)m) >> 12);
		glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
	}
	glGetError();
	say("\n");
}

/*
 * One round over all buffers. Round 0 only writes. Returns the number of wrong
 * 16-byte blocks, -1 on a GPU fault.
 */
static int64_t gpu_test_round(unsigned round, uint64_t *bytes)
{
	/* noise and its inverse share a seed, so every bit flips in place */
#define G_SEED(n)	((n) / 4 * 0x01234567u + 0x5bd1e995u)
	struct gres r;

	g_begin(g_test);
	glProgramUniform2ui(g_test, 1, (round - 1) & 3, G_SEED(round - 1));
	glProgramUniform2ui(g_test, 2, round & 3, G_SEED(round));
	glProgramUniform1ui(g_test, 3, round > 0);
	for (int i = 0; i < g_n; i++)
		g_run(g_test, i);
	if (g_end(g_n * (GBUF / GPART), &r))
		return -1;
	*bytes += g_n * GBUF * 2;
	if (r.bad)
		say("  WRONG DATA (GPU) block %x wanted %08x %08x %08x %08x got %08x %08x %08x %08x (%u blocks)\n",
		    r.at, r.want[0], r.want[1], r.want[2], r.want[3],
		    r.got[0], r.got[1], r.got[2], r.got[3], r.bad);
	if (r.bad == 1 && known_error(r.at * 16ULL + 8, (uint64_t)r.want[3] << 32 | r.want[2], (uint64_t)r.got[3] << 32 | r.got[2]) &&
	    r.want[0] == r.got[0] && r.want[1] == r.got[1]) {
		g_where(r.at);
		return 0;
	}
	return r.bad;
}
