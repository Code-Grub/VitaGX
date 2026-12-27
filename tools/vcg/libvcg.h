/*
 * libvcg.h - compile shaders while the program runs.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * vcg as a library, for the Vita and for PCs: Cg source in, a .gxp shader
 * out, ready for sceGxmShaderPatcherRegisterProgram or vgxProgramInit. It
 * needs nothing of Sony's (no libshacccg.suprx) and no other part of vgx.
 * What it understands is in vcg's README; the rest is an error with a line
 * number, never a wrong shader.
 *
 *   void *gxp;
 *   char log[512];
 *   if (vcgCompile(source, NULL, &gxp, NULL, log, sizeof(log)) < 0)
 *       show(log);
 *   ...
 *   vcgFree(gxp);     when nothing uses the shader any more
 *
 * It never ends the program: running out of memory is an error like any
 * other. While it compiles it takes a few MB from malloc, and gives them
 * all back. Call it from one thread at a time.
 */
#ifndef LIBVCG_H
#define LIBVCG_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	VCG_STAGE_AUTO = 0,  /* a shader with a POSITION output is a vertex shader */
	VCG_STAGE_VERTEX,
	VCG_STAGE_FRAGMENT,
} vcgStage;

/* Start from all zeros: every field has a default. */
typedef struct {
	const char *name;             /* what messages call the source: "shader" */
	const char *entry;            /* entry function: main, or the only one */
	vcgStage stage;
	const char *const *defines;   /* "NAME" or "NAME=VALUE", at most 32 */
	unsigned int defineCount;
	char *params;                 /* room for the uniforms and samplers the */
	size_t paramsSize;            /* shader uses, as declared, one per line:
	                               * "float4x4 uMvp", "float3[8] uLights",
	                               * "sampler2D uTex", "float4 uSun[4].color" for a
	                               * member of an array of structs. A .gxp doesn't tell a
	                               * matrix from an array of vectors */
} vcgOptions;

/* Compile source (ended by a 0). Returns 0 and the shader in *gxp, 16-byte
 * aligned, with its size in *size if that isn't NULL; or -1 and *gxp NULL.
 * log gets the error ("name:line: error: ...") and any warnings, one per
 * line, cut to fit; it is empty when there is nothing to say. options and
 * log may be NULL. */
int vcgCompile(const char *source, const vcgOptions *options, void **gxp, size_t *size, char *log, size_t logSize);

/* Free a shader from vcgCompile. NULL is ignored. */
void vcgFree(void *gxp);

#ifdef __cplusplus
}
#endif

#endif
