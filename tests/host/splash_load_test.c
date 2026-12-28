/*
 * vgxSplashLoad and vgxSplashCall (src/vgx_splash.c) with real threads and a
 * stand-in vgx that draws nothing. The clock moves one 60 Hz frame with
 * every vgxFrameEnd.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include "vgx_internal.h"
#include "vgx_splash.h"

static int g_failed;
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); g_failed++; } } while (0)

/* ---- the kernel --------------------------------------------------------- */

static _Atomic unsigned long long g_clock;
SceUInt64 sceKernelGetProcessTimeWide(void) { return g_clock; }

static struct { pthread_mutex_t m; pthread_cond_t c; int n, used; } g_sema[16];
static struct { pthread_t t; SceKernelThreadEntry entry; SceSize len; _Alignas(16) char arg[64]; int used; } g_thread[16];
static int g_failThread, g_failSema, g_threads, g_semas;
static _Thread_local int g_self = 100;

SceUID sceKernelCreateSema(const char *name, SceUInt attr, int initVal, int maxVal, SceKernelSemaOptParam *o)
{
	(void)name; (void)attr; (void)maxVal; (void)o;
	if (g_failSema)
		return -1;
	for (int i = 0; i < 16; i++)
		if (!g_sema[i].used) {
			pthread_mutex_init(&g_sema[i].m, NULL);
			pthread_cond_init(&g_sema[i].c, NULL);
			g_sema[i].n = initVal;
			g_sema[i].used = 1;
			g_semas++;
			return 200 + i;
		}
	return -1;
}
int sceKernelDeleteSema(SceUID id) { g_sema[id - 200].used = 0; g_semas--; return 0; }
int sceKernelSignalSema(SceUID id, int n)
{
	pthread_mutex_lock(&g_sema[id - 200].m);
	g_sema[id - 200].n += n;
	pthread_cond_broadcast(&g_sema[id - 200].c);
	pthread_mutex_unlock(&g_sema[id - 200].m);
	return 0;
}
int sceKernelWaitSema(SceUID id, int n, SceUInt *timeout)
{
	struct timespec ts;
	int r = 0;
	clock_gettime(CLOCK_REALTIME, &ts);
	if (timeout) {
		CHECK(*timeout > 0 && *timeout <= 16667);
		ts.tv_nsec += 4 * 1000 * 1000; /* real frames go by faster than the clock's */
		ts.tv_sec += ts.tv_nsec / 1000000000;
		ts.tv_nsec %= 1000000000;
	}
	pthread_mutex_lock(&g_sema[id - 200].m);
	while (g_sema[id - 200].n < n && r != ETIMEDOUT)
		r = timeout ? pthread_cond_timedwait(&g_sema[id - 200].c, &g_sema[id - 200].m, &ts)
		            : pthread_cond_wait(&g_sema[id - 200].c, &g_sema[id - 200].m);
	int ok = g_sema[id - 200].n >= n;
	if (ok)
		g_sema[id - 200].n -= n;
	pthread_mutex_unlock(&g_sema[id - 200].m);
	return ok ? 0 : (int)0x800201A3;
}

SceUID sceKernelCreateThread(const char *name, SceKernelThreadEntry entry, int prio, SceSize stack, SceUInt attr,
                             int cpu, const SceKernelThreadOptParam *o)
{
	(void)name; (void)attr; (void)cpu; (void)o;
	CHECK(prio > 0x10000100); /* the splash goes first */
	CHECK(stack >= 0x1000 && stack % 0x1000 == 0);
	if (g_failThread == 1)
		return -1;
	for (int i = 0; i < 16; i++)
		if (!g_thread[i].used) {
			g_thread[i].used = 1;
			g_thread[i].entry = entry;
			g_threads++;
			return 300 + i;
		}
	return -1;
}
static void *run_thread(void *p)
{
	int i = (int)(intptr_t)p;
	g_self = 300 + i;
	g_thread[i].entry(g_thread[i].len, g_thread[i].arg);
	return NULL;
}
int sceKernelStartThread(SceUID id, SceSize len, void *arg)
{
	if (g_failThread == 2)
		return -1;
	g_thread[id - 300].len = len;
	if (len)
		memcpy(g_thread[id - 300].arg, arg, len);
	return pthread_create(&g_thread[id - 300].t, NULL, run_thread, (void *)(intptr_t)(id - 300));
}
int sceKernelWaitThreadEnd(SceUID id, int *stat, SceUInt *timeout)
{
	(void)stat; (void)timeout;
	return pthread_join(g_thread[id - 300].t, NULL);
}
int sceKernelDeleteThread(SceUID id) { g_thread[id - 300].used = 0; g_threads--; return 0; }
int sceKernelGetThreadId(void) { return g_self; }

/* ---- the pad ------------------------------------------------------------- */

static uint32_t g_pressFrom; /* frame from which X is down, 0: never */
static _Atomic unsigned g_frames;
static float g_fade;
int sceCtrlSetSamplingMode(SceCtrlPadInputMode m) { (void)m; return 0; }
int sceCtrlGetSamplingMode(SceCtrlPadInputMode *m) { *m = SCE_CTRL_MODE_DIGITAL; return 0; }
int sceCtrlPeekBufferPositive(int port, SceCtrlData *d, int n)
{
	(void)port;
	d->buttons = g_pressFrom && g_frames >= g_pressFrom ? SCE_CTRL_CROSS : 0;
	return n;
}

/* ---- vgx ------------------------------------------------------------------- */

const unsigned char vgx_splash_v_gxp[4], vgx_splash_f_gxp[4], vgx2d_v_gxp[4], vgx2d_f_gxp[4];
static int g_failProgram, g_programs, g_buffers, g_inFrame;
void vgxVertexLayoutInit(vgxVertexLayout *l) { (void)l; }
int vgxVertexLayoutAdd(vgxVertexLayout *l, unsigned int s, const char *n, SceGxmAttributeFormat f, unsigned int c,
                       unsigned int o) { (void)l; (void)s; (void)n; (void)f; (void)c; (void)o; return 0; }
void vgxVertexLayoutSetStride(vgxVertexLayout *l, unsigned int s, unsigned int n) { (void)l; (void)s; (void)n; }
int vgxProgramInit(vgxProgram *p, const SceGxmProgram *v, const SceGxmProgram *f, const vgxVertexLayout *l)
{
	(void)v; (void)f; (void)l;
	memset(p, 0, sizeof(*p));
	if (g_failProgram)
		return -7;
	g_programs++;
	return 0;
}
void vgxProgramFini(vgxProgram *p) { (void)p; g_programs--; }
int vgxProgramGetUniform(const vgxProgram *p, vgxStage s, const char *n, vgxUniform *u)
{
	(void)p; (void)s;
	memset(u, 0, sizeof(*u));
	u->word = !strcmp(n, "uFade") ? 77 : 1;
	return 0;
}
void vgxProgramSetUniformF(vgxProgram *p, vgxUniform u, unsigned int o, unsigned int n, const float *v)
{
	(void)p; (void)o; (void)n;
	if (u.word == 77)
		g_fade = v[0];
}
int vgxProgramGetSampler(const vgxProgram *p, const char *n) { (void)p; (void)n; return 0; }
int vgxTextureInit(vgxTexture *t, unsigned int w, unsigned int h, SceGxmTextureFormat f, vgxTexLayout l, vgxMemType m)
{ (void)t; (void)w; (void)h; (void)f; (void)l; (void)m; return -1; }
int vgxTextureSetFilter(vgxTexture *t, SceGxmTextureFilter a, SceGxmTextureFilter b) { (void)t; (void)a; (void)b; return 0; }
void vgxTextureFree(vgxTexture *t) { (void)t; }
int vgxRenderTargetCreateFromTexture(vgxRenderTarget **o, vgxTexture *t, unsigned int f) { (void)o; (void)t; (void)f; return -1; }
void vgxRenderTargetDelete(vgxRenderTarget *t) { (void)t; }
void vgxRenderTargetSetClear(vgxRenderTarget *t, unsigned int f, uint32_t c, float d) { (void)t; (void)f; (void)c; (void)d; }
vgxRenderTarget *vgxGetScreen(void) { return NULL; }
int vgxBufferInit(vgxBuffer *b, vgxMemType t, size_t n, const void *d)
{
	(void)t; (void)d;
	b->data = malloc(n);
	g_buffers++;
	return 0;
}
void vgxBufferFree(vgxBuffer *b) { free(b->data); g_buffers--; }
void *vgxFrameAlloc(size_t n, size_t a) { (void)n; (void)a; return NULL; }
int vgxFrameBegin(void) { CHECK(!g_inFrame); g_inFrame = 1; return 0; }
int vgxFrameDrawOn(vgxRenderTarget *t) { (void)t; return 0; }
void vgxFrameEnd(void) { g_inFrame = 0; g_frames++; g_clock += 16667; }
void vgxFinish(void) {}
void vgxBindProgram(vgxProgram *p) { (void)p; }
void vgxBindTexture(unsigned int u, const vgxTexture *t) { (void)u; (void)t; }
void vgxBindVertexBuffer(unsigned int s, const void *d) { (void)s; (void)d; }
void vgxSetDepthTest(int e, SceGxmDepthFunc f) { (void)e; (void)f; }
void vgxSetDepthWrite(int e) { (void)e; }
void vgxSetStencilTest(int e) { (void)e; }
void vgxSetCullMode(vgxCullMode m) { (void)m; }
void vgxSetBlendMode(vgxBlendMode m) { (void)m; }
int vgxDrawArrays(SceGxmPrimitiveType p, unsigned int f, unsigned int c) { (void)p; (void)f; (void)c; return 0; }
int vgxDrawElements(SceGxmPrimitiveType p, SceGxmIndexFormat f, const void *i, unsigned int c)
{ (void)p; (void)f; (void)i; (void)c; return 0; }
void vgxi_StateReset(void) {}

/* ---- the tests ------------------------------------------------------------- */

typedef struct {
	unsigned waitFrames;   /* load until this many frames were drawn */
	int calls, result;
	int runs, thread;      /* how often load ran, and where */
	int made, outside, order, inFrame;
	unsigned doneAt;
} Game;

static int make(void *p)
{
	Game *g = p;
	g->outside += sceKernelGetThreadId() != 100;
	g->inFrame += g_inFrame;
	return ++g->made;
}

static int load(void *p)
{
	Game *g = p;
	g->runs++;
	g->thread = sceKernelGetThreadId();
	for (int i = 0; i < g->calls; i++)
		g->order += vgxSplashCall(make, g) != i + 1;
	while (g_frames < g->waitFrames)
		nanosleep(&(struct timespec){ 0, 200000 }, NULL);
	g->doneAt = g_frames;
	return g->result;
}

static int play(Game *g, const vgxSplashParams *p)
{
	g_frames = 0;
	int r = vgxSplashLoad(p, load, g);
	CHECK(g->runs == 1);
	CHECK(g_programs == 0 && g_buffers == 0 && g_threads == 0 && g_semas == 0);
	return r;
}

static void *other_thread(void *p)
{
	Game *g = p;
	g_self = 400;
	for (int i = 0; i < 40; i++)
		vgxSplashCall(make, g);
	return NULL;
}
static int load_two(void *p)
{
	Game *g = p;
	pthread_t t;
	g->runs++;
	pthread_create(&t, NULL, other_thread, g);
	for (int i = 0; i < 40; i++)
		vgxSplashCall(make, g);
	pthread_join(t, NULL);
	return 5;
}
static int load_nested(void *p) { return vgxSplashLoad(NULL, load, p) + 1; }

int main(void)
{
	/* a long load: frames all the way, over soon after it, its result back */
	Game a = { .waitFrames = 60, .result = 42 };
	CHECK(play(&a, NULL) == 42);
	CHECK(a.thread >= 300);
	CHECK(a.doneAt >= 60 && g_frames > a.doneAt && g_frames <= a.doneAt + 40);
	CHECK(g_fade == 0.0f);

	/* a quick one: shown for the least time, not longer */
	vgxSplashParams p;
	vgxSplashParamsDefault(&p);
	p.seconds = 2.0f;
	Game b = { .result = -3 }; /* and a failure comes back as it is */
	CHECK(play(&b, &p) == -3);
	CHECK(g_frames >= 119 && g_frames <= 123);

	/* X doesn't end a load, but does end the rest of the least time */
	Game c = { .waitFrames = 140 };
	g_pressFrom = 20;
	play(&c, &p);
	CHECK(g_frames >= 140 && g_frames <= 160);
	Game c2 = { 0 };
	g_pressFrom = 60;
	play(&c2, &p);
	CHECK(g_frames >= 60 && g_frames <= 80);
	g_pressFrom = 0;

	/* the clock given by the game */
	p.frameStep = 1.0f / 30.0f;
	Game d = { 0 };
	play(&d, &p);
	CHECK(g_frames >= 59 && g_frames <= 62);
	p.frameStep = 0.0f;

	/* calls run here, in order, between frames, and many fit in one frame */
	Game e = { .calls = 500 };
	play(&e, NULL);
	CHECK(e.made == 500 && !e.outside && !e.order && !e.inFrame);
	CHECK(e.doneAt < 100);

	/* from two threads at once */
	Game f = { 0 };
	CHECK(vgxSplashLoad(NULL, load_two, &f) == 5);
	CHECK(f.made == 80 && !f.outside && !f.inFrame);

	/* without a splash the game still loads, once */
	for (int k = 0; k < 4; k++) {
		g_failProgram = k == 0;
		g_failSema = k == 1;
		g_failThread = k == 2 ? 1 : k == 3 ? 2 : 0;
		Game n = { .calls = 3, .result = 9 + k };
		CHECK(play(&n, NULL) == 9 + k);
		CHECK(n.thread == 100 && n.made == 3 && !n.outside && !n.inFrame);
	}
	g_failThread = 0;

	/* a splash within a load just loads */
	Game m = { .calls = 2, .result = 1 };
	CHECK(vgxSplashLoad(NULL, load_nested, &m) == 2);
	CHECK(m.made == 2 && !m.outside && g_threads == 0 && g_semas == 0);

	/* no load running: a plain call; and the plain splash is as it was */
	Game q = { 0 };
	CHECK(vgxSplashCall(make, &q) == 1);
	g_frames = 0;
	CHECK(vgxSplashRun(NULL) == 0);
	CHECK(g_frames >= 180 && g_frames <= 182 && g_threads == 0);

	printf("splash load: %s\n", g_failed ? "FAIL" : "PASS");
	return g_failed != 0;
}
