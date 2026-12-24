#ifndef N64VIDEO_STATE_H
#define N64VIDEO_STATE_H

#include <stdint.h>

/* The RDP in a savestate: its registers, as the commands that set them, a
 * command of which only a part has come, and texture memory. And which
 * field the VI is at, as it is worked out from one picture to the next. When this has
 * to change, so does the savestate's version. */
#define RDP_STATE_SETS      15          /* the registers there is one of */
#define RDP_STATE_CMD_WORDS 44          /* the longest command */
#define RDP_STATE_RECT      32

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

#ifdef __cplusplus
extern "C" {
#endif

void n64video_state_save(struct rdp_saved_state* out);
void n64video_state_load(const struct rdp_saved_state* in);
/* the RDP as at power-on, for new content */
void n64video_state_reset(void);
void n64video_state_unused(void);       /* another renderer is the RDP */

#ifdef __cplusplus
}
#endif

#endif
