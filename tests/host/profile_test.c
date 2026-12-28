/*
 * The profiler's warnings, with made-up times and clocks: clocks lower
 * than the game asked for, and a GPU that something outside the game uses
 * at every refresh of the screen.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vgx_internal.h"
#include "vgx_profile_internal.h"

#define REFRESH 16683.35

static int failed;
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); failed++; } } while (0)

/* what vgx_profile.c needs from the rest of vgx and the system */
static int clk[4] = { 333, 222, 111, 111 };
int scePowerGetArmClockFrequency(void) { return clk[0]; }
int scePowerGetBusClockFrequency(void) { return clk[1]; }
int scePowerGetGpuClockFrequency(void) { return clk[2]; }
int scePowerGetGpuXbarClockFrequency(void) { return clk[3]; }
uint64_t sceKernelGetProcessTimeWide(void) { return 0; }
static char text[8][64];
static unsigned int texts;
void vgxi_2dDrawOverlay(const char *const *lines, unsigned int count)
{
	texts = count;
	for (unsigned int i = 0; i < count && i < 8; i++)
		snprintf(text[i], sizeof(text[i]), "%s", lines[i]);
}
void vgxi_FlushPending(void) {}
void vgxi_StateInvalidate(void) {}
void vgxi_2dOverlayFini(void) {}
vgxiSavedState *vgxi_StateSave(void) { return NULL; }
void vgxi_StateRestore(vgxiSavedState *st) { (void)st; }

static int shown(const char *what)
{
	texts = 0;
	vgxi_ProfFrameEnd(1, 0);
	for (unsigned int i = 0; i < texts; i++)
		if (strstr(text[i], what))
			return 1;
	return 0;
}

enum { STEADY, ALTERNATE, RAMP, VSYNC, CPU_BOUND };

static double noise(void)
{
	double v = 0;
	for (int i = 0; i < 12; i++)
		v += (double)rand() / RAND_MAX;
	return v - 6;
}

/* n frames of work us each on the GPU; other us of something else at every
 * refresh. Returns how much the profiler says is shared, in ms. */
static int inQueue; /* where the wait is: the display queue or vgxFrameBegin */

static float play(int kind, double work, double other, int n)
{
	vgxi_ProfFini();
	vgxProfileShowOverlay(1);
	double t = 1e6 + rand() % 16683;
	for (int i = 0; i < n; i++) {
		double g = work + 300 * noise(), e;
		if (kind == ALTERNATE)
			g += i & 1 ? 4000 : 0;
		if (kind == RAMP)
			g += 30 * i;
		if (kind == VSYNC)
			g = REFRESH * (1 + (rand() % 5 < 2));
		e = t + g;
		for (double k = floor(t / REFRESH) + 1; other > 0 && k * REFRESH < e; k++)
			e += other;
		/* the game's own part of the frame, then the wait for the GPU */
		double wait = kind == CPU_BOUND ? 0 : (e - t) / 2;
		if (inQueue) {
			vgxi_ProfQueueWait((uint64_t)(e - wait), (uint64_t)e);
			vgxi_ProfFrameBegin((uint64_t)e + 50, (uint64_t)e + 51);
		} else
			vgxi_ProfFrameBegin((uint64_t)(e - wait), (uint64_t)e);
		t = e;
	}
	vgxProfileStats st;
	CHECK(vgxProfileGet(&st) == 0);
	return st.gpuSharedMs;
}

static void test_clocks(void)
{
	vgxProfileStats st;
	vgxi_ProfFini();
	vgxProfileShowOverlay(1);
	for (int i = 0; i < 40; i++)
		vgxi_ProfFrameBegin(1000000 + i * 16000, 1000000 + i * 16000);
	vgxProfileGet(&st);
	CHECK(st.cpuMHz == 333 && st.busMHz == 222 && st.gpuMHz == 111 && st.xbarMHz == 111);
	CHECK(!st.clocksLow);           /* nothing was asked for */
	CHECK(shown("gpu 111") && !shown("LOW"));

	vgxProfileExpectClocks(333, 222, 222, 166);
	vgxProfileGet(&st);
	CHECK(st.clocksLow);            /* at once, not 30 frames later */
	CHECK(shown("LOW"));

	clk[2] = 222; clk[3] = 166;     /* read again while the game runs */
	for (int i = 40; i < 80; i++)
		vgxi_ProfFrameBegin(1000000 + i * 16000, 1000000 + i * 16000);
	vgxProfileGet(&st);
	CHECK(!st.clocksLow && st.gpuMHz == 222);
	clk[0] = 500;                   /* faster than asked is fine */
	vgxProfileExpectClocks(444, 0, 222, 0);
	vgxProfileGet(&st);
	CHECK(!st.clocksLow && st.cpuMHz == 500);
	clk[1] = 111;                   /* 0: not checked */
	vgxProfileExpectClocks(444, 0, 222, 0);
	vgxProfileGet(&st);
	CHECK(!st.clocksLow);
	vgxProfileExpectClocks(0, 222, 0, 0);
	vgxProfileGet(&st);
	CHECK(st.clocksLow);
}

/* 10 ms frames: 3 ms waiting in the queue, 1 ms in vgxFrameBegin */
static void test_wait(void)
{
	vgxProfileStats st;
	vgxi_ProfFini();
	for (int i = 0; i < 70; i++) {
		uint64_t t = 1000000 + (uint64_t)i * 10000;
		vgxi_ProfFrameBegin(t, t + 1000);
		vgxi_ProfQueueWait(t + 6000, t + 9000);
	}
	vgxProfileGet(&st);
	CHECK(fabsf(st.frameMs - 10) < 0.01f && fabsf(st.gpuWaitMs - 4) < 0.01f);
	CHECK(fabsf(st.cpuMs - 6) < 0.01f);
}

static void test_shared(void)
{
	static const double work[] = { 5600, 9000, 14000, 16600, 18600, 25000 };
	for (unsigned int w = 0; w < sizeof(work) / sizeof(work[0]); w++) {
		for (int k = STEADY; k <= CPU_BOUND; k++)
			for (int i = 0; i < 50; i++) {
				float v = play(k, work[w], 0, 400);
				if (v != 0) {
					printf("false alarm: kind %d, %g us, %g ms\n", k, work[w], (double)v);
					failed++;
				}
			}
		int found = 0;
		for (int i = 0; i < 50; i++) {
			float v = play(STEADY, work[w], 4900, 400);
			found += v > 3 && v < 7;
		}
		if (found < 45) {
			printf("%g us: found %d of 50\n", work[w], found);
			failed++;
		}
	}
	CHECK(play(STEADY, 5600, 4900, 400) > 0 && shown("shared"));
	CHECK(play(STEADY, 5600, 0, 400) == 0 && !shown("shared"));
	CHECK(play(STEADY, 5600, 4900, 60) == 0); /* too few frames to say */
}

/* Frames of a real game's menu (Jazz2, hardware run 110), as the time from
 * each frame's end to the next in ms, 'a' = 0, 'z' the one long pause. The first run lost about
 * 5 ms at every refresh, the second none; same build, same clocks. */
static const char slow_run[] =
	"kglglgkglglgkglglglflglglglflglgkglglglgzigkglgkglglgkglglgkg"
	"lglgkglglglgkglgkglglglgkglglgkglglgkglglgkglglglgkglgkglglg";
static const char fast_run[] =
	"gggggggfgggggggggfggggggggfgggggggggggfgzgggfgggggggggfgggggg"
	"gggggfgggggggggggfggggggfggggggggggggfggggggggggfgggggggggfg";

static float replay(const char *run, int pause)
{
	vgxi_ProfFini();
	uint64_t t = 5000000;
	for (const char *c = run; *c; c++) {
		t += (uint64_t)(*c == 'z' ? pause : *c - 'a') * 1000;
		vgxi_ProfFrameBegin(t - 1000, t);
	}
	vgxProfileStats st;
	vgxProfileGet(&st);
	return st.gpuSharedMs;
}

static void test_recorded(void)
{
	float slow = replay(slow_run, 2739), fast = replay(fast_run, 2750);
	printf("recorded runs: %.1f and %.1f ms\n", (double)slow, (double)fast);
	CHECK(slow > 3 && slow < 7);
	CHECK(fast == 0);
}

int main(void)
{
	srand(1);
	test_clocks();
	test_wait();
	test_shared();
	inQueue = 1;
	test_shared();
	test_recorded();
	printf("%d failed\n", failed);
	return failed != 0;
}
