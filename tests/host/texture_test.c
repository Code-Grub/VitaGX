/*
 * Host test of vgx's texture memory (src/vgx_texture.c): how much is
 * allocated, and where vgxTextureUpload puts texels and DXT blocks. The
 * block order and mip level places expected here are the ones measured on
 * the Vita. ASan catches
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

static size_t mip_size(unsigned int w, unsigned int h, SceGxmTextureFormat f, vgxTexLayout l,
                       unsigned int n, unsigned int count)
{
	vgxTexture t;
	g.allocSize = 0;
	CHECK(vgxTextureInitMips(&t, w, h, f, l, VGX_MEM_RAM, n) == 0);
	CHECK(t.mipCount == count && g.texMips == count);
	vgxTextureFree(&t);
	return g.allocSize;
}

static void test_mip_sizes(void)
{
	vgxTexture t;
	CHECK(mip_size(64, 64, RGBA8, VGX_TEX_SWIZZLED, 0, 7) == 5461 * 4);
	CHECK(mip_size(64, 64, RGBA8, VGX_TEX_SWIZZLED, 3, 3) == (4096 + 1024 + 256) * 4);
	/* Linear rows are at least 8 texels. */
	CHECK(mip_size(16, 8, RGBA8, VGX_TEX_LINEAR, 0, 5) == (128 + 32 + 16 + 8 + 8) * 4);
	/* Never less than a block per level. */
	CHECK(mip_size(8, 8, DXT1, VGX_TEX_SWIZZLED, 0, 4) == (4 + 1 + 1 + 1) * 8);
	/* Other sizes: every level's memory is half the next powers of two. */
	CHECK(mip_size(100, 52, RGBA8, VGX_TEX_LINEAR, 2, 2) == (128 * 64 + 64 * 32) * 4);
	CHECK(mip_size(60, 36, DXT5, VGX_TEX_SWIZZLED, 0, 6) == (256 + 64 + 16 + 4 + 1 + 1) * 16);

	/* One level: as vgxTextureInit, no padding. */
	CHECK(vgxTextureInitMips(&t, 100, 52, RGBA8, VGX_TEX_LINEAR, VGX_MEM_RAM, 1) == 0);
	CHECK(t.mipCount == 1 && g.allocSize == 104 * 52 * 4);
	vgxTextureFree(&t);
	CHECK(init(&t, 100, 52, RGBA8, VGX_TEX_LINEAR) == 0 && t.mipCount == 1);
	CHECK(g.texMips == 0 && g.allocSize == 104 * 52 * 4 && !t.gxm.generic.mip_filter);
	CHECK(vgxTextureUploadLevel(&t, 1, &t, 0) < 0);
	vgxTextureFree(&t);
	CHECK(vgxTextureInitMips(&t, 64, 16, RGBA8, VGX_TEX_LINEAR, VGX_MEM_RAM, 8) == -1);
	CHECK(vgxTextureInitMips(&t, 100, 52, RGBA8, VGX_TEX_SWIZZLED, VGX_MEM_RAM, 0) == -1);
}

/* Upload every level with texel (or block) (x, y) numbered l, y, x, 0 and
 * check slot `at` of memory, counted in texels or blocks, for each. */
typedef struct { unsigned int at; uint8_t l, y, x; } Place;

static void check_places(unsigned int w, unsigned int h, SceGxmTextureFormat f, vgxTexLayout l,
                         unsigned int extra, const Place *p, int n)
{
	static uint8_t src[256 * 128 * 4];
	vgxTexture t;
	CHECK(vgxTextureInitMips(&t, w, h, f, l, VGX_MEM_RAM, 0) == 0);
	if (!t.data)
		return;
	memset(t.data, 0xEE, g.allocSize);
	for (unsigned int lv = 0; lv < t.mipCount; lv++) {
		unsigned int lw = w >> lv ? w >> lv : 1, lh = h >> lv ? h >> lv : 1;
		unsigned int bw = (lw + t.blockW - 1) / t.blockW, bh = (lh + t.blockH - 1) / t.blockH;
		unsigned int pitch = (bw + extra) * t.blockBytes;
		for (unsigned int y = 0; y < bh; y++)
			for (unsigned int x = 0; x < bw; x++) {
				uint8_t *q = src + y * pitch + x * t.blockBytes;
				memset(q, 0, t.blockBytes);
				q[0] = (uint8_t)lv; q[1] = (uint8_t)y; q[2] = (uint8_t)x;
			}
		CHECK(vgxTextureUploadLevel(&t, lv, src, extra ? pitch : 0) == 0);
	}
	for (int i = 0; i < n; i++) {
		const uint8_t *q = (const uint8_t *)t.data + (size_t)p[i].at * t.blockBytes;
		if (q[0] != p[i].l || q[1] != p[i].y || q[2] != p[i].x) {
			printf("FAIL %ux%u slot %u: level %u (%u,%u), want level %u (%u,%u)\n", w, h, p[i].at,
				q[0], q[2], q[1], p[i].l, p[i].x, p[i].y);
			g_fail++;
		}
	}
	CHECK(vgxTextureUploadLevel(&t, t.mipCount, src, 0) == -1);
	vgxTextureFree(&t);
}

/* Places read off the Vita by the mip probe before hardware run 39. */
static void test_mip_places(void)
{
	static const Place swz[] = { { 1, 0, 1, 0 }, { 1024, 1, 0, 0 }, { 1025, 1, 1, 0 }, { 1026, 1, 0, 1 },
		{ 1088, 1, 0, 8 }, { 1360, 4, 0, 0 }, { 1361, 4, 0, 1 }, { 1364, 5, 0, 0 }, { 1366, 6, 0, 0 } };
	check_places(64, 16, RGBA8, VGX_TEX_SWIZZLED, 0, swz, 9);
	check_places(64, 16, RGBA8, VGX_TEX_SWIZZLED, 5, swz, 9);
	/* Rows as long as the level's own width needs, levels where the
	 * powers of two put them. */
	static const Place lin[] = { { 104, 0, 1, 0 }, { 8192, 1, 0, 0 }, { 8248, 1, 1, 0 }, { 10240, 2, 0, 0 },
		{ 10272, 2, 1, 0 }, { 10752, 3, 0, 0 }, { 10768, 3, 1, 0 }, { 10880, 4, 0, 0 }, { 10888, 4, 1, 0 },
		{ 10912, 5, 0, 0 }, { 10915, 0xEE, 0xEE, 0xEE }, { 10928, 6, 0, 0 } };
	check_places(100, 52, RGBA8, VGX_TEX_LINEAR, 0, lin, 12);
	check_places(100, 52, RGBA8, VGX_TEX_LINEAR, 3, lin, 12);
	static const Place dxt[] = { { 256, 1, 0, 0 }, { 257, 1, 1, 0 }, { 258, 1, 0, 1 }, { 320, 2, 0, 0 },
		{ 336, 3, 0, 0 }, { 337, 3, 0, 1 }, { 340, 4, 0, 0 }, { 341, 5, 0, 0 } };
	check_places(60, 36, DXT1, VGX_TEX_SWIZZLED, 0, dxt, 8);
	static const Place thin[] = { { 128, 1, 0, 0 }, { 129, 1, 1, 0 }, { 136, 1, 8, 0 }, { 160, 2, 0, 0 } };
	check_places(9, 70, DXT1, VGX_TEX_SWIZZLED, 0, thin, 4);
}

static void generate(SceGxmTextureFormat f, vgxTexLayout l, unsigned int w, unsigned int h,
                     const void *px, unsigned int at, const void *want, size_t n)
{
	vgxTexture t;
	CHECK(vgxTextureInitMips(&t, w, h, f, l, VGX_MEM_RAM, 0) == 0);
	if (!t.data)
		return;
	CHECK(vgxTextureUpload(&t, px, 0) == 0);
	CHECK(vgxTextureGenerateMips(&t) == 0);
	CHECK(memcmp((const uint8_t *)t.data + at, want, n) == 0);
	vgxTextureFree(&t);
}

static void test_generate(void)
{
	/* 2x2: the average of the four, each channel rounded to nearest. */
	static const uint8_t rgba[16] = { 0, 10, 255, 1, 4, 20, 255, 1, 8, 30, 255, 0, 12, 41, 255, 0 };
	static const uint8_t avg[4] = { 6, 25, 255, 1 };
	generate(RGBA8, VGX_TEX_SWIZZLED, 2, 2, rgba, 16, avg, 4);
	/* 4x1 stays one row: pairs, then the pair of those. */
	static const uint8_t row[4] = { 10, 20, 30, 50 }, half[3] = { 15, 40, 28 };
	generate(SCE_GXM_TEXTURE_FORMAT_U8_R111, VGX_TEX_SWIZZLED, 4, 1, row, 4, half, 3);
	/* Packed channels don't spill into each other. */
	static const uint16_t p565[4] = { 0xF800, 0xF800, 0x07E0, 0x001F }, a565[1] = { 0x8208 };
	generate(SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB, VGX_TEX_SWIZZLED, 2, 2, p565, 8, a565, 2);
	static const uint16_t p4[4] = { 0xF000, 0xF00F, 0x0F0F, 0x0000 }, a4[1] = { 0x8408 };
	generate(SCE_GXM_TEXTURE_FORMAT_U4U4U4U4_ABGR, VGX_TEX_SWIZZLED, 2, 2, p4, 8, a4, 2);
	static const uint16_t p1[4] = { 0x8000, 0xFC00, 0x001F, 0x001F }, a1[1] = { 0xA010 };
	generate(SCE_GXM_TEXTURE_FORMAT_U1U5U5U5_ABGR, VGX_TEX_SWIZZLED, 2, 2, p1, 8, a1, 2);
	/* Linear, 6x2: level 1 is 3x1, after 8x2 padded texels. */
	static const uint8_t wide[24] = { 1,0, 1,0, 5,0, 5,0, 9,0, 9,0, 3,0, 3,0, 7,0, 7,0, 11,0, 11,0 };
	static const uint8_t wideHalf[6] = { 2, 0, 6, 0, 10, 0 };
	generate(SCE_GXM_TEXTURE_FORMAT_U8U8_GRGR, VGX_TEX_LINEAR, 6, 2, wide, 32, wideHalf, 6);

	vgxTexture t;
	CHECK(vgxTextureInitMips(&t, 8, 8, DXT1, VGX_TEX_SWIZZLED, VGX_MEM_RAM, 0) == 0);
	CHECK(vgxTextureGenerateMips(&t) == -1);
	vgxTextureFree(&t);
	CHECK(vgxTextureInitMips(&t, 8, 8, SCE_GXM_TEXTURE_FORMAT_F32_R, VGX_TEX_SWIZZLED, VGX_MEM_RAM, 0) == 0);
	CHECK(vgxTextureGenerateMips(&t) == -1);
	vgxTextureFree(&t);
}

static void test_lod(void)
{
	vgxTexture t;
	CHECK(vgxTextureInitMips(&t, 8, 8, RGBA8, VGX_TEX_SWIZZLED, VGX_MEM_RAM, 0) == 0);
	CHECK(t.gxm.generic.mip_filter == 1);
	static const struct { float bias; unsigned int field; } k[] = {
		{ 0, 31 }, { 1, 39 }, { -1, 23 }, { 0.125f, 32 }, { -0.35f, 28 }, { 4, 63 }, { 9, 63 }, { -3.875f, 0 }, { -50, 0 },
	};
	for (int i = 0; i < 9; i++) {
		CHECK(vgxTextureSetLod(&t, SCE_GXM_TEXTURE_MIP_FILTER_DISABLED, k[i].bias) == 0);
		CHECK(t.gxm.generic.lod_bias == k[i].field);
	}
	CHECK(t.gxm.generic.mip_filter == 0);
	CHECK(vgxTextureSetLod(&t, SCE_GXM_TEXTURE_MIP_FILTER_ENABLED, 0) == 0 && t.gxm.generic.mip_filter == 1);
	vgxTextureFree(&t);
	CHECK(vgxTextureSetLod(&t, SCE_GXM_TEXTURE_MIP_FILTER_ENABLED, 0) < 0);
}

#define P4 SCE_GXM_TEXTURE_FORMAT_P4_ABGR
#define P8 SCE_GXM_TEXTURE_FORMAT_P8_ABGR

static unsigned int nibble(const vgxTexture *t, unsigned int i)
{
	return ((const uint8_t *)t->data)[i / 2] >> (i & 1) * 4 & 15;
}

static void test_palette_texels(void)
{
	vgxTexture t;
	/* 6x3 texels numbered from the top left, two per byte, low bits first. */
	static const uint8_t src[9] = { 0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE, 0x10 };
	CHECK(init(&t, 6, 3, P4, VGX_TEX_LINEAR) == 0);
	CHECK(t.bytesPerTexel == 0 && t.blockW == 2 && t.blockH == 1 && t.blockBytes == 1);
	CHECK(t.stride == 4 && t.paletteSize == 16);  /* rows of 8 texels */
	CHECK(vgxTextureUpload(&t, src, 0) == 0);
	for (unsigned int i = 0; i < 18; i++)
		CHECK(nibble(&t, i / 6 * 8 + i % 6) == (i & 15));
	vgxTextureFree(&t);

	/* 5 wide: the last texel has a byte of its own. */
	static const uint8_t odd[6] = { 0x10, 0x32, 0xF4, 0x65, 0x87, 0xF9 };
	CHECK(init(&t, 5, 2, P4, VGX_TEX_LINEAR) == 0);
	CHECK(vgxTextureUpload(&t, odd, 0) == 0);
	for (unsigned int i = 0; i < 10; i++)
		CHECK(nibble(&t, i / 5 * 8 + i % 5) == i);
	vgxTextureFree(&t);

	/* Swizzled 4x4: Morton order, y in bit 0, with and without a gap
	 * between the source's rows. */
	static const uint8_t sq[8] = { 0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE };
	static const uint8_t gap[12] = { 0x10, 0x32, 0, 0x54, 0x76, 0, 0x98, 0xBA, 0, 0xDC, 0xFE, 0 };
	static const uint8_t order[16] = { 0, 4, 1, 5, 8, 12, 9, 13, 2, 6, 3, 7, 10, 14, 11, 15 };
	for (int k = 0; k < 2; k++) {
		CHECK(init(&t, 4, 4, P4, VGX_TEX_SWIZZLED) == 0);
		CHECK(vgxTextureUpload(&t, k ? gap : sq, k ? 3 : 0) == 0);
		for (unsigned int i = 0; i < 16; i++)
			CHECK(nibble(&t, i) == order[i]);
		vgxTextureFree(&t);
	}

	/* P8 is like any other format of one byte per texel. */
	CHECK(init(&t, 6, 3, P8, VGX_TEX_LINEAR) == 0);
	CHECK(t.bytesPerTexel == 1 && t.blockW == 1 && t.stride == 8 && t.paletteSize == 256);
	vgxTextureFree(&t);
	CHECK(init(&t, 100, 52, P4, VGX_TEX_SWIZZLED) == -1);

	/* Upload makes every level, into memory that is just large enough
	 * (ASan watches): 1x4, 1x2 and 1x1 texels are 2, 1 and 1 bytes. */
	static const uint8_t column[4] = { 1, 2, 3, 4 };
	CHECK(vgxTextureInitMips(&t, 1, 4, P4, VGX_TEX_SWIZZLED, VGX_MEM_RAM, 0) == 0 && t.mipCount == 3);
	for (unsigned int l = 0; l < 3; l++)
		CHECK(vgxTextureUploadLevel(&t, l, column, 0) == 0);
	static const uint8_t want[4] = { 0x21, 0x43, 0x21, 0x01 };
	CHECK(memcmp(t.data, want, 4) == 0);
	vgxTextureFree(&t);
}

static void test_palettes(void)
{
	static uint32_t c[300];
	static _Alignas(64) uint32_t other[16];
	vgxTexture t;
	for (unsigned int i = 0; i < 300; i++)
		c[i] = i * 0x01020304u + 1;
	CHECK(init(&t, 8, 8, P8, VGX_TEX_SWIZZLED) == 0);
	CHECK(t.palette && t.palette[0] == 0 && t.palette[255] == 0 && g.palette == t.palette);
	CHECK(vgxTextureUploadPalette(&t, 0, c, 256) == 0 && memcmp(t.palette, c, 1024) == 0);
	CHECK(vgxTextureUploadPalette(&t, 250, c, 6) == 0);
	CHECK(t.palette[249] == c[249] && t.palette[250] == c[0] && t.palette[255] == c[5]);
	CHECK(vgxTextureUploadPalette(&t, 250, c, 7) == -1);
	CHECK(vgxTextureUploadPalette(&t, 257, c, 0) == -1);
	CHECK(vgxTextureUploadPalette(&t, 4, c, 0xFFFFFFFFu) == -1);
	CHECK(vgxTextureUploadPalette(&t, 0, NULL, 1) == -1);
	CHECK(vgxTextureUsePalette(&t, other) == 0 && g.palette == other);
	CHECK(vgxTextureUsePalette(&t, other + 1) < 0 && g.palette == other);
	CHECK(vgxTextureUsePalette(&t, NULL) == 0 && g.palette == t.palette);
	vgxTextureFree(&t);
	CHECK(t.palette == NULL && t.paletteSize == 0);

	CHECK(init(&t, 8, 8, RGBA8, VGX_TEX_SWIZZLED) == 0 && !t.palette && !t.paletteSize);
	CHECK(vgxTextureUploadPalette(&t, 0, c, 1) == -1 && vgxTextureUsePalette(&t, other) == -1);
	vgxTextureFree(&t);
	CHECK(vgxTextureInitMips(&t, 8, 8, P8, VGX_TEX_SWIZZLED, VGX_MEM_RAM, 0) == 0);
	CHECK(t.mipCount == 4 && vgxTextureGenerateMips(&t) == -1);
	vgxTextureFree(&t);
}

int main(void)
{
	CHECK(vgxi_DrawInit() == 0);
	test_block_fields();
	test_sizes();
	test_refused();
	test_block_order();
	test_color_order();
	test_mip_sizes();
	test_mip_places();
	test_generate();
	test_lod();
	test_palette_texels();
	test_palettes();
	vgxi_DrawFini();
	if (g_fail) {
		printf("%d checks failed\n", g_fail);
		return 1;
	}
	printf("texture test: all checks passed\n");
	return 0;
}
