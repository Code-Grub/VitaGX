/*
 * vcgshark.h - vitaShaRK's functions, done by vcg.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * For programs written for vitaShaRK, and for libraries that call it, such
 * as vitaGL: link vcgshark and vcg instead of vitashark, SceShaccCg_stub
 * and SceShaccCgExt, and shaders are compiled by vcg. The user no longer
 * needs libshacccg.suprx. A program can go on including vitashark.h; this
 * header declares the same things for those that don't have it.
 *
 * Differences:
 * - vcg knows a part of Cg (its README has the list). What it doesn't know
 *   fails to compile, with a message and a line for the log callback.
 * - Optimization and fast math settings, the locale and the shader
 *   association path are accepted and change nothing.
 * - shark_init always succeeds; there is no module to load.
 * - Of SceShaccCg itself there are only the parameter queries below, over
 *   the uniforms and samplers the shader uses.
 */
#ifndef VCGSHARK_H
#define VCGSHARK_H

#ifndef _VITASHARK_H_ /* vitashark.h came first: it has these */
#define _VITASHARK_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __vita__
#include <psp2/gxm.h>
#include <psp2/shacccg.h>
#else
/* the same types for tests on a PC */
typedef struct SceGxmProgram SceGxmProgram;
typedef void const *SceShaccCgParameter;
typedef enum {
	SCE_SHACCCG_DIAGNOSTIC_LEVEL_INFO,
	SCE_SHACCCG_DIAGNOSTIC_LEVEL_WARNING,
	SCE_SHACCCG_DIAGNOSTIC_LEVEL_ERROR
} SceShaccCgDiagnosticLevel;
typedef struct { const char *fileName, *text; uint32_t size; } SceShaccCgSourceFile;
typedef struct { const SceShaccCgSourceFile *file; uint32_t lineNumber, columnNumber; } SceShaccCgSourceLocation;
typedef struct {
	SceShaccCgDiagnosticLevel level;
	uint32_t code;
	const SceShaccCgSourceLocation *location;
	const char *message;
} SceShaccCgDiagnosticMessage;
typedef struct {
	const uint8_t *programData;
	uint32_t programSize;
	int32_t diagnosticCount;
	const SceShaccCgDiagnosticMessage *diagnostics;
} SceShaccCgCompileOutput;
#endif

typedef enum shark_opt { SHARK_OPT_SLOW, SHARK_OPT_SAFE, SHARK_OPT_DEFAULT, SHARK_OPT_FAST, SHARK_OPT_UNSAFE } shark_opt;
typedef enum shark_type { SHARK_VERTEX_SHADER, SHARK_FRAGMENT_SHADER } shark_type;
typedef enum shark_locale { SHARK_LOCALE_ENGLISH, SHARK_LOCALE_JAPANESE } shark_locale;
typedef enum shark_log_level { SHARK_LOG_INFO, SHARK_LOG_WARNING, SHARK_LOG_ERROR } shark_log_level;
typedef enum shark_warn_level { SHARK_WARN_SILENT, SHARK_WARN_LOW, SHARK_WARN_MEDIUM, SHARK_WARN_HIGH, SHARK_WARN_MAX } shark_warn_level;
#define SHARK_DISABLE 0
#define SHARK_ENABLE  1

int shark_init(const char *path);
int shark_init_simple(const char *path);
void shark_end(void);
/* Where the memory for compiling comes from, a few MB that are all given
 * back when a compile ends (NULL: malloc and free). */
void shark_set_allocators(void *(*malloc_func)(size_t size), void (*free_func)(void *ptr));

/* *size is the length of src going in and the shader's size coming out. The
 * shader stays until the next compile, shark_clear_output or shark_end.
 * NULL if it can't be compiled. */
SceGxmProgram *shark_compile_shader_extended(const char *src, uint32_t *size, shark_type type, shark_opt opt,
                                             int32_t use_fastmath, int32_t use_fastprecision, int32_t use_fastint);
SceGxmProgram *shark_compile_shader(const char *src, uint32_t *size, shark_type type);
void shark_clear_output(void);
/* NULL before the first compile and after shark_clear_output. */
const SceShaccCgCompileOutput *shark_get_internal_compile_output(void);

void shark_install_log_cb(void (*cb)(const char *msg, shark_log_level msg_level, int line));
/* SHARK_WARN_SILENT keeps warnings from the callback; the rest are alike. */
void shark_set_warnings_level(shark_warn_level level);

void shark_set_shader_association_path(const char *path);
void shark_set_locale(shark_locale locale);

#ifdef __cplusplus
}
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* SceShaccCg's parameter queries, for what shark_get_internal_compile_output
 * returns. Uniform blocks don't exist in vcg, so the last two are always -1
 * and NULL. */
#if !defined(_DOLCESDK_PSP2_SHACCCG_PARAMQUERY_H_) && !defined(_PSP2_SHACCCG_PARAMQUERY_H_)
typedef enum {
	SCE_SHACCCG_PARAMETERCLASS_INVALID,
	SCE_SHACCCG_PARAMETERCLASS_SCALAR,
	SCE_SHACCCG_PARAMETERCLASS_VECTOR,
	SCE_SHACCCG_PARAMETERCLASS_MATRIX,
	SCE_SHACCCG_PARAMETERCLASS_STRUCT,
	SCE_SHACCCG_PARAMETERCLASS_ARRAY,
	SCE_SHACCCG_PARAMETERCLASS_SAMPLER,
	SCE_SHACCCG_PARAMETERCLASS_UNIFORMBLOCK
} SceShaccCgParameterClass;
SceShaccCgParameter sceShaccCgGetFirstParameter(const SceShaccCgCompileOutput *output);
SceShaccCgParameter sceShaccCgGetNextParameter(SceShaccCgParameter param);
const char *sceShaccCgGetParameterName(SceShaccCgParameter param);
SceShaccCgParameterClass sceShaccCgGetParameterClass(SceShaccCgParameter param);
uint32_t sceShaccCgGetParameterBufferIndex(SceShaccCgParameter param);
const char *sceShaccCgGetParameterUserType(SceShaccCgParameter param);
#endif

#ifdef __cplusplus
}
#endif

#endif
