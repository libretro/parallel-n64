#include <string.h>
#include <stdlib.h>
#include "OpenGL.h"
#include "ShaderCombiner.h"
#include "../../mupen64plus-video-gliden64/src/CombinerKeyJournal.h"
#include "Common.h"
#include "Textures.h"
#include "Config.h"
#include "gln64VkValues.h"
#include "../../Graphics/RDP/rdp_edge.h"

ShaderProgram *scProgramRoot = NULL;
ShaderProgram *scProgramCurrent = NULL;
int scProgramChanged = 0;
int scProgramCount = 0;

GLint _vertex_shader = 0;

int gln64_shared_shader = 0;
int gln64_three_point = 0;

/* The shared program: every combiner read from uniforms (its stages'
 * inputs, which run, fog and the alpha test), built at load. A combiner's
 * own program is never compiled on the draw path: with parallel shader
 * compiles one is started and the shared program draws until it has
 * linked; without, the key is kept for the next session to build at load
 * (AGENTS.md). 0: no shared program (the option off, or it did not link). */
static GLuint uber_program;
static UniformLocation uber_uniforms;
static GLint uber_ops_loc, uber_used_loc, uber_test_loc;
static int parallel_compile;
/* 1: everything through the shared program (tools: GLN64_COMBINER=uber,
 * with the option on) */
static int uber_only;

#ifndef GL_COMPLETION_STATUS_KHR
#define GL_COMPLETION_STATUS_KHR 0x91B1
#endif

/* The shade, and the fog that is the RDP's in its alpha, are taken evenly along
 * the screen: times W here, which the GPU then divides by W, and over the
 * same of 1 there. OpenGL.c cuts the triangles whose W is not above 0. */
#define SHADE_VARYING \
"varying highp vec4 vShadeColorW;                           \n" \
"varying highp float vShadeW;                               \n"

const char *_frag_header = "                                \n"
#if !defined(HAVE_OPENGLES) /* Desktop GL fix */
"#version 120                                               \n"
"#define highp                                              \n"
"#define lowp                                               \n"
"#define mediump                                            \n"
#else
RDP_EDGE_EXTENSION
#endif
RDP_EDGE_GLSL
"uniform sampler2D uTex0;                                   \n"\
"uniform sampler2D uTex1;                                   \n"\
"uniform sampler2D uTexNoise;                               \n"\
"uniform lowp vec4 uEnvColor;                               \n"\
"uniform lowp vec4 uPrimColor;                              \n"\
"uniform lowp vec4 uFogColor;                               \n"\
"uniform highp float uAlphaRef;                             \n"\
"uniform highp vec2 uAlphaEdge;                             \n"\
"uniform lowp float uPrimLODFrac;                           \n"\
"uniform lowp float uK4;                                    \n"\
"uniform lowp float uK5;                                    \n"\
"uniform lowp vec4 uKeyCenter;                              \n"\
"uniform lowp vec4 uKeyScale;                               \n"\
"                                                           \n"\
SHADE_VARYING
"#define vShadeColor (vShadeColorW / vShadeW)               \n"
"varying mediump vec2 vTexCoord0;                           \n"\
"varying mediump vec2 vTexCoord1;                           \n"\
"                                                           \n"\
"void main()                                                \n"\
"{                                                          \n"\
"lowp vec4 lFragColor;                                      \n";


/* How a program reads its textures, put before its main: as GL filters them,
 * or, the option on and uThreePoint set for the tile, from the three texels
 * the RDP takes, the texture itself set to GL_NEAREST */
static const char *_read_texel =
"#define readTexel(tex, coord, t) texture2D(tex, coord)     \n";
static const char *_read_texel_3point =
"uniform mediump vec2 uCacheScale[2];                       \n"
"uniform mediump vec2 uThreePoint;                          \n"
"lowp vec4 filterTexel(sampler2D tex, mediump vec2 coord, mediump vec2 scale, mediump float on) \n"
"{                                                          \n"
"if (on < 0.5) return texture2D(tex, coord);                \n"
"mediump vec2 o = fract(coord / scale - vec2(0.5));         \n"
"o -= step(1.0, o.x + o.y);                                 \n"
"lowp vec4 c0 = texture2D(tex, coord - o * scale);          \n"
"lowp vec4 c1 = texture2D(tex, coord - vec2(o.x - sign(o.x), o.y) * scale); \n"
"lowp vec4 c2 = texture2D(tex, coord - vec2(o.x, o.y - sign(o.y)) * scale); \n"
"return c0 + abs(o.x) * (c1 - c0) + abs(o.y) * (c2 - c0);   \n"
"}                                                          \n"
"#define readTexel(tex, coord, t) filterTexel(tex, coord, uCacheScale[t], uThreePoint[t]) \n";

static const char *read_texel_text(void)
{
   return config.texture.bilinearMode == BILINEAR_3POINT ? _read_texel_3point : _read_texel;
}

/* What the shared program adds before its main: the combiner, and each of
 * Combiner.h's inputs as the GL text below reads it, a colour its .rgb, an
 * alpha its .a */
static const char *_uber_inputs =
"uniform int uOps[16];                                      \n"
"uniform lowp vec4 uUsed;                                   \n"
"uniform lowp vec4 uTest;                                   \n"
"lowp vec4 pick(int s, lowp vec4 c, lowp vec4 t0, lowp vec4 t1, lowp vec4 n) \n"
"{                                                          \n"
"if (s == 0) return c;                                      \n"
"if (s == 1) return t0;                                     \n"
"if (s == 2) return t1;                                     \n"
"if (s == 3) return uPrimColor;                             \n"
"if (s == 4) return vShadeColor;                            \n"
"if (s == 5) return uEnvColor;                              \n"
"if (s == 6) return uKeyCenter;                             \n"
"if (s == 7) return uKeyScale;                              \n"
"if (s == 8) return vec4(c.a);                              \n"
"if (s == 9) return vec4(t0.a);                             \n"
"if (s == 10) return vec4(t1.a);                            \n"
"if (s == 11) return vec4(uPrimColor.a);                    \n"
"if (s == 12) return vec4(vShadeColor.a);                   \n"
"if (s == 13) return vec4(uEnvColor.a);                     \n"
"if (s == 15) return vec4(uPrimLODFrac);                    \n"
"if (s == 16) return n;                                     \n"
"if (s == 17) return vec4(uK4);                             \n"
"if (s == 18) return vec4(uK5);                             \n"
"if (s == 19) return vec4(1.0);                             \n"
"return vec4(0.0);                                          \n"
"}                                                          \n";

#define UBER_STAGE(i, sw) \
"(pick(uOps[" #i "*4], lFragColor, lTex0, lTex1, lNoise)." sw " - pick(uOps[" #i "*4+1], lFragColor, lTex0, lTex1, lNoise)." sw ") * " \
"pick(uOps[" #i "*4+2], lFragColor, lTex0, lTex1, lNoise)." sw " + pick(uOps[" #i "*4+3], lFragColor, lTex0, lTex1, lNoise)." sw ";\n"

/* its main, after _frag_header's start of it: the text written for a
 * combiner, each choice read from the uniforms */
static const char *_uber_body =
"lFragColor = vec4(0.0);                                    \n"
"lowp vec4 lTex0 = readTexel(uTex0, vTexCoord0, 0);         \n"
"lowp vec4 lTex1 = readTexel(uTex1, vTexCoord1, 1);         \n"
"lowp vec4 lNoise = texture2D(uTexNoise, (1.0 / 1024.0) * gl_FragCoord.st); \n"
"if (uUsed.x > 0.5) lFragColor.rgb = " UBER_STAGE(0, "rgb")
"if (uUsed.y > 0.5) lFragColor.a = " UBER_STAGE(1, "a")
"if (uUsed.z > 0.5) lFragColor.rgb = " UBER_STAGE(2, "rgb")
"if (uUsed.w > 0.5) lFragColor.a = " UBER_STAGE(3, "a")
"gl_FragColor = lFragColor;                                 \n"
"if (uTest.x > 4.5)                                         \n"
"   gl_FragColor.rgb = mix(gl_FragColor.rgb, uFogColor.rgb, uFogColor.a); \n"
"else if (uTest.x > 3.5)                                    \n"
"   gl_FragColor.rgb = mix(uFogColor.rgb, gl_FragColor.rgb, gl_FragColor.a); \n"
"else if (uTest.x > 2.5)                                    \n"
"   gl_FragColor.rgb = mix(gl_FragColor.rgb, uFogColor.rgb, gl_FragColor.a); \n"
"else if (uTest.x > 1.5)                                    \n"
"   gl_FragColor.rgb = uFogColor.rgb;                       \n"
"else if (uTest.x > 0.5)                                    \n"
"   gl_FragColor.rgb = mix(gl_FragColor.rgb, uFogColor.rgb, vShadeColor.a); \n"
"if (uTest.y > 0.5)                                         \n"
"{                                                          \n"
"   highp float least = edgeLeast(gl_FragColor.a, uAlphaRef, uAlphaEdge); \n"
"   bool failed = uTest.z > 0.5 ? gl_FragColor.a < least : gl_FragColor.a <= least; \n"
"   if (failed)                                             \n"
"   {                                                       \n"
"      if (uTest.w > 0.5) gl_FragColor.a = 0.0;             \n"
"      else discard;                                        \n"
"   }                                                       \n"
"}                                                          \n"
"}                                                          \n";

const char *_vert = "                                       \n"
#if !defined(HAVE_OPENGLES) /* Desktop GL fix */
"#version 120                                               \n"
"#define highp                                              \n"
"#define lowp                                               \n"
"#define mediump                                            \n"
#endif
"attribute highp vec4 	aPosition;                          \n"\
"attribute lowp vec4 	aColor;                             \n"\
"attribute highp vec2   aTexCoord0;                         \n"\
"attribute highp vec2   aTexCoord1;                         \n"\
"                                                           \n"\
"uniform float 			uRenderState;                       \n"\
"                                                           \n"\
"uniform mediump vec2 	uTexScale;                          \n"\
"uniform mediump vec2 	uTexOffset[2];                      \n"\
"uniform mediump vec2 	uCacheShiftScale[2];                \n"\
"uniform mediump vec2 	uCacheScale[2];                     \n"\
"uniform mediump vec2 	uCacheOffset[2];                    \n"\
"                                                           \n"\
SHADE_VARYING
"varying mediump vec2 	vTexCoord0;                         \n"\
"varying mediump vec2 	vTexCoord1;                         \n"\
"                                                           \n"\
"void main()                                                \n"\
"{                                                          \n"\
"gl_Position = aPosition;                                   \n"\
"highp float w = max(aPosition.w, 1.0 / 65536.0);           \n"\
"vShadeColorW = aColor * w;                                 \n"\
"vShadeW = w;                                               \n"\
"                                                           \n"\
"if (uRenderState == 1.0)                                   \n"\
"{                                                          \n"\
"vTexCoord0 = (aTexCoord0 * (uTexScale[0] *                 \n"\
"           uCacheShiftScale[0]) + (uCacheOffset[0] -       \n"\
"           uTexOffset[0])) * uCacheScale[0];               \n"\
"vTexCoord1 = (aTexCoord0 * (uTexScale[1] *                 \n"\
"           uCacheShiftScale[1]) + (uCacheOffset[1] -       \n"\
"           uTexOffset[1])) * uCacheScale[1];               \n"\
"}                                                          \n"\
"else                                                       \n"\
"{                                                          \n"\
"vTexCoord0 = aTexCoord0;                                   \n"\
"vTexCoord1 = aTexCoord1;                                   \n"\
"}                                                          \n"\
"                                                           \n";

const char * _vertzhack = "                                 \n"\
"if (uRenderState == 1.0)                                   \n"\
"{                                                          \n"\
"gl_Position.z = (gl_Position.z + gl_Position.w*9.0) * 0.1; \n"\
"}                                                          \n";


static const char * _color_param_str(int param)
{
   switch(param)
   {
      case COMBINED:          return "lFragColor.rgb";
      case TEXEL0:            return "lTex0.rgb";
      case TEXEL1:            return "lTex1.rgb";
      case PRIMITIVE:         return "uPrimColor.rgb";
      case SHADE:             return "vShadeColor.rgb";
      case ENVIRONMENT:       return "uEnvColor.rgb";
      case CENTER:            return "uKeyCenter.rgb";
      case SCALE:             return "uKeyScale.rgb";
      case COMBINED_ALPHA:    return "vec3(lFragColor.a)";
      case TEXEL0_ALPHA:      return "vec3(lTex0.a)";
      case TEXEL1_ALPHA:      return "vec3(lTex1.a)";
      case PRIMITIVE_ALPHA:   return "vec3(uPrimColor.a)";
      case SHADE_ALPHA:       return "vec3(vShadeColor.a)";
      case ENV_ALPHA:         return "vec3(uEnvColor.a)";
      case LOD_FRACTION:      return "vec3(0.0)";
      case PRIM_LOD_FRAC:     return "vec3(uPrimLODFrac)";
      case NOISE:             return "lNoise.rgb";
      case K4:                return "vec3(uK4)";
      case K5:                return "vec3(uK5)";
      case ONE:               return "vec3(1.0)";
      case ZERO:              return "vec3(0.0)";
      default:
                              return "vec3(0.0)";
   }
}

static const char * _alpha_param_str(int param)
{
   switch(param)
   {
      case COMBINED:          return "lFragColor.a";
      case TEXEL0:            return "lTex0.a";
      case TEXEL1:            return "lTex1.a";
      case PRIMITIVE:         return "uPrimColor.a";
      case SHADE:             return "vShadeColor.a";
      case ENVIRONMENT:       return "uEnvColor.a";
      case CENTER:            return "0.0";
      case SCALE:             return "0.0";
      case COMBINED_ALPHA:    return "lFragColor.a";
      case TEXEL0_ALPHA:      return "lTex0.a";
      case TEXEL1_ALPHA:      return "lTex1.a";
      case PRIMITIVE_ALPHA:   return "uPrimColor.a";
      case SHADE_ALPHA:       return "vShadeColor.a";
      case ENV_ALPHA:         return "uEnvColor.a";
      case LOD_FRACTION:      return "0.0";
      case PRIM_LOD_FRAC:     return "uPrimLODFrac";
      case NOISE:             return "lNoise.a";
      case K4:                return "uK4";
      case K5:                return "uK5";
      case ONE:               return "1.0";
      case ZERO:              return "0.0";
      default:
                              return "0.0";
   }
}

static int program_compare(ShaderProgram *prog, DecodedMux *dmux, uint32_t flags)
{
   if (prog)
      return ((prog->combine.mux == dmux->combine.mux) && (prog->flags == flags));
   return 1;
}

static void glcompiler_error(GLint shader)
{
   int len = 0, i;
   char* log;

   glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &len);
   if (len <= 0 || !(log = (char*) malloc(len + 1)))
   {
      LOG(LOG_ERROR, "COMPILE ERROR (no log available) \n");
      return;
   }
   glGetShaderInfoLog(shader, len, &i, log);
   log[len] = 0;
   LOG(LOG_ERROR, "COMPILE ERROR: %s \n", log);
   free(log);
}

static void gllinker_error(GLint program)
{
   int len = 0, i;
   char* log;

   glGetProgramiv(program, GL_INFO_LOG_LENGTH, &len);
   if (len <= 0 || !(log = (char*) malloc(len + 1)))
   {
      LOG(LOG_ERROR, "LINK ERROR (no log available) \n");
      return;
   }
   glGetProgramInfoLog(program, len, &i, log);
   log[len] = 0;
   LOG(LOG_ERROR, "LINK ERROR: %s \n", log);
   free(log);
}

static void locate_attributes(ShaderProgram *p)
{
   glBindAttribLocation(p->program, SC_POSITION,   "aPosition");
   glBindAttribLocation(p->program, SC_COLOR,      "aColor");
   glBindAttribLocation(p->program, SC_TEXCOORD0,  "aTexCoord0");
   glBindAttribLocation(p->program, SC_TEXCOORD1,  "aTexCoord1");
}

#define LocateUniform(A) \
    p->uniforms.A.loc = glGetUniformLocation(p->program, #A);

/* on Vulkan: each uniform's place in the shared program's block */
static void place_uniforms(ShaderProgram *p)
{
   p->uniforms.uTex0.loc = p->uniforms.uTex1.loc = p->uniforms.uTexNoise.loc = -1;
   p->uniforms.uEnvColor.loc        = GLN64_VK_ENV;
   p->uniforms.uPrimColor.loc       = GLN64_VK_PRIM;
   p->uniforms.uPrimLODFrac.loc     = GLN64_VK_PRIM_LOD;
   p->uniforms.uK4.loc              = GLN64_VK_K4;
   p->uniforms.uK5.loc              = GLN64_VK_K5;
   p->uniforms.uKeyCenter.loc       = GLN64_VK_KEY_CENTER;
   p->uniforms.uKeyScale.loc        = GLN64_VK_KEY_SCALE;
   p->uniforms.uFogColor.loc        = GLN64_VK_FOG_COLOR;
   p->uniforms.uRenderState.loc     = GLN64_VK_RENDER;
   p->uniforms.uAlphaRef.loc        = GLN64_VK_ALPHA_REF;
   p->uniforms.uAlphaEdge.loc       = GLN64_VK_ALPHA_EDGE;
   p->uniforms.uTexScale.loc        = GLN64_VK_TEX_SCALE;
   p->uniforms.uThreePoint.loc      = GLN64_VK_THREE_POINT;
   p->uniforms.uTexOffset[0].loc    = GLN64_VK_TEX_OFFSET;
   p->uniforms.uTexOffset[1].loc    = GLN64_VK_TEX_OFFSET + 2;
   p->uniforms.uCacheShiftScale[0].loc = GLN64_VK_SHIFT_SCALE;
   p->uniforms.uCacheShiftScale[1].loc = GLN64_VK_SHIFT_SCALE + 2;
   p->uniforms.uCacheScale[0].loc   = GLN64_VK_CACHE_SCALE;
   p->uniforms.uCacheScale[1].loc   = GLN64_VK_CACHE_SCALE + 2;
   p->uniforms.uCacheOffset[0].loc  = GLN64_VK_CACHE_OFF;
   p->uniforms.uCacheOffset[1].loc  = GLN64_VK_CACHE_OFF + 2;
}

/* What the shared program (on Vulkan, or on GL) is given to draw as the
 * GL program written below does: each stage the GL text writes, its four inputs, and
 * fog and the alpha test as it tests */
static void vk_combiner(ShaderProgram *prog, const DecodedMux *dmux, int flags)
{
   int i;
   for (i = 0; i < 4; i++)
   {
      prog->vk_ops[4 * i + 0] = dmux->decode[i].sa;
      prog->vk_ops[4 * i + 1] = dmux->decode[i].sb;
      prog->vk_ops[4 * i + 2] = dmux->decode[i].m;
      prog->vk_ops[4 * i + 3] = dmux->decode[i].a;
   }
   prog->vk_flags = 0;
   for (i = 0; i < ((flags & SC_2CYCLE) ? 4 : 2); i++)
      if ((dmux->flags & (1 << i)) == 0)
         prog->vk_flags |= GLN64_VK_USED0 << i;
   /* a stage not used reads nothing: one key for all it could have had */
   for (i = 0; i < 16; i++)
      if (!(prog->vk_flags & (GLN64_VK_USED0 << (i >> 2))))
         prog->vk_ops[i] = ZERO;
   prog->vk_own = 0;
   if (config.texture.bilinearMode == BILINEAR_3POINT)
      prog->vk_flags |= GLN64_VK_3POINT;
   if (flags & SC_FOGENABLED)
      prog->vk_flags |= GLN64_VK_FOG;
   if (flags & SC_BLENDCOLOR)
      prog->vk_flags |= GLN64_VK_BLENDCOLOR;
   if (flags & SC_BLENDFROM)
      prog->vk_flags |= GLN64_VK_BLENDFROM;
   if (flags & SC_BLENDTO)
      prog->vk_flags |= GLN64_VK_BLENDTO;
   if (flags & SC_BLENDGOES)
      prog->vk_flags |= GLN64_VK_BLENDGOES;
   if (flags & SC_ALPHAENABLED)
   {
      prog->vk_flags |= GLN64_VK_ALPHA;
      if (flags & SC_ALPHAGREATER)
         prog->vk_flags |= GLN64_VK_GREATER;
      if (config.hackAlpha)
         prog->vk_flags |= GLN64_VK_HACK;
   }
}

static void locate_uniforms(ShaderProgram *p)
{
   LocateUniform(uTex0);
   LocateUniform(uTex1);
   LocateUniform(uTexNoise);
   LocateUniform(uEnvColor);
   LocateUniform(uPrimColor);
   LocateUniform(uPrimLODFrac);
   LocateUniform(uK4);
   LocateUniform(uK5);
   LocateUniform(uKeyCenter);
   LocateUniform(uKeyScale);
   LocateUniform(uFogColor);
   LocateUniform(uRenderState);
   LocateUniform(uAlphaRef);
   LocateUniform(uAlphaEdge);
   LocateUniform(uTexScale);
   LocateUniform(uThreePoint);
   LocateUniform(uTexOffset[0]);
   LocateUniform(uTexOffset[1]);
   LocateUniform(uCacheShiftScale[0]);
   LocateUniform(uCacheShiftScale[1]);
   LocateUniform(uCacheScale[0]);
   LocateUniform(uCacheScale[1]);
   LocateUniform(uCacheOffset[0]);
   LocateUniform(uCacheOffset[1]);
}

/* uThreePoint, once the textures the program reads are set */
void ShaderCombiner_UpdateThreePoint(void)
{
   if (config.texture.bilinearMode == BILINEAR_3POINT)
      SC_ForceUniform2f(uThreePoint,
            cache.current[0] && TextureCache_ThreePoint(cache.current[0]) ? 1.0f : 0.0f,
            cache.current[1] && TextureCache_ThreePoint(cache.current[1]) ? 1.0f : 0.0f);
}

/* what uFogColor holds: with one of SC_BLENDERS, the blender's own color */
static const float *fog_color(void)
{
   const float *c = Combiner_BlendColor();
   return c ? c : &gDP.fogColor.r;
}

/* rdp_edge.h's edge: an N64 pixel's size, 0 where the alpha test is no edge's */
static void alpha_edge(float *edge)
{
   const bool is = gDP.otherMode.cycleType < G_CYC_COPY && GDP_CVG_ALPHA_EDGE(gDP.otherMode);
   edge[0] = is ? OGL.scaleX : 0.0f;
   edge[1] = is ? OGL.scaleY : 0.0f;
}

static void force_uniforms(void)
{
   float offsetS, offsetT, edge[2];

   SC_ForceUniform1i(uTex0, 0);
   SC_ForceUniform1i(uTex1, 1);
   SC_ForceUniform1i(uTexNoise, 2);
   SC_ForceUniform4fv(uEnvColor, &gDP.envColor.r);
   SC_ForceUniform4fv(uPrimColor, &gDP.primColor.r);
   SC_ForceUniform1f(uPrimLODFrac, gDP.primColor.l);
   ShaderCombiner_UpdateConvertColor();
   ShaderCombiner_UpdateKeyColor();
   SC_ForceUniform4fv(uFogColor, fog_color());
   SC_ForceUniform1f(uRenderState, (float) OGL.renderState);
   SC_ForceUniform1f(uAlphaRef, ShaderCombiner_AlphaRef());
   alpha_edge(edge);
   SC_ForceUniform2f(uAlphaEdge, edge[0], edge[1]);
   SC_ForceUniform2f(uTexScale, gSP.texture.scales, gSP.texture.scalet);

   if (gSP.textureTile[0])
      SC_ForceUniform2f(uTexOffset[0], gSP.textureTile[0]->fuls, gSP.textureTile[0]->fult);
   else
      SC_ForceUniform2f(uTexOffset[0], 0.0f, 0.0f);

   if (gSP.textureTile[1])
      SC_ForceUniform2f(uTexOffset[1], gSP.textureTile[1]->fuls, gSP.textureTile[1]->fult);
   else
      SC_ForceUniform2f(uTexOffset[1], 0.0f, 0.0f);

   if (cache.current[0])
   {
      SC_ForceUniform2f(uCacheShiftScale[0], cache.current[0]->shiftScaleS, cache.current[0]->shiftScaleT);
      SC_ForceUniform2f(uCacheScale[0], cache.current[0]->scaleS, cache.current[0]->scaleT);
      TextureCache_Offset(cache.current[0], &offsetS, &offsetT);
      SC_ForceUniform2f(uCacheOffset[0], offsetS, offsetT);
   }
   else
   {
      SC_ForceUniform2f(uCacheShiftScale[0], 1.0f, 1.0f);
      SC_ForceUniform2f(uCacheScale[0], 1.0f, 1.0f);
      SC_ForceUniform2f(uCacheOffset[0], 0.0f, 0.0f);
   }

   if (cache.current[1])
   {
      SC_ForceUniform2f(uCacheShiftScale[1], cache.current[1]->shiftScaleS, cache.current[1]->shiftScaleT);
      SC_ForceUniform2f(uCacheScale[1], cache.current[1]->scaleS, cache.current[1]->scaleT);
      TextureCache_Offset(cache.current[1], &offsetS, &offsetT);
      SC_ForceUniform2f(uCacheOffset[1], offsetS, offsetT);
   }
   else
   {
      SC_ForceUniform2f(uCacheShiftScale[1], 1.0f, 1.0f);
      SC_ForceUniform2f(uCacheScale[1], 1.0f, 1.0f);
      SC_ForceUniform2f(uCacheOffset[1], 0.0f, 0.0f);
   }
   ShaderCombiner_UpdateThreePoint();
}

static combiner_journal_t *sc_journal = NULL;

void ShaderCombiner_OpenJournal(const char *path, const char *game)
{
   sc_journal = combiner_journal_open_game(path, 2u, game);
}

/* the shared program's uniforms, for a combiner it draws */
static void uber_upload(const ShaderProgram *prog)
{
   GLint ops[16];
   int i;
   for (i = 0; i < 16; i++)
      ops[i] = prog->vk_ops[i];
   glUniform1iv(uber_ops_loc, 16, ops);
   glUniform4f(uber_used_loc,
         (prog->vk_flags & (GLN64_VK_USED0 << 0)) ? 1.0f : 0.0f,
         (prog->vk_flags & (GLN64_VK_USED0 << 1)) ? 1.0f : 0.0f,
         (prog->vk_flags & (GLN64_VK_USED0 << 2)) ? 1.0f : 0.0f,
         (prog->vk_flags & (GLN64_VK_USED0 << 3)) ? 1.0f : 0.0f);
   glUniform4f(uber_test_loc,
         (prog->vk_flags & GLN64_VK_BLENDGOES) ? 5.0f : (prog->vk_flags & GLN64_VK_BLENDTO) ? 4.0f : (prog->vk_flags & GLN64_VK_BLENDFROM) ? 3.0f :
         (prog->vk_flags & GLN64_VK_BLENDCOLOR) ? 2.0f : (prog->vk_flags & GLN64_VK_FOG) ? 1.0f : 0.0f,
         (prog->vk_flags & GLN64_VK_ALPHA) ? 1.0f : 0.0f,
         (prog->vk_flags & GLN64_VK_GREATER) ? 1.0f : 0.0f,
         (prog->vk_flags & GLN64_VK_HACK) ? 1.0f : 0.0f);
}

/* A combiner whose own program was linking behind: drawn by it from now
 * if that is done (and linked; if not, the shared program draws it on). */
static int own_ready(ShaderProgram *prog)
{
   GLint done = 0;
   if (prog->pending != 1)
      return !prog->pending;
   glGetProgramiv(prog->program, GL_COMPLETION_STATUS_KHR, &done);
   if (!done)
      return 0;
   glDeleteShader(prog->fragment);
   glGetProgramiv(prog->program, GL_LINK_STATUS, &done);
   if (!done)
   {
      gllinker_error(prog->program);
      prog->pending = 2;
      return 0;
   }
   locate_uniforms(prog);
   prog->pending = 0;
   return 1;
}

/* @draw: met by a draw. There, with the shared program, nothing is
 * compiled or waited for: the shared program draws it while its own is
 * linked behind where the driver can, else all session. */
static ShaderProgram *ShaderCombiner_Compile(DecodedMux *dmux, int flags, int draw)
{
   int i, j;
   GLint success, len[1];
   char frag[8192], *src[1], *buffer;
   const char *main_at;
   ShaderProgram *prog;

   buffer = (char*)frag;
   prog = (ShaderProgram*) malloc(sizeof(ShaderProgram));
   if (!prog)
      return NULL;

   prog->left = prog->right = NULL;
   prog->usesT0 = prog->usesT1 = prog->usesCol = prog->usesNoise = 0;
   prog->combine = dmux->combine;
   prog->flags = flags;
   prog->vertex = _vertex_shader;
   prog->pending = 0;

   for(i = 0; i < ((flags & SC_2CYCLE) ? 4 : 2); i++)
   {
      //make sure were not ignoring cycle:
      if ((dmux->flags&(1<<i)) == 0)
      {
         {
            prog->usesT0 |= (dmux->decode[i].sa == TEXEL0 || dmux->decode[i].sa == TEXEL0_ALPHA);
            prog->usesT1 |= (dmux->decode[i].sa == TEXEL1 || dmux->decode[i].sa == TEXEL1_ALPHA);
            prog->usesCol |= (dmux->decode[i].sa == SHADE || dmux->decode[i].sa == SHADE_ALPHA);
            prog->usesNoise |= (dmux->decode[i].sa == NOISE);

            prog->usesT0 |= (dmux->decode[i].sb == TEXEL0 || dmux->decode[i].sb == TEXEL0_ALPHA);
            prog->usesT1 |= (dmux->decode[i].sb == TEXEL1 || dmux->decode[i].sb == TEXEL1_ALPHA);
            prog->usesCol |= (dmux->decode[i].sb == SHADE || dmux->decode[i].sb == SHADE_ALPHA);
            prog->usesNoise |= (dmux->decode[i].sb == NOISE);

            prog->usesT0 |= (dmux->decode[i].m == TEXEL0 || dmux->decode[i].m == TEXEL0_ALPHA);
            prog->usesT1 |= (dmux->decode[i].m == TEXEL1 || dmux->decode[i].m == TEXEL1_ALPHA);
            prog->usesCol |= (dmux->decode[i].m == SHADE || dmux->decode[i].m == SHADE_ALPHA);
            prog->usesNoise |= (dmux->decode[i].m == NOISE);

            prog->usesT0 |= (dmux->decode[i].a == TEXEL0 || dmux->decode[i].a == TEXEL0_ALPHA);
            prog->usesT1 |= (dmux->decode[i].a == TEXEL1 || dmux->decode[i].a == TEXEL1_ALPHA);
            prog->usesCol |= (dmux->decode[i].a == SHADE || dmux->decode[i].a == SHADE_ALPHA);
            prog->usesNoise |= (dmux->decode[i].a == NOISE);
         }
      }
   }

   vk_combiner(prog, dmux, flags);
   /* on Vulkan nothing is compiled: the shared program draws it */
   if (GLN64_ON_VK)
   {
      prog->program = prog->fragment = 0;
      place_uniforms(prog);
      return prog;
   }
   /* the shared program's uniforms until its own has linked */
   if (uber_program && draw)
   {
      prog->uniforms = uber_uniforms;
      prog->program = prog->fragment = 0;
      prog->pending = 2;
      if (!parallel_compile || uber_only)
         return prog;
      prog->pending = 1;
   }

   main_at = strstr(_frag_header, "void main()");
   buffer += sprintf(buffer, "%.*s%s%s", (int)(main_at - _frag_header), _frag_header, read_texel_text(), main_at);
   if (prog->usesT0)
      buffer += sprintf(buffer, "lowp vec4 lTex0 = readTexel(uTex0, vTexCoord0, 0); \n");
   if (prog->usesT1)
      buffer += sprintf(buffer, "lowp vec4 lTex1 = readTexel(uTex1, vTexCoord1, 1); \n");
   if (prog->usesNoise)
      buffer += sprintf(buffer, "lowp vec4 lNoise = texture2D(uTexNoise, (1.0 / 1024.0) * gl_FragCoord.st); \n");

   for(i = 0; i < ((flags & SC_2CYCLE) ? 2 : 1); i++)
   {
      if ((dmux->flags&(1<<(i*2))) == 0)
      {
         buffer += sprintf(buffer, "lFragColor.rgb = (%s - %s) * %s + %s; \n",
               _color_param_str(dmux->decode[i*2].sa),
               _color_param_str(dmux->decode[i*2].sb),
               _color_param_str(dmux->decode[i*2].m),
               _color_param_str(dmux->decode[i*2].a)
               );
      }

      if ((dmux->flags&(1<<(i*2+1))) == 0)
      {
         buffer += sprintf(buffer, "lFragColor.a = (%s - %s) * %s + %s; \n",
               _alpha_param_str(dmux->decode[i*2+1].sa),
               _alpha_param_str(dmux->decode[i*2+1].sb),
               _alpha_param_str(dmux->decode[i*2+1].m),
               _alpha_param_str(dmux->decode[i*2+1].a)
               );
      }
      buffer += sprintf(buffer, "gl_FragColor = lFragColor; \n");
   };

   //fog
   if (flags&SC_FOGENABLED)
   {
      buffer += sprintf(buffer, "gl_FragColor.rgb = mix(gl_FragColor.rgb, uFogColor.rgb, vShadeColor.a); \n");
   }

   if (flags&SC_BLENDCOLOR)
      buffer += sprintf(buffer, "gl_FragColor.rgb = uFogColor.rgb; \n");
   if (flags&SC_BLENDFROM)
      buffer += sprintf(buffer, "gl_FragColor.rgb = mix(gl_FragColor.rgb, uFogColor.rgb, gl_FragColor.a); \n");
   if (flags&SC_BLENDTO)
      buffer += sprintf(buffer, "gl_FragColor.rgb = mix(uFogColor.rgb, gl_FragColor.rgb, gl_FragColor.a); \n");
   if (flags&SC_BLENDGOES)
      buffer += sprintf(buffer, "gl_FragColor.rgb = mix(gl_FragColor.rgb, uFogColor.rgb, uFogColor.a); \n");

   //alpha function
   if (flags&SC_ALPHAENABLED)
   {
      if (flags&SC_ALPHAGREATER)
         buffer += sprintf(buffer, "if (gl_FragColor.a < edgeLeast(gl_FragColor.a, uAlphaRef, uAlphaEdge)) %s;\n", config.hackAlpha ? "gl_FragColor.a = 0" : "discard");
      else
         buffer += sprintf(buffer, "if (gl_FragColor.a <= uAlphaRef) %s;\n", config.hackAlpha ? "gl_FragColor.a = 0" : "discard");
   }
   buffer += sprintf(buffer, "} \n\n");
   *buffer = 0;

   prog->program = glCreateProgram();

   //Compile:

   src[0] = frag;
   len[0] = MIN(8192, strlen(frag));
   prog->fragment = glCreateShader(GL_FRAGMENT_SHADER);

   glShaderSource(prog->fragment, 1, (const char**) src, len);
   glCompileShader(prog->fragment);


   glGetShaderiv(prog->fragment, GL_COMPILE_STATUS, &success);
   if (!success)
      glcompiler_error(prog->fragment);

   //link
   locate_attributes(prog);
   glAttachShader(prog->program, prog->fragment);
   glAttachShader(prog->program, prog->vertex);
   glLinkProgram(prog->program);
   /* asked nothing: it links behind, own_ready() asking when it is done */
   if (prog->pending)
      return prog;
   glGetProgramiv(prog->program, GL_LINK_STATUS, &success);
   if (!success)
      gllinker_error(prog->program);

   //remove fragment shader:
   glDeleteShader(prog->fragment);

   locate_uniforms(prog);
   return prog;
}

void ShaderCombiner_UpdateAlphaTest(void)
{
   float edge[2];
   alpha_edge(edge);
   SC_SetUniform1f(uAlphaRef, ShaderCombiner_AlphaRef());
   SC_SetUniform2f(uAlphaEdge, edge[0], edge[1]);
}

void ShaderCombiner_UpdateBlendColor(void)
{
   SC_SetUniform1f(uAlphaRef, ShaderCombiner_AlphaRef());
   ShaderCombiner_UpdateFogColor();
}

void ShaderCombiner_UpdateEnvColor(void)
{
   SC_SetUniform4fv(uEnvColor, &gDP.envColor.r);
}

/* what alpha is to have: a copy's is a bit, but to a frame buffer of 8 bits */
float ShaderCombiner_AlphaRef(void)
{
   if (gDP.otherMode.cycleType == G_CYC_COPY)
      return gDP.colorImage.size == G_IM_SIZ_8b ? gDP.blendColor.a : 0.5f;
   return Combiner_AlphaCut();
}

void ShaderCombiner_UpdateFogColor(void)
{
   SC_SetUniform4fv(uFogColor, fog_color());
}

/* (a YUV texture is made RGB by K0 to K3 as it is loaded, the rest left to
 * the combiner, as on the RDP) */
void ShaderCombiner_UpdateConvertColor(void)
{
   SC_SetUniform1f(uK4, gDP.convert.k4 * 0.0039215689f);
   SC_SetUniform1f(uK5, gDP.convert.k5 * 0.0039215689f);
}

void ShaderCombiner_UpdatePrimColor(void)
{
   SC_SetUniform4fv(uPrimColor, &gDP.primColor.r);
   SC_SetUniform1f(uPrimLODFrac, gDP.primColor.l);
}

void ShaderCombiner_UpdateKeyColor(void)
{
   float center[4], scale[4];
   center[0] = gDP.key.center.r; center[1] = gDP.key.center.g; center[2] = gDP.key.center.b; center[3] = 0.0f;
   scale[0]  = gDP.key.scale.r;  scale[1]  = gDP.key.scale.g;  scale[2]  = gDP.key.scale.b;  scale[3]  = 0.0f;
   SC_SetUniform4fv(uKeyCenter, center);
   SC_SetUniform4fv(uKeyScale, scale);
}

void ShaderCombiner_UpdateLightParameters(void)
{
}

/* Built at load where the option asks for it; without it (it did not
 * link) a combiner met by a draw compiles there, as before */
static void init_uber_program(void)
{
   static char frag[8192];
   const char *main_at = strstr(_frag_header, "void main()");
   const char *ext, *mode;
   GLuint fragment;
   GLint ok = 0;
   const char *src[1];
   ShaderProgram p;

   uber_program = 0;
   if (!gln64_shared_shader || !main_at)
      return;
   mode      = getenv("GLN64_COMBINER");
   uber_only = mode && !strcmp(mode, "uber");
   ext       = (const char*)glGetString(GL_EXTENSIONS);
   parallel_compile = ext && (strstr(ext, "GL_KHR_parallel_shader_compile")
         || strstr(ext, "GL_ARB_parallel_shader_compile"));

   frag[0] = '\0';
   strncat(frag, _frag_header, (size_t)(main_at - _frag_header));
   strcat(frag, read_texel_text());
   strcat(frag, _uber_inputs);
   strcat(frag, main_at);
   strcat(frag, _uber_body);

   src[0] = frag;
   fragment = glCreateShader(GL_FRAGMENT_SHADER);
   glShaderSource(fragment, 1, src, NULL);
   glCompileShader(fragment);
   glGetShaderiv(fragment, GL_COMPILE_STATUS, &ok);
   if (!ok)
   {
      glcompiler_error(fragment);
      glDeleteShader(fragment);
      return;
   }
   p.program = glCreateProgram();
   locate_attributes(&p);
   glAttachShader(p.program, fragment);
   glAttachShader(p.program, _vertex_shader);
   glLinkProgram(p.program);
   glDeleteShader(fragment);
   glGetProgramiv(p.program, GL_LINK_STATUS, &ok);
   if (!ok)
   {
      gllinker_error(p.program);
      glDeleteProgram(p.program);
      return;
   }
   locate_uniforms(&p);
   uber_program   = p.program;
   uber_uniforms  = p.uniforms;
   uber_ops_loc   = glGetUniformLocation(uber_program, "uOps");
   uber_used_loc  = glGetUniformLocation(uber_program, "uUsed");
   uber_test_loc  = glGetUniformLocation(uber_program, "uTest");
}

void ShaderCombiner_Init(void)
{
   /* compile vertex shader: */
   GLint success;
   const char *src[1];
   char buff[4096], *str;
   str = buff;

   gDP.otherMode.cycleType = G_CYC_1CYCLE;
   if (GLN64_ON_VK)
      return;

   str += sprintf(str, "%s", _vert);
   if (config.zHack)
      str += sprintf(str, "%s", _vertzhack);

   str += sprintf(str, "}\n\n");

   src[0] = buff;
   _vertex_shader = glCreateShader(GL_VERTEX_SHADER);
   glShaderSource(_vertex_shader, 1, (const char**) src, NULL);
   glCompileShader(_vertex_shader);
   glGetShaderiv(_vertex_shader, GL_COMPILE_STATUS, &success);
   if (!success)
      glcompiler_error(_vertex_shader);

   init_uber_program();
}

static void Combiner_DeletePrograms(ShaderProgram *prog)
{
   if (prog)
   {
      Combiner_DeletePrograms(prog->left);
      Combiner_DeletePrograms(prog->right);
      if (!GLN64_ON_VK && prog->program)
      {
         if (prog->pending == 1)
            glDeleteShader(prog->fragment);
         glDeleteProgram(prog->program);
      }
      //glDeleteShader(prog->fragment);
      free(prog);
      scProgramCount--;
   }
}

void ShaderCombiner_Destroy(void)
{
   combiner_journal_close(sc_journal);
   sc_journal = NULL;
   Combiner_DeletePrograms(scProgramRoot);
   if (uber_program)
      glDeleteProgram(uber_program);
   uber_program = 0;
   if (!GLN64_ON_VK)
      glDeleteShader(_vertex_shader);
   scProgramCount = scProgramChanged = 0;
   scProgramRoot = scProgramCurrent = NULL;
}

static ShaderProgram *ShaderCombiner_Find(DecodedMux *dmux, int flags, int draw)
{
   ShaderProgram *root = (ShaderProgram*)scProgramRoot;
   ShaderProgram *prog = root;

   /* traverse binary tree for cached programs */
   while (!program_compare(prog, dmux, flags))
   {
      root = prog;
      if (prog->combine.mux < dmux->combine.mux)
         prog = prog->right;
      else
         prog = prog->left;
   }

   if (prog)
      return prog;

   if (draw)
   {
      static int strict = -1;
      if (strict < 0)
         strict = getenv("PARALLEL_N64_COMBINER_STRICT") != NULL;
      /* a key the journal had would have been built at load: none
       * where there is no journal (the plugin's own first start) */
      if (strict && sc_journal)
         abort();
      combiner_journal_push(sc_journal, dmux->combine.mux | ((uint64_t)(flags >> 4) << SC_KEY_FLAGS), (unsigned)flags & 0xf);
   }

   prog = ShaderCombiner_Compile(dmux, flags, draw);
   if (!prog)
      return NULL;
   scProgramCount++;
   if (!root)
      scProgramRoot = prog;
   else if (root->combine.mux < dmux->combine.mux)
      root->right = prog;
   else
      root->left = prog;
   return prog;
}

/* Keys earlier sessions met, built now so that a draw does not have to. */
void ShaderCombiner_Prebuild(DecodedMux *dmux, int flags)
{
   ShaderCombiner_Find(dmux, flags, 0);
}

void ShaderCombiner_Set(DecodedMux *dmux, int flags)
{
   ShaderProgram *root, *prog;

   /* if already bound: unless its own program, linking behind the shared
    * one, is done now */
   if (scProgramCurrent && program_compare(scProgramCurrent, dmux, flags)
         && (scProgramCurrent->pending != 1 || !own_ready(scProgramCurrent)))
   {
      /* (the blend color now, where it was the fog's) */
      if (flags & SC_BLENDERS)
         ShaderCombiner_UpdateFogColor();
      scProgramChanged = 0;
      return;
   }

   scProgramChanged = 1;

   prog = ShaderCombiner_Find(dmux, flags, 1);
   if (!prog)
      return;

   prog->lastUsed = OGL.frame_dl;
   scProgramCurrent = prog;
   if (GLN64_ON_VK)
      gln64_vk_use(prog->vk_ops, prog->vk_flags, &prog->vk_own);
   else if (!own_ready(prog))
   {
      glUseProgram(uber_program);
      uber_upload(prog);
   }
   else
      glUseProgram(prog->program);
   force_uniforms();
}
