#ifndef SHADERCOMBINER_H
#define SHADERCOMBINER_H

#include "OpenGL.h"

#include "../../Graphics/RDP/gDP_state.h"

#include "Combiner.h"

#ifdef __cplusplus
extern "C" {
#endif

void ShaderCombiner_Prebuild(DecodedMux *dmux, int flags);
void ShaderCombiner_OpenJournal(const char *path, const char *game);

#define SC_POSITION             0
#define SC_COLOR                1
#define SC_TEXCOORD0            2
#define SC_TEXCOORD1            3

#define SC_SetUniform1i(A, B)       GLN_Uniform1i(scProgramCurrent->uniforms.A.loc, B)
#define SC_SetUniform1f(A, B)       GLN_Uniform1f(scProgramCurrent->uniforms.A.loc, B)
#define SC_SetUniform4fv(A, B)      GLN_Uniform4fv(scProgramCurrent->uniforms.A.loc, 1, B)
#define SC_SetUniform2f(A, B, C)    GLN_Uniform2f(scProgramCurrent->uniforms.A.loc, B, C)
#define SC_ForceUniform1i(A, B)     GLN_Uniform1i(scProgramCurrent->uniforms.A.loc, B)
#define SC_ForceUniform1f(A, B)     GLN_Uniform1f(scProgramCurrent->uniforms.A.loc, B)
#define SC_ForceUniform4fv(A, B)    GLN_Uniform4fv(scProgramCurrent->uniforms.A.loc, 1, B)
#define SC_ForceUniform2f(A, B, C)  GLN_Uniform2f(scProgramCurrent->uniforms.A.loc, B, C)

struct iUniform {GLint loc; int val;};
struct fUniform {GLint loc; float val;};
struct fv2Uniform {GLint loc; float val[2];};
struct fv4Uniform {GLint loc; float val[4];};

typedef struct
{
    struct iUniform uTex0, uTex1, uTexNoise;
    struct fUniform uAlphaRef, uPrimLODFrac, uRenderState, uK4, uK5;
    struct fv4Uniform uEnvColor, uPrimColor, uFogColor, uKeyCenter, uKeyScale;
    struct fv2Uniform  uTexScale, uTexOffset[2], uCacheShiftScale[2],
        uCacheScale[2], uCacheOffset[2], uThreePoint, uAlphaEdge;
} UniformLocation;

typedef struct ShaderProgram
{
    GLint       program;
    GLint       fragment;
    GLint       vertex;
    int         usesT0;       //uses texcoord0 attrib
    int         usesT1;       //uses texcoord1 attrib
    int         usesCol;      //uses color attrib
    int         usesNoise;    //requires noise texture

    UniformLocation uniforms;
    struct gDPCombine      combine;
    uint32_t             flags;
    struct ShaderProgram   *left, *right;
    /* on Vulkan, what the shared program is pushed (gln64_vk_use) */
    int         vk_ops[16];
    int         vk_flags;
    /* its own program's place among gln64Vk.c's, plus one; 0 before it
     * is looked for */
    int         vk_own;
    /* on GL with the shared program: 0 its own linked and drawing; 1
     * linking behind (parallel shader compiles), the shared program
     * drawing for it; 2 the shared program drawing for it all session */
    int         pending;
    uint32_t             lastUsed;
} ShaderProgram;

extern ShaderProgram    *scProgramRoot;
extern ShaderProgram    *scProgramCurrent;
extern int              scProgramChanged;
extern int              scProgramCount;

void ShaderCombiner_UpdateBlendColor(void);
void ShaderCombiner_UpdateEnvColor(void);
float ShaderCombiner_AlphaRef(void);
/* uAlphaRef and uAlphaEdge, as the other modes and the scale are now */
void ShaderCombiner_UpdateAlphaTest(void);
void ShaderCombiner_UpdateFogColor(void);
void ShaderCombiner_UpdateThreePoint(void);
void ShaderCombiner_UpdatePrimColor(void);
void ShaderCombiner_UpdateKeyColor(void);
void ShaderCombiner_UpdateLightParameters(void);
void ShaderCombiner_UpdateConvertColor(void);

#ifdef __cplusplus
}
#endif

#endif

