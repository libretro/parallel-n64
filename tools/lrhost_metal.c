/* A headless libretro host with a Metal device, for the renderer's Metal
 * backend.
 *
 *   lrhost_metal core.so rom FRAMES [key=value ...]
 *
 * On a Mac the device is the machine's. Anywhere else it is a stand-in for
 * Metal in software (tools/metal/mtlsim.h), linked in here with the
 * Objective-C runtime's few functions, which the core finds in this program
 * (a core built with HAVE_VKR_METAL=1): it runs the AIR the core made, holds
 * the core to what Metal asks of its caller, and any complaint fails the
 * run.
 *
 * It does what a frontend does: what it shows of a frame is a command buffer
 * of its own on the queue it shares with the core, and no more than three
 * frames are under way - before the core draws into a sync index again, the
 * frame that index had is waited for. A frame is read then, so all the core
 * wrote for later ones has been written by the time it is drawn.
 *
 * LRHOST_DUMPDIR, LRHOST_DUMP_FROM, LRHOST_DUMP_TO, LRHOST_DUMP_EVERY:
 * frames written as NNNN.raw (RGBA, rows top-down) with NNNN.raw.size, as
 * lrhost_vk writes them, so the two can be compared frame for frame.
 * LRHOST_HASHLOG: a hash of each frame. LRHOST_SYSTEM_DIR: the system,
 * save and assets folder. LRHOST_RESET_AT: the context destroyed and made
 * anew before that frame. LRHOST_WAITS: the times the core itself may wait
 * for the GPU, 0 where it is not given (known on the stand-in only).
 * LRHOST_NO_METAL: a frontend whose driver is Metal but that has no context
 * to give, for the software pictures. LRHOST_INPUT: "from-to:id,...", buttons
 * held, as lrhost has it. C89. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <dlfcn.h>
#include <sys/stat.h>

#include <libretro.h>
#include <libretro_metal.h>

#include <objc/message.h>
#include <objc/runtime.h>

#ifdef __APPLE__
extern id MTLCreateSystemDefaultDevice(void);
#else
#include "metal/mtlsim_host.h"
#endif

#define SYNC_INDICES 3

static const char *system_dir = "lrhost-system";
static struct { char key[64]; char val[64]; } opts[64];
static int nopts;
static long run_frame, frames_presented, frames_duped, dump_from = 595, dump_to = 605, dump_every = 1;

typedef unsigned long host_uint;
typedef struct { host_uint width, height, depth; } host_size;
typedef struct { host_uint x, y, z; } host_origin;

static id dev, queue, shown;
static struct retro_hw_render_callback hw;
static struct retro_hw_render_interface_metal iface;
static long reset_at = -1;
static unsigned host_waits;
static long frames_software;
static int gpu_failed;
static int pixel_format = RETRO_PIXEL_FORMAT_0RGB1555;

/* a frame under way: by its sync index */
static struct
{
   id cmd, buffer;
   host_uint bytes;
   unsigned w, h;
   long number;
} flights[SYNC_INDICES];

/* objc_msgSend() is called as what the method is */
static void (*host_message)(void) = (void (*)(void))objc_msgSend;
#define SEND(ret, params) ((ret (*) params)host_message)
#define SEL_OF(name) sel_registerName(name)
static id send(id o, const char *name) { return SEND(id, (id, SEL))(o, SEL_OF(name)); }

static const char *opt(const char *key)
{
   int i;
   for (i = 0; i < nopts; i++)
      if (!strcmp(opts[i].key, key))
         return opts[i].val;
   return NULL;
}

static void set_texture(void *h, void *texture) { (void)h; shown = (id)texture; }
static uint32_t get_sync_index(void *h) { (void)h; return (uint32_t)(run_frame % SYNC_INDICES); }
static uint32_t get_sync_index_mask(void *h) { (void)h; return (1u << SYNC_INDICES) - 1; }
static void wait_sync_index(void *h);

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
         pixel_format = (int)*(const enum retro_pixel_format*)data;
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
         *(unsigned*)data = RETRO_HW_CONTEXT_METAL;
         return true;
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
      {
         struct retro_hw_render_callback *cb = (struct retro_hw_render_callback*)data;
         if (cb->context_type != RETRO_HW_CONTEXT_METAL || getenv("LRHOST_NO_METAL"))
            return false;
         hw = *cb;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         *(const struct retro_hw_render_interface_metal**)data = &iface;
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

/* a frame, RGBA rows from the top */
static void show(const uint8_t *p, unsigned w, unsigned h, long number)
{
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
         fprintf(hl, "%ld %ux%u %016llx\n", number, w, h, (unsigned long long)hh);
         fflush(hl);
      }
   }
   if (getenv("LRHOST_DUMPDIR") && number >= dump_from && number <= dump_to
         && (number - dump_from) % dump_every == 0)
   {
      char n[512], sp[520];
      FILE *f;
      sprintf(n, "%s/%04ld.raw", getenv("LRHOST_DUMPDIR"), number);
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

/* the frame that sync index @i has under way, waited for and read */
static void land(unsigned i)
{
   if (!flights[i].cmd)
      return;
   if (SEND(host_uint, (id, SEL))(flights[i].cmd, SEL_OF("status")) < 4)
   {
      host_waits++;
      send(flights[i].cmd, "waitUntilCompleted");
   }
   if (SEND(host_uint, (id, SEL))(flights[i].cmd, SEL_OF("status")) != 4)
   {
      const id error = send(flights[i].cmd, "error"), text = error ? send(error, "localizedDescription") : NULL;
      fprintf(stderr, "FAIL frame %ld: the GPU gave up on it: %s\n", flights[i].number,
            text ? (const char*)send(text, "UTF8String") : "no reason given");
      gpu_failed = 1;
   }
   send(flights[i].cmd, "release");
   flights[i].cmd = NULL;
   show((const uint8_t*)send(flights[i].buffer, "contents"), flights[i].w, flights[i].h, flights[i].number);
}
static void wait_sync_index(void *h) { land(get_sync_index(h)); }

/* What the frontend does with the texture: here, a copy the CPU can read */
static void present(unsigned w, unsigned h)
{
   const unsigned i = get_sync_index(NULL);
   const host_uint bytes = (host_uint)w * h * 4;
   id pool = send((id)objc_getClass("NSAutoreleasePool"), "new"), enc;
   host_origin from;
   host_size size;
   land(i);
   if (flights[i].bytes < bytes)
   {
      if (flights[i].buffer)
         send(flights[i].buffer, "release");
      flights[i].buffer = SEND(id, (id, SEL, host_uint, host_uint))(dev, SEL_OF("newBufferWithLength:options:"), bytes, 0);
      flights[i].bytes = bytes;
   }
   flights[i].cmd = send(send(queue, "commandBuffer"), "retain");
   enc = send(flights[i].cmd, "blitCommandEncoder");
   from.x = from.y = from.z = 0;
   if (hw.bottom_left_origin)
      from.y = SEND(host_uint, (id, SEL))(shown, SEL_OF("height")) - h;
   size.width  = w;
   size.height = h;
   size.depth  = 1;
   SEND(void, (id, SEL, id, host_uint, host_uint, host_origin, host_size, id, host_uint, host_uint, host_uint))(enc,
         SEL_OF("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
            "toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:"),
         shown, 0, 0, from, size, flights[i].buffer, 0, (host_uint)w * 4, bytes);
   send(enc, "endEncoding");
   send(flights[i].cmd, "commit");
   flights[i].w = w;
   flights[i].h = h;
   flights[i].number = frames_presented;
   send(pool, "drain");
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   if (data == RETRO_HW_FRAME_BUFFER_VALID)
   {
      if (!shown || SEND(host_uint, (id, SEL))(shown, SEL_OF("width")) < w
            || SEND(host_uint, (id, SEL))(shown, SEL_OF("height")) < h)
      {
         fprintf(stderr, "FAIL a frame of %ux%u and no texture for it\n", w, h);
         gpu_failed = 1;
         return;
      }
      frames_presented++;
      present(w, h);
   }
   else if (data && w && h)
   {
      /* a picture of the CPU's */
      uint8_t *out = (uint8_t*)malloc((size_t)w * h * 4);
      unsigned x, y;
      for (y = 0; out && y < h; y++)
      {
         const uint8_t *row = (const uint8_t*)data + y * pitch;
         for (x = 0; x < w; x++)
         {
            uint8_t *o = out + ((size_t)y * w + x) * 4;
            if (pixel_format == RETRO_PIXEL_FORMAT_XRGB8888)
            {
               uint32_t v;
               memcpy(&v, row + x * 4, 4);
               o[0] = (uint8_t)(v >> 16);
               o[1] = (uint8_t)(v >> 8);
               o[2] = (uint8_t)v;
            }
            else
            {
               uint16_t v;
               memcpy(&v, row + x * 2, 2);
               o[0] = (uint8_t)((v >> (pixel_format == RETRO_PIXEL_FORMAT_RGB565 ? 11 : 10) & 31) << 3);
               o[1] = (uint8_t)(pixel_format == RETRO_PIXEL_FORMAT_RGB565 ? (v >> 5 & 63) << 2 : (v >> 5 & 31) << 3);
               o[2] = (uint8_t)((v & 31) << 3);
            }
            o[3] = 0xff;
         }
      }
      frames_presented++;
      frames_software++;
      if (out)
         show(out, w, h, frames_presented);
      free(out);
   }
   else
      frames_duped++;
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
   if (getenv("LRHOST_RESET_AT")) reset_at = atol(getenv("LRHOST_RESET_AT"));
   mkdir(system_dir, 0777);

#ifdef __APPLE__
   dev = MTLCreateSystemDefaultDevice();
#else
   dev = mtlsim_device();
#endif
   if (!dev)
   {
      fprintf(stderr, "there is no Metal device\n");
      return 77;
   }
   queue = send(dev, "newCommandQueue");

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
   if (hw.context_type != RETRO_HW_CONTEXT_METAL && !getenv("LRHOST_NO_METAL"))
      fprintf(stderr, "the core asked for no Metal context\n");
   iface.interface_type      = RETRO_HW_RENDER_INTERFACE_METAL;
   iface.interface_version   = RETRO_HW_RENDER_INTERFACE_METAL_VERSION;
   iface.handle              = &iface;
   iface.device              = dev;
   iface.command_queue       = queue;
   iface.set_texture         = set_texture;
   iface.get_sync_index      = get_sync_index;
   iface.get_sync_index_mask = get_sync_index_mask;
   iface.wait_sync_index     = wait_sync_index;
   if (hw.context_reset)
      hw.context_reset();

   for (i = 0; i < nframes; i++)
   {
      run_frame = i;
      if (i == reset_at && hw.context_destroy)
      {
         hw.context_destroy();
         hw.context_reset();
      }
      r_run();
   }
   for (i = 0; i < SYNC_INDICES; i++)
   {
      run_frame++;
      land(get_sync_index(NULL));
   }
   if (hw.context_destroy)
      hw.context_destroy();
   r_unload();
   r_deinit();
   free((void*)game.data);
   for (i = 0; i < SYNC_INDICES; i++)
      if (flights[i].buffer)
         send(flights[i].buffer, "release");
   printf("frames: %ld presented, %ld of them the CPU's, %ld duped\n", frames_presented, frames_software, frames_duped);
#ifndef __APPLE__
   mtlsim_advance(queue, 0);
   send(queue, "release");
   send(dev, "release");
   printf("mtlsim: %u passes, %u draws, %u pipeline states, %u of them on the core's thread for that\n",
         mtlsim_passes, mtlsim_draws, mtlsim_pipelines, mtlsim_pipelines_elsewhere);
   if (mtlsim_alive())
      fprintf(stderr, "%u objects were never let go of\n", mtlsim_alive());
   if (mtlsim_waits - host_waits > (getenv("LRHOST_WAITS") ? (unsigned)atol(getenv("LRHOST_WAITS")) : 0u))
   {
      fprintf(stderr, "the core waited for the GPU %u times\n", mtlsim_waits - host_waits);
      return 1;
   }
   if (mtlsim_errors || mtlsim_alive())
      return 1;
#endif
   return gpu_failed;
}
