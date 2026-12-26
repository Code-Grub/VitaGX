/*
 * Host test of vgx's texture memory (src/vgx_texture.c): how much is
 * allocated, and where vgxTextureUpload puts texels and DXT blocks. The
 * block order expected here is the one measured on the Vita. ASan catches
 * writes past an allocation.
 *
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <stdio.h>
#include <string.h>
#include "standins.h"

void *vgxi_FrameReserve(size_t align, size_t *avail) { (void)align; *avail = 0; return NULL; }
void vgxi_FrameCommit(const void *end) { (void)end; }

static int g_fail;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); g_fail++; } } while (0)

#define DXT1 SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR
#define DXT3 SCE_GXM_TEXTURE_FORMAT_UBC2_ABGR
#define DXT5 SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR
#define RGBA8 SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR

static int init(vgxTexture *t, unsigned int w, unsigned int h, SceGxmTextureFormat f, vgxTexLayout l)
{
	return vgxTextureInit(t, w, h, f, l, VGX_MEM_RAM);
}

static void test_block_fields(void)
{
	vgxTexture t;
	CHECK(init(&t, 64, 32, DXT1, VGX_TEX_SWIZZLED) == 0);
	CHECK(t.blockW == 4 && t.blockH == 4 && t.blockBytes == 8);
	CHECK(t.bytesPerTexel == 0 && t.stride == 0 && t.width == 64 && t.height == 32);
	vgxTextureFree(&t);
	CHECK(init(&t, 64, 32, DXT3, VGX_TEX_SWIZZLED) == 0 && t.blockBytes == 16);
	vgxTextureFree(&t);
	CHECK(init(&t, 64, 32, DXT5, VGX_TEX_SWIZZLED) == 0 && t.blockBytes == 16);
	vgxTextureFree(&t);
	CHECK(init(&t, 6, 4, RGBA8, VGX_TEX_LINEAR) == 0);
	CHECK(t.blockW == 1 && t.blockH == 1 && t.blockBytes == 4 && t.bytesPerTexel == 4 && t.stride == 32);
	vgxTextureFree(&t);
}

static size_t size_of(unsigned int w, unsigned int h, SceGxmTextureFormat f, int kind)
{
	vgxTexture t;
	g.allocSize = 0;
	g.texInit = 0;
	CHECK(init(&t, w, h, f, VGX_TEX_SWIZZLED) == 0);
	CHECK(g.texInit == kind);
	vgxTextureFree(&t);
	return g.allocSize;
}

static void test_sizes(void)
{
	CHECK(size_of(64, 64, DXT1, 'S') == 16 * 16 * 8);
	CHECK(size_of(64, 32, DXT5, 'S') == 16 * 8 * 16);
	CHECK(size_of(4, 4, DXT1, 'S') == 8);
	CHECK(size_of(2, 1, DXT1, 'S') == 8);   /* never less than a block */
	/* Other sizes: memory runs to the next powers of two. */
	CHECK(size_of(100, 52, DXT1, 'A') == 32 * 16 * 8);
	CHECK(size_of(30, 18, DXT5, 'A') == 8 * 8 * 16);
}

static void test_refused(void)
{
	vgxTexture t;
	g.allocSize = 0;
	/* GXM has no linear DXT textures (SCE_GXM_ERROR_UNSUPPORTED). */
	CHECK(init(&t, 64, 64, DXT1, VGX_TEX_LINEAR) < 0);
	CHECK(init(&t, 64, 64, SCE_GXM_TEXTURE_FORMAT_PVRT4BPP_ABGR, VGX_TEX_SWIZZLED) < 0);
	CHECK(init(&t, 100, 52, RGBA8, VGX_TEX_SWIZZLED) < 0);
	CHECK(g.allocSize == 0);
}

/* DXT1 blocks numbered row by row; returns the number at memory slot i. */
static unsigned int slot(const vgxTexture *t, unsigned int i)
{
	uint16_t v;
	memcpy(&v, (const uint8_t *)t->data + i * 8, 2);
	return v;
}

static void upload_numbered(vgxTexture *t, unsigned int w, unsigned int h, unsigned int pitchBlocks)
{
	static uint16_t src[1024 * 4];
	unsigned int bw = (w + 3) / 4, bh = (h + 3) / 4;
	memset(src, 0xEE, sizeof(src));
	for (unsigned int y = 0; y < bh; y++)
		for (unsigned int x = 0; x < bw; x++)
			src[(y * (pitchBlocks ? pitchBlocks : bw) + x) * 4] = (uint16_t)(y * 100 + x);
	CHECK(init(t, w, h, DXT1, VGX_TEX_SWIZZLED) == 0);
	CHECK(vgxTextureUpload(t, src, pitchBlocks * 8) == 0);
}

static void test_block_order(void)
{
	vgxTexture t;
	/* 4x4 blocks: Morton order, y in bit 0. */
	static const unsigned int square[16] = { 0, 100, 1, 101, 200, 300, 201, 301, 2, 102, 3, 103, 202, 302, 203, 303 };
	upload_numbered(&t, 16, 16, 0);
	for (unsigned int i = 0; i < 16; i++)
		CHECK(slot(&t, i) == square[i]);
	vgxTextureFree(&t);

	/* 4x2 and 2x4 blocks: square ones one after another. */
	upload_numbered(&t, 16, 8, 0);
	CHECK(slot(&t, 1) == 100 && slot(&t, 2) == 1 && slot(&t, 4) == 2 && slot(&t, 5) == 102);
	vgxTextureFree(&t);
	upload_numbered(&t, 8, 16, 0);
	CHECK(slot(&t, 1) == 100 && slot(&t, 2) == 1 && slot(&t, 4) == 200 && slot(&t, 6) == 201);
	vgxTextureFree(&t);

	/* 18x10 texels: 5x3 blocks placed as in 8x4. */
	upload_numbered(&t, 18, 10, 0);
	CHECK(slot(&t, 3) == 101 && slot(&t, 4) == 200 && slot(&t, 16) == 4 && slot(&t, 20) == 204);
	vgxTextureFree(&t);

	/* Source rows further apart than the texture is wide. */
	upload_numbered(&t, 16, 16, 7);
	for (unsigned int i = 0; i < 16; i++)
		CHECK(slot(&t, i) == square[i]);
	vgxTextureFree(&t);
}

static void upload_one(SceGxmTextureFormat f, const uint8_t *block, uint8_t *stored, size_t n)
{
	vgxTexture t;
	CHECK(init(&t, 4, 4, f, VGX_TEX_SWIZZLED) == 0);
	CHECK(vgxTextureUpload(&t, block, 0) == 0);
	memcpy(stored, t.data, n);
	vgxTextureFree(&t);
}

/* The GPU decodes DXT3 and DXT5 colors in DXT1's three-color mode when
 * color0 <= color1; the formats always mean four. Upload turns such blocks
 * round: colors swapped, indices 0 <-> 1 and 2 <-> 3. */
static void test_color_order(void)
{
	static const uint8_t alpha[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	uint8_t b[16], got[16], want[16];
	memcpy(b, alpha, 8);

	const uint8_t less[8] = { 0x34, 0x12, 0x78, 0x56, 0xE4, 0x00, 0xFF, 0x1B };
	const uint8_t turned[8] = { 0x78, 0x56, 0x34, 0x12, 0xB1, 0x55, 0xAA, 0x4E };
	memcpy(b + 8, less, 8);
	memcpy(want, alpha, 8);
	memcpy(want + 8, turned, 8);
	upload_one(DXT5, b, got, 16);
	CHECK(memcmp(got, want, 16) == 0);
	upload_one(DXT3, b, got, 16);
	CHECK(memcmp(got, want, 16) == 0);

	/* The right way round already: untouched. */
	memcpy(b + 8, turned, 8);
	upload_one(DXT5, b, got, 16);
	CHECK(memcmp(got, b, 16) == 0);

	/* Equal colors: every index means that color, but 3 would be black. */
	const uint8_t equal[8] = { 0x34, 0x12, 0x34, 0x12, 0xFF, 0xE4, 0xFF, 0x1B };
	memcpy(b + 8, equal, 8);
	memcpy(want + 8, equal, 4);
	memset(want + 12, 0, 4);
	upload_one(DXT5, b, got, 16);
	CHECK(memcmp(got, want, 16) == 0);

	/* In DXT1 the order is meant: untouched. */
	upload_one(DXT1, less, got, 8);
	CHECK(memcmp(got, less, 8) == 0);
}

int main(void)
{
	CHECK(vgxi_DrawInit() == 0);
	test_block_fields();
	test_sizes();
	test_refused();
	test_block_order();
	test_color_order();
	vgxi_DrawFini();
	if (g_fail) {
		printf("%d checks failed\n", g_fail);
		return 1;
	}
	printf("texture test: all checks passed\n");
	return 0;
}
