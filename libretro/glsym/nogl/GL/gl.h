/* GL/gl.h for a build that draws with Metal alone (HAVE_VKR_ALONE): what of
 * OpenGL the plugins name - its types, constants and the types of its
 * functions - from the core profile's header in this tree, and what that
 * one leaves out of older versions. No function is declared: they are all
 * pointers (libretro/glsym/glsym_gl.h), which such a build never fills in or
 * calls. */
#ifndef __gl_h_
#define __gl_h_

#include "glcorearb.h"

/* what the core profile dropped */
#define GL_CLAMP                          0x2900
#define GL_MAX_TEXTURE_UNITS              0x84E2
#define GL_LUMINANCE                      0x1909
#define GL_LUMINANCE8                     0x8040
#define GL_LUMINANCE8_ALPHA8              0x8045
#define GL_INTENSITY8                     0x804B

#endif
