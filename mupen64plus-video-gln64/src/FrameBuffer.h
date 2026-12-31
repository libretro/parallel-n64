#ifndef FRAMEBUFFER_H
#define FRAMEBUFFER_H

/* The images a list draws to beside the picture (Graphics/RDP/rdp_images.h),
 * as glN64's textures. C89. */

#include <stdint.h>
#include <boolean.h>

#include "../../Graphics/RDP/rdp_images.h"

/* The color image of the commands that follow */
void FrameBuffer_SetColorImage(uint32_t format, uint32_t size, uint32_t width, uint32_t address);
/* before anything is drawn, and before the scissor and the viewport are set */
void FrameBuffer_Begin(void);
/* the one drawn to, NULL for the picture */
const rdp_image *FrameBuffer_GetCurrent(void);
/* what is drawn to the color image is not drawn: it has no colors */
bool FrameBuffer_Colorless(void);

/* TMEM's @words from @tmem on are loaded over (rdp_images_load) */
void FrameBuffer_Load(uint32_t tmem, uint32_t words, uint32_t address, uint32_t pitch, uint32_t size);
/* Tile @t's texture is one of the images: bound for it. False if not. */
bool FrameBuffer_ActivateTexture(uint32_t t);

/* a display list's start and its end */
void FrameBuffer_StartList(void);
void FrameBuffer_EndList(void);
void FrameBuffer_Destroy(void);

#endif
