/*
Copyright (C) 2003 Rice1964

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
/* Rice's textures on GL (OGLTexture.h). C89. */
#include <stdlib.h>
#include <string.h>

#include "OGLTexture.h"
#include "RiceVk.h"
#include "RiceGLTex.h"

/* RiceConfig.h's */
#define TXT_QUALITY_DEFAULT 0
#define TXT_QUALITY_32BIT   1
#define TXT_QUALITY_16BIT   2

static void ogl_upload(CTexture *tex)
{
    COGLTexture *t = (COGLTexture *)tex;

    RiceGLTex_BindToLoad(t->m_dwTextureName);
    RGL_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    /* (the libretro build never mipmaps: RiceConfig.c) */
    if (RiceConfig_Mipmapping() && !RICE_ON_VK)
    {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST);
        glGenerateMipmap(GL_TEXTURE_2D);
    }
    else
        RGL_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    /* its filter is now this one, whatever a unit last set on it */
    RiceGLTex_Forget(t->m_dwTextureName);

    /* from where the pixels were converted to the GPU */
    if (RICE_ON_VK)
    {
        rice_vk_texture_upload(t->m_dwTextureName, tex->m_dwCreatedTextureWidth,
              tex->m_dwCreatedTextureHeight, tex->m_pTexture);
        return;
    }
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, tex->m_dwCreatedTextureWidth, tex->m_dwCreatedTextureHeight,
          GL_RGBA, GL_UNSIGNED_BYTE, tex->m_pTexture);
}

/* ---- textures let go, kept for the next of their size ---- */

/* a game loads and lets go of textures as it plays: a new one takes one of
 * these, its pixels' memory and its storage on GL with it. The oldest goes
 * first where there are too many */
#define MAX_SPARES      256
#define MAX_SPARE_BYTES (2 * 1024 * 1024)

static COGLTexture *spares[MAX_SPARES];
static unsigned     n_spares;
static size_t       spare_bytes;

static size_t pixel_bytes(const CTexture *tex)
{
    return (size_t)tex->m_dwCreatedTextureWidth * tex->m_dwCreatedTextureHeight * CTexture_GetPixelSize(tex);
}

static void texture_free(COGLTexture *t)
{
    if (!RICE_ON_VK)
        glDeleteTextures(1, &t->m_dwTextureName);
    free(t->base.m_pTexture);
    free(t);
}

static COGLTexture *spare_take(unsigned i)
{
    COGLTexture *t = spares[i];

    spare_bytes -= pixel_bytes(&t->base);
    n_spares--;
    memmove(&spares[i], &spares[i + 1], (n_spares - i) * sizeof(spares[0]));
    return t;
}

void COGLTexture_FreeSpares(void)
{
    while (n_spares)
        texture_free(spare_take(n_spares - 1));
}

static void ogl_release(CTexture *tex)
{
    COGLTexture *t = (COGLTexture *)tex;
    size_t bytes   = pixel_bytes(tex);

    /* (RiceVk.c keeps images of its own) */
    if (RICE_ON_VK)
        rice_vk_texture_delete(t->m_dwTextureName);
    if (!tex->m_pTexture || bytes > MAX_SPARE_BYTES / 4)
    {
        texture_free(t);
        return;
    }
    while (n_spares == MAX_SPARES || spare_bytes + bytes > MAX_SPARE_BYTES)
        texture_free(spare_take(0));
    spares[n_spares++] = t;
    spare_bytes       += bytes;
}

static const CTextureOps ogl_ops = { ogl_upload, ogl_release };

static GLuint format_asked(void)
{
    switch (RiceConfig_TextureQuality())
    {
        case TXT_QUALITY_DEFAULT:
            return RiceConfig_ColorQuality() == TEXTURE_FMT_A4R4G4B4 ? GL_RGBA4 : GL_RGBA;
        case TXT_QUALITY_16BIT:
            return GL_RGBA4;
    }
    return GL_RGBA;
}

CTexture *COGLTexture_New(uint32_t dwWidth, uint32_t dwHeight, TextureUsage usage)
{
    const GLuint fmt = format_asked();
    COGLTexture *t   = NULL;
    void *pixels     = NULL;
    CTexture *tex;
    uint32_t w, h;
    unsigned i;

    /* a power of 2 each way */
    for (w = 1; w < dwWidth; w <<= 1);
    for (h = 1; h < dwHeight; h <<= 1);

    for (i = n_spares; i-- > 0;)
        if (spares[i]->base.m_dwCreatedTextureWidth == w && spares[i]->base.m_dwCreatedTextureHeight == h
              && spares[i]->m_glFmt == fmt)
        {
            t      = spare_take(i);
            pixels = t->base.m_pTexture;
            break;
        }

    if (!t)
    {
        t = (COGLTexture *)calloc(1, sizeof(*t));
        if (!t)
            return NULL;
    }
    tex = &t->base;
    CTexture_Init(tex, &ogl_ops, dwWidth, dwHeight, usage);
    /* always 32 bits a texel to load */
    tex->m_dwTextureFmt           = TEXTURE_FMT_A8R8G8B8;
    tex->m_dwCreatedTextureWidth  = w;
    tex->m_dwCreatedTextureHeight = h;
    tex->m_pTexture               = pixels;
    t->m_glFmt                    = fmt;

    /* on Vulkan its image at once, of 8 bits a channel whatever the
     * quality asked: no narrower than the texels Rice converted */
    if (RICE_ON_VK)
        t->m_dwTextureName = rice_vk_texture_new(tex->m_dwCreatedTextureWidth, tex->m_dwCreatedTextureHeight);
    else if (!pixels)
        glGenTextures(1, &t->m_dwTextureName);
    /* a name can be one a deleted texture had */
    RiceGLTex_Forget(t->m_dwTextureName);

    tex->m_fYScale = (float)tex->m_dwCreatedTextureHeight / (float)tex->m_dwHeight;
    tex->m_fXScale = (float)tex->m_dwCreatedTextureWidth / (float)tex->m_dwWidth;

    if (!pixels)
        tex->m_pTexture = malloc(pixel_bytes(tex));
    if (!tex->m_pTexture)
    {
        CTexture_Delete(tex);
        return NULL;
    }

    RiceGLTex_BindToLoad(t->m_dwTextureName);
    if (RICE_ON_VK || pixels)
        return tex;
    /* storage only: the pixels come with the first update */
    glTexImage2D(GL_TEXTURE_2D, 0, t->m_glFmt, tex->m_dwCreatedTextureWidth, tex->m_dwCreatedTextureHeight, 0,
          GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    return tex;
}
