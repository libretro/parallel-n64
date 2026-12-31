#ifndef GLIDE64_FBIMAGES_H
#define GLIDE64_FBIMAGES_H

/* The images a list draws to beside the picture and draws the picture with
 * (CI_IMAGE), as textures (Graphics/RDP/rdp_images.h). C89. */
#include <stdint.h>
#include <boolean.h>

#include "../../../Graphics/RDP/rdp_images.h"

/* The color image set now. Where the list was looked through for them (@known)
 * it is one beside the picture or not (@beside); else by its width. */
void FBImages_Set(uint32_t format, uint32_t size, uint32_t width, uint32_t address, bool known, bool beside);
/* Before anything is drawn. One beside the picture is drawn to as to a window
 * of its own size. */
void FBImages_Begin(void);
/* what is drawn to the color image is not drawn: it has no colors */
bool FBImages_Colorless(void);
/* the window drawn to again, until something is drawn */
void FBImages_Leave(void);
/* is the color image one, drawn to yet or not? */
bool FBImages_Wanted(void);
/* the one drawn to, NULL for the picture */
const rdp_image *FBImages_Current(void);

/* TMEM's @words from @tmem on are loaded over (rdp_images_load) */
void FBImages_Load(uint32_t tmem, uint32_t words, uint32_t address, uint32_t pitch, uint32_t size);
/* Tile @tile is of one of them: set as TMU @tmu's texture. False if not. */
bool FBImages_Source(int tmu, int tile);

/* a display list's start and its end */
void FBImages_StartList(void);
void FBImages_EndList(void);
void FBImages_Destroy(void);

#endif
