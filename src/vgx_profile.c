/*
 * vgx profiler: frame timing, draw counts and an on-screen overlay.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Built in only with VGX_PROFILE defined (CMake option VGX_PROFILE, off by
 * default). Without it the counters in the draw path compile to nothing
 * and the public calls below are empty stubs, so a normal build pays
 * nothing. Built in but with the overlay hidden, it costs a few counter
 * increments per draw and two timer reads per frame.
 *
 * Times: a frame runs from one vgxFrameBegin to the next. The GPU wait is
 * the time spent waiting for the GPU to finish an older frame: in the full
 * display queue at vgxFrameEnd, where a game that shows every frame waits,
 * and in vgxFrameBegin for the frame that used the same per-frame memory
 * (with vsync on, both include waiting for the display). The rest is CPU time: the game's own
 * work plus vgx's. Times are averaged over PROF_AVG frames; counts are
 * the last finished frame's.
 *
 * Sharing the GPU: the system doesn't say when something outside the game
 * uses it (a run of a full game lost 5 ms at every refresh of the screen
 * that way, its clocks as set). What draws for the screen does so once a
 * refresh, so then a frame's GPU time depends on where in the refresh it
 * starts; the game's own work doesn't. When vgx had to wait, the
 * wait ends as the GPU finishes a frame: from one such end to the next is
 * one frame's GPU time. gpu_shared sorts 120 of them by their start's
 * place in the refresh, and reports only a clear pattern.
 */
#include <stdio.h>
#include <string.h>
#include "vgx_internal.h"
#include "vgx_profile_internal.h"

#ifdef VGX_PROFILE

#include <psp2/kernel/processmgr.h>
#include <psp2/power.h>

#define PROF_AVG 30

#define SHARE_FRAMES  120      /* judged together */
#define SHARE_NEEDED  100      /* of them with a GPU time */
#define SHARE_BINS    8        /* parts of a refresh */
#define SHARE_NEAR    4        /* neighbours each side a frame is compared with */
#define SHARE_WAIT    200      /* us: a shorter wait ends on its own */
#define SHARE_LONG    60000    /* us: a hitch, not a frame */
#define REFRESH_NS    16683350ull

vgxiProfCounters vgxi_prof;

static struct {
	int show;
	uint64_t lastBegin;          /* 0 = no frame yet */
	/* Sums over the frames since the last average. */
	uint64_t sumFrame, sumWait;
	unsigned int sumCount;
	vgxProfileStats stats;       /* what vgxProfileGet returns */
	unsigned int frameMem;
	int asked[4];                /* cpu, bus, gpu, crossbar; 0 = any */
	uint64_t gpuEnd;             /* when the GPU finished a frame, 0 = unknown */
	uint64_t waitEnd;            /* of this frame's last real wait, 0 = none */
	unsigned int shareFrames, shareCount;
	struct {
		unsigned int place;  /* the start's, in 1/16ths of a refresh */
		float us;
	} share[SHARE_FRAMES];
} p;

static void read_clocks(void)
{
	int now[4] = { scePowerGetArmClockFrequency(), scePowerGetBusClockFrequency(),
	               scePowerGetGpuClockFrequency(), scePowerGetGpuXbarClockFrequency() };
	p.stats.cpuMHz = now[0];
	p.stats.busMHz = now[1];
	p.stats.gpuMHz = now[2];
	p.stats.xbarMHz = now[3];
	p.stats.clocksLow = 0;
	for (int i = 0; i < 4; i++)
		if (now[i] < p.asked[i])
			p.stats.clocksLow = 1;
}

/* Milliseconds that something else takes at each refresh, 0 = no sign. */
static float gpu_shared(void)
{
	const int n = (int)p.shareCount;
	float diff[SHARE_FRAMES], mean = 0.0f, all = 0.0f;

	/* Against its neighbours, so that a scene that slowly changes doesn't
	 * count. */
	for (int i = 0; i < n; i++) {
		int from = i - SHARE_NEAR, len = 2 * SHARE_NEAR + 1;
		if (from > n - len)
			from = n - len;
		if (from < 0)
			from = 0;
		float sum = 0.0f;
		for (int k = 0; k < len; k++)
			sum += p.share[from + k].us;
		diff[i] = p.share[i].us - sum / (float)len;
		mean += diff[i] / (float)n;
	}
	for (int i = 0; i < n; i++)
		all += (diff[i] - mean) * (diff[i] - mean);
	if (all <= 0.0f)
		return 0.0f;

	/* Twice, the parts moved by half: the change can fall inside one. */
	for (unsigned int half = 0; half < 2; half++) {
		float sum[SHARE_BINS] = { 0 }, explained = 0.0f, low = 0.0f, high = 0.0f;
		int count[SHARE_BINS] = { 0 }, used = 0;
		for (int i = 0; i < n; i++) {
			unsigned int b = (p.share[i].place + half) / 2 % SHARE_BINS;
			sum[b] += diff[i];
			count[b]++;
		}
		for (int b = 0; b < SHARE_BINS; b++) {
			if (count[b] < 5)
				continue;
			float m = sum[b] / (float)count[b];
			explained += (float)count[b] * (m - mean) * (m - mean);
			if (!used || m < low)
				low = m;
			if (!used || m > high)
				high = m;
			used++;
		}
		/* More than 12 ms is vsync, which moves by whole refreshes. */
		float size = high - low;
		if (used >= 2 && explained >= 0.5f * all && size >= 1500.0f && size <= 12000.0f)
			return size / 1000.0f;
	}
	return 0.0f;
}

static void note_wait(uint64_t before, uint64_t after)
{
	if (after - before >= SHARE_WAIT)
		p.waitEnd = after;
}

static void share_frame(void)
{
	uint64_t end = p.waitEnd;
	p.waitEnd = 0;
	if (end && p.gpuEnd && end - p.gpuEnd < SHARE_LONG) {
		p.share[p.shareCount].place =
			(unsigned int)(p.gpuEnd * 1000 % REFRESH_NS * (2 * SHARE_BINS) / REFRESH_NS);
		p.share[p.shareCount].us = (float)(end - p.gpuEnd);
		p.shareCount++;
	}
	p.gpuEnd = end;
	if (++p.shareFrames >= SHARE_FRAMES) {
		p.stats.gpuSharedMs = p.shareCount >= SHARE_NEEDED ? gpu_shared() : 0.0f;
		p.shareFrames = p.shareCount = 0;
	}
}

uint64_t vgxi_ProfNow(void)
{
	return sceKernelGetProcessTimeWide();
}

void vgxi_ProfFrameBegin(uint64_t beforeWait, uint64_t afterWait)
{
	if (p.lastBegin) {
		/* The frame that just ended: its counts, and its time into the
		 * running average. */
		p.stats.drawCalls = vgxi_prof.drawCalls;
		p.stats.gpuDraws = vgxi_prof.gpuDraws;
		p.stats.merged = vgxi_prof.merged;
		p.stats.uniformUploads = vgxi_prof.uniformUploads;
		p.stats.uniformSkips = vgxi_prof.uniformSkips;
		p.stats.frameMemBytes = p.frameMem;
		p.stats.frames++;
		p.sumFrame += beforeWait - p.lastBegin;
		p.sumCount++;
		if (p.sumCount >= PROF_AVG) {
			float frame = (float)p.sumFrame / (float)p.sumCount / 1000.0f;
			float wait = (float)p.sumWait / (float)p.sumCount / 1000.0f;
			p.stats.frameMs = frame;
			p.stats.gpuWaitMs = wait;
			p.stats.cpuMs = frame - wait;
			p.stats.fps = frame > 0.0f ? 1000.0f / frame : 0.0f;
			p.sumFrame = p.sumWait = 0;
			p.sumCount = 0;
			read_clocks();
		}
	}
	note_wait(beforeWait, afterWait);
	share_frame();
	/* This frame's wait counts towards this frame. */
	p.sumWait += afterWait - beforeWait;
	p.lastBegin = beforeWait;
	memset(&vgxi_prof, 0, sizeof(vgxi_prof));
}

void vgxi_ProfQueueWait(uint64_t before, uint64_t after)
{
	p.sumWait += after - before;
	note_wait(before, after);
}

static void draw_overlay(void)
{
	char l[7][64];
	unsigned int n = 4;
	const vgxProfileStats *st = &p.stats;
	snprintf(l[0], sizeof(l[0]), "%5.1f fps  frame %5.2f ms", (double)st->fps, (double)st->frameMs);
	snprintf(l[1], sizeof(l[1]), "cpu %5.2f ms  gpu wait %5.2f ms", (double)st->cpuMs,
	         (double)st->gpuWaitMs);
	snprintf(l[2], sizeof(l[2]), "draws %u  gpu %u  merged %u", st->drawCalls, st->gpuDraws,
	         st->merged);
	snprintf(l[3], sizeof(l[3]), "uploads %u  skipped %u  mem %u KiB", st->uniformUploads,
	         st->uniformSkips, (st->frameMemBytes + 1023) / 1024);
	if (st->cpuMHz)
		snprintf(l[n++], sizeof(l[0]), "MHz: cpu %d  bus %d  gpu %d  xbar %d", st->cpuMHz, st->busMHz,
		         st->gpuMHz, st->xbarMHz);
	if (st->clocksLow)
		snprintf(l[n++], sizeof(l[0]), "LOW! asked %d  %d  %d  %d", p.asked[0], p.asked[1],
		         p.asked[2], p.asked[3]);
	if (st->gpuSharedMs > 0.0f)
		snprintf(l[n++], sizeof(l[0]), "GPU shared? %.1f ms a refresh", (double)st->gpuSharedMs);
	const char *lines[7] = { l[0], l[1], l[2], l[3], l[4], l[5], l[6] };

	/* The overlay's own draws are not the game's: keep the counts, after
	 * the game's last held draw has gone out (run 25 lost it). */
	vgxi_FlushPending();
	vgxiProfCounters keep = vgxi_prof;
	vgxiSavedState *saved = vgxi_StateSave();
	vgxi_2dDrawOverlay(lines, n);
	vgxi_StateRestore(saved);
	vgxi_prof = keep;
}

void vgxi_ProfFrameEnd(int onScreen, unsigned int frameMemBytes)
{
	p.frameMem = frameMemBytes;
	if (p.show && onScreen)
		draw_overlay();
}

int vgxProfileGet(vgxProfileStats *out)
{
	if (!out)
		return -1;
	*out = p.stats;
	return 0;
}

void vgxProfileShowOverlay(int show)
{
	p.show = show != 0;
}

void vgxi_ProfFini(void)
{
	vgxi_2dOverlayFini();
	memset(&p, 0, sizeof(p));
	memset(&vgxi_prof, 0, sizeof(vgxi_prof));
}

void vgxProfileExpectClocks(int cpu, int bus, int gpu, int xbar)
{
	p.asked[0] = cpu;
	p.asked[1] = bus;
	p.asked[2] = gpu;
	p.asked[3] = xbar;
	read_clocks();
}

#else /* !VGX_PROFILE */

void vgxProfileExpectClocks(int cpu, int bus, int gpu, int xbar)
{
	(void)cpu; (void)bus; (void)gpu; (void)xbar;
}

int vgxProfileGet(vgxProfileStats *out)
{
	if (out)
		memset(out, 0, sizeof(*out));
	return -1;
}

void vgxProfileShowOverlay(int show)
{
	(void)show;
}

#endif
