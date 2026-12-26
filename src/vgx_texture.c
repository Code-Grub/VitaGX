/*
 * vgx textures.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <string.h>
#include "vgx_internal.h"

#define BASE_FORMAT_MASK 0x9F000000u

static unsigned int bytes_per_texel(SceGxmTextureFormat format)
{
	switch ((unsigned int)format & BASE_FORMAT_MASK) {
	case SCE_GXM_TEXTURE_BASE_FORMAT_U8:
	case SCE_GXM_TEXTURE_BASE_FORMAT_S8:
		return 1;
	case SCE_GXM_TEXTURE_BASE_FORMAT_U4U4U4U4:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U8U3U3U2:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U1U5U5U5:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U5U6U5:
	case SCE_GXM_TEXTURE_BASE_FORMAT_S5S5U6:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U8U8:
	case SCE_GXM_TEXTURE_BASE_FORMAT_S8S8:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U16:
	case SCE_GXM_TEXTURE_BASE_FORMAT_S16:
	case SCE_GXM_TEXTURE_BASE_FORMAT_F16:
		return 2;
	case SCE_GXM_TEXTURE_BASE_FORMAT_U8U8U8U8:
	case SCE_GXM_TEXTURE_BASE_FORMAT_S8S8S8S8:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U2U10U10U10:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U16U16:
	case SCE_GXM_TEXTURE_BASE_FORMAT_S16S16:
	case SCE_GXM_TEXTURE_BASE_FORMAT_F16F16:
	case SCE_GXM_TEXTURE_BASE_FORMAT_F32:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U32:
	case SCE_GXM_TEXTURE_BASE_FORMAT_S32:
		return 4;
	case SCE_GXM_TEXTURE_BASE_FORMAT_F16F16F16F16:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U16U16U16U16:
	case SCE_GXM_TEXTURE_BASE_FORMAT_S16S16S16S16:
	case SCE_GXM_TEXTURE_BASE_FORMAT_F32F32:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U32U32:
		return 8;
	default:
		return 0; /* compressed (see block_bytes), palettes, YUV */
	}
}

/* Bytes per 4x4 block of the compressed formats vgx handles, else 0. */
static unsigned int block_bytes(SceGxmTextureFormat format)
{
	switch ((unsigned int)format & BASE_FORMAT_MASK) {
	case SCE_GXM_TEXTURE_BASE_FORMAT_UBC1: /* DXT1 */
		return 8;
	case SCE_GXM_TEXTURE_BASE_FORMAT_UBC2: /* DXT3 */
	case SCE_GXM_TEXTURE_BASE_FORMAT_UBC3: /* DXT5 */
		return 16;
	default:
		return 0;
	}
}

static int is_pow2(unsigned int v)
{
	return v && !(v & (v - 1));
}

/* Texel index in a swizzled texture of power-of-two size w x h: the low bits
 * of x and y interleave, y in bit 0 (hardware run 2: 0 of 64 texels wrong
 * this way, 56 of 64 with x in bit 0), up to the smaller dimension; the
 * larger dimension's remaining bits go on top, so a non-square texture is a
 * row or column of square Morton blocks (run 3 checks this). */
static size_t swizzle_index(unsigned int x, unsigned int y,
                            unsigned int w, unsigned int h)
{
	unsigned int minDim = w < h ? w : h;
	size_t idx = 0;
	unsigned int bit = 0;

	for (unsigned int m = 1; m < minDim; m <<= 1) {
		if (y & m)
			idx |= (size_t)1 << bit;
		bit++;
		if (x & m)
			idx |= (size_t)1 << bit;
		bit++;
	}
	unsigned int rest = w > h ? x / minDim : y / minDim;
	return idx | ((size_t)rest << bit);
}

static unsigned int next_pow2(unsigned int v)
{
	unsigned int p = 1;
	while (p < v)
		p <<= 1;
	return p;
}

/* Blocks across and down a compressed texture's memory. Sizes that aren't
 * powers of two are laid out inside the next ones that are (measured on
 * hardware, as is the blocks' order: swizzle_index, on blocks). */
static void block_grid(const vgxTexture *tex, unsigned int *across, unsigned int *down)
{
	*across = next_pow2((tex->width + tex->blockW - 1) / tex->blockW);
	*down = next_pow2((tex->height + tex->blockH - 1) / tex->blockH);
}

int vgxTextureInit(vgxTexture *tex, unsigned int width, unsigned int height,
                   SceGxmTextureFormat format, vgxTexLayout layout, vgxMemType mem)
{
	if (!tex || width == 0 || height == 0 || width > 4096 || height > 4096)
		return -1;
	memset(tex, 0, sizeof(*tex));

	unsigned int bpt = bytes_per_texel(format);
	unsigned int bb = bpt ? 0 : block_bytes(format);
	int pow2 = is_pow2(width) && is_pow2(height);
	if (!bpt && !bb)
		return -1;
	/* GXM refuses linear DXT textures (SCE_GXM_ERROR_UNSUPPORTED). */
	if (bb ? layout != VGX_TEX_SWIZZLED : (layout == VGX_TEX_SWIZZLED && !pow2))
		return -1;

	tex->width = width;
	tex->height = height;
	tex->blockW = tex->blockH = bb ? 4 : 1;
	tex->blockBytes = bb ? bb : bpt;

	size_t size;
	if (bb) {
		unsigned int across, down;
		block_grid(tex, &across, &down);
		size = (size_t)across * down * bb;
	} else if (layout == VGX_TEX_LINEAR) {
		tex->stride = VGX_ALIGN(width, 8) * bpt;
		size = (size_t)tex->stride * height;
	} else {
		size = (size_t)width * height * bpt;
	}

	tex->data = vgxAlloc(mem, size);
	if (!tex->data) {
		memset(tex, 0, sizeof(*tex));
		return SCE_GXM_ERROR_OUT_OF_MEMORY;
	}
	memset(tex->data, 0, size);

	int err = layout == VGX_TEX_LINEAR
		? sceGxmTextureInitLinear(&tex->gxm, tex->data, format, width, height, 0)
		: pow2
		? sceGxmTextureInitSwizzled(&tex->gxm, tex->data, format, width, height, 0)
		: sceGxmTextureInitSwizzledArbitrary(&tex->gxm, tex->data, format, width, height, 0);
	if (err < 0) {
		vgxFree(tex->data);
		memset(tex, 0, sizeof(*tex));
		return err;
	}

	tex->bytesPerTexel = bpt;
	tex->format = format;
	tex->layout = layout;

	vgxTextureSetFilter(tex, SCE_GXM_TEXTURE_FILTER_POINT, SCE_GXM_TEXTURE_FILTER_POINT);
	vgxTextureSetWrap(tex, SCE_GXM_TEXTURE_ADDR_CLAMP, SCE_GXM_TEXTURE_ADDR_CLAMP);
	return 0;
}

void vgxTextureFree(vgxTexture *tex)
{
	if (!tex)
		return;
	vgxi_TextureForget(tex);
	vgxFree(tex->data);
	memset(tex, 0, sizeof(*tex));
}

/* A DXT3 or DXT5 block's color half always means four colors, but the GPU
 * reads it as DXT1's three colors and black when color0 <= color1 (measured
 * on hardware). Turn such a block round: swap the colors, and with them
 * indices 0 and 1, 2 and 3. */
static void fix_color_order(uint8_t *c)
{
	unsigned int c0 = c[0] | (unsigned int)c[1] << 8, c1 = c[2] | (unsigned int)c[3] << 8;
	if (c0 > c1)
		return;
	if (c0 == c1) {
		memset(c + 4, 0, 4);
		return;
	}
	c[0] = (uint8_t)c1;
	c[1] = (uint8_t)(c1 >> 8);
	c[2] = (uint8_t)c0;
	c[3] = (uint8_t)(c0 >> 8);
	for (int i = 4; i < 8; i++)
		c[i] ^= 0x55;
}

static void upload_blocks(vgxTexture *tex, const uint8_t *src, unsigned int pitch)
{
	unsigned int bw = (tex->width + tex->blockW - 1) / tex->blockW;
	unsigned int bh = (tex->height + tex->blockH - 1) / tex->blockH;
	unsigned int bytes = tex->blockBytes, across, down;
	uint8_t *dst = (uint8_t *)tex->data;
	uint8_t block[16];

	block_grid(tex, &across, &down);
	if (pitch == 0)
		pitch = bw * bytes;
	for (unsigned int y = 0; y < bh; y++) {
		const uint8_t *row = src + (size_t)y * pitch;
		for (unsigned int x = 0; x < bw; x++) {
			memcpy(block, row + (size_t)x * bytes, bytes);
			if (bytes == 16)
				fix_color_order(block + 8);
			memcpy(dst + swizzle_index(x, y, across, down) * bytes, block, bytes);
		}
	}
}

int vgxTextureUpload(vgxTexture *tex, const void *texels, unsigned int pitch)
{
	if (!tex || !tex->data || !texels)
		return -1;

	const uint8_t *src = (const uint8_t *)texels;
	if (!tex->bytesPerTexel) {
		upload_blocks(tex, src, pitch);
		return 0;
	}
	uint8_t *dst = (uint8_t *)tex->data;
	unsigned int bpt = tex->bytesPerTexel;
	unsigned int rowBytes = tex->width * bpt;
	if (pitch == 0)
		pitch = rowBytes;

	if (tex->layout == VGX_TEX_LINEAR) {
		for (unsigned int y = 0; y < tex->height; y++)
			memcpy(dst + (size_t)y * tex->stride, src + (size_t)y * pitch, rowBytes);
		return 0;
	}

	for (unsigned int y = 0; y < tex->height; y++) {
		const uint8_t *row = src + (size_t)y * pitch;
		for (unsigned int x = 0; x < tex->width; x++)
			memcpy(dst + swizzle_index(x, y, tex->width, tex->height) * bpt,
			       row + (size_t)x * bpt, bpt);
	}
	return 0;
}

int vgxTextureSetFilter(vgxTexture *tex, SceGxmTextureFilter mag, SceGxmTextureFilter min)
{
	if (!tex || !tex->data)
		return -1;
	if (mag != SCE_GXM_TEXTURE_FILTER_POINT && mag != SCE_GXM_TEXTURE_FILTER_LINEAR)
		return SCE_GXM_ERROR_INVALID_VALUE;
	/* Waiting 2D sprites keep the filter they were drawn with. */
	vgxi_FlushPending();

	int err = sceGxmTextureSetMinFilter(&tex->gxm, min);
	if (err < 0)
		return err;

	/* Hardware run 3: sceGxmTextureSetMagFilter returned 0 but left the
	 * mag filter field (control word 0, bits 12-13) unchanged, on linear
	 * and swizzled textures alike, so magnified textures stayed point
	 * sampled. vgx never makes LINEAR_STRIDED textures, so it writes the
	 * field itself, through the SDK's own description of the word. */
	sceGxmTextureSetMagFilter(&tex->gxm, mag);
	tex->gxm.generic.mag_filter = (uint32_t)mag;
	return 0;
}

void vgxTextureSetWrap(vgxTexture *tex, SceGxmTextureAddrMode u, SceGxmTextureAddrMode v)
{
	if (!tex || !tex->data)
		return;
	vgxi_FlushPending();
	sceGxmTextureSetUAddrMode(&tex->gxm, u);
	sceGxmTextureSetVAddrMode(&tex->gxm, v);
}
