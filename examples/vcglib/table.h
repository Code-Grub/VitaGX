/* The shaders built in (table.c, written by CMakeLists.txt). */
#ifndef VCGLIB_TABLE_H
#define VCGLIB_TABLE_H

typedef struct {
	const char *name;
	const unsigned char *source; /* no 0 at the end */
	const unsigned int *sourceSize;
	const unsigned char *gxp;
	const unsigned int *gxpSize;
} Shader;

extern const Shader kShaders[];
extern const int kShaderCount;

#endif
