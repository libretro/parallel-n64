#ifndef RDP_SAVED_IMAGES_H
#define RDP_SAVED_IMAGES_H

/* Where the RDP has drawn, for a savestate (n64video_state.h): noted when a
 * draw comes after another colour image, depth image or scissor; and the
 * ninth bits of RDRAM packed, 64 words at a time. What the renderers that
 * keep an RDP of their own share. C89. */

#include <string.h>

#include <boolean.h>
#include <retro_inline.h>

#include "n64video_state.h"

#define RDP_HIDDEN_DEFAULT 0x0303030303030303ull

/* A save and a load go through the ninth bits of what was drawn in, and not
 * through all the rest: a bit for each 64 KiB. */
#define RDP_HIDDEN_REGION_BITS 16
/* blocks of 64 words in a region */
#define RDP_HIDDEN_BLOCKS      (RDP_HIDDEN_SIZE / RDP_IMAGES_REGIONS / 16)

static INLINE bool rdp_images_is_drawn(const struct rdp_saved_images* images, uint32_t region)
{
    return (images->drawn[region >> 5] >> (region & 31)) & 1;
}

static INLINE void rdp_images_note_bytes(struct rdp_saved_images* images, uint32_t addr, uint32_t bytes)
{
    /* (a page more on both sides: a fill writes whole doublewords) */
    const uint32_t first = (addr < 0x1000 ? 0 : addr - 0x1000) >> RDP_HIDDEN_REGION_BITS;
    const uint32_t last  = (addr + bytes + 0x1000) >> RDP_HIDDEN_REGION_BITS;
    uint32_t region;
    for (region = first; region <= last; region++)
    {
        /* past the end is the start of the RDP's 16 MiB, or nowhere */
        const uint32_t r = region & (2 * RDP_IMAGES_REGIONS - 1);
        if (r < RDP_IMAGES_REGIONS)
            images->drawn[r >> 5] |= 1u << (r & 31);
    }
}

static INLINE uint32_t rdp_image_bytes(uint32_t pixels, uint32_t size)
{
    return (pixels << size) >> 1;
}

static INLINE void rdp_images_remove(struct rdp_saved_images* images, uint32_t i)
{
    images->count--;
    memmove(images->image[i], images->image[i + 1], (images->count - i) * sizeof(images->image[0]));
    memset(images->image[images->count], 0, sizeof(images->image[0]));
}

static INLINE void rdp_images_note(struct rdp_saved_images* images, uint32_t addr, uint32_t width,
                                   uint32_t rows, uint32_t size)
{
    const uint32_t lo = addr, hi = addr + rdp_image_bytes(width * rows, size);
    uint32_t i;
    for (i = 0; i < images->count; i++)
    {
        uint32_t* image = images->image[i];
        if (image[0] == addr && image[1] == width && image[3] == size)
        {
            if (rows > image[2])
                image[2] = rows;
            return;
        }
    }
    /* A new image over memory an older one covered: the older one is gone -
     * the game has reused its memory - and must stop answering for those
     * addresses. Junk Runner 64 shows libdragon's 640x480 logo and then
     * renders into three 320x240 buffers inside the same memory; one of
     * them was still looked up as row N, column M of the 640-wide image,
     * and every third frame came out shifted sideways by half a screen. */
    for (i = 0; i < images->count; )
    {
        const uint32_t* image = images->image[i];
        const uint32_t ohi = image[0] + rdp_image_bytes(image[1] * image[2], image[3]);
        if (image[0] < hi && lo < ohi)
            rdp_images_remove(images, i);
        else
            i++;
    }
    if (images->count == RDP_HIDDEN_IMAGES)
        rdp_images_remove(images, 0);
    images->image[images->count][0] = addr;
    images->image[images->count][1] = width;
    images->image[images->count][2] = rows;
    images->image[images->count][3] = size;
    images->count++;
}

/* What the next draw can change, by the words of the last SET_COLOR_IMAGE,
 * SET_MASK_IMAGE and SET_SCISSOR. True when the colour image is one of 16 or
 * 32 bits, which has a place among the images. */
static INLINE bool rdp_images_target(struct rdp_saved_images* images, const uint32_t* color,
                                     const uint32_t* depth, const uint32_t* scissor)
{
    const uint32_t width = (color[0] & 0x3ff) + 1, size = (color[0] >> 19) & 3;
    /* a row goes as far as the scissor, whatever the width is */
    const uint32_t pixels = width * (((scissor[1] & 0xfff) >> 2) + 1)
                          + ((scissor[1] >> 14) & 0x3ff) + 1;
    /* The rows the scissor lets the RDP reach: its YL is exclusive, so a
     * bound on a row boundary (480.0 for a 480-row image) reaches rows
     * 0..479 and only a fractional one reaches the row it lies in. One row
     * too many here makes the resolve write a row past the end of the
     * colour image: libdragon puts its framebuffers back to back with the
     * heap behind them, and Junk Runner 64 took a reserved-instruction
     * exception moments after its first upscaled frame. */
    const uint32_t rows = ((scissor[1] & 0xfff) + 3) >> 2;
    rdp_images_note_bytes(images, color[1] & 0xffffff, rdp_image_bytes(pixels, size));
    rdp_images_note_bytes(images, depth[1] & 0xffffff, pixels * 2);
    if (size < 2 || rows == 0)
        return false;
    rdp_images_note(images, color[1] & 0xffffff, width, rows, size);
    return true;
}

/* Only what is well formed out of a state's */
static INLINE void rdp_images_load(struct rdp_saved_images* images, const struct rdp_saved_images* in)
{
    uint32_t i;
    memset(images, 0, sizeof(*images));
    if (!in)
        return;
    memcpy(images->drawn, in->drawn, sizeof(images->drawn));
    for (i = 0; i < in->count && i < RDP_HIDDEN_IMAGES; i++)
    {
        const uint32_t* image = in->image[i];
        if (image[0] < 0x1000000 && image[1] >= 1 && image[1] <= 1024
                && image[2] >= 1 && image[2] <= 1024 && (image[3] == 2 || image[3] == 3))
            rdp_images_note(images, image[0], image[1], image[2], image[3]);
    }
}

/* 64 words' bits, a byte each, into 16 bytes, and back. Almost all of them
 * are 3 at any time. */
static INLINE void rdp_hidden_pack(uint8_t* packed, const uint8_t* hidden)
{
    uint64_t v[8];
    uint32_t i;
    memcpy(v, hidden, sizeof(v));
    if (((v[0] ^ RDP_HIDDEN_DEFAULT) | (v[1] ^ RDP_HIDDEN_DEFAULT)
       | (v[2] ^ RDP_HIDDEN_DEFAULT) | (v[3] ^ RDP_HIDDEN_DEFAULT)
       | (v[4] ^ RDP_HIDDEN_DEFAULT) | (v[5] ^ RDP_HIDDEN_DEFAULT)
       | (v[6] ^ RDP_HIDDEN_DEFAULT) | (v[7] ^ RDP_HIDDEN_DEFAULT)) == 0)
    {
        memset(packed, 0, 16);
        return;
    }
    for (i = 0; i < 16; i++, hidden += 4)
        packed[i] = (uint8_t)(~(hidden[0] << 6 | (hidden[1] & 3) << 4
                                | (hidden[2] & 3) << 2 | (hidden[3] & 3)));
}

static INLINE void rdp_hidden_unpack(uint8_t* hidden, const uint8_t* packed)
{
    uint64_t v[2];
    uint32_t i;
    memcpy(v, packed, sizeof(v));
    if ((v[0] | v[1]) == 0)
    {
        memset(hidden, 3, 64);
        return;
    }
    for (i = 0; i < 16; i++, hidden += 4)
    {
        const uint8_t bits = (uint8_t)~packed[i];
        hidden[0] = bits >> 6;
        hidden[1] = (bits >> 4) & 3;
        hidden[2] = (bits >> 2) & 3;
        hidden[3] = bits & 3;
    }
}

#endif
