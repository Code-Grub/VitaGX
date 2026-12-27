/*
 * mem.c - memory for gxptool and vcg (see mem.h).
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 */
#define GXT_MEM_IMPLEMENTATION
#include "mem.h"

#include <stdio.h>
#include <string.h>

typedef union block {
	struct {
		union block *prev, *next;
		size_t n;
	} h;
	long double align_ld;
	void *align_p;
	double align_d;
} block;

static block g_list = { { &g_list, &g_list, 0 } };
static void (*g_handler)(const char *);
static void *(*g_malloc)(size_t);
static void (*g_free)(void *);

void gxt_set_malloc(void *(*m)(size_t), void (*f)(void *))
{
	g_malloc = m;
	g_free = f;
}

void gxt_fatal(const char *msg)
{
	if (g_handler)
		g_handler(msg);
	fprintf(stderr, "%s\n", msg);
	exit(1);
}

void *gxt_malloc(size_t n)
{
	block *b = NULL;
	if (n < (size_t)-1 - sizeof(block))
		b = g_malloc ? g_malloc(sizeof(block) + n) : malloc(sizeof(block) + n);
	if (!b)
		gxt_fatal("out of memory");
	b->h.n = n;
	b->h.prev = &g_list;
	b->h.next = g_list.h.next;
	g_list.h.next->h.prev = b;
	g_list.h.next = b;
	return b + 1;
}

void *gxt_calloc(size_t n, size_t size)
{
	if (size && n > (size_t)-1 / size)
		gxt_fatal("out of memory");
	return memset(gxt_malloc(n * size), 0, n * size);
}

void gxt_free(void *p)
{
	if (!p)
		return;
	block *b = (block *)p - 1;
	b->h.prev->h.next = b->h.next;
	b->h.next->h.prev = b->h.prev;
	if (g_free)
		g_free(b);
	else
		free(b);
}

void *gxt_realloc(void *p, size_t n)
{
	void *q = gxt_malloc(n);
	if (p) {
		size_t old = ((block *)p - 1)->h.n;
		memcpy(q, p, old < n ? old : n);
		gxt_free(p);
	}
	return q;
}

void gxt_begin(void (*handler)(const char *msg))
{
	g_handler = handler;
}

void gxt_end(void)
{
	while (g_list.h.next != &g_list)
		gxt_free(g_list.h.next + 1);
	g_handler = NULL;
}
