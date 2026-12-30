/* The compiler on the console: a library with C functions, so that programs with other compiler settings can link it. */
#pragma once

#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { VSC_FRAGMENT = 1 };  /* a vertex shader without it */
enum { VSC_NO_HALF = 2 };   /* textures and colours with 32 bits, for depths */
enum { VSC_FULL = 4 };      /* the search of the PC version, which takes minutes here */

/* GLSL 450 in, GXP out. NULL if the shader is refused, message (may be NULL) then says why.
   The caller gives the result back with free(). One call at a time; the thread needs 1 MiB of stack. */
void* vsc_compile(const char* source, int flags, size_t* size, char* message, size_t message_size);

#ifdef __cplusplus
}
#endif
