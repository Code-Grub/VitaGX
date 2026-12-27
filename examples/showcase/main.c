/*
 * vgx showcase: four scenes, each a common way to use the library.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 *   1  a shadow map, a mirrored floor and 4x MSAA
 *   2  960 moving cubes, one draw each, with shadows
 *   3  a 2D landscape with vgx2d, mirrored in water
 *   4  a glowing shape: blurred copies of the picture added on top
 *
 * Left and right change the scene, SELECT hides the caption, START quits.
 * The shaders are in shaders/, compiled with tools/vcg.
 *
 * Relay runs (see vgx_test.h) save a picture of every scene and exit.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/power.h>
#include <vgx.h>
#include <vgx2d.h>
#include <vgx_math.h>
#include <vgx_test.h>
#include "../../src/vgx_splash_mesh.h"

#ifndef SHOWCASE_TAG
#define SHOWCASE_TAG "VGXG00001"
#endif

#define SHADOW_SIZE 1024
#define W VGX_SCREEN_WIDTH
#define H VGX_SCREEN_HEIGHT

#define GXP(n) extern const unsigned char n##_gxp[];
GXP(scene_v) GXP(scene_f) GXP(floor_v) GXP(floor_f) GXP(depth_v) GXP(depth_f)
GXP(glow_v) GXP(glow_f) GXP(screen_v) GXP(blur_f) GXP(compose_f)

static unsigned int g_draws;

/* ---- meshes -------------------------------------------------------- */

typedef struct {
	float pos[3], nrm[3];
	uint8_t col[4];
} Vertex;

typedef struct {
	vgxBuffer vb, ib;
	unsigned int count;
} Mesh;

typedef struct {
	Vertex *v;
	uint16_t *i;
	unsigned int nv, ni;
} Build;

static Build build_new(unsigned int nv, unsigned int ni)
{
	Build b = { malloc(nv * sizeof(Vertex)), malloc(ni * sizeof(uint16_t)), 0, 0 };
	return b;
}

static void build_vertex(Build *b, vgxVec3 p, vgxVec3 n, uint32_t rgba)
{
	Vertex *v = &b->v[b->nv++];
	v->pos[0] = p.x; v->pos[1] = p.y; v->pos[2] = p.z;
	v->nrm[0] = n.x; v->nrm[1] = n.y; v->nrm[2] = n.z;
	v->col[0] = rgba >> 24; v->col[1] = rgba >> 16; v->col[2] = rgba >> 8; v->col[3] = rgba;
}

/* Two triangles per cell of a grid of (w + 1) x (h + 1) vertices. */
static void build_grid(Build *b, unsigned int first, unsigned int w, unsigned int h)
{
	for (unsigned int y = 0; y < h; y++)
		for (unsigned int x = 0; x < w; x++) {
			unsigned int a = first + y * (w + 1) + x, c = a + w + 1;
			const uint16_t q[6] = { a, a + 1, c + 1, a, c + 1, c };
			memcpy(b->i + b->ni, q, sizeof(q));
			b->ni += 6;
		}
}

static int build_end(Build *b, Mesh *m)
{
	int err = vgxBufferInit(&m->vb, VGX_MEM_VRAM, b->nv * sizeof(Vertex), b->v);
	if (err >= 0)
		err = vgxBufferInit(&m->ib, VGX_MEM_VRAM, b->ni * sizeof(uint16_t), b->i);
	m->count = b->ni;
	free(b->v);
	free(b->i);
	return err;
}

/* A cube from -1 to 1 with rounded edges. */
static int mesh_cube(Mesh *m, unsigned int n, float round)
{
	Build b = build_new(6 * (n + 1) * (n + 1), 6 * n * n * 6);
	for (int f = 0; f < 6; f++) {
		unsigned int first = b.nv;
		for (unsigned int y = 0; y <= n; y++)
			for (unsigned int x = 0; x <= n; x++) {
				/* The outer cells are the rounded edge, the rest is flat. */
				float g[2] = { x / (float)n, y / (float)n };
				for (int k = 0; k < 2; k++)
					g[k] = n >= 3 ? (g[k] == 0.0f ? -1.0f : g[k] == 1.0f ? 1.0f :
					       ((g[k] * n - 1.0f) / (n - 2.0f) * 2.0f - 1.0f) * (1.0f - round * 0.42f)) : g[k] * 2.0f - 1.0f;
				float p[3], s = f & 1 ? -1.0f : 1.0f;
				p[f / 2] = s;
				p[(f / 2 + 1) % 3] = g[0] * s;
				p[(f / 2 + 2) % 3] = g[1];
				float c[3];
				for (int k = 0; k < 3; k++)
					c[k] = p[k] > 1.0f - round ? 1.0f - round : p[k] < round - 1.0f ? round - 1.0f : p[k];
				vgxVec3 nrm = vgxVec3Normalize(vgxVec3Make(p[0] - c[0], p[1] - c[1], p[2] - c[2]));
				build_vertex(&b, vgxVec3Add(vgxVec3Make(c[0], c[1], c[2]), vgxVec3Scale(nrm, round)), nrm, 0xFFFFFFFFu);
			}
		build_grid(&b, first, n, n);
	}
	return build_end(&b, m);
}

static int mesh_sphere(Mesh *m, unsigned int w, unsigned int h)
{
	Build b = build_new((w + 1) * (h + 1), w * h * 6);
	for (unsigned int y = 0; y <= h; y++)
		for (unsigned int x = 0; x <= w; x++) {
			float a = x * 2.0f * VGX_PI / w, t = y * VGX_PI / h;
			vgxVec3 p = vgxVec3Make(sinf(t) * cosf(a), cosf(t), sinf(t) * sinf(a));
			build_vertex(&b, p, p, 0xFFFFFFFFu);
		}
	build_grid(&b, 0, w, h);
	return build_end(&b, m);
}

static uint32_t hue(float h)
{
	float c[3];
	for (int k = 0; k < 3; k++)
		c[k] = 0.5f + 0.5f * cosf(2.0f * VGX_PI * (h + k / 3.0f));
	return (uint32_t)(c[0] * 255) << 24 | (uint32_t)(c[1] * 255) << 16 | (uint32_t)(c[2] * 255) << 8 | 0xFF;
}

/* A tube along a (p, q) torus knot; p = 1, q = 0 is a plain ring. The
 * colors run along it when rainbow is set. */
static vgxVec3 knot_point(float t, int p, int q)
{
	float r = q ? 1.0f + 0.42f * cosf(q * t) : 1.0f;
	return vgxVec3Make(r * cosf(p * t), r * sinf(p * t), q ? 0.42f * sinf(q * t) : 0.0f);
}

static int mesh_tube(Mesh *m, int p, int q, float radius, unsigned int w, unsigned int h, int rainbow)
{
	Build b = build_new((w + 1) * (h + 1), w * h * 6);
	for (unsigned int y = 0; y <= h; y++) {
		float t = y * 2.0f * VGX_PI / h;
		vgxVec3 c = knot_point(t, p, q);
		vgxVec3 along = vgxVec3Normalize(vgxVec3Sub(knot_point(t + 0.01f, p, q), c));
		vgxVec3 out = q ? vgxVec3Make(0, 0, 1) : c;
		vgxVec3 side = vgxVec3Normalize(vgxVec3Cross(along, out));
		out = vgxVec3Cross(side, along);
		for (unsigned int x = 0; x <= w; x++) {
			float a = x * 2.0f * VGX_PI / w;
			vgxVec3 n = vgxVec3Add(vgxVec3Scale(side, cosf(a)), vgxVec3Scale(out, sinf(a)));
			/* From cyan through blue to pink and back. */
			float k = 0.5f + 0.5f * cosf(t * 2.0f);
			build_vertex(&b, vgxVec3Add(c, vgxVec3Scale(n, radius)), n, rainbow ? hue(0.52f - 0.36f * k) : 0xFFFFFFFFu);
		}
	}
	build_grid(&b, 0, w, h);
	return build_end(&b, m);
}

static int mesh_logo(Mesh *m)
{
	Build b = build_new(VGXI_SPLASH_VERTEX_COUNT, VGXI_SPLASH_INDEX_COUNT);
	for (int k = 0; k < VGXI_SPLASH_VERTEX_COUNT; k++) {
		const int16_t *p = vgxi_splash_vertices[k].pos;
		const int8_t *n = vgxi_splash_vertices[k].nrm;
		const uint8_t *c = vgxi_splash_vertices[k].col;
		const float s = VGXI_SPLASH_EXTENT / 32767.0f;
		build_vertex(&b, vgxVec3Make(p[0] * s, p[1] * s, p[2] * s),
		             vgxVec3Normalize(vgxVec3Make(n[0], n[1], n[2])),
		             (uint32_t)c[0] << 24 | c[1] << 16 | c[2] << 8 | 0xFF);
	}
	memcpy(b.i, vgxi_splash_indices, sizeof(uint16_t) * VGXI_SPLASH_INDEX_COUNT);
	b.ni = VGXI_SPLASH_INDEX_COUNT;
	return build_end(&b, m);
}

static int mesh_floor(Mesh *m, float size)
{
	/* Its shader works out the fog and the mirror's strength per corner. */
	enum { N = 80 };
	Build b = build_new((N + 1) * (N + 1), N * N * 6);
	for (int k = 0; k < (N + 1) * (N + 1); k++)
		build_vertex(&b, vgxVec3Make((k % (N + 1) * 2.0f / N - 1) * size, 0, (k / (N + 1) * 2.0f / N - 1) * size), vgxVec3Make(0, 1, 0), 0xFFFFFFFFu);
	build_grid(&b, 0, N, N);
	return build_end(&b, m);
}

/* ---- programs and targets ------------------------------------------ */

typedef struct {
	vgxProgram p;
	vgxUniform viewProj, model, light, tint, eye, sun[2], fog, fogRange, extra;
	int shadow, mirror, tile;
} Program;

static Program g_scene, g_floor, g_glow, g_depth;
static vgxProgram g_blur, g_compose;
static Mesh g_cube, g_smallCube, g_sphere, g_ring, g_knot, g_logo, g_ground;

typedef struct {
	vgxTexture tex;
	vgxRenderTarget *rt;
} Surface;
static vgxTexture g_tile;
static Surface g_shadow, g_mirror, g_picture, g_half[2], g_quarter[2];

static int program_init(Program *o, const unsigned char *v, const unsigned char *f, const char *extra)
{
	vgxVertexLayout l;
	vgxVertexLayoutInit(&l);
	vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, offsetof(Vertex, pos));
	if (v == scene_v_gxp || v == glow_v_gxp) {
		vgxVertexLayoutAdd(&l, 0, "aNormal", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, offsetof(Vertex, nrm));
		vgxVertexLayoutAdd(&l, 0, "aColor", SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, offsetof(Vertex, col));
	}
	vgxVertexLayoutSetStride(&l, 0, sizeof(Vertex));
	int err = vgxProgramInit(&o->p, (const SceGxmProgram *)v, (const SceGxmProgram *)f, &l);
	if (err < 0)
		return err;
	vgxProgramGetUniform(&o->p, VGX_STAGE_VERTEX, "uViewProj", &o->viewProj);
	vgxProgramGetUniform(&o->p, VGX_STAGE_VERTEX, "uModel", &o->model);
	vgxProgramGetUniform(&o->p, VGX_STAGE_VERTEX, v == depth_v_gxp ? "uLightProj" : "uLight", &o->light);
	vgxProgramGetUniform(&o->p, VGX_STAGE_VERTEX, "uTint", &o->tint);
	vgxProgramGetUniform(&o->p, VGX_STAGE_VERTEX, "uEye", &o->eye);
	vgxProgramGetUniform(&o->p, VGX_STAGE_VERTEX, "uSun", &o->sun[0]);
	vgxProgramGetUniform(&o->p, VGX_STAGE_FRAGMENT, "uSun", &o->sun[1]);
	vgxProgramGetUniform(&o->p, v == scene_v_gxp ? VGX_STAGE_VERTEX : VGX_STAGE_FRAGMENT, "uFog", &o->fog);
	vgxProgramGetUniform(&o->p, VGX_STAGE_VERTEX, "uFogRange", &o->fogRange);
	if (extra)
		vgxProgramGetUniform(&o->p, VGX_STAGE_FRAGMENT, extra, &o->extra);
	o->shadow = vgxProgramGetSampler(&o->p, "uShadow");
	o->mirror = vgxProgramGetSampler(&o->p, "uMirror");
	o->tile = vgxProgramGetSampler(&o->p, "uTile");
	return 0;
}

static int screen_program(vgxProgram *p, const unsigned char *f)
{
	vgxVertexLayout l;
	vgxVertexLayoutInit(&l);
	vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0);
	vgxVertexLayoutAdd(&l, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 8);
	vgxVertexLayoutSetStride(&l, 0, 16);
	return vgxProgramInit(p, (const SceGxmProgram *)screen_v_gxp, (const SceGxmProgram *)f, &l);
}

static int surface_init(Surface *s, unsigned int w, unsigned int h, unsigned int flags, SceGxmTextureFilter filter)
{
	int err = vgxTextureInit(&s->tex, w, h, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_VRAM);
	if (err < 0)
		return err;
	vgxTextureSetFilter(&s->tex, filter, filter);
	vgxTextureSetWrap(&s->tex, SCE_GXM_TEXTURE_ADDR_CLAMP, SCE_GXM_TEXTURE_ADDR_CLAMP);
	return vgxRenderTargetCreateFromTexture(&s->rt, &s->tex, flags);
}

/* One floor tile: light, with a dark seam round it. */
static int tile_init(void)
{
	enum { N = 256 };
	uint32_t *px = malloc(N * N * 4);
	if (!px)
		return -1;
	for (int y = 0; y < N; y++)
		for (int x = 0; x < N; x++) {
			int dx = x < N / 2 ? x : N - 1 - x, dy = y < N / 2 ? y : N - 1 - y, d = dx < dy ? dx : dy;
			px[y * N + x] = 0xFF000000u | (d < 2 ? 150u : d == 2 ? 200u : 255u) * 0x010101u;
		}
	int err = vgxTextureInitMips(&g_tile, N, N, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_SWIZZLED, VGX_MEM_VRAM, 9);
	if (err >= 0)
		err = vgxTextureUpload(&g_tile, px, 0);
	if (err >= 0)
		err = vgxTextureGenerateMips(&g_tile);
	if (err >= 0) {
		vgxTextureSetFilter(&g_tile, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
		vgxTextureSetWrap(&g_tile, SCE_GXM_TEXTURE_ADDR_REPEAT, SCE_GXM_TEXTURE_ADDR_REPEAT);
		vgxTextureSetLod(&g_tile, SCE_GXM_TEXTURE_MIP_FILTER_ENABLED, 0);
	}
	free(px);
	return err;
}

static void set_uniform(Program *p, const vgxUniform *u, unsigned int count, const float *v)
{
	if (u->param)
		vgxProgramSetUniformF(&p->p, *u, 0, count, v);
}

/* ---- the 3D scenes -------------------------------------------------- */

typedef struct {
	const Mesh *mesh;
	vgxMat4 model;
	float tint[4];
} Object;

static Object g_objects[1100];
static unsigned int g_objectCount;

typedef struct {
	vgxVec3 eye, target;
	float fovy;
	float shadowSize;       /* half the width the shadow map covers */
	uint32_t fog;           /* also the background */
	float fogRange[4];      /* start, 1 / length */
	int floor, glow;
} View;

static void add(const Mesh *mesh, vgxVec3 at, vgxQuat turn, float size, uint32_t rgb)
{
	Object *o = &g_objects[g_objectCount++];
	o->mesh = mesh;
	vgxMat4FromTRS(&o->model, at, turn, vgxVec3Make(size, size, size));
	for (int k = 0; k < 3; k++)
		o->tint[k] = (rgb >> (16 - 8 * k) & 0xFF) / 255.0f;
	o->tint[3] = 1.0f;
}

static void draw_objects(Program *p)
{
	const Mesh *bound = NULL;
	for (unsigned int k = 0; k < g_objectCount; k++) {
		const Object *o = &g_objects[k];
		if (o->mesh != bound)
			vgxBindVertexBuffer(0, o->mesh->vb.data);
		bound = o->mesh;
		vgxProgramSetUniformF(&p->p, p->model, 0, 16, o->model.m);
		if (p != &g_depth)
			vgxProgramSetUniformF(&p->p, p->tint, 0, 4, o->tint);
		vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, o->mesh->ib.data, o->mesh->count);
		g_draws++;
	}
}

static void set_view(Program *p, const vgxMat4 *viewProj, const vgxMat4 *light, vgxVec3 eye, vgxVec3 sun, const View *v)
{
	const float e[4] = { eye.x, eye.y, eye.z, 0 }, s[4] = { sun.x, sun.y, sun.z, 0 };
	const float fog[4] = { (v->fog >> 24) / 255.0f, (v->fog >> 16 & 0xFF) / 255.0f, (v->fog >> 8 & 0xFF) / 255.0f, 1 };
	vgxBindProgram(&p->p);
	/* Each program has some of these. */
	set_uniform(p, &p->viewProj, 16, viewProj->m);
	set_uniform(p, &p->light, 16, light->m);
	set_uniform(p, &p->eye, 4, e);
	set_uniform(p, &p->sun[0], 4, s);
	set_uniform(p, &p->sun[1], 4, s);
	set_uniform(p, &p->fog, 4, fog);
	set_uniform(p, &p->fogRange, 4, v->fogRange);
	if (p->shadow >= 0)
		vgxBindTexture((unsigned int)p->shadow, &g_shadow.tex);
}

static void state_3d(void)
{
	vgxSetBlendMode(VGX_BLEND_NONE);
	vgxSetDepthTest(1, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
	vgxSetDepthWrite(1);
	vgxSetCullMode(VGX_CULL_NONE);
}

/* Three passes: what the light sees, the mirrored scene, the picture. */
static void draw_view(const View *v, vgxRenderTarget *to)
{
	const vgxVec3 up = vgxVec3Make(0, 1, 0);
	const vgxVec3 sun = vgxVec3Normalize(vgxVec3Make(-0.45f, 0.80f, 0.52f));
	Program *main = v->glow ? &g_glow : &g_scene;
	vgxMat4 a, b, lightProj, light, viewProj, mirrored;

	vgxMat4LookAt(&a, vgxVec3Add(v->target, vgxVec3Scale(sun, 12.0f)), v->target, up);
	vgxMat4Ortho(&b, -v->shadowSize, v->shadowSize, -v->shadowSize, v->shadowSize, 0.0f, 24.0f);
	vgxMat4Mul(&lightProj, &b, &a);
	/* From -1..1 to texture coordinates, with v down. */
	vgxMat4Identity(&a);
	a.m[0] = 0.5f; a.m[5] = -0.5f; a.m[10] = 0.5f;
	a.m[12] = a.m[13] = a.m[14] = 0.5f;
	vgxMat4Mul(&light, &a, &lightProj);

	vgxMat4LookAt(&a, v->eye, v->target, up);
	vgxMat4Perspective(&b, vgxRadians(v->fovy), W / (float)H, 0.2f, 80.0f);
	vgxMat4Mul(&viewProj, &b, &a);
	vgxMat4Scaling(&a, 1, -1, 1);
	vgxMat4Mul(&mirrored, &viewProj, &a);

	vgxFrameDrawOn(g_shadow.rt);
	if (!v->glow) {
		state_3d();
		vgxBindProgram(&g_depth.p);
		vgxProgramSetUniformF(&g_depth.p, g_depth.light, 0, 16, lightProj.m);
		draw_objects(&g_depth);
	}

	if (v->floor) {
		vgxRenderTargetSetClear(g_mirror.rt, VGX_CLEAR_ALL, v->fog, 1.0f);
		vgxFrameDrawOn(g_mirror.rt);
		state_3d();
		set_view(main, &mirrored, &light, vgxVec3Make(v->eye.x, -v->eye.y, v->eye.z), sun, v);
		draw_objects(main);
	}

	vgxRenderTargetSetClear(to, VGX_CLEAR_ALL, v->fog, 1.0f);
	vgxFrameDrawOn(to);
	state_3d();
	set_view(main, &viewProj, &light, v->eye, sun, v);
	draw_objects(main);
	if (v->floor) {
		static const float kFloor[4] = { 0.15f, 0.19f, 0.30f, 1 }, kDark[4] = { 0.035f, 0.040f, 0.075f, 1 };
		set_view(&g_floor, &viewProj, &light, v->eye, sun, v);
		vgxProgramSetUniformF(&g_floor.p, g_floor.extra, 0, 4, v->glow ? kDark : kFloor);
		vgxBindTexture((unsigned int)g_floor.mirror, &g_mirror.tex);
		vgxBindTexture((unsigned int)g_floor.tile, &g_tile);
		vgxBindVertexBuffer(0, g_ground.vb.data);
		vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_ground.ib.data, g_ground.count);
		g_draws++;
	}
}

static vgxQuat turn(float x, float y, float z, float a)
{
	return vgxQuatFromAxisAngle(vgxVec3Normalize(vgxVec3Make(x, y, z)), a);
}

static void scene_shapes(float t)
{
	const float s = sinf(t * 0.5f);
	g_objectCount = 0;
	add(&g_logo, vgxVec3Make(0, 1.92f + 0.05f * sinf(t * 1.3f), 0.1f), turn(0, 1, 0, 0.26f * s), 2.55f, 0xFFFFFF);
	for (int k = 0; k < 3; k++)
		g_objects[0].tint[k] = 1.5f;
	add(&g_cube, vgxVec3Make(-3.35f, 0.62f, -1.3f), turn(0, 1, 0, 0.5f + t * 0.3f), 0.62f, 0xFF8A3D);
	add(&g_ring, vgxVec3Make(3.35f, 0.88f, -1.2f), turn(0, 1, 0, -1.5f + t * 0.4f), 0.64f, 0xEF476F);
	add(&g_sphere, vgxVec3Make(-2.15f, 0.40f, 1.15f), vgxQuatIdentity(), 0.40f, 0x2EC4B6);
	add(&g_sphere, vgxVec3Make(2.35f, 0.34f, 1.25f), vgxQuatIdentity(), 0.34f, 0xFFD166);
	add(&g_cube, vgxVec3Make(1.05f, 0.24f, 2.0f), turn(0, 1, 0, 0.4f - t * 0.4f), 0.24f, 0x3D8BFF);
	add(&g_sphere, vgxVec3Make(-0.55f, 0.20f, 2.25f), vgxQuatIdentity(), 0.20f, 0xF4F6FF);
	add(&g_cube, vgxVec3Make(-1.75f, 0.55f, -3.4f), turn(0, 1, 0, 0.9f), 0.55f, 0x5B6CFF);
	add(&g_sphere, vgxVec3Make(1.60f, 0.50f, -3.2f), vgxQuatIdentity(), 0.50f, 0x8E6CFF);
	const View v = { { 1.1f * sinf(t * 0.35f), 2.05f, 7.2f }, { 0, 1.02f, 0 }, 38, 6.5f, 0x0D1224FFu, { 9.0f, 1 / 14.0f }, 1, 0 };
	draw_view(&v, vgxGetScreen());
}

static void scene_field(float t)
{
	enum { NX = 40, NZ = 24 };
	g_objectCount = 0;
	for (int z = 0; z < NZ; z++)
		for (int x = 0; x < NX; x++) {
			float px = (x - (NX - 1) * 0.5f) * 0.60f, pz = (z - (NZ - 1) * 0.5f) * 0.60f;
			float d = sqrtf(px * px + pz * pz);
			float h = 0.75f * sinf(d * 0.85f - t * 2.0f) * (1.0f - d / 22.0f) + 0.30f * sinf(px * 0.7f + t);
			float k = x / (float)(NX - 1), lift = 0.62f + 0.38f * (h + 0.8f) / 1.6f;
			/* Teal to blue to pink across, brighter at the top. */
			float r = (k < 0.5f ? 0.10f + 0.30f * k : 0.25f + 1.45f * (k - 0.5f)) * lift;
			float g = (k < 0.5f ? 0.80f - 0.85f * k : 0.375f - 0.15f * (k - 0.5f)) * lift;
			float b = (k < 0.5f ? 0.72f + 0.56f * k : 1.00f - 0.80f * (k - 0.5f)) * lift;
			b = b > 1.0f ? 1.0f : b;
			uint32_t c = (uint32_t)(r * 255) << 16 | (uint32_t)(g * 255) << 8 | (uint32_t)(b * 255);
			add(&g_smallCube, vgxVec3Make(px, h, pz), turn(1, 0.6f, 0.3f, h * 0.7f), 0.23f, c);
		}
	const View v = { { 5.2f, 5.6f, 9.4f }, { 0.3f, -0.9f, 0.6f }, 44, 13.0f, 0x0B1020FFu, { 9.0f, 1 / 15.0f }, 0, 0 };
	draw_view(&v, vgxGetScreen());
}

static void screen_pass(vgxProgram *p)
{
	static const float kQuad[16] = { -1, 1, 0, 0, 1, 1, 1, 0, -1, -1, 0, 1, 1, -1, 1, 1 };
	float *v = vgxFrameAlloc(sizeof(kQuad), 16);
	if (!v)
		return;
	memcpy(v, kQuad, sizeof(kQuad));
	vgxSetBlendMode(VGX_BLEND_NONE);
	vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS);
	vgxSetDepthWrite(0);
	vgxSetCullMode(VGX_CULL_NONE);
	vgxBindVertexBuffer(0, v);
	vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
	g_draws++;
	(void)p;
}

static void blur(Surface *from, Surface *to, float x, float y, float threshold)
{
	const float step[4] = { x, y, threshold, 0 };
	vgxFrameDrawOn(to->rt);
	vgxBindProgram(&g_blur);
	vgxProgramSetUniformByName(&g_blur, VGX_STAGE_FRAGMENT, "uStep", 4, step);
	vgxBindTexture((unsigned int)vgxProgramGetSampler(&g_blur, "uTex"), &from->tex);
	screen_pass(&g_blur);
}

static void scene_glow(float t)
{
	g_objectCount = 0;
	add(&g_knot, vgxVec3Make(0, 1.72f, 0), vgxQuatMul(turn(0, 1, 0, t * 0.5f), turn(1, 0, 0, 0.25f)), 1.02f, 0xFFFFFF);
	for (int k = 0; k < 14; k++) {
		float a = k * 2.0f * VGX_PI / 14 + t * 0.25f;
		uint32_t c = hue(0.52f - 0.36f * (0.5f + 0.5f * cosf(a))) >> 8;
		add(&g_sphere, vgxVec3Make(3.3f * cosf(a), 0.32f + 0.16f * sinf(a * 3.0f + t), 3.3f * sinf(a) * 0.85f), vgxQuatIdentity(), 0.15f, c);
	}
	const View v = { { 0, 1.75f, 6.6f }, { 0, 1.22f, 0 }, 42, 6.5f, 0x05060DFFu, { 8.0f, 1 / 13.0f }, 1, 1 };
	draw_view(&v, g_picture.rt);

	blur(&g_picture, &g_half[0], 1.0f / W, 0, 0.16f);
	blur(&g_half[0], &g_half[1], 0, 2.0f / H, 0);
	blur(&g_half[1], &g_quarter[0], 4.0f / W, 0, 0);
	blur(&g_quarter[0], &g_quarter[1], 0, 4.0f / H, 0);
	blur(&g_quarter[1], &g_quarter[0], 9.0f / W, 0, 0);
	blur(&g_quarter[0], &g_quarter[1], 0, 9.0f / H, 0);

	static const float kAmount[4] = { 0.55f, 0.85f, 0.55f, 0 };
	vgxFrameDrawOn(vgxGetScreen());
	vgxBindProgram(&g_compose);
	vgxProgramSetUniformByName(&g_compose, VGX_STAGE_FRAGMENT, "uAmount", 4, kAmount);
	vgxBindTexture((unsigned int)vgxProgramGetSampler(&g_compose, "uTex"), &g_picture.tex);
	vgxBindTexture((unsigned int)vgxProgramGetSampler(&g_compose, "uGlow"), &g_half[1].tex);
	vgxBindTexture((unsigned int)vgxProgramGetSampler(&g_compose, "uWide"), &g_quarter[1].tex);
	screen_pass(&g_compose);
}

/* ---- the 2D scene --------------------------------------------------- */

#define RIDGE_W 1024
#define RIDGE_H 256
#define LAYERS 4
#define SHORE 392
static vgxTexture g_ridge[LAYERS], g_soft, g_moon;

static float noise(float x, int layer)
{
	/* Whole waves over the texture, so it repeats. */
	const float a = x * 2.0f * VGX_PI / RIDGE_W, p = layer * 1.9f;
	return 0.50f * sinf(a * (2 + layer) + p) + 0.27f * sinf(a * (5 + layer) + p * 2.1f)
	     + 0.13f * sinf(a * (11 + layer) + p * 0.7f) + 0.05f * sinf(a * 29 + p) + 0.03f * sinf(a * 53 + p * 3);
}

static int landscape_init(void)
{
	uint32_t *px = malloc(RIDGE_W * RIDGE_H * 4);
	int err = px ? 0 : -1;
	for (int l = 0; l < LAYERS && err >= 0; l++) {
		float top[RIDGE_W];
		for (int x = 0; x < RIDGE_W; x++)
			top[x] = 96.0f - 58.0f * noise(x, l) * (l == 3 ? 0.55f : 1.0f);
		if (l >= 2) {
			/* Pines stand on the two nearest ridges. */
			uint32_t seed = 77 + l;
			float ground[RIDGE_W];
			memcpy(ground, top, sizeof(top));
			for (int x = 0; x < RIDGE_W;) {
				seed = seed * 1103515245u + 12345u;
				int r = seed >> 16 & 0x7FFF, high = (l == 2 ? 16 : 34) + r % (l == 2 ? 14 : 30), half = high / 4 + 1;
				for (int d = -half; d <= half; d++) {
					int at = (x + d + RIDGE_W) % RIDGE_W, a = abs(d);
					/* Three tiers of branches. */
					float y = 0;
					for (int tier = 0; tier < 3; tier++) {
						float reach = half * (0.45f + 0.275f * tier);
						if (a <= reach) {
							float hy = high * (1.0f - 0.27f * tier) - a * (high * 0.44f / reach);
							if (hy > y)
								y = hy;
						}
					}
					if (ground[x] - y < top[at])
						top[at] = ground[x] - y;
				}
				x += half + r % (l == 2 ? 13 : 19);
			}
		}
		for (int y = 0; y < RIDGE_H; y++)
			for (int x = 0; x < RIDGE_W; x++) {
				float a = y + 1 - top[x];
				a = a < 0 ? 0 : a > 1 ? 1 : a;
				/* Fades towards the foot, as if mist lay there. */
				int c = 255 - (y > 110 ? (y - 110) * (l == 3 ? 0 : 1) / 2 : 0);
				px[y * RIDGE_W + x] = (uint32_t)(a * 255) << 24 | (uint32_t)(c * 0x010101);
			}
		err = vgxTextureInit(&g_ridge[l], RIDGE_W, RIDGE_H, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_SWIZZLED, VGX_MEM_VRAM);
		if (err >= 0) {
			vgxTextureUpload(&g_ridge[l], px, 0);
			vgxTextureSetFilter(&g_ridge[l], SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
			vgxTextureSetWrap(&g_ridge[l], SCE_GXM_TEXTURE_ADDR_REPEAT, SCE_GXM_TEXTURE_ADDR_CLAMP);
		}
	}
	for (int k = 0; k < 2 && err >= 0; k++) {
		vgxTexture *t = k ? &g_moon : &g_soft;
		for (int y = 0; y < 128; y++)
			for (int x = 0; x < 128; x++) {
				float dx = (x - 63.5f) / 63.5f, dy = (y - 63.5f) / 63.5f, d = sqrtf(dx * dx + dy * dy);
				float a = k ? (0.97f - d) * 40.0f : (1.0f - d) * (1.0f - d);
				/* A few darker seas on the moon. */
				float c = 1.0f;
				static const float seas[5][3] = { { -0.3f, -0.25f, 0.34f }, { 0.25f, -0.4f, 0.22f }, { 0.3f, 0.2f, 0.30f }, { -0.35f, 0.4f, 0.20f }, { 0.0f, 0.62f, 0.16f } };
				for (int s = 0; k && s < 5; s++) {
					float ex = dx - seas[s][0], ey = dy - seas[s][1], e = 1.0f - sqrtf(ex * ex + ey * ey) / seas[s][2];
					c -= e > 0 ? 0.16f * (e > 0.35f ? 1.0f : e / 0.35f) : 0;
				}
				a = d >= 1.0f || a < 0 ? 0 : a > 1 ? 1 : a;
				/* Adding ignores alpha, so the soft circle fades to black. */
				if (!k)
					c = a;
				px[y * 128 + x] = (uint32_t)(a * 255) << 24 | (uint32_t)(c * 255) * 0x010101u;
			}
		err = vgxTextureInit(t, 128, 128, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_SWIZZLED, VGX_MEM_VRAM);
		if (err >= 0) {
			vgxTextureUpload(t, px, 0);
			vgxTextureSetFilter(t, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
		}
	}
	free(px);
	return err;
}

static void gradient(float y0, float y1, uint32_t top, uint32_t bottom)
{
	const float xy[8] = { 0, y0, W, y0, W, y1, 0, y1 };
	const uint32_t c[4] = { top, top, bottom, bottom };
	vgx2dDrawQuad(NULL, xy, NULL, c);
}

static uint32_t dim(uint32_t color, float by)
{
	uint32_t c = 0xFF;
	for (int k = 8; k < 32; k += 8)
		c |= (uint32_t)((color >> k & 0xFF) * by) << k;
	return c;
}

static void soft(float x, float y, float r, uint32_t color)
{
	vgx2dDrawTexturePart(&g_soft, 0, 0, 128, 128, x - r, y - r, r * 2, r * 2, color);
}

static void scene_landscape(float t)
{
	const float moonX = 690, moonY = 128;
	vgxRenderTargetSetClear(g_picture.rt, VGX_CLEAR_ALL, 0x10133AFFu, 1.0f);
	vgxFrameDrawOn(g_picture.rt);
	vgx2dSetBlendMode(VGX_BLEND_ALPHA);
	gradient(0, 170, 0x0B0F33FF, 0x34307AFF);
	gradient(170, 300, 0x34307AFF, 0xB65C93FF);
	gradient(300, SHORE, 0xB65C93FF, 0xFFB27AFF);
	uint32_t seed = 5;
	for (int k = 0; k < 170; k++) {
		seed = seed * 1103515245u + 12345u;
		float x = (seed >> 16 & 0x7FFF) % W;
		seed = seed * 1103515245u + 12345u;
		int r = seed >> 16 & 0x7FFF;
		float y = r % 230, s = r % 11 == 0 ? 2 : 1;
		float a = (1.0f - y / 240.0f) * (0.55f + 0.45f * sinf(t * 2.0f + k));
		vgx2dDrawRect(x, y, s, s, 0xFFFFFF00u | (uint32_t)(a * 235));
	}
	vgx2dSetBlendMode(VGX_BLEND_ADD);
	soft(moonX, moonY, 250, 0x8C7BC8FF);
	vgx2dSetBlendMode(VGX_BLEND_ALPHA);
	vgx2dDrawTexturePart(&g_moon, 0, 0, 128, 128, moonX - 46, moonY - 46, 92, 92, 0xFFF3DAFF);

	static const uint32_t kTint[LAYERS] = { 0x9A5C9CFF, 0x654A8FFF, 0x3A3570FF, 0x171A42FF };
	static const float kY[LAYERS] = { 196, 226, 252, 292 }, kScale[LAYERS] = { 1.0f, 1.0f, 1.0f, 1.15f };
	for (int l = 0; l < LAYERS; l++) {
		float w = W / kScale[l], h = RIDGE_H;
		vgx2dDrawTexturePart(&g_ridge[l], 60.0f * l + t * (4.0f + l * l * 5.0f), 0, w, h, 0, kY[l], W, h * kScale[l], kTint[l]);
		if (l < LAYERS - 1)
			gradient(kY[l] + 90, kY[l] + 175, 0xFFA98A00u, 0xE88FA04Cu);
	}

	/* The land again upside down, in strips that sway: water. */
	vgxFrameDrawOn(vgxGetScreen());
	vgx2dSetBlendMode(VGX_BLEND_NONE);
	vgx2dDrawTexturePart(&g_picture.tex, 0, 0, W, SHORE, 0, 0, W, SHORE, VGX2D_WHITE);
	for (int y = SHORE; y < H; y += 2) {
		float d = y - SHORE, sway = sinf(d * 0.55f / (1.0f + d * 0.012f) - t * 2.2f) * (0.8f + d * 0.055f);
		float k = 0.80f - d * 0.0016f;
		uint32_t c = (uint32_t)(k * 215) << 24 | (uint32_t)(k * 225) << 16 | (uint32_t)(k * 255) << 8 | 0xFF;
		vgx2dDrawTexturePart(&g_picture.tex, 8 + sway, SHORE - 2 - d * 1.75f, W - 16, 2, 0, y, W, 2, c);
	}
	vgx2dSetBlendMode(VGX_BLEND_ADD);
	/* Moonlight on the water, then fireflies. */
	for (int k = 0; k < 26; k++) {
		float y = SHORE + 6 + k * 5.6f, w = 12 + k * 1.6f + 14 * sinf(k * 2.3f + t * 1.7f);
		if (w > 2)
			vgx2dDrawTexturePart(&g_soft, 0, 0, 128, 128, moonX - w + 7 * sinf(k * 1.7f + t), y, w * 2, 5, dim(0xFFE2B4FFu, 0.75f));
	}
	for (int k = 0; k < 34; k++) {
		float x = fmodf(k * 137.5f + 26 * sinf(t * 0.6f + k), W), y = SHORE - 18 - (k * 53 % 92) + 9 * sinf(t * 0.9f + k * 1.3f);
		float a = 0.45f + 0.55f * sinf(t * 1.8f + k * 2.1f);
		if (a > 0) {
			soft(x, y, 15, dim(0xFFB84AFFu, a * 0.8f));
			soft(x, y, 4, dim(0xFFF6C8FFu, a));
		}
	}
	vgx2dSetBlendMode(VGX_BLEND_ALPHA);
}

/* ------------------------------------------------------------------ */

static const struct {
	void (*draw)(float t);
	const char *name, *title, *detail;
	float shotAt;                   /* the moment a relay run saves */
} kScenes[] = {
	{ scene_shapes, "shapes", "Shadows and reflections", "shadow map, mirrored floor, 4x MSAA", 2.2f },
	{ scene_field, "field", "960 moving cubes", "one draw each, lit and shadowed", 3.0f },
	{ scene_landscape, "landscape", "2D with vgx2d", "sprites, gradients, additive light", 4.0f },
	{ scene_glow, "glow", "Glow", "render to texture, blurred and added", 1.2f },
};
#define SCENES ((int)(sizeof(kScenes) / sizeof(kScenes[0])))

static void caption(int s, float fps, unsigned int draws)
{
	const float x = 28, y = H - 62;
	vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS);
	vgx2dSetBlendMode(VGX_BLEND_ALPHA);
	vgx2dDrawRect(x, y, 392, 40, 0x050814A0u);
	vgx2dDrawRect(x, y, 4, 40, 0x1E88E5FFu);
	vgx2dDrawText(NULL, x + 16, y + 4, 1, VGX2D_WHITE, kScenes[s].title);
	vgx2dDrawText(NULL, x + 16, y + 20, 1, 0xA9B4D0FFu, kScenes[s].detail);
	if (fps > 0) {
		vgx2dDrawTextf(NULL, x + 336, y + 4, 1, 0x7FC4FFFFu, "%2.0f fps", fps);
		if (draws)
			vgx2dDrawTextf(NULL, x + 304, y + 20, 1, 0xA9B4D0FFu, "%4u draws", draws);
	}
}

static int setup(void)
{
	int err;
#define TRY(x) do { err = (x); if (err < 0) { vgxTestLog("%s: 0x%08X", #x, (unsigned int)err); return err; } } while (0)
	TRY(vgx2dInit());
	TRY(mesh_cube(&g_cube, 8, 0.16f));
	TRY(mesh_cube(&g_smallCube, 3, 0.18f));
	TRY(mesh_sphere(&g_sphere, 40, 24));
	TRY(mesh_tube(&g_ring, 1, 0, 0.36f, 24, 48, 0));
	TRY(mesh_tube(&g_knot, 2, 3, 0.17f, 18, 260, 1));
	TRY(mesh_logo(&g_logo));
	TRY(mesh_floor(&g_ground, 40.0f));
	TRY(program_init(&g_scene, scene_v_gxp, scene_f_gxp, NULL));
	TRY(program_init(&g_floor, floor_v_gxp, floor_f_gxp, "uFloor"));
	TRY(program_init(&g_glow, glow_v_gxp, glow_f_gxp, NULL));
	TRY(program_init(&g_depth, depth_v_gxp, depth_f_gxp, NULL));
	TRY(screen_program(&g_blur, blur_f_gxp));
	TRY(screen_program(&g_compose, compose_f_gxp));
	TRY(surface_init(&g_shadow, SHADOW_SIZE, SHADOW_SIZE, VGX_TARGET_DEPTH, SCE_GXM_TEXTURE_FILTER_POINT));
	TRY(surface_init(&g_mirror, W / 2, H / 2, VGX_TARGET_DEPTH | VGX_TARGET_MSAA_4X, SCE_GXM_TEXTURE_FILTER_LINEAR));
	TRY(surface_init(&g_picture, W, H, VGX_TARGET_DEPTH | VGX_TARGET_MSAA_4X, SCE_GXM_TEXTURE_FILTER_LINEAR));
	for (int k = 0; k < 2; k++) {
		TRY(surface_init(&g_half[k], W / 2, H / 2, 0, SCE_GXM_TEXTURE_FILTER_LINEAR));
		TRY(surface_init(&g_quarter[k], W / 4, H / 4, 0, SCE_GXM_TEXTURE_FILTER_LINEAR));
	}
	vgxRenderTargetSetClear(g_shadow.rt, VGX_CLEAR_ALL, 0xFFFFFFFFu, 1.0f);
	TRY(tile_init());
	TRY(landscape_init());
	return 0;
}

int main(void)
{
	int status = 1, relay = vgxTestBegin(SHOWCASE_TAG) > 0;
	/* The clocks games run at; homebrew starts at half the GPU's. */
	scePowerSetArmClockFrequency(444);
	scePowerSetBusClockFrequency(222);
	scePowerSetGpuClockFrequency(222);
	scePowerSetGpuXbarClockFrequency(166);
	vgxInitParams params;
	vgxInitParamsDefault(&params);
	params.multisample = SCE_GXM_MULTISAMPLE_4X;
	params.vertexRingSize = 4 * 1024 * 1024;
	params.vdmRingSize = 512 * 1024;
	params.fragmentRingSize = 2 * 1024 * 1024;
	int err = vgxInit(&params);
	if (err >= 0)
		err = setup();
	vgxTestLog("setup: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto done;

	int scene = 0, frame = 0, show = 1;
	unsigned int pressed = 0;
	float fps = 0;
	uint64_t since = sceKernelGetProcessTimeWide();
	for (;;) {
		SceCtrlData pad;
		sceCtrlPeekBufferPositive(0, &pad, 1);
		unsigned int hit = pad.buttons & ~pressed;
		pressed = pad.buttons;
		if (!relay && (hit & SCE_CTRL_START))
			break;
		if (hit & SCE_CTRL_SELECT)
			show = !show;
		if (!relay && (hit & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT))) {
			scene = (scene + (hit & SCE_CTRL_LEFT ? SCENES - 1 : 1)) % SCENES;
			frame = 0;
			fps = 0;
			since = sceKernelGetProcessTimeWide();
		}
		/* A relay run steps the clock itself, so its pictures repeat. */
		float t = relay ? kScenes[scene].shotAt - (150 - frame) / 60.0f : frame / 60.0f;
		g_draws = 0;
		vgxFrameBegin();
		kScenes[scene].draw(t);
		if (show)
			caption(scene, fps, g_draws);
		vgxFrameEnd();
		vgxTestFrame();
		if (++frame % 60 == 0) {
			uint64_t now = sceKernelGetProcessTimeWide();
			fps = 60e6f / (now - since);
			since = now;
		}
		if (relay && frame == 151) {
			vgxTestLog("%s: %d fps x10, %u draws", kScenes[scene].name, (int)(fps * 10), g_draws);
			vgxTestScreenshot(kScenes[scene].name);
			frame = 0;
			fps = 0;
			since = sceKernelGetProcessTimeWide();
			if (++scene == SCENES)
				break;
		}
	}
	status = 0;
done:
	vgxFinish();
	vgxTestEnd(status);
	sceKernelExitProcess(0);
	return 0;
}
