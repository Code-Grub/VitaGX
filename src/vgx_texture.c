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
	case SCE_GXM_TEXTURE_BASE_FORMAT_P8:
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
		return 0; /* compressed (see block_bytes), P4, YUV */
	}
}

/* Colors in the palette of a palette format, else 0. */
static unsigned int palette_size(SceGxmTextureFormat format)
{
	switch ((unsigned int)format & BASE_FORMAT_MASK) {
	case SCE_GXM_TEXTURE_BASE_FORMAT_P4:
		return 16;
	case SCE_GXM_TEXTURE_BASE_FORMAT_P8:
		return 256;
	default:
		return 0;
	}
}

/* Two texels per byte. */
static int is_p4(const vgxTexture *tex)
{
	return tex->paletteSize == 16;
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

static unsigned int max1(unsigned int v)
{
	return v ? v : 1;
}

/* Texels across or down a level. */
static unsigned int level_dim(unsigned int dim, unsigned int level)
{
	return max1(dim >> level);
}

static unsigned int blocks(unsigned int texels, unsigned int blockDim)
{
	return (texels + blockDim - 1) / blockDim;
}

/* Bytes per row of a level of a linear texture. */
static unsigned int level_stride(const vgxTexture *tex, unsigned int level)
{
	return VGX_ALIGN(level_dim(tex->width, level), 8) / tex->blockW * tex->blockBytes;
}

/* Memory a level takes. Each level has room for half the one before,
 * starting from the texture's sizes rounded up to powers of two (measured
 * on hardware, as are the places within a level: see upload_level). */
static size_t level_size(const vgxTexture *tex, unsigned int level)
{
	if (tex->layout == VGX_TEX_LINEAR && tex->mipCount == 1)
		return (size_t)tex->stride * tex->height;
	unsigned int w = level_dim(next_pow2(tex->width), level);
	unsigned int h = level_dim(next_pow2(tex->height), level);
	if (tex->layout == VGX_TEX_LINEAR)
		w = VGX_ALIGN(w, 8);
	/* A swizzled P4 byte holds two texels one above the other. */
	if (is_p4(tex))
		return ((size_t)w * h + 1) / 2;
	return (size_t)blocks(w, tex->blockW) * blocks(h, tex->blockH) * tex->blockBytes;
}

static uint8_t *level_data(const vgxTexture *tex, unsigned int level)
{
	uint8_t *p = (uint8_t *)tex->data;
	for (unsigned int i = 0; i < level; i++)
		p += level_size(tex, i);
	return p;
}

int vgxTextureInit(vgxTexture *tex, unsigned int width, unsigned int height,
                   SceGxmTextureFormat format, vgxTexLayout layout, vgxMemType mem)
{
	return vgxTextureInitMips(tex, width, height, format, layout, mem, 1);
}

int vgxTextureInitMips(vgxTexture *tex, unsigned int width, unsigned int height,
                       SceGxmTextureFormat format, vgxTexLayout layout, vgxMemType mem,
                       unsigned int mipCount)
{
	if (!tex || width == 0 || height == 0 || width > 4096 || height > 4096)
		return -1;
	memset(tex, 0, sizeof(*tex));

	unsigned int bpt = bytes_per_texel(format);
	unsigned int bb = bpt ? 0 : block_bytes(format);
	unsigned int colors = palette_size(format);
	int pow2 = is_pow2(width) && is_pow2(height);
	if (!bpt && !bb && !colors)
		return -1;
	/* GXM refuses linear DXT textures (SCE_GXM_ERROR_UNSUPPORTED). */
	if (bb ? layout != VGX_TEX_SWIZZLED : (layout == VGX_TEX_SWIZZLED && !pow2))
		return -1;
	unsigned int most = 1;
	while ((width | height) >> most)
		most++;
	if (mipCount > most)
		return -1;

	tex->width = width;
	tex->height = height;
	tex->blockW = tex->blockH = bb ? 4 : 1;
	tex->blockBytes = bb ? bb : bpt;
	if (colors == 16) {
		tex->blockW = 2;
		tex->blockBytes = 1;
	}
	tex->paletteSize = colors;
	tex->bytesPerTexel = bpt;
	tex->format = format;
	tex->layout = layout;
	tex->mipCount = mipCount ? mipCount : most;
	if (layout == VGX_TEX_LINEAR)
		tex->stride = level_stride(tex, 0);

	size_t size = 0;
	for (unsigned int i = 0; i < tex->mipCount; i++)
		size += level_size(tex, i);

	tex->data = vgxAlloc(mem, size);
	/* vgxAlloc's 64 byte alignment is SCE_GXM_PALETTE_ALIGNMENT. */
	if (colors)
		tex->palette = vgxAlloc(mem, colors * sizeof(uint32_t));
	if (!tex->data || (colors && !tex->palette)) {
		vgxFree(tex->data);
		vgxFree(tex->palette);
		memset(tex, 0, sizeof(*tex));
		return SCE_GXM_ERROR_OUT_OF_MEMORY;
	}
	memset(tex->data, 0, size);

	unsigned int mips = tex->mipCount > 1 ? tex->mipCount : 0;
	int err = layout == VGX_TEX_LINEAR
		? sceGxmTextureInitLinear(&tex->gxm, tex->data, format, width, height, mips)
		: pow2
		? sceGxmTextureInitSwizzled(&tex->gxm, tex->data, format, width, height, mips)
		: sceGxmTextureInitSwizzledArbitrary(&tex->gxm, tex->data, format, width, height, mips);
	if (err >= 0 && colors)
		err = sceGxmTextureSetPalette(&tex->gxm, tex->palette);
	if (err < 0) {
		vgxFree(tex->data);
		vgxFree(tex->palette);
		memset(tex, 0, sizeof(*tex));
		return err;
	}

	vgxTextureSetFilter(tex, SCE_GXM_TEXTURE_FILTER_POINT, SCE_GXM_TEXTURE_FILTER_POINT);
	vgxTextureSetWrap(tex, SCE_GXM_TEXTURE_ADDR_CLAMP, SCE_GXM_TEXTURE_ADDR_CLAMP);
	if (mips)
		vgxTextureSetLod(tex, SCE_GXM_TEXTURE_MIP_FILTER_ENABLED, 0.0f);
	return 0;
}

void vgxTextureFree(vgxTexture *tex)
{
	if (!tex)
		return;
	vgxi_TextureForget(tex);
	vgxFree(tex->data);
	vgxFree(tex->palette);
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

int vgxTextureUploadLevel(vgxTexture *tex, unsigned int level,
                          const void *texels, unsigned int pitch)
{
	if (!tex || !tex->data || !texels || level >= tex->mipCount)
		return -1;

	const uint8_t *src = (const uint8_t *)texels;
	uint8_t *dst = level_data(tex, level);
	unsigned int w = blocks(level_dim(tex->width, level), tex->blockW);
	unsigned int h = blocks(level_dim(tex->height, level), tex->blockH);
	unsigned int bytes = tex->blockBytes;
	if (pitch == 0)
		pitch = w * bytes;

	if (tex->layout == VGX_TEX_LINEAR) {
		unsigned int stride = level_stride(tex, level);
		for (unsigned int y = 0; y < h; y++)
			memcpy(dst + (size_t)y * stride, src + (size_t)y * pitch, w * bytes);
		return 0;
	}

	if (is_p4(tex)) {
		unsigned int tw = level_dim(tex->width, level);
		for (unsigned int y = 0; y < h; y++)
			for (unsigned int x = 0; x < tw; x++) {
				unsigned int v = src[(size_t)y * pitch + x / 2] >> (x & 1) * 4 & 15;
				size_t i = swizzle_index(x, y, tw, h);
				uint8_t *p = dst + i / 2;
				*p = i & 1 ? (uint8_t)((*p & 0x0F) | v << 4) : (uint8_t)((*p & 0xF0) | v);
			}
		return 0;
	}

	/* Swizzled: texels, or DXT blocks, laid out inside the next powers of
	 * two of the level's own size. */
	unsigned int across = next_pow2(w), down = next_pow2(h);
	int fix = !tex->bytesPerTexel && bytes == 16;
	uint8_t block[16];
	for (unsigned int y = 0; y < h; y++) {
		const uint8_t *row = src + (size_t)y * pitch;
		for (unsigned int x = 0; x < w; x++) {
			memcpy(block, row + (size_t)x * bytes, bytes);
			if (fix)
				fix_color_order(block + 8);
			memcpy(dst + swizzle_index(x, y, across, down) * bytes, block, bytes);
		}
	}
	return 0;
}

int vgxTextureUpload(vgxTexture *tex, const void *texels, unsigned int pitch)
{
	return vgxTextureUploadLevel(tex, 0, texels, pitch);
}

int vgxTextureUploadPalette(vgxTexture *tex, unsigned int first,
                            const uint32_t *colors, unsigned int count)
{
	if (!tex || !tex->palette || !colors || first > tex->paletteSize ||
	    count > tex->paletteSize - first)
		return -1;
	memcpy(tex->palette + first, colors, count * sizeof(uint32_t));
	return 0;
}

int vgxTextureUsePalette(vgxTexture *tex, const void *palette)
{
	if (!tex || !tex->palette)
		return -1;
	if ((uintptr_t)palette % SCE_GXM_PALETTE_ALIGNMENT)
		return SCE_GXM_ERROR_INVALID_ALIGNMENT;
	/* Waiting draws keep the palette they were made with. */
	vgxi_FlushPending();
	return sceGxmTextureSetPalette(&tex->gxm, palette ? palette : tex->palette);
}

/* Bits per channel, lowest first, of the formats vgxTextureGenerateMips
 * can average. Returns the number of channels, 0 for any other format. */
static int channel_bits(SceGxmTextureFormat format, unsigned char bits[4])
{
	static const struct { unsigned int base; int n; unsigned char bits[4]; } k[] = {
		{ SCE_GXM_TEXTURE_BASE_FORMAT_U8, 1, { 8 } },
		{ SCE_GXM_TEXTURE_BASE_FORMAT_U8U8, 2, { 8, 8 } },
		{ SCE_GXM_TEXTURE_BASE_FORMAT_U8U8U8U8, 4, { 8, 8, 8, 8 } },
		{ SCE_GXM_TEXTURE_BASE_FORMAT_U5U6U5, 3, { 5, 6, 5 } },
		{ SCE_GXM_TEXTURE_BASE_FORMAT_U4U4U4U4, 4, { 4, 4, 4, 4 } },
		{ SCE_GXM_TEXTURE_BASE_FORMAT_U1U5U5U5, 4, { 5, 5, 5, 1 } },
	};
	for (unsigned int i = 0; i < sizeof(k) / sizeof(k[0]); i++)
		if (((unsigned int)format & BASE_FORMAT_MASK) == k[i].base) {
			memcpy(bits, k[i].bits, 4);
			return k[i].n;
		}
	return 0;
}

/* Where texel (x, y) of an uncompressed level is, w and h its size. */
static size_t texel_offset(const vgxTexture *tex, unsigned int x, unsigned int y,
                           unsigned int w, unsigned int h, unsigned int stride)
{
	return tex->layout == VGX_TEX_LINEAR
		? (size_t)y * stride + (size_t)x * tex->bytesPerTexel
		: swizzle_index(x, y, w, h) * tex->bytesPerTexel;
}

int vgxTextureGenerateMips(vgxTexture *tex)
{
	unsigned char bits[4];
	if (!tex || !tex->data)
		return -1;
	int channels = channel_bits(tex->format, bits);
	if (!channels)
		return -1;

	unsigned int bpt = tex->bytesPerTexel;
	for (unsigned int level = 1; level < tex->mipCount; level++) {
		const uint8_t *src = level_data(tex, level - 1);
		uint8_t *dst = level_data(tex, level);
		unsigned int sw = level_dim(tex->width, level - 1), sh = level_dim(tex->height, level - 1);
		unsigned int w = level_dim(tex->width, level), h = level_dim(tex->height, level);
		unsigned int sstride = level_stride(tex, level - 1), stride = level_stride(tex, level);

		for (unsigned int y = 0; y < h; y++)
			for (unsigned int x = 0; x < w; x++) {
				uint32_t t[4] = { 0 }, out = 0;
				for (unsigned int k = 0; k < 4; k++) {
					unsigned int sx = x * 2 + (k & 1), sy = y * 2 + (k >> 1);
					/* A side of 1 stays 1: use its texel twice. */
					sx = sx < sw ? sx : sw - 1;
					sy = sy < sh ? sy : sh - 1;
					memcpy(&t[k], src + texel_offset(tex, sx, sy, sw, sh, sstride), bpt);
				}
				unsigned int shift = 0;
				for (int c = 0; c < channels; c++) {
					uint32_t mask = (1u << bits[c]) - 1, sum = 2;
					for (int k = 0; k < 4; k++)
						sum += t[k] >> shift & mask;
					out |= (sum >> 2) << shift;
					shift += bits[c];
				}
				memcpy(dst + texel_offset(tex, x, y, w, h, stride), &out, bpt);
			}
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

int vgxTextureSetLod(vgxTexture *tex, SceGxmTextureMipFilter filter, float bias)
{
	if (!tex || !tex->data)
		return -1;
	vgxi_FlushPending();

	/* GXM's bias is in steps of 1/8 of a level, with 31 for none. */
	float b = bias * 8.0f + 31.0f;
	int err = sceGxmTextureSetLodBias(&tex->gxm, b <= 0.0f ? 0 : b >= 63.0f ? 63 : (unsigned int)(b + 0.5f));
	if (err < 0)
		return err;
	return sceGxmTextureSetMipFilter(&tex->gxm, filter);
}

void vgxTextureSetWrap(vgxTexture *tex, SceGxmTextureAddrMode u, SceGxmTextureAddrMode v)
{
	if (!tex || !tex->data)
		return;
	vgxi_FlushPending();
	sceGxmTextureSetUAddrMode(&tex->gxm, u);
	sceGxmTextureSetVAddrMode(&tex->gxm, v);
}
