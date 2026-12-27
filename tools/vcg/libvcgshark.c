/*
 * libvcgshark.c - vitaShaRK's functions, done by vcg (see vcgshark.h).
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * Written from the interface its users call. Nothing of vitaShaRK or
 * SceShaccCg is in here.
 */
#include "libvcg.h"
#include "vcgshark.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#endif

/* What gxt_set_malloc is, without the rest of mem.h. */
void gxt_set_malloc(void *(*m)(size_t), void (*f)(void *));

#define MAXDIAG 16
#define MAXPARAM 160

typedef struct {
	SceShaccCgParameterClass cls;
	const char *name;
} param;

static struct {
	void *gxp;
	int compiled;                          /* there is an output, maybe an empty one */
	SceShaccCgCompileOutput out;
	SceShaccCgDiagnosticMessage diag[MAXDIAG];
	SceShaccCgSourceLocation at[MAXDIAG];
	param params[MAXPARAM + 1];            /* ended by one without a name */
	char log[1200], names[6000];
} R;

static const SceShaccCgSourceFile kFile = { "shader", "", 0 };
static void (*g_cb)(const char *msg, shark_log_level level, int line);
static shark_warn_level g_warn = SHARK_WARN_MAX;

int shark_init(const char *path)
{
	(void)path;
	return 0;
}

int shark_init_simple(const char *path)
{
	return shark_init(path);
}

void shark_clear_output(void)
{
	vcgFree(R.gxp);
	memset(&R, 0, sizeof(R));
}

void shark_end(void)
{
	shark_clear_output();
}

void shark_set_allocators(void *(*malloc_func)(size_t size), void (*free_func)(void *ptr))
{
	int both = malloc_func && free_func;
	gxt_set_malloc(both ? malloc_func : NULL, both ? free_func : NULL);
}

void shark_install_log_cb(void (*cb)(const char *msg, shark_log_level msg_level, int line)) { g_cb = cb; }
void shark_set_warnings_level(shark_warn_level level) { g_warn = level; }
void shark_set_shader_association_path(const char *path) { (void)path; }
void shark_set_locale(shark_locale locale) { (void)locale; }

/* "shader:12: error: text", one a line, into R.diag */
static void read_log(void)
{
	char *next;
	for (char *s = R.log; s && *s && R.out.diagnosticCount < MAXDIAG; s = next) {
		next = strchr(s, '\n');
		if (next)
			*next++ = 0;
		int i = R.out.diagnosticCount, line = 0;
		char *m = strchr(s, ':');
		SceShaccCgDiagnosticLevel level = SCE_SHACCCG_DIAGNOSTIC_LEVEL_ERROR;
		if (m)
			line = (int)strtol(m + 1, &m, 10);
		if (!m || strncmp(m, ": ", 2))
			m = s;
		else
			m += 2;
		if (!strncmp(m, "error: ", 7))
			m += 7;
		else if (!strncmp(m, "warning: ", 9)) {
			m += 9;
			level = SCE_SHACCCG_DIAGNOSTIC_LEVEL_WARNING;
			if (g_warn == SHARK_WARN_SILENT)
				continue;
		}
		R.at[i].file = &kFile;
		R.at[i].lineNumber = (uint32_t)line;
		R.diag[i].level = level;
		R.diag[i].location = &R.at[i];
		R.diag[i].message = m;
		R.out.diagnosticCount++;
	}
	R.out.diagnostics = R.diag;
}

/* "float4x4 uMvp", one a line, into R.params */
static void read_params(void)
{
	char *next;
	int n = 0;
	for (char *s = R.names; s && *s && n < MAXPARAM; s = next) {
		next = strchr(s, '\n');
		if (!next)
			break; /* cut off */
		*next++ = 0;
		char *name = strchr(s, ' ');
		if (!name)
			continue;
		*name++ = 0;
		size_t l = strlen(s);
		param *p = &R.params[n++];
		p->name = name;
		if (!strncmp(s, "sampler", 7))
			p->cls = SCE_SHACCCG_PARAMETERCLASS_SAMPLER;
		else if (strchr(s, '['))
			p->cls = SCE_SHACCCG_PARAMETERCLASS_ARRAY;
		else if (l > 3 && s[l - 2] == 'x')
			p->cls = SCE_SHACCCG_PARAMETERCLASS_MATRIX;
		else if (s[l - 1] >= '2' && s[l - 1] <= '4')
			p->cls = SCE_SHACCCG_PARAMETERCLASS_VECTOR;
		else
			p->cls = SCE_SHACCCG_PARAMETERCLASS_SCALAR;
	}
}

typedef struct {
	const char *src;
	vcgOptions o;
	size_t size;
} job;

static void compile(job *j)
{
	vcgCompile(j->src, &j->o, &R.gxp, &j->size, R.log, sizeof(R.log));
}

#ifdef __vita__
static int compile_thread(SceSize n, void *arg)
{
	(void)n;
	compile(*(job **)arg);
	return 0;
}
#endif

/* vcg takes up to 150 KB of stack, more than the caller may have left */
static void run(job *j)
{
#ifdef __vita__
	SceUID t = sceKernelCreateThread("vcgshark", compile_thread, sceKernelGetThreadCurrentPriority(), 512 * 1024, 0, 0, NULL);
	if (t >= 0) {
		int started = sceKernelStartThread(t, sizeof(j), &j) >= 0;
		if (started)
			sceKernelWaitThreadEnd(t, NULL, NULL);
		sceKernelDeleteThread(t);
		if (started)
			return;
	}
#endif
	compile(j);
}

SceGxmProgram *shark_compile_shader_extended(const char *src, uint32_t *size, shark_type type, shark_opt opt,
                                             int32_t use_fastmath, int32_t use_fastprecision, int32_t use_fastint)
{
	job j;
	(void)opt, (void)use_fastmath, (void)use_fastprecision, (void)use_fastint;
	shark_clear_output();
	memset(&j, 0, sizeof(j));
	/* src may have no 0 at its end */
	size_t n = src && size ? *size : 0;
	char *text = src ? malloc(n + 1) : NULL;
	if (text) {
		memcpy(text, src, n);
		text[n] = 0;
	}
	j.src = text;
	j.o.name = "shader";
	j.o.stage = type == SHARK_VERTEX_SHADER ? VCG_STAGE_VERTEX : VCG_STAGE_FRAGMENT;
	j.o.params = R.names;
	j.o.paramsSize = sizeof(R.names);
	run(&j);
	free(text);

	R.compiled = 1;
	R.out.programData = R.gxp;
	R.out.programSize = (uint32_t)j.size;
	read_log();
	read_params();
	for (int i = 0; g_cb && i < R.out.diagnosticCount; i++)
		g_cb(R.diag[i].message, (shark_log_level)R.diag[i].level, (int)R.at[i].lineNumber);
	if (size && R.gxp)
		*size = (uint32_t)j.size;
	return R.gxp;
}

SceGxmProgram *shark_compile_shader(const char *src, uint32_t *size, shark_type type)
{
	return shark_compile_shader_extended(src, size, type, SHARK_OPT_DEFAULT, SHARK_DISABLE, SHARK_DISABLE, SHARK_DISABLE);
}

const SceShaccCgCompileOutput *shark_get_internal_compile_output(void)
{
	return R.compiled ? &R.out : NULL;
}

SceShaccCgParameter sceShaccCgGetFirstParameter(const SceShaccCgCompileOutput *output)
{
	return output == &R.out && R.params[0].name ? &R.params[0] : NULL;
}

SceShaccCgParameter sceShaccCgGetNextParameter(SceShaccCgParameter p)
{
	const param *q = p;
	return q && q[1].name ? q + 1 : NULL;
}

const char *sceShaccCgGetParameterName(SceShaccCgParameter p)
{
	return p ? ((const param *)p)->name : NULL;
}

SceShaccCgParameterClass sceShaccCgGetParameterClass(SceShaccCgParameter p)
{
	return p ? ((const param *)p)->cls : SCE_SHACCCG_PARAMETERCLASS_INVALID;
}

uint32_t sceShaccCgGetParameterBufferIndex(SceShaccCgParameter p)
{
	(void)p;
	return (uint32_t)-1;
}

const char *sceShaccCgGetParameterUserType(SceShaccCgParameter p)
{
	(void)p;
	return NULL;
}
