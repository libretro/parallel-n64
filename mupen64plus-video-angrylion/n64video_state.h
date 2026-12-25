#ifndef N64VIDEO_STATE_H
#define N64VIDEO_STATE_H

#include <stdint.h>

#include <boolean.h>

/* The RDP in a savestate: its registers, as the commands that set them, a
 * command of which only a part has come, and texture memory. And which
 * field the VI is at, as it is worked out from one picture to the next. When this has
 * to change, so does the savestate's version. */
#define RDP_STATE_SETS      15          /* the registers there is one of */
#define RDP_STATE_CMD_WORDS 44          /* the longest command */
#define RDP_STATE_RECT      32

/* Whether field @now is shown with what is kept of field @kept: a frame of run-
 * ahead or a rewind is a field or two away, any other state is another picture. */
#define RDP_FIELD_NEAR(now, kept) ((uint32_t)((now) - (kept) + 2u) <= 5u)

struct rdp_saved_state
{
    uint32_t there;                     /* 0: not this renderer's state */
    uint32_t seen;                      /* which sets there have been, */
    uint32_t seen_tiles;                /* and tiles, and tile sizes << 8 */
    uint32_t sets[RDP_STATE_SETS][2];
    uint32_t tile[8][2];
    uint32_t tile_size[8][2];
    uint32_t crashed;
    uint32_t cmd_pos;                   /* the words that have come */
    uint32_t cmd[RDP_STATE_CMD_WORDS];
    /* what the next rectangle reads if it is the same as the last */
    uint32_t rect_n;                    /* 0: it reads what is there */
    uint32_t rect[2];
    uint32_t rect_idx[RDP_STATE_RECT];
    uint32_t rect_pre[RDP_STATE_RECT];
    uint32_t field[6];                  /* (vi.c) */
    uint32_t tmem[0x1000 / 4];
};

#define RDP_STATE_WORDS (sizeof(struct rdp_saved_state) / 4)

/* The ninth bits of RDRAM, two to a 16-bit word: the coverage of colour
 * images, and the rest of the depth in others. Packed with those of the
 * first word on top, and with 3, which is what they are where nothing was
 * drawn, as 0. After them are the images that were drawn, for a renderer
 * at a higher resolution: address, width, rows, and size of a pixel. */
#define RDP_HIDDEN_SIZE   0x100000
#define RDP_HIDDEN_IMAGES 16
#define RDP_IMAGES_REGIONS 128          /* of 64 KiB, in 8 MiB */

struct rdp_saved_images
{
    uint32_t drawn[RDP_IMAGES_REGIONS / 32]; /* where not all of them are 3 */
    uint32_t count;
    uint32_t image[RDP_HIDDEN_IMAGES][4];
};

#define RDP_IMAGES_WORDS (sizeof(struct rdp_saved_images) / 4)

/* The combined colour of the last pixel drawn, which the first cycle of the
 * next has: a mark, and four times 9 bits. It is in the zeros a state ends
 * with, where a build that does not know of it passes over it, and a state
 * without it has no mark. */
#define RDP_COMBINED_WORDS 3
#define RDP_COMBINED_MARK  0x424d4f43u

#ifdef __cplusplus
extern "C" {
#endif

void n64video_state_save(struct rdp_saved_state* out);
void n64video_state_load(const struct rdp_saved_state* in);
/* (after n64video_state_load, which clears it) */
void n64video_combined_save(uint32_t* out);
void n64video_combined_load(const uint32_t* in);
/* packed: RDP_HIDDEN_SIZE bytes, or NULL for a state that has none */
void n64video_hidden_save(uint8_t* packed, struct rdp_saved_images* images);
void n64video_hidden_load(const uint8_t* packed, const struct rdp_saved_images* images);
/* one of them was, from outside of the RDP: a save has to look there */
void n64video_hidden_written(uint32_t byte_addr);
/* the RDP as at power-on, for new content */
void n64video_state_reset(void);
void n64video_state_unused(void);       /* another renderer is the RDP */

/* The same of ParaLLEl-RDP (mupen64plus-video-paraLLEl/parallel.c), when it
 * is the renderer of what runs. Before RDRAM is read or replaced, the GPU
 * has to be done with it. */
bool parallel_state_used(void);
void parallel_state_finish(void);
void parallel_state_save(struct rdp_saved_state* rdp, uint8_t* packed, struct rdp_saved_images* images);
/* (all NULL for a state that has none of it) */
void parallel_state_load(const struct rdp_saved_state* rdp, const uint8_t* packed,
                         const struct rdp_saved_images* images);

#ifdef __cplusplus
}
#endif

#endif
