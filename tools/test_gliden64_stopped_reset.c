/* Build from the repository root:
 * cc -std=gnu99 -Ilibretro-common/include tools/test_gliden64_stopped_reset.c \
 *    libretro-common/features/features_cpu.c -o /tmp/test_gliden64_stopped_reset \
 *    -ldl -lEGL -lm
 * Windows (MinGW shell, with EGL headers and an import library in EGL_ROOT):
 * gcc -std=gnu99 -Iinclude -Ilibretro-common/include -I"$EGL_ROOT/include" \
 *    tools/test_gliden64_stopped_reset.c libretro-common/features/features_cpu.c \
 *    -o test_gliden64_stopped_reset.exe -L"$EGL_ROOT/lib" -lEGL -lm
 * Run with the core and a temporary system directory as arguments.
 */
#define LRHOST_GL
#define main lrhost_main
#include "lrhost.c"
#undef main
#include <assert.h>
#include <GL/gl.h>
#include <GL/glext.h>

#define NAME_COUNT 64

static uint8_t rom[2 * 1024 * 1024];

static void make_cart(void)
{
    static const uint32_t boot[] = {
        0x3c08a440, 0xad00000c, 0x3409020d, 0xad090018, /* Set VI timing. */
        0x3c08a000, 0x34091234, 0xad092400, /* Signal boot in RAM. */
        0x8d092404, 0x1120fffe, 0, /* Wait for the frontend to let it go. */
        0x49000000, /* BC2F: reserved, and there is no exception handler. */
    };
    size_t i;
    memcpy(rom, "\x80\x37\x12\x40\0\0\0\0\x80\0\x04\0", 12);
    memcpy(rom + 0x20, "STRAY  CONTEXT  TEST", 20);
    rom[0x3e] = 'E';
    for (i = 0; i < sizeof(boot) / sizeof(boot[0]); i++)
    {
        uint8_t *p = rom + 0x40 + 4 * i;
        p[0] = boot[i] >> 24;
        p[1] = boot[i] >> 16;
        p[2] = boot[i] >> 8;
        p[3] = boot[i];
    }
}

int main(int argc, char **argv)
{
    void (*set_env)(retro_environment_t), (*set_video)(retro_video_refresh_t);
    void (*set_audio)(retro_audio_sample_batch_t), (*set_poll)(retro_input_poll_t);
    void (*set_input)(retro_input_state_t);
    void (*init)(void), (*run)(void), (*unload)(void), (*deinit)(void);
    void *(*memory)(unsigned);
    bool (*load)(const struct retro_game_info *), (*save)(void *, size_t);
    size_t (*save_size)(void);
    void (*get_av)(struct retro_system_av_info *);
    struct retro_system_av_info av;
    struct retro_game_info game = { "stopped-reset.z64", rom, sizeof(rom), NULL };
    static const char *const renderers[] = { "gliden64", "glide64", "gln64", "rice" };
    GLuint buffers[NAME_COUNT], textures[NAME_COUNT];
    PFNGLISBUFFERPROC is_buffer;
    PFNGLGENBUFFERSPROC gen_buffers;
    void (APIENTRY *gen_textures)(GLsizei, GLuint *);
    void (APIENTRY *bind_texture)(GLenum, GLuint);
    GLboolean (APIENTRY *is_texture)(GLuint);
    uint32_t *ram;
    void *state, *h;
    EGLContext old;
    unsigned i, r;

    assert(argc == 3);
    h = lib_open(argv[1]);
    assert(h);
    system_dir = argv[2];
    strcpy(opts[0].key, "parallel-n64-gfxplugin"); strcpy(opts[0].val, renderers[0]);
    strcpy(opts[1].key, "parallel-n64-rspplugin"); strcpy(opts[1].val, "hle");
    strcpy(opts[2].key, "parallel-n64-cpucore"); strcpy(opts[2].val, "cached_interpreter");
    nopts = 3;
    SYM(set_env, "retro_set_environment"); SYM(set_video, "retro_set_video_refresh");
    SYM(set_audio, "retro_set_audio_sample_batch"); SYM(set_poll, "retro_set_input_poll");
    SYM(set_input, "retro_set_input_state"); SYM(init, "retro_init");
    SYM(get_av, "retro_get_system_av_info"); SYM(load, "retro_load_game");
    SYM(run, "retro_run"); SYM(unload, "retro_unload_game"); SYM(deinit, "retro_deinit");
    SYM(memory, "retro_get_memory_data"); SYM(save, "retro_serialize");
    SYM(save_size, "retro_serialize_size");
    set_env(env_cb);
    init();
    set_video(video_cb);
    set_audio(audio_batch_cb);
    set_poll(input_poll_cb);
    set_input(input_state_cb);
    make_cart();
    for (r = 0; r < sizeof(renderers) / sizeof(renderers[0]); r++)
    {
        strcpy(opts[0].val, renderers[r]);
        assert(load(&game));
        get_av(&av);
        assert(gl_init(av.geometry.max_width, av.geometry.max_height));
        gl_hw.context_reset();
        run();
        ram = memory(RETRO_MEMORY_SYSTEM_RAM);
        assert(ram[0x900] == 0x1234);
        state = malloc(save_size());
        assert(state && save(state, save_size()));
        ram[0x901] = 1;
        /* The game has gone astray: its frames go on as the console's do. */
        for (i = 0; i < 4; i++)
            run();
        assert(save(state, save_size()));

        /* The replacement does not share object names with the old context.
         * Allocate frontend buffers before the core learns about the switch. */
        old = gl_egl_ctx;
        gl_egl_ctx = eglCreateContext(gl_dpy, gl_cfg, EGL_NO_CONTEXT, gl_ctx_attr);
        assert(gl_egl_ctx != EGL_NO_CONTEXT);
        assert(eglMakeCurrent(gl_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, gl_egl_ctx));
        assert(eglDestroyContext(gl_dpy, old));
        assert(gl_make_framebuffer(gl_fb_w, gl_fb_h));
        is_buffer = (PFNGLISBUFFERPROC)eglGetProcAddress("glIsBuffer");
        gen_buffers = (PFNGLGENBUFFERSPROC)eglGetProcAddress("glGenBuffers");
        gen_textures = (void (APIENTRY *)(GLsizei, GLuint *))eglGetProcAddress("glGenTextures");
        bind_texture = (void (APIENTRY *)(GLenum, GLuint))eglGetProcAddress("glBindTexture");
        is_texture = (GLboolean (APIENTRY *)(GLuint))eglGetProcAddress("glIsTexture");
        assert(is_buffer && gen_buffers && gen_textures && bind_texture && is_texture);
        gen_buffers(NAME_COUNT, buffers);
        gen_textures(NAME_COUNT, textures);
        for (i = 0; i < NAME_COUNT; i++)
        {
            p_glBindBuffer(GL_ARRAY_BUFFER, buffers[i]);
            bind_texture(GL_TEXTURE_2D, textures[i]);
            assert(is_buffer(buffers[i]) && is_texture(textures[i]));
        }
        p_glBindBuffer(GL_ARRAY_BUFFER, 0);
        bind_texture(GL_TEXTURE_2D, 0);
        gl_hw.context_reset(); /* No context_destroy callback for the old context. */
        unload();
        for (i = 0; i < NAME_COUNT; i++)
            if (!is_buffer(buffers[i]) || !is_texture(textures[i]))
            {
                fprintf(stderr, "%s: replacement context lost frontend buffer %u or texture %u\n",
                        renderers[r], buffers[i], textures[i]);
                return 1;
            }
        printf("PASS: frontend objects survive %s context replacement and unload\n", renderers[r]);
        gl_shutdown();
        gl_frame = NULL;
        gl_frame_cap = 0;
        free(state);
    }
    deinit();
    return 0;
}
