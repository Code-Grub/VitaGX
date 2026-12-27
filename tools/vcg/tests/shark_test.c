/*
 * shark_test.c - vitaShaRK's functions on top of vcg (libvcgshark.c).
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 */
#include "../libvcg.h"
#include "../vcgshark.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); g_fail++; } } while (0)

static long g_live, g_total;
static void *my_malloc(size_t n) { g_live++; g_total++; return malloc(n); }
static void my_free(void *p) { if (p) g_live--; free(p); }

static int g_calls, g_line;
static shark_log_level g_level;
static char g_msg[600];
static void log_cb(const char *msg, shark_log_level level, int line)
{
	g_calls++;
	g_level = level;
	g_line = line;
	snprintf(g_msg, sizeof(g_msg), "%s", msg);
}

static const char kVert[] =
	"uniform float4x4 uMvp;\nuniform float3x3 uTurn;\nuniform float4 uRows[4];\nuniform float uSize;\nuniform float4 uUnused;\n"
	"void main(float3 p, float2 uv, float4 out o : POSITION, float2 out t : TEXCOORD0, float out s : PSIZE)\n"
	"{ o = mul(float4(mul(p, uTurn), 1), uMvp) + uRows[0] + uRows[3]; t = uv; s = uSize; }\n";
static const char kFrag[] =
	"uniform sampler2D uTex;\nuniform int uMode;\n"
	"float4 main(float2 t : TEXCOORD0) : COLOR { return tex2D(uTex, t) * uMode; }\n";
static const char kWarn[] = "#pragma strange\nfloat4 main(float4 c : COLOR) : COLOR { return c; }\n";
static const char kBad[] = "float4 main(float4 c : COLOR) : COLOR\n{\n\treturn c + nothing;\n}\n";

static int class_of(const char *name)
{
	for (SceShaccCgParameter p = sceShaccCgGetFirstParameter(shark_get_internal_compile_output()); p; p = sceShaccCgGetNextParameter(p))
		if (!strcmp(sceShaccCgGetParameterName(p), name))
			return (int)sceShaccCgGetParameterClass(p);
	return -1;
}

int main(void)
{
	void *want;
	size_t wantn;
	uint32_t n;
	vcgOptions o = { 0 };

	shark_set_allocators(my_malloc, my_free);
	CHECK(shark_init(NULL) == 0);
	shark_install_log_cb(log_cb);

	/* the same bytes as vcgCompile, and what the source declared */
	o.stage = VCG_STAGE_VERTEX;
	CHECK(vcgCompile(kVert, &o, &want, &wantn, NULL, 0) == 0);
	n = (uint32_t)strlen(kVert);
	SceGxmProgram *p = shark_compile_shader_extended(kVert, &n, SHARK_VERTEX_SHADER, SHARK_OPT_FAST, SHARK_ENABLE, SHARK_DISABLE, SHARK_ENABLE);
	CHECK(p && n == wantn && !memcmp(p, want, wantn));
	CHECK(g_calls == 0);
	CHECK(g_total > 0 && g_live == 0);
	const SceShaccCgCompileOutput *out = shark_get_internal_compile_output();
	CHECK(out && (const void *)out->programData == (const void *)p && out->programSize == n && out->diagnosticCount == 0);
	CHECK(class_of("uMvp") == SCE_SHACCCG_PARAMETERCLASS_MATRIX);
	CHECK(class_of("uTurn") == SCE_SHACCCG_PARAMETERCLASS_MATRIX);
	CHECK(class_of("uRows") == SCE_SHACCCG_PARAMETERCLASS_ARRAY);
	CHECK(class_of("uSize") == SCE_SHACCCG_PARAMETERCLASS_SCALAR);
	CHECK(class_of("uUnused") == -1);
	vcgFree(want);

	/* compiling again replaces the first one; the source may lack its 0 */
	char *open = malloc(sizeof(kFrag) + 3);
	memcpy(open, kFrag, sizeof(kFrag) - 1);
	memcpy(open + sizeof(kFrag) - 1, "@@@", 4);
	n = sizeof(kFrag) - 1;
	p = shark_compile_shader(open, &n, SHARK_FRAGMENT_SHADER);
	CHECK(p && n > 0 && g_calls == 0);
	CHECK(class_of("uTex") == SCE_SHACCCG_PARAMETERCLASS_SAMPLER);
	CHECK(class_of("uMode") == SCE_SHACCCG_PARAMETERCLASS_SCALAR);
	CHECK(class_of("uMvp") == -1);
	free(open);
	shark_clear_output();
	CHECK(!shark_get_internal_compile_output());
	CHECK(!sceShaccCgGetFirstParameter(shark_get_internal_compile_output()));
	shark_clear_output();

	/* errors go to the callback with their line, and give NULL */
	n = (uint32_t)strlen(kBad);
	CHECK(!shark_compile_shader(kBad, &n, SHARK_FRAGMENT_SHADER));
	CHECK(g_calls == 1 && g_level == SHARK_LOG_ERROR && g_line == 3 && strstr(g_msg, "nothing") && !strstr(g_msg, "error:"));
	CHECK(!sceShaccCgGetFirstParameter(shark_get_internal_compile_output()));
	out = shark_get_internal_compile_output();
	CHECK(out && !out->programData && out->diagnosticCount == 1);
	CHECK(out && out->diagnosticCount == 1 && out->diagnostics[0].level == SCE_SHACCCG_DIAGNOSTIC_LEVEL_ERROR &&
	      out->diagnostics[0].location->lineNumber == 3);

	/* warnings, unless they are switched off */
	n = (uint32_t)strlen(kWarn);
	g_calls = 0;
	CHECK(shark_compile_shader(kWarn, &n, SHARK_FRAGMENT_SHADER));
	CHECK(g_calls == 1 && g_level == SHARK_LOG_WARNING && g_line == 1);
	shark_set_warnings_level(SHARK_WARN_SILENT);
	g_calls = 0;
	n = (uint32_t)strlen(kWarn);
	CHECK(shark_compile_shader(kWarn, &n, SHARK_FRAGMENT_SHADER) && g_calls == 0);

	/* without a callback, and after the end and a new start */
	shark_install_log_cb(NULL);
	n = (uint32_t)strlen(kBad);
	CHECK(!shark_compile_shader(kBad, &n, SHARK_FRAGMENT_SHADER));
	shark_set_locale(SHARK_LOCALE_JAPANESE);
	shark_set_shader_association_path("ux0:data/x");
	shark_end();
	CHECK(!shark_get_internal_compile_output());
	CHECK(g_live == 0);
	CHECK(shark_init_simple("ur0:data/external/libshacccg.suprx") == 0);
	n = (uint32_t)strlen(kFrag);
	CHECK(shark_compile_shader(kFrag, &n, SHARK_FRAGMENT_SHADER));
	shark_end();

	/* the list of parameters itself (vcgOptions.params) */
	char params[200], tiny[8];
	void *q;
	vcgOptions a = { 0 };
	a.params = params;
	a.paramsSize = sizeof(params);
	CHECK(vcgCompile(kVert, &a, &q, NULL, NULL, 0) == 0);
	CHECK(!strcmp(params, "float4x4 uMvp\nfloat3x3 uTurn\nfloat4[4] uRows\nfloat uSize\n"));
	vcgFree(q);
	CHECK(vcgCompile(kFrag, &a, &q, NULL, NULL, 0) == 0 && !strcmp(params, "int uMode\nsampler2D uTex\n"));
	vcgFree(q);
	CHECK(vcgCompile(kBad, &a, &q, NULL, NULL, 0) == -1 && !params[0]);
	a.params = tiny;
	a.paramsSize = sizeof(tiny);
	CHECK(vcgCompile(kVert, &a, &q, NULL, NULL, 0) == 0 && strlen(tiny) < sizeof(tiny));
	vcgFree(q);

	puts(g_fail ? "FAIL" : "PASS");
	return g_fail != 0;
}
