/*
 * vcgshark - vitaGL with its shaders compiled by vcg.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * vitaGL writes shaders while it runs, for OpenGL's fixed functions and for
 * the GLSL and Cg a program gives it, and has them compiled through
 * vitaShaRK. This app is built twice: with vcgshark (VGXK00001), and with
 * vitaShaRK and Sony's compiler (VGXK00002) to see what vitaGL draws with
 * the shaders it was made for. Each test draws one picture, reads four
 * pixels back and compares them with what OpenGL's rules give.
 *
 * vitaGL is LGPL-3.0. This file only calls its public API, and links the
 * package VitaSDK installs. A test tool, not something to ship.
 *
 * vitaGL keeps compiled shaders in ux0:data/shader_cache, for every program
 * that uses it. The wrapped file functions below keep this app out of
 * there: it neither reads nor writes them, so every shader is compiled.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <vitaGL.h>
#include <vitashark.h>
#include "vgx_test.h"

#ifdef USE_VCG
#define TAG "VGXK00001"
#else
#define TAG "VGXK00002"
#endif

#define W 960
#define H 544

int _newlib_heap_size_user = 64 * 1024 * 1024;

static const char kCache[] = "ux0:data/shader_cache";
SceUID __real_sceIoOpen(const char *path, int flags, SceMode mode);
SceUID __wrap_sceIoOpen(const char *path, int flags, SceMode mode)
{
	return strncmp(path, kCache, sizeof(kCache) - 1) ? __real_sceIoOpen(path, flags, mode) : -1;
}
int __real_sceIoMkdir(const char *path, SceMode mode);
int __wrap_sceIoMkdir(const char *path, SceMode mode)
{
	return strncmp(path, kCache, sizeof(kCache) - 1) ? __real_sceIoMkdir(path, mode) : -1;
}

/* every compile, with its time */
static int g_compiles, g_bad;
static const char *g_test = "start";
SceGxmProgram *__real_shark_compile_shader_extended(const char *, uint32_t *, shark_type, shark_opt, int32_t, int32_t, int32_t);
SceGxmProgram *__wrap_shark_compile_shader_extended(const char *src, uint32_t *size, shark_type type, shark_opt opt,
                                                    int32_t a, int32_t b, int32_t c)
{
	uint32_t in = *size;
	SceUInt64 t = sceKernelGetProcessTimeWide();
	SceGxmProgram *p = __real_shark_compile_shader_extended(src, size, type, opt, a, b, c);
	t = sceKernelGetProcessTimeWide() - t;
	g_compiles++;
#ifdef SAVE_SHADERS /* to look at them with gxptool */
	char path[80];
	snprintf(path, sizeof(path), "ux0:data/vgx/" TAG "/%02d.gxp", g_compiles);
	SceUID f = p ? __real_sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777) : -1;
	if (f >= 0) {
		sceIoWrite(f, p, *size);
		sceIoClose(f);
	}
#endif
	g_bad += !p;
	vgxTestLog("  %s: %s shader, %u bytes of source, %u of gxp, %u us%s", g_test, type == SHARK_VERTEX_SHADER ? "vertex" : "fragment",
	           (unsigned)in, p ? (unsigned)*size : 0, (unsigned)t, p ? "" : " FAILED");
	return p;
}

static int g_errors, g_errorLine;
static void log_cb(const char *msg, shark_log_level level, int line)
{
	if (level == SHARK_LOG_ERROR) {
		g_errors++;
		g_errorLine = line;
	}
	vgxTestLog("  %s: compiler %s, line %d: %s", g_test, level == SHARK_LOG_ERROR ? "error" : level == SHARK_LOG_WARNING ? "warning" : "note",
	           line, msg);
}

/* what vgx_test.c needs of vgx */
void vgxFinish(void) { glFinish(); }
int vgxi_GetLastFrame(const void **data, unsigned int *w, unsigned int *h, unsigned int *stride)
{
	(void)data, (void)w, (void)h, (void)stride;
	return -1;
}

static int g_pass, g_fail;

/* The middles of the four quarters: top left, top right, bottom left and
 * right. want holds r, g, b for each, 0-255. */
static void check(const char *name, const int want[4][3], int tol)
{
	int ok = 1, l = 0;
	char line[200];
	for (int i = 0; i < 4; i++) {
		unsigned char p[4] = { 0 };
		glReadPixels(i % 2 ? W * 3 / 4 : W / 4, i / 2 ? H / 4 : H * 3 / 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
		l += snprintf(line + l, sizeof(line) - l, " %d,%d,%d", p[0], p[1], p[2]);
		for (int c = 0; c < 3; c++)
			ok &= abs(p[c] - want[i][c]) <= tol;
	}
	GLenum e = glGetError();
	vgxTestLog("%s %s:%s%s", ok ? "PASS" : "FAIL", name, line, e ? " (GL error)" : "");
	if (ok)
		g_pass++;
	else {
		g_fail++;
		vgxTestLog("     wanted: %d,%d,%d %d,%d,%d %d,%d,%d %d,%d,%d", want[0][0], want[0][1], want[0][2], want[1][0], want[1][1],
		           want[1][2], want[2][0], want[2][1], want[2][2], want[3][0], want[3][1], want[3][2]);
	}
	vglSwapBuffers(GL_FALSE);
	vgxTestFrame();
}

static const GLfloat kPos[] = { 0, 0, 0, W, 0, 0, 0, H, 0, W, H, 0 }; /* y goes up */
static const GLfloat kUv[] = { 0, 0, 1, 0, 0, 1, 1, 1 };
static const GLfloat kNormal[] = { 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1 };
static GLuint g_tex[2];

/* 2x2 texels: the first row is the bottom one on the screen */
static const unsigned char kTexels[2][16] = {
	{ 255, 0, 0, 255, 0, 255, 0, 128, 0, 0, 255, 64, 255, 255, 255, 0 },
	{ 128, 128, 128, 255, 255, 255, 255, 255, 64, 64, 64, 255, 0, 0, 0, 255 },
};

static void begin(const char *name)
{
	g_test = name;
	glClearColor(0.2f, 0.2f, 0.2f, 1.0f); /* 51 */
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glUseProgram(0);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrthof(0, W, 0, H, -1, 1);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glColor4f(1, 1, 1, 1);
	glDisable(GL_BLEND);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
}

static void texture(int unit, int which, int env)
{
	glActiveTexture(GL_TEXTURE0 + unit);
	glClientActiveTexture(GL_TEXTURE0 + unit);
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, g_tex[which]);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, env);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glTexCoordPointer(2, GL_FLOAT, 0, kUv);
}

static void no_textures(void)
{
	for (int u = 1; u >= 0; u--) {
		glActiveTexture(GL_TEXTURE0 + u);
		glClientActiveTexture(GL_TEXTURE0 + u);
		glDisable(GL_TEXTURE_2D);
		glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	}
}

static void quad(void)
{
	glEnableClientState(GL_VERTEX_ARRAY);
	glVertexPointer(3, GL_FLOAT, 0, kPos);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

#define ALL(r, g, b) { { r, g, b }, { r, g, b }, { r, g, b }, { r, g, b } }

static void fixed_functions(void)
{
	begin("color");
	glColor4f(0.25f, 0.5f, 0.75f, 1);
	quad();
	check("one color", (const int[4][3])ALL(64, 128, 191), 2);

	/* each way of combining a texture (alpha 255 128 / 64 0) with a color */
	static const struct { const char *name; int env, want[4][3]; } env[] = {
		{ "texture: modulate", GL_MODULATE, { { 0, 0, 191 }, { 64, 128, 191 }, { 64, 0, 0 }, { 0, 128, 0 } } },
		{ "texture: replace", GL_REPLACE, { { 0, 0, 255 }, { 255, 255, 255 }, { 255, 0, 0 }, { 0, 255, 0 } } },
		{ "texture: add", GL_ADD, { { 64, 128, 255 }, { 255, 255, 255 }, { 255, 128, 191 }, { 64, 255, 191 } } },
		{ "texture: decal", GL_DECAL, { { 48, 96, 207 }, { 64, 128, 191 }, { 255, 0, 0 }, { 32, 191, 95 } } },
		/* the environment color is 1, 0.5, 0 */
		{ "texture: blend", GL_BLEND, { { 64, 128, 0 }, { 255, 128, 0 }, { 255, 128, 191 }, { 64, 128, 191 } } },
	};
	for (unsigned i = 0; i < sizeof(env) / sizeof(env[0]); i++) {
		GLfloat c[4] = { 1, 0.5f, 0, 1 };
		begin(env[i].name);
		glColor4f(0.25f, 0.5f, 0.75f, 1);
		texture(0, 0, env[i].env);
		glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, c);
		quad();
		no_textures();
		check(env[i].name, env[i].want, 3);
	}

	begin("two textures");
	texture(0, 0, GL_REPLACE);
	texture(1, 1, GL_MODULATE);
	quad();
	no_textures();
	check("two textures", (const int[4][3]){ { 0, 0, 64 }, { 0, 0, 0 }, { 128, 0, 0 }, { 0, 255, 0 } }, 3);

	begin("texture matrix"); /* moved by half a texture: the texels change places */
	texture(0, 0, GL_REPLACE);
	glMatrixMode(GL_TEXTURE);
	glTranslatef(0.5f, 0, 0);
	quad();
	glLoadIdentity();
	glMatrixMode(GL_MODELVIEW);
	no_textures();
	check("texture matrix", (const int[4][3]){ { 255, 255, 255 }, { 0, 0, 255 }, { 0, 255, 0 }, { 255, 0, 0 } }, 3);

	static const struct { const char *name; int func, seen[4]; } alpha[] = {
		{ "alpha test: greater", GL_GREATER, { 0, 0, 1, 1 } }, { "alpha test: less", GL_LESS, { 1, 1, 0, 0 } },
		{ "alpha test: never", GL_NEVER, { 0, 0, 0, 0 } },
	};
	for (int i = 0; i < 3; i++) {
		int want[4][3];
		static const int texel[4][3] = { { 0, 0, 255 }, { 255, 255, 255 }, { 255, 0, 0 }, { 0, 255, 0 } };
		for (int k = 0; k < 12; k++)
			want[k / 3][k % 3] = alpha[i].seen[k / 3] ? texel[k / 3][k % 3] : 51;
		begin(alpha[i].name);
		glEnable(GL_ALPHA_TEST);
		glAlphaFunc(alpha[i].func, 0.4f);
		texture(0, 0, GL_REPLACE);
		quad();
		no_textures();
		glDisable(GL_ALPHA_TEST);
		check(alpha[i].name, want, 3);
	}

	/* a wall from 2 to 6 in front of the eye, on the right further away */
	static const GLfloat wall[] = { -4, -4, -2, 12, -4, -6, -4, 4, -2, 12, 4, -6 };
	/* colors as Sony's compiler has them (hardware run 61): vitaGL takes its
	 * distance from the depth buffer's */
	static const int fogc[3][4][3] = {
		{ { 207, 103, 48 }, { 156, 78, 99 }, { 207, 103, 48 }, { 156, 78, 99 } },
		{ { 135, 68, 120 }, { 101, 51, 154 }, { 135, 68, 120 }, { 101, 51, 154 } },
		{ { 193, 97, 62 }, { 141, 71, 114 }, { 193, 97, 62 }, { 141, 71, 114 } },
	};
	static const int fogs[] = { GL_LINEAR, GL_EXP, GL_EXP2 };
	static const char *const fogn[] = { "fog: linear", "fog: exp", "fog: exp2" };
	for (int i = 0; i < 3; i++) {
		GLfloat c[4] = { 0, 0, 1, 1 };
		begin(fogn[i]);
		glMatrixMode(GL_PROJECTION);
		glLoadIdentity();
		glFrustum(-1, 1, -1, 1, 1, 20);
		glEnable(GL_FOG);
		glFogf(GL_FOG_MODE, fogs[i]);
		glFogf(GL_FOG_START, 1);
		glFogf(GL_FOG_END, 5);
		glFogf(GL_FOG_DENSITY, 0.25f);
		glFogfv(GL_FOG_COLOR, c);
		glColor4f(1, 0.5f, 0, 1);
		glEnableClientState(GL_VERTEX_ARRAY);
		glVertexPointer(3, GL_FLOAT, 0, wall);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		glDisable(GL_FOG);
		check(fogn[i], fogc[i], 3);
	}

	begin("clip planes"); /* keep the left half, then the bottom of that */
	glColor4f(1, 1, 0, 1);
	{
		const GLfloat left[4] = { -1, 0, 0, W / 2 }, bottom[4] = { 0, -1, 0, H / 2 };
		glEnable(GL_CLIP_PLANE0);
		glClipPlanef(GL_CLIP_PLANE0, left);
		quad();
		check("one clip plane", (const int[4][3]){ { 255, 255, 0 }, { 51, 51, 51 }, { 255, 255, 0 }, { 51, 51, 51 } }, 2);
		/* several times: a wrong way to write the distances was right now and
		 * then (hardware runs 67 to 72) */
		for (int i = 0; i < 8; i++) {
			begin("two clip planes");
			glColor4f(1, 1, 0, 1);
			glEnable(GL_CLIP_PLANE1);
			glClipPlanef(GL_CLIP_PLANE1, bottom);
			texture(0, 0, GL_MODULATE);
			quad();
			no_textures();
			check("two clip planes, texture", (const int[4][3]){ { 51, 51, 51 }, { 51, 51, 51 }, { 255, 0, 0 }, { 51, 51, 51 } }, 3);
		}
		glDisable(GL_CLIP_PLANE0);
		glDisable(GL_CLIP_PLANE1);
	}

	/* lights from the front: ambient + diffuse of each */
	for (int n = 1; n <= 3; n++) {
		static const char *const names[] = { "one light", "two lights", "three lights" };
		static const GLfloat none[4] = { 0, 0, 0, 1 }, diffuse[3][4] = { { 0.5f, 0, 0, 1 }, { 0, 0.25f, 0, 1 }, { 0, 0, 1, 1 } };
		static const GLfloat ambient[4] = { 0.1f, 0.1f, 0.1f, 1 }, white[4] = { 1, 1, 1, 1 };
		/* straight on, at 60 degrees, and close by */
		static const GLfloat from[3][4] = { { 0, 0, 1, 0 }, { 0.8660254f, 0, 0.5f, 0 }, { W / 4, H / 4, 0.01f, 1 } };
		begin(names[n - 1]);
		glEnable(GL_LIGHTING);
		glLightModelfv(GL_LIGHT_MODEL_AMBIENT, ambient);
		glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, white);
		for (int i = 0; i < n; i++) {
			glEnable(GL_LIGHT0 + i);
			glLightfv(GL_LIGHT0 + i, GL_AMBIENT, none);
			glLightfv(GL_LIGHT0 + i, GL_SPECULAR, none);
			glLightfv(GL_LIGHT0 + i, GL_DIFFUSE, diffuse[i]);
			glLightfv(GL_LIGHT0 + i, GL_POSITION, from[i]);
		}
		glEnableClientState(GL_NORMAL_ARRAY);
		glNormalPointer(GL_FLOAT, 0, kNormal);
		quad();
		glDisableClientState(GL_NORMAL_ARRAY);
		for (int i = 0; i < n; i++)
			glDisable(GL_LIGHT0 + i);
		glDisable(GL_LIGHTING);
		check(names[n - 1], (const int[4][3])ALL(153, n > 1 ? 57 : 26, 26), 3);
	}

	/* more uniforms than registers: eight lights, each a color of its own,
	 * alone and with two textures; then for each pixel */
	for (int t = 0; t < 3; t++) {
		static const char *const names[] = { "eight lights", "eight lights, two textures", "eight lights per pixel" };
		static const GLfloat none[4] = { 0, 0, 0, 1 }, white[4] = { 1, 1, 1, 1 }, front[4] = { 0, 0, 1, 0 };
		begin(names[t]);
		glEnable(GL_LIGHTING);
		glShadeModel(t == 2 ? GL_PHONG_WIN : GL_SMOOTH);
		glLightModelfv(GL_LIGHT_MODEL_AMBIENT, none);
		glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, white);
		for (int i = 0; i < 8; i++) {
			GLfloat d[4] = { i < 4 ? 0.2f : 0, i % 2 ? 0.1f * i / 2 : 0, i > 5 ? 0.3f : 0, 1 };
			glEnable(GL_LIGHT0 + i);
			glLightfv(GL_LIGHT0 + i, GL_AMBIENT, none);
			glLightfv(GL_LIGHT0 + i, GL_SPECULAR, none);
			glLightfv(GL_LIGHT0 + i, GL_DIFFUSE, d);
			glLightfv(GL_LIGHT0 + i, GL_POSITION, front);
		}
		if (t == 1) {
			texture(0, 0, GL_REPLACE);
			texture(1, 1, GL_MODULATE);
			glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_ADD);
		}
		glEnableClientState(GL_NORMAL_ARRAY);
		glNormalPointer(GL_FLOAT, 0, kNormal);
		quad();
		no_textures();
		glDisableClientState(GL_NORMAL_ARRAY);
		for (int i = 0; i < 8; i++)
			glDisable(GL_LIGHT0 + i);
		glDisable(GL_LIGHTING);
		glShadeModel(GL_SMOOTH);
		if (t == 1)
			check(names[t], (const int[4][3]){ { 64, 64, 255 }, { 255, 255, 255 }, { 255, 128, 128 }, { 255, 255, 255 } }, 3);
		else
			check(names[t], (const int[4][3])ALL(204, 204, 153), 3);
	}
}

static GLuint compile(GLenum type, const char *src)
{
	GLint ok = 0;
	GLuint s = glCreateShader(type);
	glShaderSource(s, 1, &src, NULL);
	glCompileShader(s);
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok)
		vgxTestLog("  %s: compile status %d", g_test, ok);
	return s;
}

static GLuint program(int cg, const char *vs, const char *fs)
{
	GLint ok = 0;
	GLuint p = glCreateProgram();
	glAttachShader(p, compile(cg ? GL_CG_VERTEX_SHADER_EXT : GL_VERTEX_SHADER, vs));
	glAttachShader(p, compile(cg ? GL_CG_FRAGMENT_SHADER_EXT : GL_FRAGMENT_SHADER, fs));
	glBindAttribLocation(p, 0, "aPos");
	glBindAttribLocation(p, 1, "aUv");
	glLinkProgram(p);
	glGetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok)
		vgxTestLog("  %s: link status %d", g_test, ok);
	return p;
}

static GLenum g_kind = GL_TEXTURE_2D;
static GLuint g_other, g_mips, g_cube;

/* a quad that a matrix moves right by half the screen, columns first as GL
 * has them */
static void draw_with(GLuint p, float amount)
{
	static const GLfloat pos[] = { -1, -1, 0, 1, -1, 0, -1, 1, 0, 1, 1, 0 };
	static const GLfloat move[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1 };
	static const GLfloat tint[4] = { 0.5f, 1, 0.5f, 1 };
	glUseProgram(p);
	glUniformMatrix4fv(glGetUniformLocation(p, "uMvp"), 1, GL_FALSE, move);
	glUniform4fv(glGetUniformLocation(p, "uTint"), 1, tint);
	glUniform1f(glGetUniformLocation(p, "uAmount"), amount);
	glUniform1i(glGetUniformLocation(p, "uTex"), 0);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(g_kind, g_other ? g_other : g_tex[0]);
	glEnableVertexAttribArray(0);
	glEnableVertexAttribArray(1);
	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, pos);
	glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, kUv);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	glDisableVertexAttribArray(0);
	glDisableVertexAttribArray(1);
	glUseProgram(0);
}

/* the same quad with another texture */
static void draw_tex(GLuint p, float amount, GLenum kind, GLuint tex)
{
	g_kind = kind;
	g_other = tex;
	draw_with(p, amount);
	g_other = 0;
	g_kind = GL_TEXTURE_2D;
}

/* 64x64 texels with mip levels, and the six sides of a cube. vitaGL makes the
 * levels itself, each texel the average of four. In every 4x4 texels the
 * first is red, the three next to it are black and the other twelve blue:
 * where the test looks, level 0 is red, level 1 a quarter of that, and the
 * rest 1/16 red and 3/4 blue. */
static void make_textures(void)
{
	static const unsigned char side[6][3] = { { 255, 0, 0 }, { 0, 255, 255 }, { 0, 255, 0 },
	                                          { 255, 0, 255 }, { 0, 0, 255 }, { 255, 255, 0 } };
	unsigned char t[64 * 64 * 4];
	glGenTextures(1, &g_mips);
	glBindTexture(GL_TEXTURE_2D, g_mips);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	for (int i = 0; i < 64 * 64; i++) {
		int a = i % 4, b = i / 64 % 4, first = a < 2 && b < 2;
		memcpy(t + 4 * i, (const unsigned char[4]){ a + b ? 0 : 255, 0, first ? 0 : 255, 255 }, 4);
	}
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
	glGenerateMipmap(GL_TEXTURE_2D);
	glGenTextures(1, &g_cube);
	glBindTexture(GL_TEXTURE_CUBE_MAP, g_cube);
	for (int s = 0; s < 6; s++) {
		for (int i = 0; i < 64 * 64; i++)
			memcpy(t + 4 * i, (const unsigned char[4]){ side[s][0], side[s][1], side[s][2], 255 }, 4);
		glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + s, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
	}
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

static void own_shaders(void)
{
	static const char glslV[] =
		"attribute vec3 aPos;\nattribute vec2 aUv;\nuniform mat4 uMvp;\nvarying vec2 vUv;\nvarying float vHeight;\n"
		"void main() {\n\tvUv = aUv;\n\tvHeight = aPos.y * 0.5 + 0.5;\n\tgl_Position = uMvp * vec4(aPos, 1.0);\n}\n";
	static const char glslF[] =
		"precision mediump float;\nuniform sampler2D uTex;\nuniform vec4 uTint;\nuniform float uAmount;\n"
		"varying vec2 vUv;\nvarying float vHeight;\nvec3 grey(vec3 c) { return vec3(dot(c, vec3(0.25, 0.5, 0.25))); }\n"
		"void main() {\n\tvec4 c = texture2D(uTex, fract(vUv + vec2(0.25, 0.0)));\n\tif (c.a < uAmount && vHeight > 0.5)\n\t\tdiscard;\n"
		"\tgl_FragColor = vec4(mix(grey(c.rgb), c.rgb, 0.5) * uTint.rgb, 1.0);\n}\n";
	/* the quad's middle, u 0.5, is at 3/4 of the screen: the texel right of
	 * the middle after the shift, 0,255,0 below and 255,255,255 above */
	begin("GLSL");
	GLuint p = program(0, glslV, glslF);
	draw_with(p, 0.1f);
	check("GLSL, a matrix, a texture, discard", (const int[4][3]){ { 51, 51, 51 }, { 51, 51, 51 }, { 51, 51, 51 }, { 32, 191, 32 } }, 3);
	begin("GLSL");
	draw_with(p, -1);
	check("GLSL, nothing discarded", (const int[4][3]){ { 51, 51, 51 }, { 128, 255, 128 }, { 51, 51, 51 }, { 32, 191, 32 } }, 3);

	static const char slopeF[] =
		"precision mediump float;\nuniform vec4 uTint;\nvarying vec2 vUv;\nvarying float vHeight;\n"
		"void main() {\n\tgl_FragColor = vec4(dFdx(vUv.x) * 240.0, abs(dFdy(vHeight)) * 136.0, uTint.a * 0.25, 1.0);\n}\n";
	begin("GLSL, dFdx");
	draw_with(program(0, glslV, slopeF), 0); /* 1 / 960 a pixel across, 1 / 544 down */
	check("GLSL, dFdx and dFdy", (const int[4][3]){ { 51, 51, 51 }, { 64, 64, 64 }, { 51, 51, 51 }, { 64, 64, 64 } }, 3);

	/* level 2 above and 1 below, and the last level through the bias */
	static const char lodF[] =
		"precision mediump float;\nuniform sampler2D uTex;\nvarying vec2 vUv;\nvarying float vHeight;\n"
		"void main() {\n\tvec4 a = texture2DLod(uTex, vUv, vUv.y > 0.5 ? 2.0 : 1.0);\n"
		"\tvec4 b = texture2D(uTex, vUv, 20.0);\n\tgl_FragColor = vec4(a.rgb * 0.5 + b.rgb * 0.25 + vHeight * 0.0, 1.0);\n}\n";
	begin("GLSL, mip levels");
	p = program(0, glslV, lodF);
	draw_tex(p, 0, GL_TEXTURE_2D, g_mips);
	check("GLSL, chosen mip levels", (const int[4][3]){ { 51, 51, 51 }, { 12, 0, 143 }, { 51, 51, 51 }, { 36, 0, 48 } }, 4);

	/* a cube with a color on each side: up, then down (vitaGL has the sides
	 * at -x and -y the other way round, with Sony's compiler too) */
	static const char cubeF[] =
		"precision mediump float;\nuniform samplerCube uTex;\nvarying vec2 vUv;\nvarying float vHeight;\n"
		"void main() {\n\tvec3 d = vec3(vUv.x - 0.5, vHeight - 0.5, 0.2);\n"
		"\tgl_FragColor = vec4(textureCube(uTex, d).rgb * 0.5 + textureCube(uTex, d.yxz).rgb * 0.25, 1.0);\n}\n";
	begin("GLSL, cube");
	draw_tex(program(0, glslV, cubeF), 0, GL_TEXTURE_CUBE_MAP, g_cube);
	check("GLSL, a cube map", (const int[4][3]){ { 51, 51, 51 }, { 64, 128, 0 }, { 51, 51, 51 }, { 64, 128, 191 } }, 3);

	/* which color of a list, worked out for each pixel */
	static const char listF[] =
		"precision mediump float;\nuniform vec4 uList[6];\nvarying vec2 vUv;\nvarying float vHeight;\n"
		"void main() {\n\tgl_FragColor = uList[int(vUv.y * 5.9)] + vHeight * 0.0;\n}\n";
	static const GLfloat list[24] = { 1, 0, 0, 1, 0, 0.5f, 0, 1, 0, 0, 1, 1, 1, 1, 0, 1, 0.25f, 0.5f, 0.75f, 1, 0, 1, 1, 1 };
	begin("GLSL, list");
	p = program(0, glslV, listF);
	glUseProgram(p);
	glUniform4fv(glGetUniformLocation(p, "uList"), 6, list);
	draw_with(p, 0);
	check("GLSL, an array indexed by a value", (const int[4][3]){ { 51, 51, 51 }, { 64, 128, 191 }, { 51, 51, 51 }, { 0, 128, 0 } }, 3);

	static const char cgV[] =
		"void main(float3 aPos, float2 aUv, uniform float4x4 uMvp, float4 out o : POSITION, float2 out t : TEXCOORD0) {\n"
		"\tt = aUv;\n\to = mul(float4(aPos, 1.0f), uMvp);\n}\n";
	static const char cgF[] =
		"float4 main(float2 t : TEXCOORD0, uniform sampler2D uTex, uniform float4 uTint, uniform float uAmount) : COLOR {\n"
		"\treturn float4(tex2D(uTex, t + float2(0.25f, 0.0f)).rgb * uTint.rgb * uAmount, 1.0f);\n}\n";
	begin("Cg");
	draw_with(program(1, cgV, cgF), 0.5f);
	check("Cg, a matrix, a texture", (const int[4][3]){ { 51, 51, 51 }, { 64, 128, 64 }, { 51, 51, 51 }, { 0, 128, 0 } }, 3);

	/* straight to the compiler: vitaGL (this build) stops when a shader
	 * can't be compiled, whoever compiles it */
	static const char wrong[] = "float4 main(float4 c : COLOR) : COLOR {\n\treturn c + nothing;\n}\n";
	uint32_t size = sizeof(wrong) - 1;
	g_test = "a mistake";
	g_errors = 0;
	int right = !__real_shark_compile_shader_extended(wrong, &size, SHARK_FRAGMENT_SHADER, SHARK_OPT_FAST, 1, 0, 1) &&
	            g_errors == 1 && g_errorLine == 2;
	shark_clear_output();
	vgxTestLog("%s a mistake is reported with its line", right ? "PASS" : "FAIL");
	g_pass += right;
	g_fail += !right;
}

#ifdef CODE_PAD
__attribute__((used)) static const char code_pad[CODE_PAD] = { 1 };
#endif

int main(void)
{
	vgxTestBegin(TAG);
	vglSetDisplayBufferCount(2);
	vglInitExtended(0x100000, W, H, 0x1000000, SCE_GXM_MULTISAMPLE_NONE);
	shark_install_log_cb(log_cb);
	shark_set_warnings_level(SHARK_WARN_HIGH);
	glGenTextures(2, g_tex);
	for (int i = 0; i < 2; i++) {
		glBindTexture(GL_TEXTURE_2D, g_tex[i]);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, kTexels[i]);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	}
	fixed_functions();
	make_textures();
	own_shaders();
	if (g_bad)
		g_fail++;
	vgxTestLog("%d passed, %d failed; %d shaders compiled, %d of them could not be", g_pass, g_fail, g_compiles, g_bad);
	vgxTestEnd(g_fail);
	sceKernelExitProcess(0);
	return 0;
}
