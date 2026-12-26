/*
 * Stand-in kernel memory blocks and GXM memory mapping for the host tests.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#ifndef VGX_HOST_MEMBLOCKS_H
#define VGX_HOST_MEMBLOCKS_H

#include <stddef.h>

typedef struct {
	size_t limit[2];              /* bytes the RAM and VRAM pools have */
	size_t used[2];
	unsigned int blocks[2];       /* live blocks */
	unsigned int mapped;          /* blocks mapped for the GPU now */
	unsigned int errors;          /* wrong sizes, double frees, ... */
	int failMap;                  /* make sceGxmMapMemory fail */
} MemBlocks;

extern MemBlocks memblocks;

/* The block p lies in is mapped for the GPU, up to p + size. */
int memblocks_mapped(const void *p, size_t size);
/* sceGxmTerminate: every mapping is gone, the blocks stay. */
void memblocks_unmap_all(void);

#endif
