/*
 * Stand-in kernel memory blocks and GXM memory mapping (see memblocks.h).
 * Like the kernel's: sizes in steps of 4 KiB (RAM) or 256 KiB (CDRAM),
 * filled with zeros. Only what vgx_mem.c relies on is modelled.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/gxm.h>
#include "memblocks.h"

MemBlocks memblocks = { .limit = { 256u << 20, 112u << 20 } };

#define MAX_BLOCKS 2048
static struct { uint8_t *raw, *base; size_t size; int vram, mapped; } b[MAX_BLOCKS];

SceUID sceKernelAllocMemBlock(const char *name, SceKernelMemBlockType type, SceSize size, SceKernelAllocMemBlockOpt *opt)
{
	(void)name; (void)opt;
	int v = type == SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW;
	size_t step = v ? 256 * 1024 : 4096;
	if (!size || size % step) {
		memblocks.errors++;
		return -1;
	}
	if (size > memblocks.limit[v] || memblocks.used[v] > memblocks.limit[v] - size)
		return -1;
	for (int i = 0; i < MAX_BLOCKS; i++)
		if (!b[i].raw) {
			b[i].raw = calloc(1, size + step);
			if (!b[i].raw)
				return -1;
			b[i].base = b[i].raw + (step - (uintptr_t)b[i].raw % step);
			b[i].size = size;
			b[i].vram = v;
			b[i].mapped = 0;
			memblocks.used[v] += size;
			memblocks.blocks[v]++;
			return i + 1;
		}
	return -1;
}

int sceKernelGetMemBlockBase(SceUID uid, void **base)
{
	*base = b[uid - 1].base;
	return 0;
}

int sceKernelFreeMemBlock(SceUID uid)
{
	int i = uid - 1;
	if (i < 0 || i >= MAX_BLOCKS || !b[i].raw || b[i].mapped) {
		memblocks.errors++;
		return -1;
	}
	memblocks.used[b[i].vram] -= b[i].size;
	memblocks.blocks[b[i].vram]--;
	free(b[i].raw);
	memset(&b[i], 0, sizeof(b[i]));
	return 0;
}

static int find(const void *base)
{
	for (int i = 0; i < MAX_BLOCKS; i++)
		if (b[i].raw && b[i].base == base)
			return i;
	memblocks.errors++;
	return -1;
}

static int map(void *base, SceSize size)
{
	int i = find(base);
	if (i < 0 || b[i].mapped || size != b[i].size || memblocks.failMap)
		return -1;
	b[i].mapped = 1;
	memblocks.mapped++;
	return 0;
}

static int unmap(void *base)
{
	int i = find(base);
	if (i < 0 || !b[i].mapped)
		return -1;
	b[i].mapped = 0;
	memblocks.mapped--;
	return 0;
}

int memblocks_mapped(const void *p, size_t size)
{
	const uint8_t *q = p;
	for (int i = 0; i < MAX_BLOCKS; i++)
		if (b[i].raw && b[i].mapped && q >= b[i].base && q + size <= b[i].base + b[i].size)
			return 1;
	return 0;
}

void memblocks_unmap_all(void)
{
	for (int i = 0; i < MAX_BLOCKS; i++)
		b[i].mapped = 0;
	memblocks.mapped = 0;
}

int sceGxmMapMemory(void *base, SceSize size, SceGxmMemoryAttribFlags attr) { (void)attr; return map(base, size); }
int sceGxmUnmapMemory(void *base) { return unmap(base); }
int sceGxmMapVertexUsseMemory(void *base, SceSize size, unsigned int *offset) { *offset = 0; return map(base, size); }
int sceGxmUnmapVertexUsseMemory(void *base) { return unmap(base); }
int sceGxmMapFragmentUsseMemory(void *base, SceSize size, unsigned int *offset) { *offset = 0; return map(base, size); }
int sceGxmUnmapFragmentUsseMemory(void *base) { return unmap(base); }
