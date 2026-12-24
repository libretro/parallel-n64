/* The RDP in a savestate. Each worker has registers of its own, unpacked,
 * and they lag behind the commands; what set them last is the same for all
 * and is noted where commands come in. A load gives it to the RDP again. */

static struct rdp_saved_state rdp_saved;

/* Where a command is among the sets, or -1 */
static int rdp_saved_set(uint32_t id)
{
    if (id >= CMD_ID_SET_KEY_GB && id <= CMD_ID_SET_OTHER_MODES)
        return (int)(id - CMD_ID_SET_KEY_GB);
    if (id >= CMD_ID_SET_FILL_COLOR && id <= CMD_ID_SET_COLOR_IMAGE)
        return (int)(id - CMD_ID_SET_FILL_COLOR) + 6;
    return -1;
}

static void rdp_saved_note(uint32_t id, const uint32_t* cmd)
{
    uint32_t tile;
    int set;
    if (id < CMD_ID_SET_KEY_GB || id == CMD_ID_FILL_RECTANGLE)
        return;
    set = rdp_saved_set(id);
    if (set >= 0)
    {
        rdp_saved.sets[set][0] = cmd[0];
        rdp_saved.sets[set][1] = cmd[1];
        rdp_saved.seen |= 1u << set;
        if (id == CMD_ID_SET_COLOR_IMAGE || id == CMD_ID_SET_MASK_IMAGE || id == CMD_ID_SET_SCISSOR)
            al_target_new = true;
        return;
    }
    tile = (cmd[1] >> 24) & 7;
    if (id == CMD_ID_SET_TILE)
    {
        rdp_saved.tile[tile][0] = cmd[0];
        rdp_saved.tile[tile][1] = cmd[1];
        rdp_saved.seen_tiles |= 1u << tile;
    }
    else if (id != 0x31)
    {
        /* a load sets the size of its tile, too */
        rdp_saved.tile_size[tile][0] = ((uint32_t)CMD_ID_SET_TILE_SIZE << 24)
                                     | (cmd[0] & 0xffffff);
        rdp_saved.tile_size[tile][1] = cmd[1];
        rdp_saved.seen_tiles |= 0x100u << tile;
    }
}

/* What the next draw can reach: false if that is nothing to resolve */
static bool rdp_saved_target(uint32_t* addr, uint32_t* width, uint32_t* rows, uint32_t* size)
{
    const uint32_t* image   = rdp_saved.sets[rdp_saved_set(CMD_ID_SET_COLOR_IMAGE)];
    const uint32_t* scissor = rdp_saved.sets[rdp_saved_set(CMD_ID_SET_SCISSOR)];
    *addr  = image[1] & 0xffffff;
    *width = (image[0] & 0x3ff) + 1;
    *size  = (image[0] >> 19) & 3;
    /* The rows the scissor lets the RDP reach: its YL is exclusive, so a
     * bound on a row boundary (480.0 for a 480-row image) reaches rows
     * 0..479 and only a fractional one reaches the row it lies in. One row
     * too many here makes the resolve write a row past the end of the
     * colour image: libdragon puts its framebuffers back to back with the
     * heap behind them, and Junk Runner 64 took a reserved-instruction
     * exception moments after its first upscaled frame. */
    *rows  = ((scissor[1] & 0xfff) + 3) >> 2;
    return *size >= 2 && *rows > 0;
}

void n64video_state_reset(void)
{
    uint32_t i;
    memset(&rdp_saved, 0, sizeof(rdp_saved));
    rdp_saved.there = 1;
    for (i = 0; i < PARALLEL_MAX_WORKERS; i++)
    {
        memset(state[i].tmem, 0, sizeof(state[i].tmem));
        state[i].rect_stale.valid = 0;
    }
}

void n64video_state_unused(void)
{
    rdp_saved.there = 0;
}

void n64video_state_save(struct rdp_saved_state* out)
{
    uint32_t i;
    if (!rdp_saved.there)
    {
        memset(out, 0, sizeof(*out));
        return;
    }
    n64video_finish();
    *out = rdp_saved;
    out->crashed = rdp_pipeline_crashed != 0;
    if (rdp_cmd_pos > 0 && rdp_cmd_pos < rdp_cmd_len)
    {
        out->cmd_pos = rdp_cmd_pos;
        memcpy(out->cmd, rdp_cmd_buf[rdp_cmd_buf_pos], rdp_cmd_pos * sizeof(uint32_t));
    }
    if (state[0].rect_stale.valid)
    {
        /* the memory is with the worker whose row it is */
        const uint32_t row = (state[0].rect_stale.w1 & 0xfff) >> 2;
        const uint32_t owner = config.parallel ? row % parallel_num_workers() : 0;
        out->rect_n  = state[0].rect_stale.n;
        out->rect[0] = state[0].rect_stale.w0;
        out->rect[1] = state[0].rect_stale.w1;
        for (i = 0; i < out->rect_n; i++)
        {
            out->rect_idx[i] = state[owner].rect_stale.idx[i];
            out->rect_pre[i] = state[owner].rect_stale.pre[i];
        }
    }
    vi_field_save(out->field);
    memcpy(out->tmem, state[0].tmem, sizeof(out->tmem));
}

/* The commands go in as any others do, for what is kept about them on the
 * way: they are in a buffer of ours, and the registers are put back. */
static void rdp_saved_run(const uint32_t* cmds, uint32_t words)
{
    uint32_t** dp_reg = config.gfx.dp_reg;
    const uint32_t current = *dp_reg[DP_CURRENT];
    const uint32_t end     = *dp_reg[DP_END];
    *dp_reg[DP_CURRENT] = 0;
    *dp_reg[DP_END]     = words * 4;
    n64video_set_hle_cmd_buffer(cmds, 0, words * 4);
    n64video_process_list();
    n64video_set_hle_cmd_buffer(NULL, 0, 0);
    *dp_reg[DP_CURRENT] = current;
    *dp_reg[DP_END]     = end;
}

void n64video_state_load(const struct rdp_saved_state* in)
{
    uint32_t cmds[(RDP_STATE_SETS + 8 + 8) * 2];
    uint32_t n = 0, i, k;
    if (!rdp_saved.there || !in->there || config.gfx.dp_reg == NULL)
        return;
    /* none of what was on its way is this machine's */
    rdp_cmd_buf_pos = 0;
    al_target_new = true;
    ns_q_pos = ns_q_len = 0;
    rdp_pipeline_crashed = 0;
    cmd_init();

#define RDP_SAVED_ADD(id, words) \
    do { cmds[n++] = ((uint32_t)(id) << 24) | ((words)[0] & 0xffffff); \
         cmds[n++] = (words)[1]; } while (0)
    for (i = 0; i < 0x40; i++)
    {
        const int set = rdp_saved_set(i);
        if (set >= 0 && (in->seen & (1u << set)))
            RDP_SAVED_ADD(i, in->sets[set]);
    }
    for (i = 0; i < 8; i++)
    {
        uint32_t words[2];
        words[0] = in->tile[i][0];
        words[1] = (in->tile[i][1] & 0xf8ffffff) | i << 24;
        if (in->seen_tiles & (1u << i))
            RDP_SAVED_ADD(CMD_ID_SET_TILE, words);
        words[0] = in->tile_size[i][0];
        words[1] = (in->tile_size[i][1] & 0xf8ffffff) | i << 24;
        if (in->seen_tiles & (0x100u << i))
            RDP_SAVED_ADD(CMD_ID_SET_TILE_SIZE, words);
    }
#undef RDP_SAVED_ADD
    if (n > 0)
        rdp_saved_run(cmds, n);
    if (config.parallel)
        cmd_flush();
    rdp_saved = *in;
    /* the rest is filled in by a save */
    memset(&rdp_saved.crashed, 0, sizeof(rdp_saved)
           - offsetof(struct rdp_saved_state, crashed));

    for (k = 0; k < (config.parallel ? parallel_num_workers() : 1); k++)
    {
        memcpy(state[k].tmem, in->tmem, sizeof(state[k].tmem));
        state[k].rect_stale.valid = in->rect_n > 0 && in->rect_n <= RDP_STATE_RECT;
        if (!state[k].rect_stale.valid)
            continue;
        state[k].rect_stale.n  = (uint8_t)in->rect_n;
        state[k].rect_stale.w0 = in->rect[0];
        state[k].rect_stale.w1 = in->rect[1];
        for (i = 0; i < in->rect_n; i++)
        {
            state[k].rect_stale.idx[i] = in->rect_idx[i];
            state[k].rect_stale.pre[i] = (uint16_t)in->rect_pre[i];
        }
    }
    if (in->cmd_pos > 0)
    {
        const uint32_t id  = CMD_ID(in->cmd);
        const uint32_t len = rdp_commands[id].length >> 2;
        if (in->cmd_pos < len)
        {
            rdp_cmd_id  = id;
            rdp_cmd_len = len;
            rdp_cmd_pos = in->cmd_pos;
            memcpy(rdp_cmd_buf[0], in->cmd, rdp_cmd_pos * sizeof(uint32_t));
        }
    }
    rdp_pipeline_crashed = in->crashed != 0;
    vi_field_load(in->field);
}

/* Almost all of it is 3 at any time: 64 words are looked at together. */
#define RDP_HIDDEN_DEFAULT 0x0303030303030303ull

static uint32_t rdp_hidden_differs(const uint8_t* hidden)
{
    uint64_t v[8];
    memcpy(v, hidden, sizeof(v));
    return ((v[0] ^ RDP_HIDDEN_DEFAULT) | (v[1] ^ RDP_HIDDEN_DEFAULT)
          | (v[2] ^ RDP_HIDDEN_DEFAULT) | (v[3] ^ RDP_HIDDEN_DEFAULT)
          | (v[4] ^ RDP_HIDDEN_DEFAULT) | (v[5] ^ RDP_HIDDEN_DEFAULT)
          | (v[6] ^ RDP_HIDDEN_DEFAULT) | (v[7] ^ RDP_HIDDEN_DEFAULT)) != 0;
}

/* They change only where the RDP draws, and that is noted, so that a save
 * and a load need not go through all the rest: a bit for each 64 KiB. */
#define RDP_HIDDEN_REGION_BITS 16
#define RDP_HIDDEN_REGIONS     (RDRAM_MAX_SIZE >> RDP_HIDDEN_REGION_BITS)
#define RDP_HIDDEN_BLOCKS      (RDP_HIDDEN_SIZE / RDP_HIDDEN_REGIONS / 16)

static uint32_t rdp_hidden_drawn[RDP_IMAGES_REGIONS / 32];

static bool rdp_hidden_is_drawn(const uint32_t* drawn, uint32_t region)
{
    return (drawn[region >> 5] >> (region & 31)) & 1;
}

static void rdp_hidden_note(uint32_t addr, uint32_t bytes)
{
    /* (a page more on both sides: a fill writes whole doublewords) */
    const uint32_t first = (addr < 0x1000 ? 0 : addr - 0x1000) >> RDP_HIDDEN_REGION_BITS;
    const uint32_t last  = (addr + bytes + 0x1000) >> RDP_HIDDEN_REGION_BITS;
    uint32_t region;
    for (region = first; region <= last; region++)
    {
        /* past the end is the start of the RDP's 16 MiB, or nowhere */
        const uint32_t r = region & (2 * RDP_HIDDEN_REGIONS - 1);
        if (r < RDP_HIDDEN_REGIONS)
            rdp_hidden_drawn[r >> 5] |= 1u << (r & 31);
    }
}

void n64video_hidden_written(uint32_t byte_addr)
{
    rdp_hidden_note(byte_addr & 0xffffff, 1);
}

/* What the next draw can change, in colour and in depth */
static void rdp_hidden_note_target(void)
{
    const uint32_t* image   = rdp_saved.sets[rdp_saved_set(CMD_ID_SET_COLOR_IMAGE)];
    const uint32_t* depth   = rdp_saved.sets[rdp_saved_set(CMD_ID_SET_MASK_IMAGE)];
    const uint32_t* scissor = rdp_saved.sets[rdp_saved_set(CMD_ID_SET_SCISSOR)];
    const uint32_t width = (image[0] & 0x3ff) + 1;
    /* a row goes as far as the scissor, whatever the width is */
    const uint32_t pixels = width * (((scissor[1] & 0xfff) >> 2) + 1)
                          + ((scissor[1] >> 14) & 0x3ff) + 1;
    rdp_hidden_note(image[1] & 0xffffff, PIXELS_TO_BYTES(pixels, (image[0] >> 19) & 3));
    rdp_hidden_note(depth[1] & 0xffffff, pixels * 2);
}

static void rdp_hidden_reset(void)
{
    memset(rdp_hidden_drawn, 0, sizeof(rdp_hidden_drawn));
}

void n64video_hidden_save(uint8_t* packed, struct rdp_saved_images* images)
{
    uint32_t region, block, i;
    memset(images, 0, sizeof(*images));
    if (!rdp_saved.there)
    {
        memset(packed, 0, RDP_HIDDEN_SIZE);
        return;
    }
    n64video_finish();
    for (region = 0; region < RDP_HIDDEN_REGIONS; region++)
    {
        const uint8_t* hidden = rdram_hidden + region * RDP_HIDDEN_BLOCKS * 64;
        if (!rdp_hidden_is_drawn(rdp_hidden_drawn, region))
        {
            memset(packed, 0, RDP_HIDDEN_BLOCKS * 16);
            packed += RDP_HIDDEN_BLOCKS * 16;
            continue;
        }
        for (block = 0; block < RDP_HIDDEN_BLOCKS; block++, hidden += 64, packed += 16)
        {
            if (!rdp_hidden_differs(hidden))
            {
                memset(packed, 0, 16);
                continue;
            }
            for (i = 0; i < 16; i++)
                packed[i] = (uint8_t)(~(hidden[i * 4] << 6 | (hidden[i * 4 + 1] & 3) << 4
                                        | (hidden[i * 4 + 2] & 3) << 2 | (hidden[i * 4 + 3] & 3)));
        }
    }
    memcpy(images->drawn, rdp_hidden_drawn, sizeof(images->drawn));
    images->count = al_img_n;
    for (i = 0; i < al_img_n; i++)
    {
        images->image[i][0] = al_img[i].addr;
        images->image[i][1] = al_img[i].width;
        images->image[i][2] = al_img[i].rows;
        images->image[i][3] = al_img[i].size;
    }
}

void n64video_hidden_load(const uint8_t* packed, const struct rdp_saved_images* images)
{
    uint32_t region, block, i;
    if (!rdp_saved.there)
        return;
    for (region = 0; region < RDP_HIDDEN_REGIONS; region++)
    {
        uint8_t* hidden = rdram_hidden + region * RDP_HIDDEN_BLOCKS * 64;
        const uint8_t* from;
        if (!images || !rdp_hidden_is_drawn(images->drawn, region))
        {
            if (rdp_hidden_is_drawn(rdp_hidden_drawn, region))
                memset(hidden, 3, RDP_HIDDEN_BLOCKS * 64);
            continue;
        }
        from = packed + region * RDP_HIDDEN_BLOCKS * 16;
        for (block = 0; block < RDP_HIDDEN_BLOCKS; block++, hidden += 64, from += 16)
        {
            uint64_t v[2];
            memcpy(v, from, sizeof(v));
            if ((v[0] | v[1]) == 0)
            {
                memset(hidden, 3, 64);
                continue;
            }
            for (i = 0; i < 16; i++)
            {
                const uint8_t bits = (uint8_t)~from[i];
                hidden[i * 4]     = bits >> 6;
                hidden[i * 4 + 1] = (bits >> 4) & 3;
                hidden[i * 4 + 2] = (bits >> 2) & 3;
                hidden[i * 4 + 3] = bits & 3;
            }
        }
    }
    rdp_hidden_reset();
    if (images)
    {
        memcpy(rdp_hidden_drawn, images->drawn, sizeof(images->drawn));
        al_img_n = 0;
        for (i = 0; i < images->count && i < RDP_HIDDEN_IMAGES; i++)
        {
            const uint32_t* image = images->image[i];
            if (image[0] < 0x1000000 && image[1] >= 1 && image[1] <= 1024
                    && image[2] >= 1 && image[2] <= 1024
                    && (image[3] == 2 || image[3] == 3))
                al_note_image(image[0], image[1], image[2], image[3]);
        }
    }
    al_dirty_n = 0;
    al_target_new = true;
    if (al_scale > 1)
        for (i = 0; i < al_img_n; i++)
            n64video_refresh(al_img[i].addr, al_img[i].width, al_img[i].rows, al_img[i].size);
}
