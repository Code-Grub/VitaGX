/*
 * libvcg.c - vcg as a library (see libvcg.h).
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 */
#include "libvcg.h"
#include "vcg.h"
#include "../gxptool/gxp.h"
#include "../gxptool/shortform.h"
#include "../gxptool/usse.h"
#define GXT_MEM_IMPLEMENTATION /* malloc is malloc here: the result outlives gxt_end */
#include "../gxptool/mem.h"

#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static jmp_buf g_out;
static char g_msg[600], g_warnings[600];

static void stop(const char *msg)
{
	snprintf(g_msg, sizeof(g_msg), "%s", msg);
	longjmp(g_out, 1);
}

/* source to a finished shader in memory that gxt_end frees; NULL with the
 * reason in g_msg */
static uint8_t *build(const char *source, const vcgOptions *o, size_t *size)
{
	char *text = gxt_malloc(strlen(source) + 1), *d = text, *gxs;
	const char *name = o->name ? o->name : "shader", *base = name;
	uint8_t *bin;
	gxp_program p;
	vcg_ppopts pp;
	vcg_genopts go;
	for (const char *s = source; *s; s++) /* CR LF to LF */
		if (!(s[0] == '\r' && s[1] == '\n'))
			*d++ = *s;
	*d = 0;
	for (const char *s = name; *s; s++)
		if (*s == '/' || *s == '\\')
			base = s + 1;
	memset(&pp, 0, sizeof(pp));
	memset(&go, 0, sizeof(go));
	for (unsigned int i = 0; i < o->defineCount && i < 32; i++)
		pp.defines[pp.ndefines++] = o->defines[i];
	go.entry = o->entry;
	go.source_name = base;
	go.stage = o->stage;
	go.params = o->params;
	go.params_size = o->paramsSize;
	if (vcg_compile(name, text, &pp, &go, &gxs, g_msg, sizeof(g_msg)))
		return NULL;
	char err[300], what[600];
	if (gxs_assemble(gxs, &bin, size, err, sizeof(err))) {
		snprintf(g_msg, sizeof(g_msg), "%s:0: error: can't assemble the shader: %s", name, err);
		return NULL;
	}
	/* the check vcg's command line makes too */
	if (!gxp_parse(&p, bin, *size, what, sizeof(what)) && usse_sched_check(p.primary, p.primary_count, what, sizeof(what))) {
		snprintf(g_msg, sizeof(g_msg), "%s:0: error: a mistake in vcg: %.500s", name, what);
		return NULL;
	}
	return bin;
}

int vcgCompile(const char *source, const vcgOptions *options, void **gxp, size_t *size, char *log, size_t logSize)
{
	static const vcgOptions none;
	const char *name = options && options->name ? options->name : "shader";
	unsigned char *volatile keep = NULL;
	*gxp = NULL;
	if (size)
		*size = 0;
	g_msg[0] = g_warnings[0] = 0;
	vcg_warnings_to(g_warnings, sizeof(g_warnings));
	gxt_begin(stop);
	if (!source)
		snprintf(g_msg, sizeof(g_msg), "%s:0: error: no source", name);
	else if (setjmp(g_out)) {
		/* gxt_fatal, from anywhere below */
		char msg[500];
		snprintf(msg, sizeof(msg), "%.499s", g_msg);
		snprintf(g_msg, sizeof(g_msg), "%.80s:0: error: %s", name, msg);
	} else {
		size_t n;
		uint8_t *bin = build(source, options ? options : &none, &n);
		if (bin) {
			/* 16-byte aligned, with the way back to the block in front */
			unsigned char *raw = malloc(n + 32);
			if (!raw)
				gxt_fatal("out of memory");
			keep = raw + 32 - ((uintptr_t)raw & 15);
			keep[-1] = (unsigned char)(keep - raw);
			memcpy(keep, bin, n);
			if (size)
				*size = n;
		}
	}
	gxt_end();
	vcg_reset();
	vcg_warnings_to(NULL, 0);
	if (log && logSize)
		snprintf(log, logSize, "%s%s%s", g_msg, g_msg[0] && g_warnings[0] ? "\n" : "", g_warnings);
	if (!keep && options && options->params && options->paramsSize)
		options->params[0] = 0;
	*gxp = keep;
	return keep ? 0 : -1;
}

void vcgFree(void *gxp)
{
	unsigned char *p = gxp;
	if (p)
		free(p - p[-1]);
}
