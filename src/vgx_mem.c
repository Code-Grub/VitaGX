/*
 * vgx GPU memory.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Kernel memory blocks come in steps of 4 KiB (RAM) or 256 KiB (VRAM), so
 * vgxAlloc hands out parts of shared ones, called chunks here. A chunk is
 * a list of ranges in address order, each in use or free, and the free
 * ones are also on a list of their own. The lists live in ordinary memory:
 * the CPU reads GPU memory slowly.
 *
 * Ring buffers, shader code and the screen's buffers keep blocks of their
 * own.
 */
#include <stdlib.h>
#include <string.h>
#include <psp2/kernel/sysmem.h>
#include "vgx_internal.h"

#define VGX_MAX_ALLOCS 64          /* blocks of their own */

enum { KIND_FREE = 0, KIND_GPU, KIND_VERTEX_USSE, KIND_FRAGMENT_USSE };

typedef struct {
	void *base;
	SceUID uid;
	size_t size;
	int kind;
} vgxAllocEntry;

static vgxAllocEntry s_allocs[VGX_MAX_ALLOCS];

static vgxAllocEntry *find_entry(const void *ptr)
{
	for (int i = 0; i < VGX_MAX_ALLOCS; i++) {
		if (s_allocs[i].kind != KIND_FREE && s_allocs[i].base == ptr)
			return &s_allocs[i];
	}
	return NULL;
}

static vgxAllocEntry *new_entry(void)
{
	for (int i = 0; i < VGX_MAX_ALLOCS; i++) {
		if (s_allocs[i].kind == KIND_FREE)
			return &s_allocs[i];
	}
	return NULL;
}

static SceKernelMemBlockType block_type(vgxMemType type)
{
	return type == VGX_MEM_VRAM ? SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW
	                            : SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
}

/* Steps kernel blocks come in. */
static size_t block_step(vgxMemType type)
{
	return type == VGX_MEM_VRAM ? 256 * 1024 : 4 * 1024;
}

/* Allocate a kernel block and record it. Does not map it for the GPU. */
static vgxAllocEntry *raw_alloc(vgxMemType type, size_t size, const char *name)
{
	if (size == 0)
		return NULL;

	vgxAllocEntry *e = new_entry();
	if (!e)
		return NULL;

	if (size > SIZE_MAX - block_step(type))
		return NULL;
	size = VGX_ALIGN(size, block_step(type));
	SceUID uid = sceKernelAllocMemBlock(name, block_type(type), size, NULL);
	if (uid < 0)
		return NULL;

	void *base = NULL;
	if (sceKernelGetMemBlockBase(uid, &base) < 0 || !base) {
		sceKernelFreeMemBlock(uid);
		return NULL;
	}

	e->base = base;
	e->uid = uid;
	e->size = size;
	return e;
}

void *vgxi_AllocMapped(vgxMemType type, size_t size, int gxmAttribs)
{
	vgxAllocEntry *e = raw_alloc(type, size, "vgx_gpu");
	if (!e)
		return NULL;

	if (sceGxmMapMemory(e->base, e->size, gxmAttribs) < 0) {
		sceKernelFreeMemBlock(e->uid);
		return NULL;
	}

	e->kind = KIND_GPU;
	return e->base;
}

/* ------------------------------------------------------------------ */
/* Shared blocks                                                       */
/* ------------------------------------------------------------------ */

/* Enough for every kind of GXM surface and texture. */
#define RANGE_ALIGN 64

typedef struct Range {
	size_t offset, size;
	struct Range *prev, *next;          /* by address, all of the chunk */
	struct Range *freePrev, *freeNext;  /* the chunk's free ranges */
	int free;
	int dirty;                          /* free, and written to before */
} Range;

typedef struct Chunk {
	struct Chunk *next;
	uint8_t *base;
	SceUID uid;
	size_t size;
	Range *first, *firstFree;
	int shared;     /* made for small allocations, not for a big one */
	int closed;     /* left over from before vgxFini */
} Chunk;

static Chunk *s_chunks[2];

/* Size of a chunk for small allocations. */
static size_t chunk_size(vgxMemType type)
{
	return type == VGX_MEM_VRAM ? 2 * 1024 * 1024 : 512 * 1024;
}

static void free_list_add(Chunk *c, Range *r)
{
	r->free = 1;
	r->freePrev = NULL;
	r->freeNext = c->firstFree;
	if (c->firstFree)
		c->firstFree->freePrev = r;
	c->firstFree = r;
}

static void free_list_remove(Chunk *c, Range *r)
{
	if (r->freePrev)
		r->freePrev->freeNext = r->freeNext;
	else
		c->firstFree = r->freeNext;
	if (r->freeNext)
		r->freeNext->freePrev = r->freePrev;
	r->free = 0;
}

static Chunk *new_chunk(vgxMemType type, size_t size)
{
	Chunk *c = calloc(1, sizeof(*c));
	Range *r = calloc(1, sizeof(*r));
	void *base = NULL;
	if (!c || !r)
		goto fail;

	c->uid = sceKernelAllocMemBlock("vgx_gpu", block_type(type), size, NULL);
	if (c->uid < 0)
		goto fail;
	if (sceKernelGetMemBlockBase(c->uid, &base) < 0 || !base ||
	    sceGxmMapMemory(base, size, SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE) < 0) {
		sceKernelFreeMemBlock(c->uid);
		goto fail;
	}

	c->base = base;
	c->size = r->size = size;
	c->first = r;
	free_list_add(c, r);
	c->next = s_chunks[type];
	s_chunks[type] = c;
	return c;
fail:
	free(c);
	free(r);
	return NULL;
}

/* The smallest free range that fits, in the chunks for small allocations
 * or in what is left of the others. */
static Range *find_free(vgxMemType type, size_t size, int shared, Chunk **chunk)
{
	Range *best = NULL;
	for (Chunk *c = s_chunks[type]; c; c = c->next) {
		if (c->closed || c->shared != shared)
			continue;
		for (Range *r = c->firstFree; r; r = r->freeNext)
			if (r->size >= size && (!best || r->size < best->size)) {
				best = r;
				*chunk = c;
			}
	}
	return best;
}

void *vgxAlloc(vgxMemType type, size_t size)
{
	type = type == VGX_MEM_VRAM ? VGX_MEM_VRAM : VGX_MEM_RAM;
	if (size == 0 || size > SIZE_MAX - block_step(type))
		return NULL;
	size = VGX_ALIGN(size, RANGE_ALIGN);

	/* Small ones stay out of the big ones' chunks while they can, so that
	 * those go back to the system when the big one is freed. */
	Chunk *c = NULL;
	Range *r = find_free(type, size, 1, &c);
	if (!r)
		r = find_free(type, size, 0, &c);
	if (!r) {
		if (size <= chunk_size(type) / 4) {
			c = new_chunk(type, chunk_size(type));
			if (c)
				c->shared = 1;
		}
		if (!c)
			c = new_chunk(type, VGX_ALIGN(size, block_step(type)));
		if (!c)
			return NULL;
		r = c->first;
	}

	if (r->size > size) {
		Range *rest = calloc(1, sizeof(*rest));
		if (!rest)
			return NULL;
		rest->offset = r->offset + size;
		rest->size = r->size - size;
		rest->dirty = r->dirty;
		rest->prev = r;
		rest->next = r->next;
		if (r->next)
			r->next->prev = rest;
		r->next = rest;
		r->size = size;
		free_list_add(c, rest);
	}
	free_list_remove(c, r);

	/* New kernel blocks are zeros already. */
	if (r->dirty)
		memset(c->base + r->offset, 0, r->size);
	return c->base + r->offset;
}

/* The range in use that starts at ptr. link: what points to its chunk. */
static Range *find_range(const void *ptr, Chunk ***link)
{
	uintptr_t p = (uintptr_t)ptr;
	for (int type = 0; type < 2; type++)
		for (Chunk **l = &s_chunks[type]; *l; l = &(*l)->next) {
			uintptr_t base = (uintptr_t)(*l)->base;
			if (p < base || p - base >= (*l)->size)
				continue;
			for (Range *r = (*l)->first; r && r->offset <= p - base; r = r->next)
				if (r->offset == p - base && !r->free) {
					*link = l;
					return r;
				}
			return NULL;
		}
	return NULL;
}

/* Join r's next range to it. */
static void swallow_next(Chunk *c, Range *r)
{
	Range *n = r->next;
	free_list_remove(c, n);
	r->size += n->size;
	r->dirty |= n->dirty;
	r->next = n->next;
	if (n->next)
		n->next->prev = r;
	free(n);
}

void vgxFree(void *ptr)
{
	if (!ptr)
		return;

	vgxAllocEntry *e = find_entry(ptr);
	if (e) {
		if (e->kind != KIND_GPU)
			return;
		sceGxmUnmapMemory(e->base);
		sceKernelFreeMemBlock(e->uid);
		memset(e, 0, sizeof(*e));
		return;
	}

	Chunk **link;
	Range *r = find_range(ptr, &link);
	if (!r)
		return;
	Chunk *c = *link;
	r->dirty = 1;
	free_list_add(c, r);
	if (r->next && r->next->free)
		swallow_next(c, r);
	if (r->prev && r->prev->free) {
		r = r->prev;
		swallow_next(c, r);
	}
	if (r->prev || r->next)
		return;

	/* Nothing left in it. */
	*link = c->next;
	if (!c->closed)
		sceGxmUnmapMemory(c->base);
	sceKernelFreeMemBlock(c->uid);
	free(r);
	free(c);
}

size_t vgxGetAllocSize(const void *ptr)
{
	Chunk **link;
	vgxAllocEntry *e = find_entry(ptr);
	Range *r = e ? NULL : find_range(ptr, &link);
	return e ? e->size : r ? r->size : 0;
}

void vgxGetMemStats(vgxMemType type, vgxMemStats *stats)
{
	if (!stats)
		return;
	memset(stats, 0, sizeof(*stats));
	for (Chunk *c = s_chunks[type == VGX_MEM_VRAM]; c; c = c->next) {
		stats->reserved += c->size;
		stats->blocks++;
		for (Range *r = c->first; r; r = r->next)
			if (!r->free) {
				stats->used += r->size;
				stats->allocations++;
			}
	}
}

void vgxi_MemFini(void)
{
	/* sceGxmTerminate drops their mappings. */
	for (int type = 0; type < 2; type++)
		for (Chunk *c = s_chunks[type]; c; c = c->next)
			c->closed = 1;
}

/* ------------------------------------------------------------------ */
/* Shader code                                                         */
/* ------------------------------------------------------------------ */

void *vgxi_VertexUsseAlloc(size_t size, unsigned int *outOffset)
{
	vgxAllocEntry *e = raw_alloc(VGX_MEM_RAM, size, "vgx_vusse");
	if (!e)
		return NULL;

	if (sceGxmMapVertexUsseMemory(e->base, e->size, outOffset) < 0) {
		sceKernelFreeMemBlock(e->uid);
		return NULL;
	}

	e->kind = KIND_VERTEX_USSE;
	return e->base;
}

void vgxi_VertexUsseFree(void *ptr)
{
	vgxAllocEntry *e = ptr ? find_entry(ptr) : NULL;
	if (!e || e->kind != KIND_VERTEX_USSE)
		return;

	sceGxmUnmapVertexUsseMemory(e->base);
	sceKernelFreeMemBlock(e->uid);
	memset(e, 0, sizeof(*e));
}

void *vgxi_FragmentUsseAlloc(size_t size, unsigned int *outOffset)
{
	vgxAllocEntry *e = raw_alloc(VGX_MEM_RAM, size, "vgx_fusse");
	if (!e)
		return NULL;

	if (sceGxmMapFragmentUsseMemory(e->base, e->size, outOffset) < 0) {
		sceKernelFreeMemBlock(e->uid);
		return NULL;
	}

	e->kind = KIND_FRAGMENT_USSE;
	return e->base;
}

void vgxi_FragmentUsseFree(void *ptr)
{
	vgxAllocEntry *e = ptr ? find_entry(ptr) : NULL;
	if (!e || e->kind != KIND_FRAGMENT_USSE)
		return;

	sceGxmUnmapFragmentUsseMemory(e->base);
	sceKernelFreeMemBlock(e->uid);
	memset(e, 0, sizeof(*e));
}
