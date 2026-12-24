/* Headless libretro host for measuring a core's frame time.
 *
 * Built by `make tools`. Loads the core and a ROM, serves every
 * key=value argument as a core option, accepts and discards video, audio
 * and input, and times each retro_run:
 *
 *   ./lrhost parallel_n64_libretro.dll rom.v64 900 \
 *       parallel-n64-gfxplugin=angrylion parallel-n64-rspplugin=hle \
 *       parallel-n64-cpucore=dynamic_recompiler \
 *       parallel-n64-angrylion-multithread="all threads" \
 *       parallel-n64-angrylion-async=disabled
 *
 * Prints the per-retro_run mean, standard deviation, p50/p90/p99 and
 * worst frame - the variance a player feels - over the run with the
 * first tenth (the boot) left out, plus how many frames were presented
 * and duplicated. LRHOST_DUMPDIR=dir writes the presented frames
 * LRHOST_DUMP_FROM..LRHOST_DUMP_TO (default 595..605), every
 * LRHOST_DUMP_EVERY-th of them (default 1), as raw rows in the
 * core's pixel format (16- or 32-bit)
 * so two configurations can be compared pixel for pixel;
 * (with NNNN.raw.size holding "width height"). LRHOST_INPUT="from-to:id,..."
 * holds RetroPad buttons over ranges of frames; LRHOST_SWFB=1 lends the core
 * a software framebuffer and reports how many frames came back in it.
 * LRHOST_AUDIODUMP=file writes the audio as raw s16 stereo frames.
 * LRHOST_CALENDAR=1 offers a held calendar clock for savestate checks.
 * LRHOST_VK_NEGOTIATION=1 makes lrhost_vk a frontend that predates
 * Vulkan negotiation v2. LRHOST_VERBOSE=1 shows the core's log; LRHOST_STATE=file loads a
 * savestate after the first frame (LRHOST_RESAVE=file saves it straight back), and LRHOST_SAVE=file with LRHOST_SAVE_AT=n saves one
 * after frame n. LRHOST_HASHLOG=file logs a hash of every presented frame with its frame
 * number, for lining up two runs; LRHOST_RAMDUMP=file writes the system RAM at the end.
 * LRHOST_REFUSE_HW_RENDER=1 refuses every hardware context, =gl only OpenGL ones.
 * LRHOST_VFS=1 gives the core a VFS, the content as saf://<path> by path only,
 * and the system and save folders as saf://<folder>.
 * LRHOST_UPSCALER (lrhost_vk) offers a temporal upscaler, and LRHOST_COUNT_PIPELINES=1
 * counts the pipelines the core creates by thread; see lrhost_vulkan.h.
 * LRHOST_SETOPT="frame:key=value,..." changes a core option before that run.
 * LRHOST_SYSTEM_DIR=dir is the system and save folder (lrhost-system). LRHOST_POKE=offset,length
 * writes bytes that change every frame into the system RAM through the memory map
 * before each run after the first, as a cheat or achievement frontend may.
 * LRHOST_RUNAHEAD=1 runs ahead as a frontend does: before each run it saves a
 * state, runs a frame with video and audio off, and loads the state back, so
 * the frames shown are the plain run's and the times include the save and load.
 * LRHOST_LOAD_AT=n loads the state LRHOST_SAVE took back after run n.
 */
#if defined(_WIN32)
#include <windows.h>
#else
#define _GNU_SOURCE
#include <dlfcn.h>
#endif
#include <sys/stat.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <math.h>
#include <stdarg.h>
#include <libretro.h>
#ifdef LRHOST_GL
#include "lrhost_gl.h"
#endif
#ifdef LRHOST_VULKAN
#include "lrhost_vulkan.h"
#endif
#include <features/features_cpu.h>

/* LRHOST_SYSTEM_DIR: the system, save and assets folder (lrhost-system) */
static const char *system_dir = "lrhost-system";
static struct { char key[64]; char val[64]; } opts[64];
static int nopts;
/* LRHOST_SETOPT="frame:key=value,...": the option changed before that run,
 * as a player changing it in the frontend's menu */
static bool opts_changed;
static void opts_at(long frame)
{
    const char *e = getenv("LRHOST_SETOPT");
    while (e && *e)
    {
        long at; char key[64], val[64]; int n = 0, i;
        if (sscanf(e, "%ld:%63[^=]=%63[^,]%n", &at, key, val, &n) != 3) break;
        if (at == frame)
        {
            for (i = 0; i < nopts && strcmp(opts[i].key, key); i++) ;
            if (i < 64)
            {
                snprintf(opts[i].key, sizeof opts[i].key, "%s", key);
                snprintf(opts[i].val, sizeof opts[i].val, "%s", val);
                if (i == nopts) nopts++;
                opts_changed = true;
            }
        }
        e += n; if (*e == ',') e++;
    }
}
static const char *opt(const char *key)
{
    int i;
    for (i = 0; i < nopts; i++) if (!strcmp(opts[i].key, key)) return opts[i].val;
    return NULL;
}

static long frames_presented, frames_duped;
static long run_frame;
/* a frame run ahead: its video and audio are not the run's */
static int hidden_run;
static long dump_from = 595, dump_to = 605, dump_every = 1;
static enum retro_pixel_format pixfmt = RETRO_PIXEL_FORMAT_0RGB1555;
static unsigned vid_w, vid_h;
static uint32_t frame_crc;

/* LRHOST_SWFB=1: answer RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER
 * the awkward way a real frontend may - a pitch wider than the frame, and a
 * buffer poisoned before every loan so a pixel the core leaves unwritten
 * shows up in the dump. */
static uint32_t *swfb; static size_t swfb_cap;
static unsigned long swfb_lent, swfb_frames, swfb_hits;

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
    if (hidden_run) return;
#ifdef LRHOST_GL
    if (data == RETRO_HW_FRAME_BUFFER_VALID)
    {
        data = gl_read_frame(w, h);
        pitch = (size_t)w * 4;
        pixfmt = RETRO_PIXEL_FORMAT_XRGB8888;
        if (!data) { frames_duped++; return; }
    }
#endif
#ifdef LRHOST_VULKAN
    /* a HW frame: read the image back and treat it like a 32-bit frame */
    if (data == RETRO_HW_FRAME_BUFFER_VALID)
    {
        data = vk_read_frame(w, h);
        pitch = (size_t)w * 4;
        pixfmt = RETRO_PIXEL_FORMAT_XRGB8888;
        if (!data) { frames_duped++; return; }
        if (vk_up_on)
        {
            static FILE *ul;
            long n = frames_presented + 1;
            if (!ul && getenv("LRHOST_UPSCALER_LOG")) ul = fopen(getenv("LRHOST_UPSCALER_LOG"), "w");
            if (ul)
            {
                if (vk_up_have_inputs)
                    fprintf(ul, "%ld %ux%u jitter %.6f %.6f flags %u mv %ux%u fmt %u depth %ux%u fmt %u mask %ux%u fmt %u\n", n, w, h,
                            vk_up_inputs.jitter_x, vk_up_inputs.jitter_y, vk_up_inputs.flags,
                            vk_up_inputs.motion_vectors.width, vk_up_inputs.motion_vectors.height, vk_up_inputs.motion_vectors.format,
                            vk_up_inputs.depth.width, vk_up_inputs.depth.height, vk_up_inputs.depth.format,
                            vk_up_inputs.transparency_mask.width, vk_up_inputs.transparency_mask.height,
                            vk_up_inputs.transparency_mask.format);
                else
                    fprintf(ul, "%ld %ux%u none\n", n, w, h);
                fflush(ul);
            }
            if (vk_up_have_inputs)
            {
                vk_up_frames++;
                if (getenv("LRHOST_DUMPDIR") && n >= dump_from && n <= dump_to && (n - dump_from) % dump_every == 0)
                {
                    const struct retro_hw_upscaler_image *imgs[3];
                    const char *names[3] = { "mv", "depth", "mask" };
                    unsigned k;
                    imgs[0] = &vk_up_inputs.motion_vectors; imgs[1] = &vk_up_inputs.depth;
                    imgs[2] = &vk_up_inputs.transparency_mask;
                    for (k = 0; k < 3; k++)
                    {
                        char fn[300]; size_t sz; FILE *df;
                        void *px = vk_read_upscaler_image(imgs[k], &sz);
                        snprintf(fn, sizeof fn, "%s/%04ld.%s.raw", getenv("LRHOST_DUMPDIR"), n, names[k]);
                        if (px && (df = fopen(fn, "wb")) != NULL) { fwrite(px, 1, sz, df); fclose(df); }
                        free(px);
                    }
                }
            }
            vk_up_have_inputs = 0;
        }
    }
#endif
    if (data) { swfb_frames++; if (swfb && data == (const void*)swfb) swfb_hits++; }
    vid_w = w; vid_h = h;
#ifdef LRHOST_VULKAN
    /* a duped frame: a frontend shows the image of set_image() again */
    if (!data) vk_image_kept();
#endif
    if (!data) { frames_duped++; return; }
    frames_presented++;
    if (getenv("LRHOST_HASHLOG"))
    {
        /* one line per presented frame: its number and an FNV-1a hash of
         * the visible pixels, for aligning two runs frame by frame */
        static FILE *hl;
        unsigned bpp = pixfmt == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2;
        uint64_t hh = 1469598103934665603ULL;
        unsigned y, x;
        if (!hl) hl = fopen(getenv("LRHOST_HASHLOG"), "w");
        for (y = 0; y < h; y++)
            for (x = 0; x < w * bpp; x++)
            {
                hh ^= ((const uint8_t*)data)[y * pitch + x];
                hh *= 1099511628211ULL;
            }
        if (hl) { fprintf(hl, "%ld %ld %ux%u %016llx\n", frames_presented, run_frame, w, h, (unsigned long long)hh); fflush(hl); }
    }
    if (getenv("LRHOST_DUMPDIR") && frames_presented >= dump_from && frames_presented <= dump_to
        && (frames_presented - dump_from) % dump_every == 0)
    {
        char n[256], sp[300]; FILE *f; unsigned y;
        unsigned bpp = pixfmt == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2;
        snprintf(n, sizeof n, "%s/%04ld.raw", getenv("LRHOST_DUMPDIR"), frames_presented);
        f = fopen(n, "wb");
        if (f)
        {
            for (y = 0; y < h; y++) fwrite((const uint8_t*)data + y * pitch, 1, w * bpp, f);
            fclose(f);
        }
        /* the frame's size beside it: upscaled and cropped frames differ */
        snprintf(sp, sizeof sp, "%s.size", n);
        f = fopen(sp, "w");
        if (f) { fprintf(f, "%u %u\n", w, h); fclose(f); }
    }
    if (frames_presented % 60 == 0) /* cheap signature: sample a few rows */
    {
        const uint8_t *p = data; unsigned y; uint32_t c = 2166136261u;
        for (y = 0; y < h; y += 16) { unsigned x; for (x = 0; x < w * 2; x += 7) { c ^= p[y * pitch + x]; c *= 16777619u; } }
        frame_crc = c;
    }
}
/* LRHOST_AUDIODUMP=file appends the core's audio, raw s16 stereo frames */
static FILE *audio_dump;
static void audio_sample_cb(int16_t l, int16_t r)
{
    int16_t f[2];
    if (!audio_dump || hidden_run) return;
    f[0] = l; f[1] = r;
    fwrite(f, sizeof(f), 1, audio_dump);
}
static size_t audio_batch_cb(const int16_t *d, size_t n)
{
    if (audio_dump && !hidden_run) fwrite(d, 4, n, audio_dump);
    return n;
}
static void input_poll_cb(void) {}
/* LRHOST_INPUT="from-to:id,from-to:id,...": hold RetroPad button <id> on
 * port 0 over a range of retro_run calls, so a test can drive a menu. */
static int16_t input_state_cb(unsigned port, unsigned dev, unsigned idx, unsigned id)
{
    const char *e = getenv("LRHOST_INPUT");
    if (port != 0 || dev != RETRO_DEVICE_JOYPAD || !e) return 0;
    if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
    {
        int16_t m = 0; unsigned b;
        for (b = 0; b < 16; b++) if (input_state_cb(port, dev, idx, b)) m |= (int16_t)(1 << b);
        return m;
    }
    while (*e)
    {
        long a, b; unsigned i; int n = 0;
        if (sscanf(e, "%ld-%ld:%u%n", &a, &b, &i, &n) != 3) break;
        if (run_frame >= a && run_frame <= b && i == id) return 1;
        e += n; if (*e == ',') e++;
    }
    return 0;
}
static void log_cb(enum retro_log_level lvl, const char *fmt, ...)
{
    if (lvl < RETRO_LOG_WARN && !getenv("LRHOST_VERBOSE")) return;
    { va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); }
}

/* LRHOST_VFS=1: a frontend whose VFS opens paths no stdio can, as
 * Android's saf:// ones: the content is handed over as saf://<its path>,
 * by path only, as to a need_fullpath core. Any other path is opened as it
 * is. VFS v3: files, then folders. */
#ifndef _WIN32
#include <dirent.h>
#include <unistd.h>
#define VFS_MKDIR(p) mkdir(p, 0755)
#else
#include <direct.h>
#define VFS_MKDIR(p) _mkdir(p)
#endif
#define LRHOST_SAF "saf://"
struct retro_vfs_file_handle { FILE *f; char *path; };
struct retro_vfs_dir_handle { void *d; void *e; };
static const char *vfs_real(const char *path)
{
    return strncmp(path, LRHOST_SAF, sizeof(LRHOST_SAF) - 1) ? path : path + sizeof(LRHOST_SAF) - 1;
}
static const char *vfs_get_path(struct retro_vfs_file_handle *h) { return h->path; }
static struct retro_vfs_file_handle *vfs_open(const char *path, unsigned mode, unsigned hints)
{
    const char *m = mode == RETRO_VFS_FILE_ACCESS_READ ? "rb"
        : mode == RETRO_VFS_FILE_ACCESS_WRITE ? "wb"
        : (mode & RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING) ? "r+b" : "w+b";
    struct retro_vfs_file_handle *h;
    FILE *f = path ? fopen(vfs_real(path), m) : NULL;
    (void)hints;
    if (!f) return NULL;
    h = (struct retro_vfs_file_handle*)calloc(1, sizeof(*h));
    h->f = f; h->path = strdup(path);
    return h;
}
static int vfs_close(struct retro_vfs_file_handle *h) { int r = fclose(h->f); free(h->path); free(h); return r ? -1 : 0; }
static int64_t vfs_tell(struct retro_vfs_file_handle *h) { return ftell(h->f); }
static int64_t vfs_seek(struct retro_vfs_file_handle *h, int64_t off, int whence)
{
    return fseek(h->f, (long)off, whence == RETRO_VFS_SEEK_POSITION_START ? SEEK_SET
        : whence == RETRO_VFS_SEEK_POSITION_CURRENT ? SEEK_CUR : SEEK_END) ? -1 : ftell(h->f);
}
static int64_t vfs_size(struct retro_vfs_file_handle *h)
{
    long at = ftell(h->f), n;
    fseek(h->f, 0, SEEK_END); n = ftell(h->f); fseek(h->f, at, SEEK_SET);
    return n;
}
static int64_t vfs_read(struct retro_vfs_file_handle *h, void *s, uint64_t len) { return (int64_t)fread(s, 1, (size_t)len, h->f); }
static int64_t vfs_write(struct retro_vfs_file_handle *h, const void *s, uint64_t len) { return (int64_t)fwrite(s, 1, (size_t)len, h->f); }
static int vfs_flush(struct retro_vfs_file_handle *h) { return fflush(h->f) ? -1 : 0; }
static int vfs_remove(const char *path) { return remove(vfs_real(path)) ? -1 : 0; }
static int vfs_rename(const char *a, const char *b) { return rename(vfs_real(a), vfs_real(b)) ? -1 : 0; }
static int64_t vfs_truncate(struct retro_vfs_file_handle *h, int64_t len)
{
#ifndef _WIN32
    fflush(h->f);
    return ftruncate(fileno(h->f), (off_t)len) ? -1 : 0;
#else
    (void)h; (void)len; return -1;
#endif
}
static int vfs_stat(const char *path, int32_t *size)
{
    struct stat st;
    if (stat(vfs_real(path), &st)) return 0;
    if (size) *size = (int32_t)st.st_size;
    return RETRO_VFS_STAT_IS_VALID | (S_ISDIR(st.st_mode) ? RETRO_VFS_STAT_IS_DIRECTORY : 0);
}
static int vfs_mkdir(const char *dir)
{
    struct stat st;
    if (!VFS_MKDIR(vfs_real(dir))) return 0;
    return (!stat(vfs_real(dir), &st) && S_ISDIR(st.st_mode)) ? -2 : -1;
}
static struct retro_vfs_dir_handle *vfs_opendir(const char *dir, bool hidden)
{
#ifndef _WIN32
    DIR *d = opendir(vfs_real(dir));
    struct retro_vfs_dir_handle *h;
    (void)hidden;
    if (!d) return NULL;
    h = (struct retro_vfs_dir_handle*)calloc(1, sizeof(*h));
    h->d = d;
    return h;
#else
    (void)dir; (void)hidden; return NULL;
#endif
}
static bool vfs_readdir(struct retro_vfs_dir_handle *h)
{
#ifndef _WIN32
    struct dirent *e;
    while ((e = readdir((DIR*)h->d)) && (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")))
        ;
    h->e = e;
    return e != NULL;
#else
    (void)h; return false;
#endif
}
static const char *vfs_dirent_get_name(struct retro_vfs_dir_handle *h)
{
#ifndef _WIN32
    return h->e ? ((struct dirent*)h->e)->d_name : NULL;
#else
    (void)h; return NULL;
#endif
}
static bool vfs_dirent_is_dir(struct retro_vfs_dir_handle *h)
{
#ifndef _WIN32
    return h->e && ((struct dirent*)h->e)->d_type == DT_DIR;
#else
    (void)h; return false;
#endif
}
static int vfs_closedir(struct retro_vfs_dir_handle *h)
{
#ifndef _WIN32
    closedir((DIR*)h->d);
#endif
    free(h);
    return 0;
}
static struct retro_vfs_interface lrhost_vfs;
static bool lrhost_vfs_get(struct retro_vfs_interface_info *info)
{
    if (!getenv("LRHOST_VFS") || info->required_interface_version > 3) return false;
    lrhost_vfs.get_path = vfs_get_path; lrhost_vfs.open = vfs_open; lrhost_vfs.close = vfs_close;
    lrhost_vfs.size = vfs_size; lrhost_vfs.tell = vfs_tell; lrhost_vfs.seek = vfs_seek;
    lrhost_vfs.read = vfs_read; lrhost_vfs.write = vfs_write; lrhost_vfs.flush = vfs_flush;
    lrhost_vfs.remove = vfs_remove; lrhost_vfs.rename = vfs_rename; lrhost_vfs.truncate = vfs_truncate;
    lrhost_vfs.stat = vfs_stat; lrhost_vfs.mkdir = vfs_mkdir; lrhost_vfs.opendir = vfs_opendir;
    lrhost_vfs.readdir = vfs_readdir; lrhost_vfs.dirent_get_name = vfs_dirent_get_name;
    lrhost_vfs.dirent_is_dir = vfs_dirent_is_dir; lrhost_vfs.closedir = vfs_closedir;
    info->required_interface_version = 3;
    info->iface = &lrhost_vfs;
    return true;
}

static bool RETRO_CALLCONV calendar_start(struct retro_calendar_time *t)
{
    t->sec = 946684800;
    t->nsec = 0;
    t->utc_offset = 19800;
    return true;
}

static bool RETRO_CALLCONV calendar_held(struct retro_calendar_time *t)
{
    (void)t;
    return false;
}

static bool env_cb(unsigned cmd, void *data)
{
    /* a frontend whose video driver cannot give the core a context */
    if (cmd == RETRO_ENVIRONMENT_SET_HW_RENDER && getenv("LRHOST_REFUSE_HW_RENDER")
            && (strcmp(getenv("LRHOST_REFUSE_HW_RENDER"), "gl") != 0
                || ((struct retro_hw_render_callback*)data)->context_type != RETRO_HW_CONTEXT_VULKAN))
        return false;
    switch (cmd)
    {
    case RETRO_ENVIRONMENT_GET_CALENDAR_TIME_INTERFACE:
    {
        struct retro_calendar_time_interface *iface = data;
        if (!getenv("LRHOST_CALENDAR") || !iface || !iface->interface_version)
            return false;
        iface->interface_version = 1;
        iface->get_start_time = calendar_start;
        iface->get_current_time = calendar_held;
        return true;
    }
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        ((struct retro_log_callback*)data)->log = log_cb; return true;
    case RETRO_ENVIRONMENT_GET_VFS_INTERFACE:
        return lrhost_vfs_get((struct retro_vfs_interface_info*)data);
    case RETRO_ENVIRONMENT_GET_VARIABLE:
    {
        struct retro_variable *v = data;
        v->value = opt(v->key);
        return v->value != NULL;
    }
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
        *(bool*)data = opts_changed; opts_changed = false; return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        pixfmt = *(enum retro_pixel_format*)data; return true;
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
    case RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY:
        if (getenv("LRHOST_VFS"))
        {
            /* the folders too at paths only the VFS opens */
            static char saf_dir[4096];
            snprintf(saf_dir, sizeof saf_dir, "%s%s", LRHOST_SAF, system_dir);
            *(const char**)data = saf_dir; return true;
        }
        *(const char**)data = system_dir; return true;
    case RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER:
    {
        struct retro_framebuffer *fb = (struct retro_framebuffer*)data;
        size_t stride, need, k;
        if (!getenv("LRHOST_SWFB")) return false;
        stride = ((size_t)fb->width + 63 + 16) & ~(size_t)63;
        need = stride * fb->height;
        if (need > swfb_cap) { free(swfb); swfb = (uint32_t*)malloc(need * 4); swfb_cap = swfb ? need : 0; }
        if (!swfb) return false;
        for (k = 0; k < need; k++) swfb[k] = 0xAB00CDEFu;
        fb->data = swfb; fb->pitch = stride * 4; fb->format = RETRO_PIXEL_FORMAT_XRGB8888;
        fb->memory_flags = RETRO_MEMORY_TYPE_CACHED;
        swfb_lent++;
        return true;
    }
    case RETRO_ENVIRONMENT_GET_CAN_DUPE:
        *(bool*)data = true; return true;
    case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
        *(int*)data = hidden_run ? 0 : 3; return true;
#ifdef LRHOST_GL
    case RETRO_ENVIRONMENT_SET_HW_RENDER:
    {
        struct retro_hw_render_callback *cb = (struct retro_hw_render_callback*)data;
        if (cb->context_type != RETRO_HW_CONTEXT_OPENGL && cb->context_type != RETRO_HW_CONTEXT_OPENGL_CORE) return false;
        cb->get_current_framebuffer = gl_get_current_framebuffer;
        cb->get_proc_address = gl_get_proc_address;
        gl_hw = *cb;
        return true;
    }
    case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
        *(unsigned*)data = RETRO_HW_CONTEXT_OPENGL; return true;
#endif
#ifdef LRHOST_VULKAN
    case RETRO_ENVIRONMENT_SET_HW_RENDER:
    {
        struct retro_hw_render_callback *cb = (struct retro_hw_render_callback*)data;
        if (cb->context_type != RETRO_HW_CONTEXT_VULKAN) return false;
        vk_hw = *cb;
        return true;
    }
    case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE:
    {
        const struct retro_hw_render_context_negotiation_interface *n =
            (const struct retro_hw_render_context_negotiation_interface*)data;
        if (n->interface_type != RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN) return false;
        /* a frontend that predates v2 drops any other version */
        if (vk_offer < 2 && n->interface_version != 1) { fprintf(stderr, "lrhost_vk: interface version %u from the core\n", n->interface_version); return true; }
        vk_neg = (const struct retro_hw_render_context_negotiation_interface_vulkan*)data;
        return true;
    }
    case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT:
    {
        struct retro_hw_render_context_negotiation_interface *n =
            (struct retro_hw_render_context_negotiation_interface*)data;
        if (vk_offer < 2) return false;   /* unknown to such a frontend */
        n->interface_version = n->interface_type == RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN ? 2 : 0;
        return true;
    }
    case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
        if (!vk_ready) return false;
        *(const struct retro_hw_render_interface**)data = (const struct retro_hw_render_interface*)&vk_iface;
        return true;
    case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
        *(unsigned*)data = RETRO_HW_CONTEXT_VULKAN; return true;
    case RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE:
        if (!vk_up_on) return false;
        if (!vk_ready) { vk_up_announced++; return false; }
        *(const struct retro_hw_render_upscaler_interface**)data = &vk_up_iface;
        return true;
#elif !defined(LRHOST_GL)
    case RETRO_ENVIRONMENT_SET_HW_RENDER:
        return false;   /* software renderers only */
    case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
        *(unsigned*)data = RETRO_HW_CONTEXT_NONE; return true;
#endif
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS:
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL:
    case RETRO_ENVIRONMENT_SET_VARIABLES:
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
    case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
    case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
    case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
    case RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO:
    case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
    case RETRO_ENVIRONMENT_SET_GEOMETRY:
    case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
    case RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY:
        return true;
    case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
        *(unsigned*)data = 2; return true;
    case RETRO_ENVIRONMENT_GET_LANGUAGE:
        *(unsigned*)data = RETRO_LANGUAGE_ENGLISH; return true;
    case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
        return false;
    default:
        return false;
    }
}

static void pace_sleep(unsigned ms)
{
#if defined(_WIN32)
    Sleep(ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000; ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

static double now_ms(void)
{
    return (double)cpu_features_get_time_usec() / 1e3;
}

#if defined(_WIN32)
static void *lib_open(const char *p) { return (void*)LoadLibraryA(p); }
static void *lib_sym(void *h, const char *n) { return (void*)GetProcAddress((HMODULE)h, n); }
static const char *lib_err(void) { static char b[64]; snprintf(b, sizeof b, "error %lu", GetLastError()); return b; }
#define MKDIR(p) _mkdir(p)
#include <direct.h>
#else
static void *lib_open(const char *p) { return dlopen(p, RTLD_NOW | RTLD_LOCAL); }
static void *lib_sym(void *h, const char *n) { return dlsym(h, n); }
static const char *lib_err(void) { return dlerror(); }
#define MKDIR(p) mkdir(p, 0755)
#endif
static int cmp_d(const void *a, const void *b) { double x = *(const double*)a, y = *(const double*)b; return (x > y) - (x < y); }

int main(int argc, char **argv)
{
    void *h; int i, nframes; double load_ms;
    void *ra_buf = NULL, *saved = NULL; size_t ra_size = 0, saved_size = 0;
    void (*set_env)(retro_environment_t);
    void (*set_video)(retro_video_refresh_t);
    void (*set_audio)(retro_audio_sample_t);
    void (*set_audio_batch)(retro_audio_sample_batch_t);
    void (*set_input_poll)(retro_input_poll_t);
    void (*set_input_state)(retro_input_state_t);
    void (*r_init)(void); void (*r_deinit)(void); void (*r_unload)(void);
    bool (*r_load)(const struct retro_game_info*);
    void (*r_run)(void);
    void (*r_get_av)(struct retro_system_av_info*);
    bool (*r_unserialize)(const void*, size_t);
    size_t (*r_serialize_size)(void);
    void *(*r_get_memory_data)(unsigned);
    size_t (*r_get_memory_size)(unsigned);
    bool (*r_serialize)(void*, size_t);
    struct retro_game_info game;
    struct retro_system_av_info av;
    double *ft, sum = 0, sq = 0, t0, t1, t_first;
    FILE *f;

    if (argc < 4) { fprintf(stderr, "usage: %s core.so rom FRAMES [key=value ...]\n", argv[0]); return 2; }
    for (i = 4; i < argc && nopts < 64; i++)
    {
        const char *eq = strchr(argv[i], '=');
        if (!eq) continue;
        snprintf(opts[nopts].key, sizeof opts[nopts].key, "%.*s", (int)(eq - argv[i]), argv[i]);
        snprintf(opts[nopts].val, sizeof opts[nopts].val, "%s", eq + 1);
        nopts++;
    }
    nframes = atoi(argv[3]);
    if (getenv("LRHOST_AUDIODUMP")) audio_dump = fopen(getenv("LRHOST_AUDIODUMP"), "wb");
    if (getenv("LRHOST_DUMP_FROM")) dump_from = atol(getenv("LRHOST_DUMP_FROM"));
    if (getenv("LRHOST_DUMP_TO"))   dump_to   = atol(getenv("LRHOST_DUMP_TO"));
    if (getenv("LRHOST_DUMP_EVERY")) dump_every = atol(getenv("LRHOST_DUMP_EVERY"));
    if (dump_every < 1) dump_every = 1;
#ifdef LRHOST_VULKAN
    if (getenv("LRHOST_VK_NEGOTIATION")) vk_offer = (unsigned)atoi(getenv("LRHOST_VK_NEGOTIATION"));
    vk_up_init();
#endif
    if (getenv("LRHOST_SYSTEM_DIR")) system_dir = getenv("LRHOST_SYSTEM_DIR");
    /* minutes of software compiling that only the pipelines lane is about */
    if (!getenv("LRHOST_KNOWN_PIPELINES")) putenv((char*)"PARALLEL_RDP_NO_KNOWN_PIPELINES=1");
    /* Counting what the frame's threads build needs the pipelines built
     * ahead to be there first: the core waits for them at load. A frontend
     * never does; LRHOST_AS_FRONTEND=1 runs the core that way */
    if (!getenv("LRHOST_AS_FRONTEND")) putenv((char*)"PARALLEL_RDP_TEST_WAIT_PIPELINES=1");
    MKDIR(system_dir);

    h = lib_open(argv[1]);
    if (!h) { fprintf(stderr, "cannot load %s: %s\n", argv[1], lib_err()); return 1; }
#define SYM(v, n) *(void**)&v = lib_sym(h, n); if (!v) { fprintf(stderr, "missing %s\n", n); return 1; }
    SYM(set_env, "retro_set_environment"); SYM(set_video, "retro_set_video_refresh");
    SYM(set_audio, "retro_set_audio_sample"); SYM(set_audio_batch, "retro_set_audio_sample_batch");
    SYM(set_input_poll, "retro_set_input_poll"); SYM(set_input_state, "retro_set_input_state");
    SYM(r_init, "retro_init"); SYM(r_deinit, "retro_deinit"); SYM(r_unload, "retro_unload_game"); SYM(r_load, "retro_load_game");
    SYM(r_run, "retro_run"); SYM(r_get_av, "retro_get_system_av_info");
    SYM(r_unserialize, "retro_unserialize");
    SYM(r_serialize_size, "retro_serialize_size");
    SYM(r_get_memory_data, "retro_get_memory_data");
    SYM(r_get_memory_size, "retro_get_memory_size");
    SYM(r_serialize, "retro_serialize");

    set_env(env_cb); r_init();
    set_video(video_cb); set_audio(audio_sample_cb); set_audio_batch(audio_batch_cb);
    set_input_poll(input_poll_cb); set_input_state(input_state_cb);

    if (getenv("LRHOST_VFS"))
    {
        /* by path only, a path only the VFS opens */
        static char saf[4096];
        snprintf(saf, sizeof saf, "%s%s", LRHOST_SAF, argv[2]);
        game.data = NULL; game.size = 0; game.path = saf;
    }
    else
    {
        f = fopen(argv[2], "rb");
        if (!f) { perror(argv[2]); return 1; }
        fseek(f, 0, SEEK_END); game.size = ftell(f); fseek(f, 0, SEEK_SET);
        game.data = malloc(game.size); if (fread((void*)game.data, 1, game.size, f) != game.size) return 1; fclose(f);
        game.path = argv[2];
    }
    game.meta = NULL;
    load_ms = now_ms();
    if (!r_load(&game)) { fprintf(stderr, "retro_load_game failed\n"); return 1; }
#ifdef LRHOST_GL
    if (gl_hw.context_type == RETRO_HW_CONTEXT_OPENGL || gl_hw.context_type == RETRO_HW_CONTEXT_OPENGL_CORE)
    {
        struct retro_system_av_info gav;
        r_get_av(&gav);
        if (!gl_init(gav.geometry.max_width, gav.geometry.max_height)) return 1;
        if (gl_hw.context_reset) gl_hw.context_reset();
    }
#endif
#ifdef LRHOST_VULKAN
    if (vk_hw.context_type == RETRO_HW_CONTEXT_VULKAN)
    {
        if (!vk_init()) return 1;
        if (vk_hw.context_reset) vk_hw.context_reset();
    }
#endif
    /* what a frontend waits through before the first frame (the host's
     * own GL or Vulkan set-up included) */
    load_ms = now_ms() - load_ms;
    printf("retro_load_game and context_reset: %.3f ms\n", load_ms);
    r_get_av(&av);

    /* LRHOST_STATE=file loads a savestate after the first frame, so a
     * run can start inside a game rather than at its boot */
    if (getenv("LRHOST_STATE"))
    {
        FILE *sf = fopen(getenv("LRHOST_STATE"), "rb");
        if (sf)
        {
            long n; void *st;
            fseek(sf, 0, SEEK_END); n = ftell(sf); fseek(sf, 0, SEEK_SET);
            st = malloc(n);
            if (!st || fread(st, 1, n, sf) != (size_t)n)
            {
                fprintf(stderr, "%s: short read\n", getenv("LRHOST_STATE"));
                return 1;
            }
            r_run();
            if (!r_unserialize(st, n))
            {
                fprintf(stderr, "savestate rejected\n");
                return 1;
            }
            /* LRHOST_RESAVE=file saves the state straight back after the load */
            if (getenv("LRHOST_RESAVE"))
            {
                size_t rn = r_serialize_size(); void *rb = malloc(rn); FILE *rf;
                if (!rb || !r_serialize(rb, rn) || (rf = fopen(getenv("LRHOST_RESAVE"), "wb")) == NULL)
                {
                    fprintf(stderr, "resave failed\n");
                    return 1;
                }
                fwrite(rb, 1, rn, rf);
                fclose(rf);
                free(rb);
            }
            free(st); fclose(sf);
        }
        else
        {
            perror(getenv("LRHOST_STATE"));
            return 1;
        }
    }

    ft = calloc(nframes, sizeof *ft);
    t_first = now_ms();
    for (i = 0; i < nframes; i++)
    {
        /* LRHOST_POKE=offset,length writes bytes that change every frame
         * into the system RAM through the memory map before each run, as a
         * cheat or achievement frontend may */
        if (getenv("LRHOST_POKE") && i > 0)
        {
            unsigned long off = 0, len = 0, k;
            unsigned char *ram = (unsigned char*)r_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
            size_t ram_size = r_get_memory_size(RETRO_MEMORY_SYSTEM_RAM);
            if (ram && sscanf(getenv("LRHOST_POKE"), "%lu,%lu", &off, &len) == 2 && off + len <= ram_size)
                for (k = 0; k < len; k++)
                    ram[off + k] = (unsigned char)((k * 7u + (unsigned)i * 13u) ^ (k >> 3));
        }
#ifdef LRHOST_VULKAN
        if (getenv("LRHOST_VK_RESET_EVERY") && i > 0 && vk_ready
              && i % atoi(getenv("LRHOST_VK_RESET_EVERY")) == 0 && !vk_reset_context())
        { fprintf(stderr, "lrhost_vk: no device after a reset at %d\n", i); return 1; }
#endif
#ifdef LRHOST_GL
        if (getenv("LRHOST_GL_SWITCH_EVERY") && i > 0 && gl_egl_ctx != EGL_NO_CONTEXT
              && i % atoi(getenv("LRHOST_GL_SWITCH_EVERY")) == 0 && !gl_switch_context())
            return 1;
#endif
        /* LRHOST_PACE_MS=n sleeps n ms before each run, as a frontend
         * paced by the display does: work on the core's own threads gets
         * real time between runs */
        if (getenv("LRHOST_PACE_MS")) pace_sleep((unsigned)atoi(getenv("LRHOST_PACE_MS")));
        opts_at(i);
        run_frame = i; t0 = now_ms();
        if (getenv("LRHOST_RUNAHEAD") && i > 0)
        {
            if (!ra_buf) { ra_size = r_serialize_size(); ra_buf = malloc(ra_size); }
            if (!ra_buf || !r_serialize(ra_buf, ra_size)) { fprintf(stderr, "run-ahead save failed at %d\n", i); return 1; }
            hidden_run = 1; r_run(); hidden_run = 0;
            if (!r_unserialize(ra_buf, ra_size)) { fprintf(stderr, "run-ahead load failed at %d\n", i); return 1; }
        }
        r_run(); t1 = now_ms();
        /* LRHOST_SAVE=file with LRHOST_SAVE_AT=n saves a state after run n */
        if (getenv("LRHOST_SAVE") && getenv("LRHOST_SAVE_AT") && i == atol(getenv("LRHOST_SAVE_AT")))
        {
            size_t sn = r_serialize_size(); void *sb = malloc(sn); FILE *sf;
            if (sb && r_serialize(sb, sn) && (sf = fopen(getenv("LRHOST_SAVE"), "wb")) != NULL)
            {
                fwrite(sb, 1, sn, sf);
                fclose(sf);
            }
            free(saved);
            saved = sb; saved_size = sn;
        }
        /* LRHOST_LOAD_AT=n loads that state back after run n */
        if (saved && getenv("LRHOST_LOAD_AT") && i == atol(getenv("LRHOST_LOAD_AT"))
              && !r_unserialize(saved, saved_size))
        {
            fprintf(stderr, "load failed at %d\n", i);
            return 1;
        }
        ft[i] = t1 - t0;
    }
    /* LRHOST_RAMDUMP=file writes the core's system RAM after the last frame */
    if (getenv("LRHOST_RAMDUMP"))
    {
        void *ram = r_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
        size_t ram_size = r_get_memory_size(RETRO_MEMORY_SYSTEM_RAM);
        FILE *rf = fopen(getenv("LRHOST_RAMDUMP"), "wb");
        if (rf)
        {
            if (ram) fwrite(ram, 1, ram_size, rf);
            fclose(rf);
        }
    }
    for (i = nframes / 10; i < nframes; i++) { sum += ft[i]; sq += ft[i] * ft[i]; }   /* skip the boot */
    {
        int n = nframes - nframes / 10; double mean = sum / n, sd = sqrt(sq / n - mean * mean);
        double *s = malloc(n * sizeof *s); memcpy(s, ft + nframes / 10, n * sizeof *s); qsort(s, n, sizeof *s, cmp_d);
        if (getenv("LRHOST_SWFB"))
            printf("swfb: lent %lu, frames %lu, presented from the lent buffer %lu\n", swfb_lent, swfb_frames, swfb_hits);
        printf("%s: %dx%d %.2ffps | %d frames in %.1fs | per retro_run: mean %.3f ms sd %.3f | p50 %.3f p90 %.3f p99 %.3f max %.3f ms | presented %ld duped %ld | sig %08x\n",
               strrchr(argv[2], '/') ? strrchr(argv[2], '/') + 1 : argv[2], av.geometry.base_width, av.geometry.base_height, av.timing.fps,
               nframes, (now_ms() - t_first) / 1e3, mean, sd, s[n / 2], s[n * 9 / 10], s[n * 99 / 100], s[n - 1],
               frames_presented, frames_duped, frame_crc);
        free(s);
    }
    load_ms = now_ms();
#ifdef LRHOST_GL
    gl_shutdown();
#endif
#ifdef LRHOST_VULKAN
    if (vk_up_on)
        printf("upscaler: asked for in retro_load_game %d, frames with inputs %ld\n", vk_up_announced, vk_up_frames);
    vk_shutdown();
#endif
    /* as RetroArch closes content: the context goes first, then the game
     * is unloaded (the core runs on to a stop: past its context) */
    r_unload();
    r_deinit();
    /* what a frontend waits through at content close */
    printf("context_destroy and retro_deinit: %.3f ms\n", now_ms() - load_ms);
    free(ft);
    free(saved);
    free(ra_buf);
    free((void*)game.data);
    return 0;
}
