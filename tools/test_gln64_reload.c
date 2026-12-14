/* Run with the core, a drawing ROM, and a temporary system directory. */
#if defined(LRHOST_VULKAN) && !defined(_WIN32)
#define _GNU_SOURCE
#include <unistd.h>
#endif
#ifndef LRHOST_VULKAN
#define LRHOST_GL
#endif
#define main lrhost_main
#include "lrhost.c"
#undef main
#include <assert.h>

static uint32_t frame_hash;
static unsigned colored_pixels;

static void read_video(const void *data, unsigned w, unsigned h, size_t pitch)
{
    const uint32_t *pixels;
    unsigned i;
    (void)pitch;
    if (data != RETRO_HW_FRAME_BUFFER_VALID)
        return;
#ifdef LRHOST_VULKAN
    pixels = vk_read_frame(w, h);
#else
    pixels = gl_read_frame(w, h);
#endif
    if (!pixels)
        return;
    colored_pixels = 0;
    frame_hash = 2166136261u;
    for (i = 0; i < w * h; i++)
    {
        const uint32_t rgb = pixels[i] & 0xffffff;
        colored_pixels += rgb != 0;
        frame_hash = (frame_hash ^ rgb) * 16777619u;
    }
}

int main(int argc, char **argv)
{
    void (*set_env)(retro_environment_t), (*set_video)(retro_video_refresh_t);
    void (*set_audio)(retro_audio_sample_batch_t), (*set_poll)(retro_input_poll_t);
    void (*set_input)(retro_input_state_t);
    void (*init)(void), (*run)(void), (*unload)(void), (*deinit)(void);
    bool (*load)(const struct retro_game_info *);
    void (*get_av)(struct retro_system_av_info *);
    struct retro_game_info game = {0};
    uint32_t first_hash = 0;
    unsigned session, frame;
    FILE *file;
    void *h;

    assert(argc == 4);
    h = lib_open(argv[1]);
    assert(h);
    system_dir = argv[3];
    strcpy(opts[0].key, "parallel-n64-gfxplugin"); strcpy(opts[0].val, "gln64");
    strcpy(opts[1].key, "parallel-n64-rspplugin"); strcpy(opts[1].val, "hle");
    strcpy(opts[2].key, "parallel-n64-cpucore"); strcpy(opts[2].val, "cached_interpreter");
    strcpy(opts[3].key, "parallel-n64-gln64-shared-shader"); strcpy(opts[3].val, "disabled");
    nopts = 4;
    SYM(set_env, "retro_set_environment"); SYM(set_video, "retro_set_video_refresh");
    SYM(set_audio, "retro_set_audio_sample_batch"); SYM(set_poll, "retro_set_input_poll");
    SYM(set_input, "retro_set_input_state"); SYM(init, "retro_init");
    SYM(get_av, "retro_get_system_av_info"); SYM(load, "retro_load_game");
    SYM(run, "retro_run"); SYM(unload, "retro_unload_game"); SYM(deinit, "retro_deinit");

    file = fopen(argv[2], "rb");
    assert(file && fseek(file, 0, SEEK_END) == 0);
    game.size = ftell(file);
    rewind(file);
    game.data = malloc(game.size);
    assert(game.data && fread((void *)game.data, 1, game.size, file) == game.size);
    fclose(file);
    game.path = argv[2];

    set_env(env_cb);
    init();
    set_video(read_video);
    set_audio(audio_batch_cb);
    set_poll(input_poll_cb);
    set_input(input_state_cb);
    for (session = 0; session < 2; session++)
    {
        struct retro_system_av_info av;
        const bool unload_first = session != 0;
        assert(load(&game));
        get_av(&av);
        colored_pixels = 0;
#ifdef LRHOST_VULKAN
        assert(vk_init());
        vk_hw.context_reset();
#else
        assert(gl_init(av.geometry.max_width, av.geometry.max_height));
        gl_hw.context_reset();
#endif
        for (frame = 0; frame < 30; frame++)
            run();
        printf("glN64 session %u: %u colored pixels, hash %08x\n",
               session + 1, colored_pixels, frame_hash);
        fflush(stdout);
        if (colored_pixels < 100 || (session && frame_hash != first_hash))
            return 1;
        first_hash = frame_hash;

        if (unload_first)
            unload();
#ifdef LRHOST_VULKAN
        vk_shutdown();
        p_vkDestroyInstance(vk_inst, NULL);
        vk_rb = VK_NULL_HANDLE;
        vk_rb_size = 0;
        memset(&vk_img, 0, sizeof(vk_img));
        vk_img_ptr = NULL;
        /* The loader may unload the ICD when the instance goes away. */
        vk_real_gdpa = NULL;
        vk_real_dwi = NULL;
        vk_real_qwi = NULL;
        vk_closing = 0;
#else
        gl_shutdown();
        gl_frame = NULL;
        gl_frame_cap = 0;
#endif
        if (!unload_first)
            unload();
    }
    deinit();
#ifdef LRHOST_VULKAN
    free(vk_frame);
#endif
    free((void *)game.data);
    puts("PASS: glN64 drew the same image on both loads");
    return 0;
}
