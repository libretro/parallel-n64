#ifndef RICE_IMAGE_H
#define RICE_IMAGE_H

/* The images a list draws to beside the picture (Graphics/RDP/rdp_images.h),
 * as Rice's textures. C89. */
#include <stdint.h>
#include <boolean.h>

#include "typedefs.h"
#include "TextureManager.h"
#include "../../Graphics/RDP/rdp_images.h"

#ifdef __cplusplus
extern "C" {
#endif

/* the color image of the commands that follow: is it one beside the picture? */
bool RiceImage_Set(const SetImgInfo *ci);
/* before anything is drawn: to such an image, the window is its size
 * (windowSetting) until RiceImage_Set or the list's end */
void RiceImage_Begin(void);
/* the one drawn to, NULL for the picture */
const rdp_image *RiceImage_Current(void);
/* is the color image one, drawn to yet or not? */
bool RiceImage_Wanted(void);
/* or has it no colours, so that what is drawn to it is not drawn? */
bool RiceImage_Colorless(void);

/* TMEM's @words from @tmem on are loaded over (rdp_images_load) */
void RiceImage_Load(uint32_t tmem, uint32_t words, uint32_t address, uint32_t pitch, uint32_t size);
/* the entry of the image tile @tile is of, NULL if of none */
TxtrCacheEntry *RiceImage_Texture(uint32_t tile);
/* @uv in tile @tile's texture, moved to where that is in the image */
void RiceImage_UV(TexCord *uv, uint32_t tile);
#define RICE_IMAGE_IS(tile) \
    (g_textures[tile].pTextureEntry && g_textures[tile].pTextureEntry->txtrBufIdx > 0)

/* a display list's start and its end */
void RiceImage_StartList(void);
void RiceImage_EndList(void);
void RiceImage_Destroy(void);

#ifdef __cplusplus
}
#endif

#endif
