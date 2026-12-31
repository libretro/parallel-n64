/* The images beside the picture (RiceImage.h). C89. */
#include <string.h>

#include "osal_opengl.h"

#include "m64p_plugin.h"
#include "Config.h"
#include "GraphicsContext.h"
#include "OGLTexture.h"
#include "RiceGLDraw.h"
#include "RenderBase.h"
#include "RiceGLState.h"
#include "RiceGLTex.h"
#include "RiceImage.h"
#include "RiceRender.h"
#include "RiceVk.h"
#include "RSP_Parser.h"
#include "Video.h"

#include "../../Graphics/RDP/gDP_state.h"

#ifndef GL_TEXTURE_SWIZZLE_R
#define GL_TEXTURE_SWIZZLE_R 0x8E42
#define GL_TEXTURE_SWIZZLE_B 0x8E44
#endif
#ifndef GL_RED
#define GL_RED  0x1903
#endif
#ifndef GL_BLUE
#define GL_BLUE 0x1905
#endif

/* each image's texture, not one of the cache's: it has no pixels here */
static struct
{
    COGLTexture    texture;
    TxtrCacheEntry entry;
} textures[RDP_IMAGES];

/* each tile's first texel in the image it is of */
static struct { uint32_t left, top; } origin[8];

/* the window's as they are for the picture */
static struct
{
    unsigned short uDisplayWidth, uDisplayHeight, uViWidth, uViHeight;
    float fViWidth, fViHeight;
} window;

static unsigned image_pixels(float n, float scale)
{
    return (unsigned)(n * scale + 0.001f);
}

static unsigned image_make(unsigned index, const rdp_image *image)
{
    COGLTexture *t = &textures[index].texture;
    CTexture *tex  = &t->base;
    GLuint name    = 0;

    memset(&textures[index], 0, sizeof(textures[index]));
    if (RICE_ON_VK)
        name = rice_vk_texture_new(image->w, image->h);
    else
        glGenTextures(1, &name);
    if (!name)
        return 0;
    t->m_dwTextureName            = name;
    tex->m_dwWidth                = tex->m_dwCreatedTextureWidth  = image->width;
    tex->m_dwHeight               = tex->m_dwCreatedTextureHeight = image->height;
    tex->m_fXScale                = tex->m_fYScale = 1.0f;
    tex->m_dwTextureFmt           = TEXTURE_FMT_A8R8G8B8;
    /* (what a tile's texture is told apart by) */
    tex->m_pTexture               = tex;
    textures[index].entry.pTexture   = tex;
    textures[index].entry.txtrBufIdx = (int)index + 1;

    RiceGLTex_Forget(name);
    RiceGLTex_BindToLoad(name);
    RGL_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    RGL_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    RGL_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    RGL_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (!RICE_ON_VK)
    {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)image->w, (GLsizei)image->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        /* Rice's texels are blue first, and its programs read them so */
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
    }
    gRDP.textureIsChanged = true;
    return name;
}

/* no tile has the texture any more */
static void unset_texture(unsigned index)
{
    unsigned i;

    for (i = 0; i < 8; i++)
        if (g_textures[i].pTextureEntry == &textures[index].entry || g_textures[i].m_pCTexture == &textures[index].texture.base)
        {
            g_textures[i].pTextureEntry   = NULL;
            g_textures[i].m_pCTexture     = NULL;
            g_textures[i].m_lpsTexturePtr = NULL;
        }
    gRDP.textureIsChanged = true;
}

static void image_drop(unsigned index, rdp_image *image)
{
    GLuint name = image->texture;

    unset_texture(index);
    RiceGLTex_UnbindTexture(name);
    RGL_TargetDelete(image->target);
    if (RICE_ON_VK)
        rice_vk_texture_delete(name);
    else
        glDeleteTextures(1, &name);
    RiceGLTex_Forget(name);
}

static rdp_images images;

static void placed(void)
{
    RiceGL_UpdateClipRectangle();
    RiceRender_UpdateScissor();
    RiceGL_ViewportN64();
}

static void image_enter(rdp_image *image, bool clear)
{
    WindowSettingStruct *w = &windowSetting;

    /* the last frame is not to be shown from here */
    if (status.bVIOriginIsUpdated && currentRomOptions.screenUpdateSetting == SCREEN_UPDATE_AT_1ST_PRIMITIVE)
    {
        status.bVIOriginIsUpdated = false;
        RiceGC_UpdateFrame();
    }

    window.uDisplayWidth  = w->uDisplayWidth;
    window.uDisplayHeight = w->uDisplayHeight;
    window.uViWidth       = w->uViWidth;
    window.uViHeight      = w->uViHeight;
    window.fViWidth       = w->fViWidth;
    window.fViHeight      = w->fViHeight;
    w->uDisplayWidth      = (unsigned short)image->w;
    w->uDisplayHeight     = (unsigned short)image->h;
    w->uViWidth           = (unsigned short)image->width;
    w->uViHeight          = (unsigned short)image->height;
    w->fViWidth           = (float)image->width;
    w->fViHeight          = (float)image->height;

    /* (what is drawn to is no tile's texture) */
    unset_texture((unsigned)(image - images.image));
    RiceGLTex_UnbindTexture(image->texture);
    RGL_Target(image->texture, image->w, image->h, image->target);
    if (clear)
    {
        RGL_Disable(SCISSOR_TEST);
        RiceGL_SetZUpdate(true);
        RiceGC_Clear(CLEAR_COLOR_AND_DEPTH_BUFFER, 0, 1.0f);
        RGL_Enable(SCISSOR_TEST);
    }
    placed();
}

static void image_leave(void)
{
    WindowSettingStruct *w = &windowSetting;

    RGL_Target(0, 0, 0, NULL);
    w->uDisplayWidth  = window.uDisplayWidth;
    w->uDisplayHeight = window.uDisplayHeight;
    w->uViWidth       = window.uViWidth;
    w->uViHeight      = window.uViHeight;
    w->fViWidth       = window.fViWidth;
    w->fViHeight      = window.fViHeight;
    /* the color image is drawn to from its start again */
    status.bCIBufferIsRendered = false;
    placed();
}

static const rdp_images_ops image_ops = { image_pixels, image_make, image_drop, image_enter, image_leave };
static rdp_images images = { &image_ops };

const rdp_image *RiceImage_Current(void)
{
    return images.current;
}

bool RiceImage_Wanted(void)
{
    return images.wanted;
}

bool RiceImage_Colorless(void)
{
    return images.colorless;
}

bool RiceImage_Set(const SetImgInfo *ci)
{
    return rdp_images_set(&images, ci->dwFormat, ci->dwSize, ci->dwWidth, ci->dwAddr & (g_dwRamSize - 1),
          images.current ? window.uViWidth : windowSetting.uViWidth,
          *gfx_info.VI_ORIGIN_REG & (g_dwRamSize - 1));
}

void RiceImage_Begin(void)
{
    rdp_images_begin(&images, (float)gRDP.scissor.bottom, windowSetting.fMultX, windowSetting.fMultY, g_dwRamSize);
}

void RiceImage_Load(uint32_t tmem, uint32_t words, uint32_t address, uint32_t pitch, uint32_t size)
{
    rdp_images_load(&images, tmem, words, address & (g_dwRamSize - 1), pitch, size, (const uint8_t*)gfx_info.RDRAM);
}

TxtrCacheEntry *RiceImage_Texture(uint32_t t)
{
    const struct gDPTile *tile = &gDP.tiles[t];
    const rdp_image *image     = rdp_images_find(&images, tile->tmem, tile->line, tile->format, tile->size,
          &origin[t & 7].left, &origin[t & 7].top);
    TxtrCacheEntry *entry;

    if (!image)
        return NULL;
    entry = &textures[image - images.image].entry;
    /* (Rice has a tile's first texels in lrs and lrt) */
    entry->ti.WidthToLoad  = tile->uls >= tile->lrs ? tile->uls - tile->lrs + 1 : image->width;
    entry->ti.HeightToLoad = tile->ult >= tile->lrt ? tile->ult - tile->lrt + 1 : image->height;
    /* set anew: of another size than the tile's that had it last */
    g_textures[t & 7].m_lpsTexturePtr = NULL;
    return entry;
}

void RiceImage_UV(TexCord *uv, uint32_t t)
{
    const RenderTexture *texture = &g_textures[t & 7];

    /* its first row is the texture's last */
    uv->u = uv->u + (float)origin[t & 7].left / texture->m_fTexWidth;
    uv->v = 1.0f - (uv->v + (float)origin[t & 7].top / texture->m_fTexHeight);
}

void RiceImage_StartList(void)
{
    rdp_images_start_list(&images);
}

void RiceImage_EndList(void)
{
    rdp_images_end_list(&images, (const uint8_t*)gfx_info.RDRAM);
}

void RiceImage_Destroy(void)
{
    rdp_images_destroy(&images);
}
