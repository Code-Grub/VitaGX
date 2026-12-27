/*
 * mem.h - memory for gxptool and vcg.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * Include it after the system headers: malloc and friends then mean the
 * functions here. They never return NULL. As a command, running out of
 * memory ends the program; as a library (vcg's libvcg.c), gxt_begin gives a
 * place to go to instead, and gxt_end frees whatever is still allocated, so
 * nothing on the way has to clean up.
 */
#ifndef GXT_MEM_H
#define GXT_MEM_H

#include <stddef.h>
#include <stdlib.h>

void *gxt_malloc(size_t n);
void *gxt_calloc(size_t n, size_t size);
void *gxt_realloc(void *p, size_t n);
void gxt_free(void *p);

/* Something went wrong that no caller expects: out of memory, or a mistake
 * in the tools. Goes to the handler of gxt_begin, which must not return, or
 * prints msg and ends the program. */
#ifdef __GNUC__
__attribute__((noreturn))
#elif defined(_MSC_VER)
__declspec(noreturn)
#endif
void gxt_fatal(const char *msg);

void gxt_begin(void (*handler)(const char *msg));
void gxt_end(void);
/* Where the memory comes from (NULL: malloc and free). */
void gxt_set_malloc(void *(*m)(size_t), void (*f)(void *));

#ifndef GXT_MEM_IMPLEMENTATION
#undef malloc
#undef calloc
#undef realloc
#undef free
#define malloc gxt_malloc
#define calloc gxt_calloc
#define realloc gxt_realloc
#define free gxt_free
#endif

#endif
