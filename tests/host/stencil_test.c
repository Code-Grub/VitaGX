/*
 * Host test of vgx's stencil state (src/vgx_draw.c): which GXM stencil
 * calls each vgxSetStencil* call ends in, per face. The GXM functions are
 * stand-ins (standins.c); whether the GPU then does what the state says is
 * for the hardware pack (examples/stencil). Built a second time with
 * VGX_PROFILE for the state kept around the profiler overlay.
 *
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <stdio.h>
#include <string.h>
#include "standins.h"
#include "vgx_profile_internal.h"

#ifdef VGX_PROFILE
vgxiProfCounters vgxi_prof;
#endif

static uint16_t g_pool[2048];
static size_t g_poolUsed;

void *vgxi_FrameReserve(size_t align, size_t *avail)
{
	(void)align;
	*avail = sizeof(g_pool) - g_poolUsed;
	return (uint8_t *)g_pool + g_poolUsed;
}

void vgxi_FrameCommit(const void *end)
{
	g_poolUsed = (size_t)((const uint8_t *)end - (const uint8_t *)g_pool);
}

static int g_fail;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); g_fail++; } } while (0)

#define KEEP SCE_GXM_STENCIL_OP_KEEP
#define REPLACE SCE_GXM_STENCIL_OP_REPLACE
#define INCR SCE_GXM_STENCIL_OP_INCR
#define ZERO SCE_GXM_STENCIL_OP_ZERO
#define ALWAYS SCE_GXM_STENCIL_FUNC_ALWAYS
#define EQUAL SCE_GXM_STENCIL_FUNC_EQUAL

/* vgx face i (0 front, 1 back) as GXM has it: GXM's front faces are the
 * clockwise ones, vgx's back (hardware run 35). */
static int face_is(int i, SceGxmStencilFunc func, unsigned int ref, unsigned int cm, unsigned int wm,
                   SceGxmStencilOp sf, SceGxmStencilOp df, SceGxmStencilOp dp)
{
	i = !i;
	return g.stencil[i].func == func && g.stencil[i].ref == ref && g.stencil[i].compareMask == cm &&
	       g.stencil[i].writeMask == wm && g.stencil[i].fail == sf && g.stencil[i].depthFail == df &&
	       g.stencil[i].depthPass == dp;
}

static int face_passes(int i)
{
	return g.stencil[i].func == ALWAYS && g.stencil[i].fail == KEEP &&
	       g.stencil[i].depthFail == KEEP && g.stencil[i].depthPass == KEEP;
}

static vgxRenderTarget g_target;

static void scene(int hasDepth)
{
	vgxi_StateEndScene();
	/* As after someone else's draws: nothing vgx wants. */
	memset(g.stencil, 0xFF, sizeof(g.stencil));
	g.twoSided = SCE_GXM_TWO_SIDED_ENABLED;
	memset(&g_target, 0, sizeof(g_target));
	g_target.width = 960;
	g_target.height = 544;
	g_target.hasDepth = hasDepth;
	vgxi_StateBeginScene(&g_target);
}

/* Everything back to its default. */
static void reset(void)
{
	vgxSetStencilTest(0);
	vgxSetStencilFunc(VGX_FACE_BOTH, ALWAYS, 0, 0xFF, 0xFF);
	vgxSetStencilOp(VGX_FACE_BOTH, KEEP, KEEP, KEEP);
	vgxSetDepthTest(1, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
	vgxSetDepthWrite(1);
	scene(1);
}

static void test_off_by_default(void)
{
	scene(1);
	CHECK(face_passes(0) && face_passes(1));
	CHECK(g.twoSided == SCE_GXM_TWO_SIDED_DISABLED);
}

static void test_defaults_are_always_keep(void)
{
	scene(1);
	vgxSetStencilTest(1);
	CHECK(face_is(0, ALWAYS, 0, 0xFF, 0xFF, KEEP, KEEP, KEEP));
	CHECK(face_is(1, ALWAYS, 0, 0xFF, 0xFF, KEEP, KEEP, KEEP));
	reset();
}

static void test_both_faces(void)
{
	vgxSetStencilTest(1);
	vgxSetStencilFunc(VGX_FACE_BOTH, EQUAL, 3, 0x0F, 0xF0);
	vgxSetStencilOp(VGX_FACE_BOTH, ZERO, INCR, REPLACE);
	CHECK(face_is(0, EQUAL, 3, 0x0F, 0xF0, ZERO, INCR, REPLACE));
	CHECK(face_is(1, EQUAL, 3, 0x0F, 0xF0, ZERO, INCR, REPLACE));
	/* The faces agree, so GXM uses the front state for all. */
	CHECK(g.twoSided == SCE_GXM_TWO_SIDED_DISABLED);
	reset();
}

/* Faces that differ need GXM's two-sided mode, or it ignores the back. */
static void test_front_only(void)
{
	vgxSetStencilTest(1);
	vgxSetStencilFunc(VGX_FACE_FRONT, EQUAL, 1, 0xFF, 0xFF);
	vgxSetStencilOp(VGX_FACE_FRONT, KEEP, KEEP, REPLACE);
	CHECK(face_is(0, EQUAL, 1, 0xFF, 0xFF, KEEP, KEEP, REPLACE));
	CHECK(face_is(1, ALWAYS, 0, 0xFF, 0xFF, KEEP, KEEP, KEEP));
	CHECK(g.twoSided == SCE_GXM_TWO_SIDED_ENABLED);
	reset();
}

static void test_back_only(void)
{
	vgxSetStencilTest(1);
	vgxSetStencilOp(VGX_FACE_BACK, KEEP, INCR, KEEP);
	CHECK(face_is(0, ALWAYS, 0, 0xFF, 0xFF, KEEP, KEEP, KEEP));
	CHECK(face_is(1, ALWAYS, 0, 0xFF, 0xFF, KEEP, INCR, KEEP));
	CHECK(g.twoSided == SCE_GXM_TWO_SIDED_ENABLED);
	/* Turning the test off ends two-sided mode as well. */
	vgxSetStencilTest(0);
	CHECK(face_passes(0) && face_passes(1));
	CHECK(g.twoSided == SCE_GXM_TWO_SIDED_DISABLED);
	reset();
}

/* In two-sided mode back faces use the back depth state. */
static void test_back_depth_follows_front(void)
{
	vgxSetStencilTest(1);
	vgxSetStencilOp(VGX_FACE_BACK, KEEP, INCR, KEEP);
	vgxSetDepthTest(1, SCE_GXM_DEPTH_FUNC_GREATER);
	vgxSetDepthWrite(0);
	CHECK(g.depthFunc[0] == SCE_GXM_DEPTH_FUNC_GREATER && g.depthFunc[1] == SCE_GXM_DEPTH_FUNC_GREATER);
	CHECK(g.depthWrite[0] == SCE_GXM_DEPTH_WRITE_DISABLED && g.depthWrite[1] == SCE_GXM_DEPTH_WRITE_DISABLED);
	reset();
	CHECK(g.depthFunc[1] == SCE_GXM_DEPTH_FUNC_LESS_EQUAL && g.depthWrite[1] == SCE_GXM_DEPTH_WRITE_ENABLED);
}

static void test_target_without_stencil(void)
{
	vgxSetStencilTest(1);
	vgxSetStencilFunc(VGX_FACE_BOTH, EQUAL, 1, 0xFF, 0xFF);
	vgxSetStencilOp(VGX_FACE_BACK, KEEP, INCR, KEEP);
	scene(0);
	CHECK(face_passes(0) && face_passes(1));
	CHECK(g.twoSided == SCE_GXM_TWO_SIDED_DISABLED);
	/* Remembered for the next target that has one. */
	scene(1);
	CHECK(face_is(0, EQUAL, 1, 0xFF, 0xFF, KEEP, KEEP, KEEP));
	CHECK(face_is(1, EQUAL, 1, 0xFF, 0xFF, KEEP, INCR, KEEP));
	reset();
}

static void test_set_between_scenes(void)
{
	vgxi_StateEndScene();
	standins_reset_counts();
	vgxSetStencilTest(1);
	vgxSetStencilFunc(VGX_FACE_BOTH, EQUAL, 7, 0xFF, 0xFF);
	CHECK(g.setStencil == 0);
	scene(1);
	CHECK(face_is(0, EQUAL, 7, 0xFF, 0xFF, KEEP, KEEP, KEEP));
	reset();
}

static void test_values_wrap_to_a_byte(void)
{
	vgxSetStencilTest(1);
	vgxSetStencilFunc(VGX_FACE_BOTH, EQUAL, 0x101, 0x1FF, 0x10F);
	CHECK(face_is(0, EQUAL, 0x01, 0xFF, 0x0F, KEEP, KEEP, KEEP));
	reset();
}

/* A held draw goes out before a stencil change, and only a change sends it. */
static const SceGxmProgramParameter vParams[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 3, 1, 0, 0, "aPosition" },
};
static const SceGxmProgram vGxp = { 0, 1, vParams };
static const SceGxmProgram fGxp = { 0, 0, NULL };

static void hold_a_draw(void)
{
	vgxi_FlushPending();
	standins_reset_counts();
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
	CHECK(g.draw == 0);
}

static void test_batching(void)
{
	static float verts[64];
	vgxVertexLayout l;
	vgxProgram prog;
	vgxVertexLayoutInit(&l);
	vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 0);
	vgxVertexLayoutSetStride(&l, 0, 12);
	CHECK(vgxProgramInit(&prog, &vGxp, &fGxp, &l) == 0);
	vgxBindProgram(&prog);
	vgxBindVertexBuffer(0, verts);
	vgxSetBatching(1);

	hold_a_draw();
	vgxSetStencilTest(0);
	vgxSetStencilFunc(VGX_FACE_BOTH, ALWAYS, 0, 0xFF, 0xFF);
	vgxSetStencilOp(VGX_FACE_BOTH, KEEP, KEEP, KEEP);
	CHECK(g.draw == 0 && g.setStencil == 0); /* nothing changed */
	vgxSetStencilTest(1);
	CHECK(g.draw == 1);

	hold_a_draw();
	vgxSetStencilFunc(VGX_FACE_BACK, EQUAL, 1, 0xFF, 0xFF);
	CHECK(g.draw == 1);

	hold_a_draw();
	vgxSetStencilOp(VGX_FACE_FRONT, KEEP, KEEP, REPLACE);
	CHECK(g.draw == 1);

	vgxSetBatching(0);
	reset();
	vgxProgramFini(&prog);
}

#ifdef VGX_PROFILE
static void test_overlay(void)
{
	vgxSetStencilTest(1);
	vgxSetStencilFunc(VGX_FACE_FRONT, EQUAL, 1, 0xFF, 0xFF);
	vgxSetStencilOp(VGX_FACE_BACK, KEEP, INCR, KEEP);

	vgxiSavedState *st = vgxi_StateSave();
	CHECK(face_passes(0) && face_passes(1)); /* the overlay always shows */
	CHECK(g.twoSided == SCE_GXM_TWO_SIDED_DISABLED);
	vgxi_StateRestore(st);
	CHECK(face_is(0, EQUAL, 1, 0xFF, 0xFF, KEEP, KEEP, KEEP));
	CHECK(face_is(1, ALWAYS, 0, 0xFF, 0xFF, KEEP, INCR, KEEP));
	CHECK(g.twoSided == SCE_GXM_TWO_SIDED_ENABLED);
	reset();
}
#endif

int main(void)
{
	CHECK(vgxi_DrawInit() == 0);
	test_off_by_default();
	test_defaults_are_always_keep();
	test_both_faces();
	test_front_only();
	test_back_only();
	test_back_depth_follows_front();
	test_target_without_stencil();
	test_set_between_scenes();
	test_values_wrap_to_a_byte();
	test_batching();
#ifdef VGX_PROFILE
	test_overlay();
#endif
	vgxi_StateEndScene();
	vgxi_DrawFini();

	if (g_fail) {
		printf("%d checks failed\n", g_fail);
		return 1;
	}
	printf("stencil test: all checks passed\n");
	return 0;
}
