/*
 * vgx: shaders written for ports, checked on the hardware.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * cases.bin holds shaders compiled by vcg, inputs for them, and the answers
 * their Cg source gives, worked out on the PC (tools/vcg/tests/hwcases.c).
 * Every input is drawn as a few pixels and compared. A fragment shader gets
 * its inputs through pass_v; a vertex shader draws points, moved into place
 * with the viewport, once for each of its outputs.
 *
 *   ux0:data/vgx/VGXQ00001/results.txt  every launch
 *   ux0:data/vgx/VGXQ00001/cases.bin    used instead of the built-in one
 *
 * A normal launch waits for START; a relay run saves "results".
 */
#include <stdarg.h>
#include <math.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <vgx.h>
#include <vgx2d.h>
#include <vgx_test.h>

#define TITLEID "VGXQ00001"
#define RESULTS_DIR "ux0:data/vgx/" TITLEID
#define RESULTS_FILE RESULTS_DIR "/results.txt"

#define RGBA8 SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR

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

extern const unsigned char cases_bin[], pass_v_gxp[], show_c0_gxp[];
extern const unsigned char show_t0_2_gxp[], show_t1_2_gxp[], show_t2_2_gxp[], show_t3_2_gxp[];
extern const unsigned char show_t0_4_gxp[], show_t1_4_gxp[], show_t2_4_gxp[], show_t3_4_gxp[];

#define TOLERANCE 4 /* of 255: colors are half floats on the way */
#define MAX_SHADERS 256

typedef struct { char name[48]; uint32_t comps, count; } Param;
typedef struct { char name[48]; uint32_t n; } Output;
typedef struct {
	char name[48];
	uint32_t vertex, gxpSize, uniforms, samplers, attributes, outputs, inputs, cell;
} Header;

static vgxTexture g_tex[4];

/* The textures hwcases.c answers with. */
static int make_textures(void)
{
	for (int k = 0; k < 4; k++) {
		uint8_t px[8][8][4];
		for (int y = 0; y < 8; y++)
			for (int x = 0; x < 8; x++) {
				px[y][x][0] = (uint8_t)(x * 36);
				px[y][x][1] = (uint8_t)(y * 36);
				px[y][x][2] = (uint8_t)(x * y * 5 + k * 60);
				px[y][x][3] = (uint8_t)(255 - (x + y) * 8);
			}
		int err = vgxTextureInit(&g_tex[k], 8, 8, RGBA8, VGX_TEX_SWIZZLED, VGX_MEM_VRAM);
		if (err < 0)
			return err;
		vgxTextureUpload(&g_tex[k], px, 0);
		vgxTextureSetWrap(&g_tex[k], SCE_GXM_TEXTURE_ADDR_REPEAT, SCE_GXM_TEXTURE_ADDR_REPEAT);
	}
	return 0;
}

static const void *g_at;
static const void *take(size_t n)
{
	const void *p = g_at;
	g_at = (const char *)g_at + n;
	return p;
}

static int g_shown; /* pixels logged for this shader */

/* The pixel of a cell (its second one) against what it should be. */
static int compare(const uint32_t *px, unsigned int stride, uint32_t cell, const float want[4], int lanes, const char *what)
{
	const uint8_t *got = (const uint8_t *)&px[(cell / 240 % 136 * 4 + 1) * stride + cell % 240 * 4 + 1];
	int w[4], bad = 0;
	for (int c = 0; c < 4; c++) {
		float v = want[c] < 0 ? 0 : want[c] > 1 ? 1 : want[c];
		w[c] = (int)(v * 255 + 0.5f);
		bad |= c < lanes && (got[c] - w[c] > TOLERANCE || w[c] - got[c] > TOLERANCE);
	}
	if (bad && g_shown++ < 4)
		results_line("  %s, input %u: got %d %d %d %d, want %d %d %d %d", what, (unsigned int)cell, got[0], got[1], got[2],
			got[3], w[0], w[1], w[2], w[3]);
	return bad;
}

static const uint32_t *frame_end(unsigned int *stride)
{
	unsigned int w, h;
	void *data;
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
	return vgxTestGetLastFrame(&data, &w, &h, stride) < 0 ? NULL : data;
}

static void frame_begin(void)
{
	vgxFrameBegin();
	vgxFrameDrawOn(vgxGetScreen());
	vgxSetBlendMode(VGX_BLEND_NONE);
	vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS);
	vgxSetCullMode(VGX_CULL_NONE);
}

/* One input's uniforms; returns the floats after them. */
static const float *set_uniforms(vgxProgram *prog, vgxStage stage, const Param *u, uint32_t n, const float *v)
{
	for (uint32_t i = 0; i < n; i++) {
		vgxProgramSetUniformByName(prog, stage, u[i].name, u[i].comps * u[i].count, v);
		v += u[i].comps * u[i].count;
	}
	return v;
}

static const float kClear[4] = { 0x20 / 255.0f, 0x20 / 255.0f, 0x28 / 255.0f, 1 };

static int run_fragment(const Header *h, const SceGxmProgram *gxp, const Param *u, const char (*smp)[48], const float *v,
                        size_t each)
{
	static const char *const names[8] = { "aPos", "t0", "t1", "t2", "t3", "t4", "t5", "c0" };
	typedef struct { float pos[2], in[7][4]; } Vertex;
	vgxVertexLayout l;
	vgxProgram prog;
	int bad = 0;
	vgxVertexLayoutInit(&l);
	for (unsigned int i = 0; i < 8; i++)
		vgxVertexLayoutAdd(&l, 0, names[i], SCE_GXM_ATTRIBUTE_FORMAT_F32, i ? 4 : 2, i ? 8 + (i - 1) * 16 : 0);
	vgxVertexLayoutSetStride(&l, 0, sizeof(Vertex));
	int err = vgxProgramInit(&prog, (const SceGxmProgram *)pass_v_gxp, gxp, &l);
	if (err < 0) {
		results_line("  program: 0x%08X", (unsigned int)err);
		return 1;
	}
	frame_begin();
	vgxBindProgram(&prog);
	for (uint32_t i = 0; i < h->samplers; i++) {
		int unit = vgxProgramGetSampler(&prog, smp[i]);
		if (unit < 0)
			bad++;
		else
			vgxBindTexture((unsigned int)unit, &g_tex[i]);
	}
	for (uint32_t j = 0; j < h->inputs; j++) {
		const float *p = set_uniforms(&prog, VGX_STAGE_FRAGMENT, u, h->uniforms, v + j * each);
		uint32_t cell = h->cell + j;
		float x = (float)(cell % 240 * 4), y = (float)(cell / 240 % 136 * 4);
		Vertex *q = vgxFrameAlloc(4 * sizeof(Vertex), 16);
		if (!q)
			return 1;
		for (int k = 0; k < 4; k++) {
			q[k].pos[0] = (x + (k & 1 ? 4 : 0)) / 480 - 1;
			q[k].pos[1] = 1 - (y + (k & 2 ? 4 : 0)) / 272;
			memcpy(q[k].in, p, sizeof(q[k].in));
		}
		vgxBindVertexBuffer(0, q);
		err = vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
		if (err < 0)
			bad++;
	}
	unsigned int stride;
	const uint32_t *px = frame_end(&stride);
	for (uint32_t j = 0; px && j < h->inputs; j++) {
		const float *w = v + (j + 1) * each - 5;
		uint32_t killed;
		memcpy(&killed, w + 4, 4);
		bad += compare(px, stride, h->cell + j, killed ? kClear : w, 4, killed ? "discarded" : "color");
	}
	vgxProgramFini(&prog);
	return bad + !px;
}

static int run_vertex(const Header *h, const SceGxmProgram *gxp, const Param *u, const Output *o, const float *v, size_t each)
{
	static const unsigned char *const show[2][4] = {
		{ show_t0_2_gxp, show_t1_2_gxp, show_t2_2_gxp, show_t3_2_gxp },
		{ show_t0_4_gxp, show_t1_4_gxp, show_t2_4_gxp, show_t3_4_gxp },
	};
	const Param *at = u + h->uniforms;
	vgxVertexLayout l;
	int bad = 0;
	uint32_t pos = 0;
	vgxVertexLayoutInit(&l);
	for (uint32_t i = 0; i < h->attributes; i++)
		vgxVertexLayoutAdd(&l, 0, at[i].name, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, i * 16);
	vgxVertexLayoutSetStride(&l, 0, h->attributes * 16);
	for (uint32_t k = 0; k < h->outputs; k++)
		if (!strcmp(o[k].name, "position"))
			pos = k;
	for (uint32_t k = 0; k < h->outputs; k++) {
		int color = !strcmp(o[k].name, "color0"), t = o[k].name[8] - '0';
		vgxProgram prog;
		if (!color && (strncmp(o[k].name, "texcoord", 8) || t > 3))
			continue; /* the position is checked by the points being there */
		int err = vgxProgramInit(&prog, gxp, (const SceGxmProgram *)(color ? show_c0_gxp : show[o[k].n > 2][t]), &l);
		if (err < 0) {
			results_line("  program for %s: 0x%08X", o[k].name, (unsigned int)err);
			bad++;
			continue;
		}
		frame_begin();
		vgxBindProgram(&prog);
		for (uint32_t j = 0; j < h->inputs; j++) {
			const float *p = set_uniforms(&prog, VGX_STAGE_VERTEX, u, h->uniforms, v + j * each);
			const float *q = p + h->attributes * 4 + pos * 4;
			uint32_t cell = h->cell + j;
			float *in = vgxFrameAlloc(h->attributes * 16, 16);
			if (!in)
				return 1;
			memcpy(in, p, h->attributes * 16);
			vgxBindVertexBuffer(0, in);
			/* the viewport puts the point in the middle of its cell */
			SceGxmContext *ctx = vgxGetContext();
			sceGxmSetViewport(ctx, (float)(cell % 240 * 4) + 1.5f - 2 * q[0] / q[3], 2,
				(float)(cell / 240 % 136 * 4) + 1.5f - 2 * q[1] / q[3], 2, 0.5f, 0.25f);
			sceGxmSetFrontPointLineWidth(ctx, 3);
			sceGxmSetBackPointLineWidth(ctx, 3);
			if (vgxDrawArrays(SCE_GXM_PRIMITIVE_POINTS, 0, 1) < 0)
				bad++;
			vgxFrameAlloc(16, 16);
		}
		unsigned int stride;
		const uint32_t *px = frame_end(&stride);
		for (uint32_t j = 0; px && j < h->inputs; j++) {
			const float *w = v + j * each;
			for (uint32_t i = 0; i < h->uniforms; i++)
				w += u[i].comps * u[i].count;
			w += h->attributes * 4 + k * 4;
			float c[4] = { w[0], w[1], 0, 1 };
			for (uint32_t i = 0; i < o[k].n; i++)
				c[i] = color ? w[i] : w[i] * 0.25f + 0.5f;
			bad += compare(px, stride, h->cell + j, c, 4, o[k].name);
		}
		vgxProgramFini(&prog);
		bad += !px;
	}
	return bad;
}

static void *load_file(const char *path)
{
	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return NULL;
	SceOff n = sceIoLseek(fd, 0, SCE_SEEK_END);
	sceIoLseek(fd, 0, SCE_SEEK_SET);
	void *p = memalign(16, (size_t)n);
	if (p && sceIoRead(fd, p, (SceSize)n) != (int)n) {
		free(p);
		p = NULL;
	}
	sceIoClose(fd);
	return p;
}

int main(void)
{
	int relay = vgxTestBegin(TITLEID) > 0, failed = 1, count = 0;
	static char names[MAX_SHADERS][48];
	static int bad[MAX_SHADERS];

	sceIoMkdir("ux0:data/vgx", 0777);
	sceIoMkdir(RESULTS_DIR, 0777);
	sceIoRemove(RESULTS_FILE);
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);
	void *file = load_file(RESULTS_DIR "/cases.bin");
	const char *start = file ? file : (const void *)cases_bin;
	results_line("vgx ports shaders, %s launch, cases %s", relay ? "relay" : "normal", file ? "from the file" : "built in");

	int err = vgxInit(NULL);
	results_line("vgxInit: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto exit;
	err = vgx2dInit();
	if (err < 0 || (err = make_textures()) < 0) {
		results_line("setup: 0x%08X", (unsigned int)err);
		goto fini;
	}
	vgxRenderTargetSetClear(vgxGetScreen(), VGX_CLEAR_ALL, 0x202028FF, 1.0f);

	g_at = start + 4;
	count = *(const int *)take(4);
	if (memcmp(start, "VGXH", 4) || count < 1 || count > MAX_SHADERS) {
		results_line("cases.bin: not a file of cases");
		goto fini;
	}
	failed = 0;
	for (int i = 0; i < count; i++) {
		const Header *h = take(sizeof(Header));
		g_at = start + (((const char *)g_at - start + 15) & ~15);
		const SceGxmProgram *gxp = take((h->gxpSize + 15) & ~15u);
		const Param *u = take((h->uniforms + h->attributes) * sizeof(Param));
		const char (*smp)[48] = take(h->samplers * 48);
		const Output *o = take(h->outputs * sizeof(Output));
		size_t each = h->vertex ? (h->attributes + h->outputs) * 4 : 7 * 4 + 5;
		for (uint32_t k = 0; k < h->uniforms; k++)
			each += u[k].comps * u[k].count;
		const float *v = take(each * 4 * h->inputs);
		/* Logged before it runs: if the GPU hangs, this is the last line. */
		results_line("SHADER %d %s", i + 1, h->name);
		g_shown = 0;
		bad[i] = h->vertex ? run_vertex(h, gxp, u, o, v, each) : run_fragment(h, gxp, u, smp, v, each);
		snprintf(names[i], sizeof(names[i]), "%s", h->name);
		failed += bad[i] != 0;
		results_line("  %s, %u inputs, %d wrong", bad[i] ? "FAIL" : "PASS", (unsigned int)h->inputs, bad[i]);
	}

	vgxFrameBegin();
	vgxFrameDrawOn(vgxGetScreen());
	vgx2dSetBlendMode(VGX_BLEND_ALPHA);
	vgx2dDrawTextf(NULL, 32, 8, 1.0f, VGX2D_WHITE, "VGX PORTS SHADERS  %d PASS  %d FAIL", count - failed, failed);
	for (int i = 0; i < count && i < 128; i++)
		vgx2dDrawText(NULL, 16 + (float)(i / 32) * 232, 28 + (float)(i % 32) * 16, 1.0f,
			bad[i] ? VGX2D_RGBA(255, 80, 70, 255) : VGX2D_RGBA(80, 230, 100, 255), names[i]);
	unsigned int stride;
	frame_end(&stride);
	results_line("DONE: %d of %d passed", count - failed, count);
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
	for (int k = 0; k < 4; k++)
		vgxTextureFree(&g_tex[k]);
	vgx2dFini();
	vgxFini();
exit:
	free(file);
	vgxTestEnd(failed);
	sceKernelExitProcess(0);
	return 0;
}
