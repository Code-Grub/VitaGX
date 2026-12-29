/*
 * vgx_splash.h - optional start-up splash: the Vita GX logo, extruded in 3D,
 * spinning.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Off unless you call it, and a game that doesn't has none of it in its
 * file. With the default settings (about 3 seconds, X / O / START skip it):
 *
 *   vgxInit(NULL);
 *   vgxSplashRun(NULL);
 *
 * or with your own style or length:
 *
 *   vgxSplashParams sp;
 *   vgxSplashParamsDefault(&sp);
 *   sp.style = VGX_SPLASH_SETTLE;
 *   vgxSplashRun(&sp);
 *   ... set your clear colour and state, then your own loop ...
 *
 * or in place of a black screen while the game loads, for as long as that
 * takes:
 *
 *   vgxInit(NULL);
 *   vgxSplashLoad(NULL, load_game, &game);
 *
 * It reads the buttons with sceCtrlPeekBufferPositive (the controller's
 * sampling mode is put back afterwards), so a game that shows it links
 * SceCtrl_stub (most do already). It adds about 21 KiB of code and
 * data (the mesh is 15.5 KiB). While it runs it uses a 15.5 KiB
 * copy of the mesh in GPU memory and about 6 MiB of VRAM for anti-aliasing
 * (the logo is drawn at twice the size and filtered down), all freed
 * before it returns. Without that VRAM it draws without anti-aliasing.
 */
#ifndef VGX_SPLASH_H
#define VGX_SPLASH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	/* Turns at a steady pace the whole time, as one long spin. */
	VGX_SPLASH_SPIN = 0,
	/* Spins in fast, slows down and settles facing the screen, holds, then
	 * fades out. The logo reads clearly for most of the splash. */
	VGX_SPLASH_SETTLE = 1,
} vgxSplashStyle;

typedef struct {
	float seconds;          /* whole length, fades included. Default 3.0 */
	vgxSplashStyle style;   /* default VGX_SPLASH_SPIN */
	uint32_t skipButtons;   /* SceCtrlButtons that end it early (with a short
	                         * fade); 0 cannot be skipped. Default X, O, START */
	uint32_t background;    /* 0xRRGGBBAA, as vgxRenderTargetSetClear.
	                         * Default 0x000000FF */
	/* Called after each splash frame is queued for display, with the time
	 * since the splash started. Keep it short (a few ms): a slice of
	 * loading work fits here. Default NULL. */
	void (*onFrame)(void *user, float seconds);
	void *user;
	/* 0 (default): the animation follows the clock, so a slow frame or a
	 * long onFrame skips ahead and the splash still ends on time. Above 0:
	 * the animation moves this many seconds each frame whatever the
	 * clock says (1/60 for tests and video capture), so it lasts
	 * seconds / frameStep frames however long each one takes. */
	float frameStep;
} vgxSplashParams;

void vgxSplashParamsDefault(vgxSplashParams *params);

/* Show the splash on the screen and return when it is over. Call after
 * vgxInit and before your own drawing. Blocks for params->seconds (less if
 * skipped). Pass NULL for the defaults.
 *
 * It sets the screen's clear colour to the splash background and leaves
 * the draw state at vgx's defaults (depth test LESS_EQUAL and depth write
 * on, stencil test off, no culling, no blending); set yours afterwards. Returns 1 if a button
 * skipped it, 0 if it ran to the end, or a negative error (nothing was
 * shown; the game can carry on). */
int vgxSplashRun(const vgxSplashParams *params);

/* ---- while the game loads ------------------------------------------------ */

/* Run load(user) on a thread of its own, with the splash on the screen until
 * it returns, and return what it returned. The logo then fades out (a quarter
 * of a second), and the game goes on.
 *
 * load runs exactly once, whatever happens: if there is no memory for the
 * splash or its thread, it runs without one.
 *
 * vgx is for one thread, so load must not call vgx itself. It reads and
 * unpacks files, and hands what needs vgx (textures, buffers, shaders) to
 * vgxSplashCall:
 *
 *   static int make_texture(void *arg)
 *   {
 *       Image *im = arg;
 *       int err = vgxTextureInit(&im->tex, im->w, im->h, ...);
 *       return err < 0 ? err : vgxTextureUpload(&im->tex, im->texels, 0);
 *   }
 *
 *   static int load_game(void *user)
 *   {
 *       read_image("app0:title.png", &title);      // this thread
 *       return vgxSplashCall(make_texture, &title); // the main thread
 *   }
 *
 * params as in vgxSplashRun, but: seconds is the least time the splash is
 * shown, so that a quick load doesn't flash by, and skipButtons end the rest
 * of that time once the load is done, never the load. NULL is
 * VGX_SPLASH_SETTLE for at least 1.5 seconds.
 *
 * load has 256 KiB of stack; large arrays belong in malloc. Its thread has a
 * lower priority than the splash's (0x10000100 is expected of the caller, as
 * a game's main thread has). */
int vgxSplashLoad(const vgxSplashParams *params, int (*load)(void *user), void *user);

/* From load, or from threads it started: run fn(arg) on the thread that
 * called vgxSplashLoad, between two frames of the splash, and return what it
 * returned. Calls run one at a time. Several short ones fit in a frame; the
 * logo stands still while a long one runs. fn must not draw.
 *
 * On that thread itself, or while nothing loads, it just calls fn(arg): the
 * same load function works without a splash. */
int vgxSplashCall(int (*fn)(void *arg), void *arg);

/* ---- for tools: the animation without the GPU ------------------------- */

/* Where the logo is at time t (seconds since start) of a splash that lasts
 * seconds: mvp and modelView (column-major, for mul(v, M) shaders, as vgx
 * uploads them) and fade (0 to 1). skippedAt < 0 when not skipped, else the
 * time the skip came. Returns 0 while running, 1 once it is over. Used by
 * vgxSplashRun and by the host preview (tools/splash/preview.c). */
int vgxSplashPose(float t, float seconds, vgxSplashStyle style, float skippedAt,
                  float mvp[16], float modelView[16], float *fade);

/* The same for vgxSplashLoad, whose end isn't known before: it goes on until
 * endAt (seconds since start; < 0: not known yet) and fades out from there. */
int vgxSplashPoseLoading(float t, vgxSplashStyle style, float endAt,
                         float mvp[16], float modelView[16], float *fade);

#ifdef __cplusplus
}
#endif

#endif
