/*
 * vgx: vcg on the Vita.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Compiles shaders with libvcg while it runs, without libshacccg.suprx:
 *  - every shader of the project that has a committed .gxp, which must come
 *    out the same byte for byte as on the PC;
 *  - broken shaders, which must give a message and leave no memory behind;
 *  - a vertex and a fragment shader it then draws with;
 *  - any .cg files in ux0:data/vgx/VGXY00001/in/, whose .gxp (or .txt with
 *    the message) it puts in ux0:data/vgx/VGXY00001/out/.
 * The compiler runs on a thread of its own, to see how much stack it needs.
 *
 *   ux0:data/vgx/VGXY00001/results.txt  every launch
 *
 * A normal launch waits for START; a relay run saves "results".
 */
#include <stdarg.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <libvcg.h>
#include <vgx.h>
#include <vgx2d.h>
#include <vgx_test.h>
#include "table.h"

#define TITLEID "VGXY00001"
#define RESULTS_DIR "ux0:data/vgx/" TITLEID
#define RESULTS_FILE RESULTS_DIR "/results.txt"

static void results_line(const char *fmt, ...)
{
	char line[256];
	va_list ap;
	va_start(ap, fmt);
	int n = sceClibVsnprintf(line, sizeof(line) - 1, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if (n > (int)sizeof(line) - 2)
		n = sizeof(line) - 2;
	line[n++] = '\n';

	SceUID fd = sceIoOpen(RESULTS_FILE, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
	if (fd >= 0) {
		sceIoWrite(fd, line, n);
		sceIoClose(fd);
	}
	line[n - 1] = '\0';
	vgxTestLog("%s", line);
}

/* ---- the compiler on a thread of its own ---------------------------------- */

#define STACK (512 * 1024)

typedef struct {
	const char *source;
	vcgOptions options;
	void *gxp;
	size_t size;
	int result;
	char log[400];
	unsigned int us, stack; /* time, stack used */
} Job;

static int compile_thread(SceSize n, void *arg)
{
	Job *j = *(Job **)arg;
	(void)n;
	/* paint the stack below here, then look how far the paint is gone */
	unsigned char *top = (unsigned char *)((uintptr_t)__builtin_frame_address(0) - 512), *low = top - (STACK - 8 * 1024);
	for (volatile unsigned char *p = low; p < top; p++)
		*p = 0xA5;
	SceUInt64 t0 = sceKernelGetProcessTimeWide();
	j->result = vcgCompile(j->source, &j->options, &j->gxp, &j->size, j->log, sizeof(j->log));
	j->us = (unsigned int)(sceKernelGetProcessTimeWide() - t0);
	const unsigned char *p = low;
	while (p < top && *p == 0xA5)
		p++;
	j->stack = (unsigned int)(top - p);
	return 0;
}

static void compile(Job *j)
{
	SceUID t = sceKernelCreateThread("vcg", compile_thread, 0x10000100, STACK, 0, 0, NULL);
	j->result = -1;
	if (t < 0) {
		snprintf(j->log, sizeof(j->log), "no thread: 0x%08X", (unsigned int)t);
		return;
	}
	sceKernelStartThread(t, sizeof(j), &j);
	sceKernelWaitThreadEnd(t, NULL, NULL);
	sceKernelDeleteThread(t);
}

static unsigned int in_use(void)
{
	struct mallinfo m = mallinfo();
	return (unsigned int)m.uordblks;
}

/* ---- tests: each returns the number of things wrong ------------------------ */

static unsigned int g_stack; /* most used by any */

static int test_same(void)
{
	int bad = 0;
	unsigned int total = 0, slowest = 0;
	const char *slow = "";
	for (int i = 0; i < kShaderCount; i++) {
		const Shader *s = &kShaders[i];
		char *text = malloc(*s->sourceSize + 1);
		if (!text)
			return bad + 1;
		memcpy(text, s->source, *s->sourceSize);
		text[*s->sourceSize] = 0;
		Job j = { .source = text, .options = { .name = s->name } };
		compile(&j);
		int same = j.result == 0 && j.size == *s->gxpSize && !memcmp(j.gxp, s->gxp, j.size);
		if (!same && ++bad <= 8) {
			unsigned int k = 0;
			while (j.gxp && k < j.size && k < *s->gxpSize && ((unsigned char *)j.gxp)[k] == s->gxp[k])
				k++;
			results_line("  %s: %u bytes, not the %u of the PC's; differs from byte %u; %s", s->name, (unsigned int)j.size,
				*s->gxpSize, k, j.log);
		}
		total += j.us;
		if (j.us > slowest) {
			slowest = j.us;
			slow = s->name;
		}
		g_stack = j.stack > g_stack ? j.stack : g_stack;
		vcgFree(j.gxp);
		free(text);
	}
	results_line("  %d shaders, %d other than the PC's; %u us each on average, the slowest %u us (%s)", kShaderCount, bad,
		total / (unsigned int)kShaderCount, slowest, slow);
	return bad;
}

static int test_memory(void)
{
	static const char *const src[4] = {
		"float4 main(float4 c : COLOR) : COLOR { return c * nothing; }",
		"float4 main(float4 c : COLOR) : COLOR { return c;",
		"float4 main(float4 c : COLOR) : COLOR { while (c.x < 1) c += 1; return c; }",
		"float4 main(float4 c : COLOR) : COLOR { return c; }",
	};
	int bad = 0;
	unsigned int before = in_use();
	for (int k = 0; k < 40; k++) {
		Job j = { .source = src[k % 4] };
		compile(&j);
		if ((j.result == 0) != (k % 4 == 3) || (j.result && !strstr(j.log, "shader:1: error: "))) {
			results_line("  shader %d: %d '%s'", k % 4, j.result, j.log);
			bad++;
		} else if (k < 3)
			results_line("  %s", j.log);
		vcgFree(j.gxp);
	}
	unsigned int after = in_use();
	results_line("  memory in use before %u, after 40 compiles %u; most stack used %u KB", before, after, g_stack / 1024);
	/* The first compile may leave the C library a buffer or two. */
	return bad + (after > before + 4096);
}

/* A game would do just this. */
static int test_draw(void)
{
	static const char vs[] =
		"struct In { float2 aPosition; float2 aPlace; };\n"
		"struct Out { float4 position : POSITION; float2 place : TEXCOORD0; };\n"
		"uniform float2 uCenter; uniform float uSize;\n"
		"Out main(In v)\n"
		"{\n"
		"	Out o;\n"
		"	o.position = float4((uCenter + v.aPlace * uSize) / float2(480.0, -272.0) + float2(-1.0, 1.0), 0.0, 1.0);\n"
		"	o.place = v.aPlace;\n"
		"	return o;\n"
		"}\n";
	static const char fs[] =
		"uniform float3 uColor;\n"
		"float4 main(float2 p : TEXCOORD0) : COLOR\n"
		"{\n"
		"	float r = length(p);\n"
		"	if (r > 1.0) discard;\n"
		"	return float4(uColor * (1.0 - 0.5 * r), 1.0);\n"
		"}\n";
	static const struct { float place[4]; } corner[4] = { { { 0, 0, -1, -1 } }, { { 0, 0, 1, -1 } }, { { 0, 0, -1, 1 } }, { { 0, 0, 1, 1 } } };
	Job v = { .source = vs, .options = { .name = "vertex" } }, f = { .source = fs, .options = { .name = "fragment" } };
	compile(&v);
	compile(&f);
	results_line("  vertex: %s%u us; fragment: %s%u us", v.log, v.us, f.log, f.us);
	if (v.result < 0 || f.result < 0)
		return 1;
	vgxVertexLayout l;
	vgxProgram prog;
	int bad = 0;
	vgxVertexLayoutInit(&l);
	vgxVertexLayoutAdd(&l, 0, "v.aPlace", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 8);
	vgxVertexLayoutSetStride(&l, 0, 16);
	int err = vgxProgramInit(&prog, v.gxp, f.gxp, &l);
	if (err < 0) {
		results_line("  vgxProgramInit: 0x%08X", (unsigned int)err);
		return 1;
	}
	const float center[2] = { 200, 150 }, size = 60, color[3] = { 0.2f, 0.6f, 1.0f };
	vgxProgramSetUniformByName(&prog, VGX_STAGE_VERTEX, "uCenter", 2, center);
	vgxProgramSetUniformByName(&prog, VGX_STAGE_VERTEX, "uSize", 1, &size);
	vgxProgramSetUniformByName(&prog, VGX_STAGE_FRAGMENT, "uColor", 3, color);
	vgxFrameBegin();
	vgxFrameDrawOn(vgxGetScreen());
	void *at = vgxFrameAlloc(sizeof(corner), 16);
	if (at) {
		memcpy(at, corner, sizeof(corner));
		vgxSetBlendMode(VGX_BLEND_NONE);
		vgxBindProgram(&prog);
		vgxBindVertexBuffer(0, at);
		bad += vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4) < 0;
	}
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
	void *data;
	unsigned int w, h, stride;
	if (vgxTestGetLastFrame(&data, &w, &h, &stride) < 0)
		return bad + 1;
	/* the middle, half way out, and a corner that is discarded */
	static const struct { int x, y, c[3]; } want[3] = { { 200, 150, { 51, 152, 253 } }, { 230, 150, { 38, 115, 191 } }, { 145, 95, { 32, 32, 40 } } };
	for (int i = 0; i < 3; i++) {
		const uint8_t *p = (const uint8_t *)((const uint32_t *)data + (size_t)want[i].y * stride + want[i].x);
		for (int c = 0; c < 3; c++)
			if (p[c] - want[i].c[c] > 3 || want[i].c[c] - p[c] > 3) {
				results_line("  pixel (%d,%d): %d %d %d", want[i].x, want[i].y, p[0], p[1], p[2]);
				bad++;
				break;
			}
	}
	vgxProgramFini(&prog);
	vcgFree(v.gxp);
	vcgFree(f.gxp);
	return bad;
}

/* .cg files somebody put there. Never fails: messages are in out/. */
static int test_files(void)
{
	SceIoDirent d;
	int n = 0, good = 0;
	unsigned int total = 0, slowest = 0;
	SceUID dir = sceIoDopen(RESULTS_DIR "/in");
	sceIoMkdir(RESULTS_DIR "/out", 0777);
	memset(&d, 0, sizeof(d));
	while (dir >= 0 && sceIoDread(dir, &d) > 0) {
		char path[400];
		size_t len = strlen(d.d_name);
		if (len < 4 || strcmp(d.d_name + len - 3, ".cg"))
			continue;
		snprintf(path, sizeof(path), RESULTS_DIR "/in/%s", d.d_name);
		SceUID f = sceIoOpen(path, SCE_O_RDONLY, 0);
		char *text = calloc(1, (size_t)d.d_stat.st_size + 1);
		if (f < 0 || !text || sceIoRead(f, text, (SceSize)d.d_stat.st_size) < 0) {
			results_line("  can't read %s", d.d_name);
			free(text);
			continue;
		}
		sceIoClose(f);
		Job j = { .source = text, .options = { .name = d.d_name } };
		compile(&j);
		n++;
		good += j.result == 0;
		total += j.us;
		slowest = j.us > slowest ? j.us : slowest;
		g_stack = j.stack > g_stack ? j.stack : g_stack;
		snprintf(path, sizeof(path), RESULTS_DIR "/out/%.*s.%s", (int)len - 3, d.d_name, j.result ? "txt" : "gxp");
		f = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
		if (f >= 0) {
			sceIoWrite(f, j.result ? j.log : j.gxp, j.result ? strlen(j.log) : j.size);
			sceIoClose(f);
		}
		vcgFree(j.gxp);
		free(text);
	}
	if (dir >= 0)
		sceIoDclose(dir);
	if (n)
		results_line("  %d files, %d compiled; %u us each on average, the slowest %u us; most stack used %u KB", n, good,
			total / (unsigned int)n, slowest, g_stack / 1024);
	else
		results_line("  no .cg files in " RESULTS_DIR "/in");
	return 0;
}

static const struct { const char *name; int (*run)(void); } kTests[] = {
	{ "SAME AS ON THE PC", test_same },
	{ "ERRORS AND MEMORY", test_memory },
	{ "DRAW WITH THEM", test_draw },
	{ "FILES", test_files },
};
#define TEST_COUNT ((int)(sizeof(kTests) / sizeof(kTests[0])))

int main(void)
{
	int relay = vgxTestBegin(TITLEID) > 0;
	int failed = TEST_COUNT;
	static int bad[TEST_COUNT];

	sceIoMkdir("ux0:data/vgx", 0777);
	sceIoMkdir(RESULTS_DIR, 0777);
	sceIoRemove(RESULTS_FILE);
	results_line("vcg on the Vita, %d tests, %s launch", TEST_COUNT, relay ? "relay" : "normal");

	vgxInitParams p;
	vgxInitParamsDefault(&p);
	int err = vgxInit(&p);
	results_line("vgxInit: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto exit;
	err = vgx2dInit();
	results_line("vgx2dInit: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto fini;
	vgxRenderTargetSetClear(vgxGetScreen(), VGX_CLEAR_ALL, 0x202028FF, 1.0f);
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);

	failed = 0;
	for (int i = 0; i < TEST_COUNT; i++) {
		/* Logged before it runs: if the GPU hangs, this is the last line. */
		results_line("TEST %d %s", i + 1, kTests[i].name);
		bad[i] = kTests[i].run();
		failed += bad[i] != 0;
		results_line("  %s", bad[i] ? "FAIL" : "PASS");
	}

	vgxFrameBegin();
	vgxFrameDrawOn(vgxGetScreen());
	vgx2dSetBlendMode(VGX_BLEND_ALPHA);
	vgx2dDrawTextf(NULL, 32, 16, 1.0f, VGX2D_WHITE, "VCG ON THE VITA  %d PASS  %d FAIL",
		TEST_COUNT - failed, failed);
	for (int i = 0; i < TEST_COUNT; i++)
		vgx2dDrawTextf(NULL, 32, 64 + (float)i * 32, 1.0f,
			bad[i] ? VGX2D_RGBA(255, 80, 70, 255) : VGX2D_RGBA(80, 230, 100, 255),
			"%d %s: %s", i + 1, kTests[i].name, bad[i] ? "FAIL" : "PASS");
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
	results_line("DONE: %d of %d passed", TEST_COUNT - failed, TEST_COUNT);

	if (relay) {
		vgxTestScreenshot("results");
	} else {
		for (;;) {
			SceCtrlData pad;
			memset(&pad, 0, sizeof(pad));
			sceCtrlPeekBufferPositive(0, &pad, 1);
			if (pad.buttons & SCE_CTRL_START)
				break;
			sceKernelDelayThread(16 * 1000);
		}
	}

fini:
	vgxFinish();
	vgx2dFini();
	vgxFini();
exit:
	vgxTestEnd(failed);
	sceKernelExitProcess(0);
	return 0;
}
