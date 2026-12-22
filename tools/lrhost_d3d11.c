/* A headless libretro host with a D3D11 device, for the renderer's D3D11
 * backend: Windows (CI runs it under Wine with DXVK on lavapipe). It
 * serves retro_hw_render_interface_d3d11, version 2 as RetroArch does
 * (LRHOST_D3D11_VERSION=1 for an older frontend's), and on every frame
 * handed over copies the texture back, to dump it as lrhost does:
 *
 *   lrhost_d3d11 core.dll rom FRAMES [key=value ...]
 *
 * LRHOST_DUMPDIR, LRHOST_DUMP_FROM, LRHOST_DUMP_TO, LRHOST_DUMP_EVERY:
 * frames written as NNNN.raw (RGBA, rows top-down) with NNNN.raw.size, as
 * lrhost_vk writes them, so the two can be compared frame for frame.
 * LRHOST_HASHLOG: a hash of each frame. LRHOST_SYSTEM_DIR: the system,
 * save and assets folder. C89. */
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <libretro.h>
#include <libretro_d3d11.h>

static const char *system_dir = "lrhost-system";
static struct { char key[64]; char val[64]; } opts[64];
static int nopts;
static long run_frame, frames_presented, frames_duped, dump_from = 595, dump_to = 605, dump_every = 1;

static ID3D11Device *dev;
static ID3D11DeviceContext *ctx;
static struct retro_hw_render_callback hw;
static struct retro_hw_render_interface_d3d11 iface;
static unsigned offer = 2, wanted = 1;
static int locks;
static ID3D11Texture2D *handed;
static ID3D11Texture2D *staging;
static unsigned staging_w, staging_h;
static uint8_t *frame;

static const char *opt(const char *key)
{
   int i;
   for (i = 0; i < nopts; i++)
      if (!strcmp(opts[i].key, key))
         return opts[i].val;
   return NULL;
}

/* one thread: the lock only counts, and the frontend never has the context
 * but in video_refresh, which the core's next lock is told of */
static int frontend_used = 1;
static bool lock_context(void *h) { int used = frontend_used; (void)h; locks++; frontend_used = 0; return used != 0; }
static void unlock_context(void *h) { (void)h; locks--; }
static void set_texture(void *h, ID3D11Texture2D *t)
{
   (void)h;
   if (locks <= 0)
      fprintf(stderr, "set_texture without the lock\n");
   if (t)
      ID3D11Texture2D_AddRef(t);
   if (handed)
      ID3D11Texture2D_Release(handed);
   handed = t;
}
static unsigned get_sync_index(void *h) { (void)h; return 0; }
static unsigned get_sync_index_mask(void *h) { (void)h; return 1; }
static void wait_sync_index(void *h) { (void)h; if (locks > 0) fprintf(stderr, "wait_sync_index with the lock\n"); }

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
         *(unsigned*)data = RETRO_HW_CONTEXT_D3D11;
         /* RetroArch with driver switching off (LRHOST_DRIVER_SWITCH=0)
          * names its driver and returns false */
         return !(getenv("LRHOST_DRIVER_SWITCH") && !strcmp(getenv("LRHOST_DRIVER_SWITCH"), "0"));
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
      {
         struct retro_hw_render_callback *cb = (struct retro_hw_render_callback*)data;
         if (cb->context_type != RETRO_HW_CONTEXT_D3D11)
            return false;
         hw = *cb;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT:
      {
         struct retro_hw_render_context_negotiation_interface *n = (struct retro_hw_render_context_negotiation_interface*)data;
         n->interface_version = n->interface_type == RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11 && offer >= 2 ? 1 : 0;
         return true;
      }
      case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE:
      {
         const struct retro_hw_render_context_negotiation_interface_d3d11 *n =
            (const struct retro_hw_render_context_negotiation_interface_d3d11*)data;
         if (n->interface_type != RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11)
            return false;
         wanted = n->max_render_interface_version;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         *(const struct retro_hw_render_interface_d3d11**)data = &iface;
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

/* the frame handed over, copied back as RGBA rows */
static const uint8_t *read_frame(unsigned w, unsigned h)
{
   ID3D11Resource *res = NULL;
   D3D11_TEXTURE2D_DESC d;
   D3D11_MAPPED_SUBRESOURCE m;
   D3D11_BOX box;
   unsigned y;

   if (iface.interface_version >= 2)
   {
      if (!handed)
         return NULL;
      res = (ID3D11Resource*)handed;
      ID3D11Resource_AddRef(res);
   }
   else
   {
      ID3D11ShaderResourceView *srv = NULL;
      ID3D11DeviceContext_PSGetShaderResources(ctx, 0, 1, &srv);
      if (!srv)
         return NULL;
      ID3D11ShaderResourceView_GetResource(srv, &res);
      ID3D11ShaderResourceView_Release(srv);
   }
   if (!staging || staging_w < w || staging_h < h)
   {
      if (staging)
         ID3D11Texture2D_Release(staging);
      memset(&d, 0, sizeof(d));
      d.Width = w;
      d.Height = h;
      d.MipLevels = 1;
      d.ArraySize = 1;
      d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      d.SampleDesc.Count = 1;
      d.Usage = D3D11_USAGE_STAGING;
      d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &staging)))
      {
         staging = NULL;
         ID3D11Resource_Release(res);
         return NULL;
      }
      staging_w = w;
      staging_h = h;
      free(frame);
      frame = (uint8_t*)malloc((size_t)w * h * 4);
   }
   box.left = box.top = box.front = 0;
   box.right = w;
   box.bottom = h;
   box.back = 1;
   ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource*)staging, 0, 0, 0, 0, res, 0, &box);
   ID3D11Resource_Release(res);
   if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource*)staging, 0, D3D11_MAP_READ, 0, &m)))
      return NULL;
   for (y = 0; y < h; y++)
      memcpy(frame + (size_t)y * w * 4, (const uint8_t*)m.pData + (size_t)y * m.RowPitch, (size_t)w * 4);
   ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource*)staging, 0);
   return frame;
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   const uint8_t *p;
   (void)pitch;
   if (locks > 0)
      fprintf(stderr, "video_refresh with the lock held\n");
   frontend_used = 1;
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
   (void)port; (void)device; (void)index; (void)id;
   return 0;
}

int main(int argc, char **argv)
{
   HMODULE h;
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
   static const D3D_FEATURE_LEVEL levels[2] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
   D3D_FEATURE_LEVEL got;

   if (argc < 4)
   {
      fprintf(stderr, "usage: %s core.dll rom FRAMES [key=value ...]\n", argv[0]);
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
   if (getenv("LRHOST_D3D11_VERSION")) offer = (unsigned)atoi(getenv("LRHOST_D3D11_VERSION"));
   CreateDirectoryA(system_dir, NULL);

   if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, levels, 2, D3D11_SDK_VERSION, &dev, &got, &ctx)))
   {
      fprintf(stderr, "no D3D11 device\n");
      return 1;
   }

   h = LoadLibraryA(argv[1]);
   if (!h)
   {
      fprintf(stderr, "cannot load %s (%lu)\n", argv[1], (unsigned long)GetLastError());
      return 1;
   }
#define SYM(v, n) *(FARPROC*)&v = GetProcAddress(h, n); if (!v) { fprintf(stderr, "missing %s\n", n); return 1; }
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
   if (hw.context_type != RETRO_HW_CONTEXT_D3D11)
   {
      fprintf(stderr, "the core asked for no D3D11 context\n");
      return 1;
   }
   iface.interface_type = RETRO_HW_RENDER_INTERFACE_D3D11;
   iface.interface_version = offer >= 2 && wanted >= 2 ? 2 : 1;
   iface.handle = &iface;
   iface.device = dev;
   iface.context = ctx;
   iface.featureLevel = got;
   iface.D3DCompile = NULL;
   iface.lock_context = lock_context;
   iface.unlock_context = unlock_context;
   iface.set_texture = set_texture;
   iface.get_sync_index = get_sync_index;
   iface.get_sync_index_mask = get_sync_index_mask;
   iface.wait_sync_index = wait_sync_index;
   if (hw.context_reset)
      hw.context_reset();

   for (i = 0; i < nframes; i++)
   {
      run_frame = i;
      r_run();
      if (locks > 0)
         fprintf(stderr, "frame %ld: retro_run returned with the lock held\n", i);
   }
   printf("frames: %ld presented, %ld duped (interface version %u)\n", frames_presented, frames_duped,
         iface.interface_version);
   if (hw.context_destroy)
      hw.context_destroy();
   r_unload();
   r_deinit();
   return 0;
}
