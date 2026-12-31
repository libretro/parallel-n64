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
    const uint32_t* color   = rdp_saved.sets[rdp_saved_set(CMD_ID_SET_COLOR_IMAGE)];
    const uint32_t* depth   = rdp_saved.sets[rdp_saved_set(CMD_ID_SET_MASK_IMAGE)];
    const uint32_t* scissor = rdp_saved.sets[rdp_saved_set(CMD_ID_SET_SCISSOR)];
    *addr  = color[1] & 0xffffff;
    *width = (color[0] & 0x3ff) + 1;
    *size  = (color[0] >> 19) & 3;
    *rows  = ((scissor[1] & 0xfff) + 3) >> 2;
    return rdp_images_target(&al_img, color, depth, scissor);
}

void n64video_state_reset(void)
{
    uint32_t i;
    memset(&rdp_saved, 0, sizeof(rdp_saved));
    rdp_saved.there = 1;
    for (i = 0; i < PARALLEL_MAX_WORKERS; i++)
    {
        memset(state[i].tmem, 0, sizeof(state[i].tmem));
        memset(&state[i].combined_color, 0, sizeof(state[i].combined_color));
        state[i].prim_seq = state[i].drew_prim = 0;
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
    if (!rdp_saved.there || config.gfx.dp_reg == NULL)
        return;
    if (in == NULL || !in->there)
    {
        /* (it is not known which field) */
        vi_field_lost();
        return;
    }
    /* none of what was on its way is this machine's */
    rdp_cmd_buf_pos = 0;
    hz_forget();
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
        /* (n64video_combined_load) */
        memset(&state[k].combined_color, 0, sizeof(state[k].combined_color));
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

void n64video_combined_save(uint32_t* out)
{
    const struct color* last;
    memset(out, 0, RDP_COMBINED_WORDS * sizeof(*out));
    if (!rdp_saved.there)
        return;
    n64video_finish();
    last = &state[config.parallel ? worker_of_last_pixel(parallel_num_workers()) : 0].combined_color;
    out[0] = RDP_COMBINED_MARK;
    out[1] = (last->r & 0x1ff) | (last->g & 0x1ff) << 9 | (last->b & 0x1ff) << 18;
    out[2] = last->a & 0x1ff;
}

void n64video_combined_load(const uint32_t* in)
{
    uint32_t k;
    if (!rdp_saved.there || in[0] != RDP_COMBINED_MARK)
        return;
    for (k = 0; k < (config.parallel ? parallel_num_workers() : 1); k++)
    {
        state[k].combined_color.r = in[1] & 0x1ff;
        state[k].combined_color.g = in[1] >> 9 & 0x1ff;
        state[k].combined_color.b = in[1] >> 18 & 0x1ff;
        state[k].combined_color.a = in[2] & 0x1ff;
    }
}

void n64video_hidden_written(uint32_t byte_addr)
{
    rdp_images_note_bytes(&al_img, byte_addr & 0xffffff, 1);
}

void n64video_hidden_save(uint8_t* packed, struct rdp_saved_images* images)
{
    uint32_t region, block;
    if (!rdp_saved.there)
    {
        memset(images, 0, sizeof(*images));
        memset(packed, 0, RDP_HIDDEN_SIZE);
        return;
    }
    n64video_finish();
    *images = al_img;
    for (region = 0; region < RDP_IMAGES_REGIONS; region++, packed += RDP_HIDDEN_BLOCKS * 16)
    {
        const uint8_t* hidden = rdram_hidden + region * RDP_HIDDEN_BLOCKS * 64;
        if (!rdp_images_is_drawn(&al_img, region))
            memset(packed, 0, RDP_HIDDEN_BLOCKS * 16);
        else
            for (block = 0; block < RDP_HIDDEN_BLOCKS; block++)
                rdp_hidden_pack(packed + block * 16, hidden + block * 64);
    }
}

void n64video_hidden_load(const uint8_t* packed, const struct rdp_saved_images* images)
{
    uint32_t region, block, i;
    if (!rdp_saved.there)
        return;
    for (region = 0; region < RDP_IMAGES_REGIONS; region++)
    {
        uint8_t* hidden = rdram_hidden + region * RDP_HIDDEN_BLOCKS * 64;
        const uint8_t* from = packed + region * RDP_HIDDEN_BLOCKS * 16;
        if (images && rdp_images_is_drawn(images, region))
            for (block = 0; block < RDP_HIDDEN_BLOCKS; block++)
                rdp_hidden_unpack(hidden + block * 64, from + block * 16);
        else if (rdp_images_is_drawn(&al_img, region))
            memset(hidden, 3, RDP_HIDDEN_BLOCKS * 64);
    }
    /* (an older state names no images: those there are stay) */
    if (images)
        rdp_images_load(&al_img, images);
    else
        memset(al_img.drawn, 0, sizeof(al_img.drawn));
    al_dirty_n = 0;
    al_target_new = true;
    if (al_scale > 1)
        for (i = 0; i < al_img.count; i++)
        {
            const uint32_t* image = al_img.image[i];
            n64video_refresh(image[0], image[1], image[2], image[3]);
        }
}
