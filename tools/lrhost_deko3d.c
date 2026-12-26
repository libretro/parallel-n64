/* A headless libretro host with a deko3d device, for the renderer's deko3d
 * backend, on a machine that is no Switch: the device is the software one
 * of tools/deko3d/dk_software.c, linked in here, whose calls the core finds
 * in this program (a core built with HAVE_DEKO3D=1).
 *
 *   lrhost_deko3d core.so rom FRAMES [key=value ...]
 *
 * LRHOST_DUMPDIR, LRHOST_DUMP_FROM, LRHOST_DUMP_TO, LRHOST_DUMP_EVERY:
 * frames written as NNNN.raw (RGBA, rows top-down) with NNNN.raw.size, as
 * lrhost_vk writes them, so the two can be compared frame for frame.
 * LRHOST_HASHLOG: a hash of each frame. LRHOST_SYSTEM_DIR: the system,
 * save and assets folder. LRHOST_RESET_AT: the context destroyed and made
 * anew before that frame. LRHOST_DRAW_FROM: nothing is drawn before that
 * many frames were presented. LRHOST_INPUT: "from-to:id,...", buttons held,
 * as lrhost has it. Fails if the device had something to complain of.
 * C89. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <dlfcn.h>
#include <sys/stat.h>

#include <libretro.h>
#include <libretro_deko3d.h>
#include "deko3d/dk_software.h"

#define SYNC_INDICES 3

static const char *system_dir = "lrhost-system";
static struct { char key[64]; char val[64]; } opts[64];
static int nopts;
static long run_frame, frames_presented, frames_duped, dump_from = 595, dump_to = 605, dump_every = 1;

static DkDevice dev;
static struct retro_hw_render_callback hw;
static struct retro_hw_render_interface_deko3d iface;
static struct retro_deko3d_image handed;
static DkImage handed_image;
static DkFence handed_fence;
static int has_image, has_fence;
static uint8_t *frame, *whole;
static unsigned whole_w, whole_h;
static long reset_at = -1, draw_from;

static const char *opt(const char *key)
{
   int i;
   for (i = 0; i < nopts; i++)
      if (!strcmp(opts[i].key, key))
         return opts[i].val;
   return NULL;
}

static void set_image(void *h, const struct retro_deko3d_image *image, const DkFence *fence)
{
   (void)h;
   has_image = image != NULL;
   has_fence = image && fence;
   if (image)
   {
      handed       = *image;
      handed_image = *image->image;
   }
   if (has_fence)
      handed_fence = *fence;
}
static uint32_t get_sync_index(void *h) { (void)h; return (uint32_t)(run_frame % SYNC_INDICES); }
static uint32_t get_sync_index_mask(void *h) { (void)h; return (1u << SYNC_INDICES) - 1; }
static void wait_sync_index(void *h) { (void)h; }

static void log_cb(enum retro_log_level lvl, const char *fmt, ...)
{
   va_list ap;
   if (lvl < RETRO_LOG_WARN && !getenv("LRHOST_VERBOSE"))
      return;
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
}

static bool env_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback*)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *v = (struct retro_variable*)data;
         v->value = opt(v->key);
         return v->value != NULL;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool*)data = false;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY:
         *(const char**)data = system_dir;
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool*)data = true;
         return true;
      case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
         if (data)
            *(int*)data = RETRO_AV_ENABLE_VIDEO | RETRO_AV_ENABLE_AUDIO;
         return true;
      case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
         *(unsigned*)data = RETRO_HW_CONTEXT_DEKO3D;
         return true;
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
      {
         struct retro_hw_render_callback *cb = (struct retro_hw_render_callback*)data;
         if (cb->context_type != RETRO_HW_CONTEXT_DEKO3D)
            return false;
         hw = *cb;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         *(const struct retro_hw_render_interface_deko3d**)data = &iface;
         return true;
      case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
         return true;
      case RETRO_ENVIRONMENT_GET_LANGUAGE:
         *(unsigned*)data = RETRO_LANGUAGE_ENGLISH;
         return true;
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
         return true;
      case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
         *(unsigned*)data = 2;
         return true;
      default:
         break;
   }
   return false;
}

/* the image handed over, its fence waited for: RGBA rows, the top one first */
static const uint8_t *read_frame(unsigned w, unsigned h)
{
   unsigned y;
   if (!has_image || w > handed.width || h > handed.height)
      return NULL;
   if (whole_w != handed.image_width || whole_h != handed.image_height)
   {
      whole_w = handed.image_width;
      whole_h = handed.image_height;
      whole = (uint8_t*)realloc(whole, (size_t)whole_w * whole_h * 4);
      frame = (uint8_t*)realloc(frame, (size_t)whole_w * whole_h * 4);
   }
   dk_software_read(&handed_image, has_fence ? &handed_fence : NULL, whole);
   for (y = 0; y < h; y++)
      memcpy(frame + (size_t)y * w * 4,
            whole + ((size_t)(hw.bottom_left_origin ? handed.y + h - 1 - y : handed.y + y) * whole_w + handed.x) * 4,
            (size_t)w * 4);
   return frame;
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   const uint8_t *p;
   (void)pitch;
   if (data != RETRO_HW_FRAME_BUFFER_VALID || !(p = read_frame(w, h)))
   {
      frames_duped++;
      return;
   }
   frames_presented++;
   if (getenv("LRHOST_HASHLOG"))
   {
      static FILE *hl;
      uint64_t hh = 1469598103934665603ULL;
      size_t i;
      for (i = 0; i < (size_t)w * h * 4; i++)
      {
         hh ^= p[i];
         hh *= 1099511628211ULL;
      }
      if (!hl)
         hl = fopen(getenv("LRHOST_HASHLOG"), "w");
      if (hl)
      {
         fprintf(hl, "%ld %ld %ux%u %016llx\n", frames_presented, run_frame, w, h, (unsigned long long)hh);
         fflush(hl);
      }
   }
   if (getenv("LRHOST_DUMPDIR") && frames_presented >= dump_from && frames_presented <= dump_to
         && (frames_presented - dump_from) % dump_every == 0)
   {
      char n[512], sp[520];
      FILE *f;
      sprintf(n, "%s/%04ld.raw", getenv("LRHOST_DUMPDIR"), frames_presented);
      f = fopen(n, "wb");
      if (f)
      {
         fwrite(p, 1, (size_t)w * h * 4, f);
         fclose(f);
      }
      sprintf(sp, "%s.size", n);
      f = fopen(sp, "w");
      if (f)
      {
         fprintf(f, "%u %u\n", w, h);
         fclose(f);
      }
   }
}

static void audio_sample_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch_cb(const int16_t *d, size_t n) { (void)d; return n; }
static void input_poll_cb(void) { }
static int16_t input_state_cb(unsigned port, unsigned device, unsigned index, unsigned id)
{
   const char *at = getenv("LRHOST_INPUT");
   (void)index;
   if (port != 0 || device != RETRO_DEVICE_JOYPAD || !at)
      return 0;
   if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
   {
      int16_t held = 0;
      unsigned k;
      for (k = 0; k < 16; k++)
         if (input_state_cb(port, device, index, k))
            held |= (int16_t)(1 << k);
      return held;
   }
   while (*at)
   {
      long from, to;
      unsigned button;
      int len = 0;
      if (sscanf(at, "%ld-%ld:%u%n", &from, &to, &button, &len) != 3)
         break;
      if (run_frame >= from && run_frame <= to && button == id)
         return 1;
      at += len;
      if (*at == ',')
         at++;
   }
   return 0;
}

int main(int argc, char **argv)
{
   void *h;
   DkDeviceMaker dm;
   struct retro_game_info game;
   FILE *f;
   long nframes, i;
   int k;
   void (*set_env)(retro_environment_t);
   void (*set_video)(retro_video_refresh_t);
   void (*set_audio)(retro_audio_sample_t);
   void (*set_audio_batch)(retro_audio_sample_batch_t);
   void (*set_input_poll)(retro_input_poll_t);
   void (*set_input_state)(retro_input_state_t);
   void (*r_init)(void);
   void (*r_deinit)(void);
   void (*r_unload)(void);
   bool (*r_load)(const struct retro_game_info*);
   void (*r_run)(void);

   if (argc < 4)
   {
      fprintf(stderr, "usage: %s core.so rom FRAMES [key=value ...]\n", argv[0]);
      return 2;
   }
   for (k = 4; k < argc && nopts < 64; k++)
   {
      const char *eq = strchr(argv[k], '=');
      if (!eq)
         continue;
      sprintf(opts[nopts].key, "%.*s", (int)(eq - argv[k]) < 63 ? (int)(eq - argv[k]) : 63, argv[k]);
      sprintf(opts[nopts].val, "%.63s", eq + 1);
      nopts++;
   }
   nframes = atol(argv[3]);
   if (getenv("LRHOST_DUMP_FROM")) dump_from = atol(getenv("LRHOST_DUMP_FROM"));
   if (getenv("LRHOST_DUMP_TO")) dump_to = atol(getenv("LRHOST_DUMP_TO"));
   if (getenv("LRHOST_DUMP_EVERY")) dump_every = atol(getenv("LRHOST_DUMP_EVERY"));
   if (dump_every < 1) dump_every = 1;
   if (getenv("LRHOST_SYSTEM_DIR")) system_dir = getenv("LRHOST_SYSTEM_DIR");
   if (getenv("LRHOST_DRAW_FROM")) draw_from = atol(getenv("LRHOST_DRAW_FROM"));
   if (getenv("LRHOST_RESET_AT")) reset_at = atol(getenv("LRHOST_RESET_AT"));
   mkdir(system_dir, 0777);

   /* as RetroArch's: depth 0 to 1, rows from the top */
   dkDeviceMakerDefaults(&dm);
   dm.flags = DkDeviceFlags_DepthZeroToOne | DkDeviceFlags_OriginUpperLeft;
   dev = dkDeviceCreate(&dm);

   h = dlopen(argv[1], RTLD_NOW);
   if (!h)
   {
      fprintf(stderr, "cannot load %s: %s\n", argv[1], dlerror());
      return 1;
   }
#define SYM(v, n) *(void**)&v = dlsym(h, n); if (!v) { fprintf(stderr, "missing %s\n", n); return 1; }
   SYM(set_env, "retro_set_environment");
   SYM(set_video, "retro_set_video_refresh");
   SYM(set_audio, "retro_set_audio_sample");
   SYM(set_audio_batch, "retro_set_audio_sample_batch");
   SYM(set_input_poll, "retro_set_input_poll");
   SYM(set_input_state, "retro_set_input_state");
   SYM(r_init, "retro_init");
   SYM(r_deinit, "retro_deinit");
   SYM(r_unload, "retro_unload_game");
   SYM(r_load, "retro_load_game");
   SYM(r_run, "retro_run");

   set_env(env_cb);
   r_init();
   set_video(video_cb);
   set_audio(audio_sample_cb);
   set_audio_batch(audio_batch_cb);
   set_input_poll(input_poll_cb);
   set_input_state(input_state_cb);

   f = fopen(argv[2], "rb");
   if (!f)
   {
      perror(argv[2]);
      return 1;
   }
   fseek(f, 0, SEEK_END);
   game.size = (size_t)ftell(f);
   fseek(f, 0, SEEK_SET);
   game.data = malloc(game.size);
   if (!game.data || fread((void*)game.data, 1, game.size, f) != game.size)
      return 1;
   fclose(f);
   game.path = argv[2];
   game.meta = NULL;
   if (!r_load(&game))
   {
      fprintf(stderr, "retro_load_game failed\n");
      return 1;
   }
   if (hw.context_type != RETRO_HW_CONTEXT_DEKO3D)
   {
      fprintf(stderr, "the core asked for no deko3d context\n");
      return 1;
   }
   iface.interface_type      = RETRO_HW_RENDER_INTERFACE_DEKO3D;
   iface.interface_version   = RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION;
   iface.handle              = &iface;
   iface.device              = dev;
   iface.set_image           = set_image;
   iface.get_sync_index      = get_sync_index;
   iface.get_sync_index_mask = get_sync_index_mask;
   iface.wait_sync_index     = wait_sync_index;
   if (hw.context_reset)
      hw.context_reset();

   for (i = 0; i < nframes; i++)
   {
      run_frame = i;
      if (i == reset_at)
      {
         has_image = 0;
         hw.context_destroy();
         hw.context_reset();
      }
      dk_software_draws(frames_presented >= draw_from);
      r_run();
   }
   printf("frames: %ld presented, %ld duped\n", frames_presented, frames_duped);
   printf("waits between draws: %lu\n", dk_software_waits());
   if (hw.context_destroy)
      hw.context_destroy();
   r_unload();
   r_deinit();
   dkDeviceDestroy(dev);
   if (dk_software_complaints())
   {
      fprintf(stderr, "the deko3d device complained %u times\n", dk_software_complaints());
      return 1;
   }
   return 0;
}
