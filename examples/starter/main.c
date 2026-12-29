/*
 * vgx starter: copy this folder and make it your game.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * It loads a picture and two shaders from files, and draws the picture where
 * the left stick moves it. START quits. The shaders are Cg in shaders/,
 * compiled with vcg.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <vgx.h>

/* 1 shows the Vita GX logo while the game loads, for 1.5 seconds or more.
 * 0 leaves it out: a black screen while loading, and nothing of the logo is
 * in your game. 1 needs vgx 0.6.0 or newer. */
#define SHOW_SPLASH 1
#if SHOW_SPLASH
#include <vgx_splash.h>
#endif

typedef struct {
	float x, y, u, v;
	uint32_t color; /* 0xAABBGGRR */
} Vertex;

typedef struct {
	/* from read_files */
	void *vertexGxp, *fragmentGxp;
	uint8_t *picture; /* the file; its pixels start at texels */
	const uint8_t *texels;
	unsigned int width, height;
	/* from make_graphics */
	vgxTexture texture;
	vgxProgram program;
	vgxUniform uShine;
	int pictureUnit;
} Game;

/* ---- loading ------------------------------------------------------------- */

/* A whole file in malloc'd memory, or NULL. app0: is what is in the .vpk. */
static void *read_file(const char *path, size_t *size)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	rewind(f);
	void *data = n > 0 ? malloc((size_t)n) : NULL;
	if (data && fread(data, 1, (size_t)n, f) != (size_t)n) {
		free(data);
		data = NULL;
	}
	fclose(f);
	*size = data ? (size_t)n : 0;
	return data;
}

/* Everything that doesn't need vgx: reading and unpacking files. */
static int read_files(Game *g)
{
	size_t n;
	g->vertexGxp = read_file("app0:shaders/sprite_v.gxp", &n);
	g->fragmentGxp = read_file("app0:shaders/sprite_f.gxp", &n);
	g->picture = read_file("app0:data/picture.tga", &n);
	if (!g->vertexGxp || !g->fragmentGxp || !g->picture)
		return -1;

	/* An uncompressed 32-bit TGA, top row first, is an 18 byte header and
	 * the pixels as blue, green, red, alpha. For PNG and JPEG use libpng
	 * and libjpeg-turbo from vdpm. */
	const uint8_t *h = g->picture;
	if (n < 18 || h[2] != 2 || h[16] != 32 || !(h[17] & 0x20))
		return -2;
	g->width = h[12] | h[13] << 8;
	g->height = h[14] | h[15] << 8;
	g->texels = h + 18 + h[0];
	if (n < 18u + h[0] + (size_t)g->width * g->height * 4)
		return -2;
	return 0;
}

/* Everything that needs vgx: textures and shaders. */
static int make_graphics(void *arg)
{
	Game *g = arg;
	int err = vgxTextureInit(&g->texture, g->width, g->height, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ARGB,
	                         VGX_TEX_LINEAR, VGX_MEM_VRAM);
	if (err < 0)
		return err;
	err = vgxTextureUpload(&g->texture, g->texels, 0);
	if (err < 0)
		return err;
	free(g->picture); /* the texture has a copy */
	g->picture = NULL;

	/* which part of a Vertex goes to which input of the vertex shader */
	vgxVertexLayout l;
	vgxVertexLayoutInit(&l);
	vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, offsetof(Vertex, x));
	vgxVertexLayoutAdd(&l, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, offsetof(Vertex, u));
	vgxVertexLayoutAdd(&l, 0, "aColor", SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, offsetof(Vertex, color));
	vgxVertexLayoutSetStride(&l, 0, sizeof(Vertex));

	/* the .gxp files stay in memory for as long as the program is used */
	err = vgxProgramInit(&g->program, g->vertexGxp, g->fragmentGxp, &l);
	if (err < 0)
		return err;
	g->pictureUnit = vgxProgramGetSampler(&g->program, "uPicture");
	if (g->pictureUnit < 0 || vgxProgramGetUniform(&g->program, VGX_STAGE_FRAGMENT, "uShine", &g->uShine) < 0)
		return -3;

	/* pixels, (0, 0) at the top left, to the screen; column-major */
	const float screen[16] = {
		2.0f / VGX_SCREEN_WIDTH, 0, 0, 0,
		0, -2.0f / VGX_SCREEN_HEIGHT, 0, 0,
		0, 0, 1, 0,
		-1, 1, 0, 1,
	};
	return vgxProgramSetUniformByName(&g->program, VGX_STAGE_VERTEX, "uScreen", 16, screen);
}

#if SHOW_SPLASH
/* on a thread of its own, so what needs vgx goes to the main one */
static int load_behind_splash(void *arg)
{
	int err = read_files(arg);
	return err < 0 ? err : vgxSplashCall(make_graphics, arg);
}
#endif

static int load_game(Game *g)
{
#if SHOW_SPLASH
	return vgxSplashLoad(NULL, load_behind_splash, g);
#else
	int err = read_files(g);
	return err < 0 ? err : make_graphics(g);
#endif
}

/* ---- drawing ------------------------------------------------------------- */

/* The picture with its middle at (x, y). */
static void draw_picture(Game *g, float x, float y, float size, uint32_t color)
{
	/* memory for this frame only; no need to free it */
	Vertex *v = vgxFrameAlloc(4 * sizeof(Vertex), 16);
	if (!v)
		return;
	const float h = size / 2;
	v[0] = (Vertex){ x - h, y - h, 0, 0, color };
	v[1] = (Vertex){ x + h, y - h, 1, 0, color };
	v[2] = (Vertex){ x - h, y + h, 0, 1, color };
	v[3] = (Vertex){ x + h, y + h, 1, 1, color };
	vgxBindVertexBuffer(0, v);
	vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
}

/* -1 to 1, and 0 while the stick rests */
static float stick(uint8_t value)
{
	float f = (value - 127.5f) / 127.5f;
	return f > -0.2f && f < 0.2f ? 0.0f : f;
}

int main(void)
{
	static Game game;
	int err = vgxInit(NULL);
	if (err >= 0) {
		err = load_game(&game);
		if (err < 0)
			vgxFini();
	}
	if (err < 0) {
		printf("could not start: 0x%08X\n", (unsigned int)err);
		sceKernelExitProcess(1);
	}

	vgxRenderTarget *screen = vgxGetScreen();
	vgxRenderTargetSetClear(screen, VGX_CLEAR_ALL, 0x182840FF, 1.0f); /* 0xRRGGBBAA */
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);

	float x = VGX_SCREEN_WIDTH / 2, y = VGX_SCREEN_HEIGHT / 2, shine = 0;
	for (;;) {
		SceCtrlData pad;
		memset(&pad, 0, sizeof(pad));
		sceCtrlPeekBufferPositive(0, &pad, 1);
		if (pad.buttons & SCE_CTRL_START)
			break;
		x += stick(pad.lx) * 8;
		y += stick(pad.ly) * 8;
		shine += 0.02f;
		if (shine > 3)
			shine = -0.5f;

		vgxFrameBegin();
		vgxFrameDrawOn(screen);
		vgxBindProgram(&game.program);
		vgxBindTexture((unsigned int)game.pictureUnit, &game.texture);
		vgxProgramSetUniformF(&game.program, game.uShine, 0, 1, &shine);
		vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS);
		vgxSetBlendMode(VGX_BLEND_ALPHA);
		draw_picture(&game, x + 12, y + 12, 256, 0x60000000); /* its shadow */
		draw_picture(&game, x, y, 256, 0xFFFFFFFF);
		vgxFrameEnd();
	}

	vgxFinish(); /* the GPU may still be drawing with them */
	vgxTextureFree(&game.texture);
	vgxProgramFini(&game.program);
	free(game.vertexGxp);
	free(game.fragmentGxp);
	vgxFini();
	sceKernelExitProcess(0);
	return 0;
}
