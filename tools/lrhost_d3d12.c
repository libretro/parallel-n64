/* A headless libretro host with a D3D12 device and queue, for the
 * renderer's D3D12 backend: Windows (CI runs it under Wine with
 * vkd3d-proton on lavapipe). It serves retro_hw_render_interface_d3d12,
 * version 2 as RetroArch does (LRHOST_D3D12_VERSION=1 for an older
 * frontend's), and on every frame handed over copies the texture back, to
 * dump it as lrhost does:
 *
 *   lrhost_d3d12 core.dll rom FRAMES [key=value ...]
 *
 * LRHOST_DUMPDIR, LRHOST_DUMP_FROM, LRHOST_DUMP_TO, LRHOST_DUMP_EVERY:
 * frames written as NNNN.raw (RGBA, rows top-down) with NNNN.raw.size, as
 * lrhost_vk writes them, so the two can be compared frame for frame.
 * LRHOST_INPUT="from-to:id,..." holds RetroPad buttons over ranges of runs.
 * LRHOST_HASHLOG: a hash of each frame. LRHOST_SYSTEM_DIR: the system,
 * save and assets folder.
 *
 * LRHOST_UPSCALER=W,H[,minW,minH,maxW,maxH[,outW,outH]] offers a temporal
 * upscaler (RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE) asking for
 * frames of that size, but over the runs of LRHOST_UPSCALER_OFF="from-to,...",
 * where it is switched off. LRHOST_UPSCALER_LOG then has a line a frame with
 * what the core handed over, and the dumps the frame's motion vectors,
 * depth and translucency mask beside it (NNNN.mv.raw, NNNN.depth.raw,
 * NNNN.mask.raw), both as lrhost_vk writes them: tools/ci/upscaler_check.py
 * reads either host's. C89. */
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <d3d12.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <libretro.h>
#include <libretro_d3d12.h>

static const GUID iid_device = { 0x189819f1, 0x1db6, 0x4b57, { 0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7 } };
static const GUID iid_queue = { 0x0ec870a6, 0x5d7e, 0x4c22, { 0x8c, 0xfc, 0x5b, 0xaa, 0xe0, 0x76, 0x16, 0xed } };
static const GUID iid_allocator = { 0x6102dee4, 0xaf59, 0x4b09, { 0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24 } };
static const GUID iid_list = { 0x5b160d0f, 0xac1b, 0x4185, { 0x8b, 0xa8, 0xb3, 0xae, 0x42, 0xa5, 0xa4, 0x55 } };
static const GUID iid_fence = { 0x0a753dcf, 0xc4d8, 0x4b91, { 0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76 } };
static const GUID iid_resource = { 0x696442be, 0xa72e, 0x4059, { 0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad } };

static const char *system_dir = "lrhost-system";
static struct { char key[64]; char val[64]; } opts[64];
static int nopts;
static long run_frame, frames_presented, frames_duped, dump_from = 595, dump_to = 605, dump_every = 1;

static ID3D12Device *dev;
static ID3D12CommandQueue *queue;
static ID3D12CommandAllocator *allocator;
static ID3D12GraphicsCommandList *list;
static ID3D12Fence *host_fence;
static UINT64 host_value;
static HANDLE host_event;
static struct retro_hw_render_callback hw;
static struct retro_hw_render_interface_d3d12 iface;
static unsigned offer = 2, wanted = 1;
static ID3D12Resource *handed;
static ID3D12Fence *handed_fence;
static UINT64 handed_value;
static int handed_new;
static ID3D12Resource *staging;
static unsigned staging_w, staging_h;
static uint8_t *staging_map;
static uint8_t *frame;

/* the temporal upscaler offered */
static struct retro_hw_render_upscaler_interface up_iface;
static struct retro_hw_upscaler_request up_req;
static struct retro_hw_upscaler_inputs up_inputs;
static int up_on, up_ready, up_announced, up_have_inputs;
static long up_frames;
static uint8_t *up_pixels;

static bool up_get_request(void *h, struct retro_hw_upscaler_request *r)
{
   const char *e = getenv("LRHOST_UPSCALER_OFF");
   long from, to;
   int n = 0;
   (void)h;
   for (; e && sscanf(e, "%ld-%ld%n", &from, &to, &n) == 2; e += n + (e[n] == ','))
      if (run_frame >= from && run_frame <= to)
         return false;
   *r = up_req;
   return true;
}

static void up_set_inputs(void *h, const struct retro_hw_upscaler_inputs *in)
{
   (void)h;
   up_have_inputs = in != NULL;
   if (in)
      up_inputs = *in;
}

static void up_init(void)
{
   unsigned v[8];
   const char *e = getenv("LRHOST_UPSCALER");
   int n;
   memset(v, 0, sizeof(v));
   if (!e)
      return;
   n = sscanf(e, "%u,%u,%u,%u,%u,%u,%u,%u", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
   if (n < 2)
      return;
   if (n < 6)
   {
      v[2] = v[0] / 4; v[3] = v[1] / 4;
      v[4] = v[0] * 2; v[5] = v[1] * 2;
   }
   if (n < 8)
   {
      v[6] = v[0] * 2; v[7] = v[1] * 2;
   }
   up_req.render_width = v[0]; up_req.render_height = v[1];
   up_req.min_render_width = v[2]; up_req.min_render_height = v[3];
   up_req.max_render_width = v[4]; up_req.max_render_height = v[5];
   up_req.output_width = v[6]; up_req.output_height = v[7];
   up_iface.interface_version = RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION;
   up_iface.handle = &up_iface;
   up_iface.get_request = up_get_request;
   up_iface.set_inputs = up_set_inputs;
   up_on = 1;
}

/* a DXGI format as the VkFormat lrhost_vk's log has for it */
static unsigned up_log_format(unsigned dxgi)
{
   switch (dxgi)
   {
      case DXGI_FORMAT_R16G16_FLOAT: return 83;  /* VK_FORMAT_R16G16_SFLOAT */
      case DXGI_FORMAT_R32G32_FLOAT: return 103; /* VK_FORMAT_R32G32_SFLOAT */
      case DXGI_FORMAT_D32_FLOAT:    return 126; /* VK_FORMAT_D32_SFLOAT */
      case DXGI_FORMAT_R32_FLOAT:    return 100; /* VK_FORMAT_R32_SFLOAT */
      case DXGI_FORMAT_D16_UNORM:    return 124; /* VK_FORMAT_D16_UNORM */
      case DXGI_FORMAT_R8_UNORM:     return 9;   /* VK_FORMAT_R8_UNORM */
      default: break;
   }
   return 0;
}

static const char *opt(const char *key)
{
   int i;
   for (i = 0; i < nopts; i++)
      if (!strcmp(opts[i].key, key))
         return opts[i].val;
   return NULL;
}

static void hand(ID3D12Resource *t, ID3D12Fence *f, UINT64 value)
{
   if (t)
      ID3D12Resource_AddRef(t);
   if (f)
      ID3D12Fence_AddRef(f);
   if (handed)
      ID3D12Resource_Release(handed);
   if (handed_fence)
      ID3D12Fence_Release(handed_fence);
   handed = t;
   handed_fence = f;
   handed_value = value;
   handed_new = t != NULL;
}

static void set_texture(void *h, ID3D12Resource *t, DXGI_FORMAT format)
{
   (void)h;
   if (t && format != DXGI_FORMAT_R8G8B8A8_UNORM)
      fprintf(stderr, "set_texture: format %d\n", (int)format);
   hand(t, NULL, 0);
}

static void set_texture_fenced(void *h, ID3D12Resource *t, DXGI_FORMAT format, ID3D12Fence *f, UINT64 value)
{
   (void)h;
   if (t && format != DXGI_FORMAT_R8G8B8A8_UNORM)
      fprintf(stderr, "set_texture_fenced: format %d\n", (int)format);
   hand(t, f, value);
}

/* one sync index: the host reads the frame back inside video_refresh, so
 * it is done with the texture by the time the core asks. LRHOST_SYNC_SLOTS=n:
 * the index goes round n of them, as a frontend's does */
static unsigned sync_slots = 1;
static unsigned get_sync_index(void *h) { (void)h; return (unsigned)run_frame % sync_slots; }
static unsigned get_sync_index_mask(void *h) { (void)h; return (1u << sync_slots) - 1; }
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
         *(unsigned*)data = RETRO_HW_CONTEXT_D3D12;
         /* RetroArch with driver switching off (LRHOST_DRIVER_SWITCH=0)
          * names its driver and returns false */
         return !(getenv("LRHOST_DRIVER_SWITCH") && !strcmp(getenv("LRHOST_DRIVER_SWITCH"), "0"));
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
      {
         struct retro_hw_render_callback *cb = (struct retro_hw_render_callback*)data;
         if (cb->context_type != RETRO_HW_CONTEXT_D3D12)
            return false;
         hw = *cb;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT:
      {
         struct retro_hw_render_context_negotiation_interface *n = (struct retro_hw_render_context_negotiation_interface*)data;
         n->interface_version = n->interface_type == RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12 && offer >= 2 ? 1 : 0;
         return true;
      }
      case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE:
      {
         const struct retro_hw_render_context_negotiation_interface_d3d12 *n =
            (const struct retro_hw_render_context_negotiation_interface_d3d12*)data;
         if (n->interface_type != RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12)
            return false;
         wanted = n->max_render_interface_version;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         *(const struct retro_hw_render_interface_d3d12**)data = &iface;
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
      case RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE:
         if (!up_on)
            return false;
         /* before there is a context: a frontend readies its upscaler */
         if (!up_ready)
         {
            up_announced++;
            return false;
         }
         *(const struct retro_hw_render_upscaler_interface**)data = &up_iface;
         return true;
      default:
         break;
   }
   return false;
}

static void host_wait(void)
{
   host_value++;
   ID3D12CommandQueue_Signal(queue, host_fence, host_value);
   if (ID3D12Fence_GetCompletedValue(host_fence) < host_value)
   {
      ID3D12Fence_SetEventOnCompletion(host_fence, host_value, host_event);
      WaitForSingleObject(host_event, INFINITE);
   }
}

/* Room to copy an image of @w x @h, four bytes a pixel at most, back */
static int staging_for(unsigned w, unsigned h)
{
   const unsigned pitch = (w * 4 + 255u) & ~255u;
   D3D12_HEAP_PROPERTIES hp;
   D3D12_RESOURCE_DESC d;
   void *map = NULL;
   if (staging && staging_w >= w && staging_h >= h)
      return 1;
   if (staging)
      ID3D12Resource_Release(staging);
   memset(&hp, 0, sizeof(hp));
   hp.Type = D3D12_HEAP_TYPE_READBACK;
   memset(&d, 0, sizeof(d));
   d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
   d.Width = (UINT64)pitch * h;
   d.Height = 1;
   d.DepthOrArraySize = 1;
   d.MipLevels = 1;
   d.SampleDesc.Count = 1;
   d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   if (FAILED(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &d,
               D3D12_RESOURCE_STATE_COPY_DEST, NULL, &iid_resource, (void**)&staging))
         || FAILED(ID3D12Resource_Map(staging, 0, NULL, &map)))
   {
      staging = NULL;
      return 0;
   }
   staging_map = (uint8_t*)map;
   staging_w = w;
   staging_h = h;
   free(frame);
   free(up_pixels);
   frame = (uint8_t*)malloc((size_t)w * h * 4);
   up_pixels = (uint8_t*)malloc((size_t)w * h * 4);
   return frame && up_pixels;
}

/* @from's texels as rows of @bytes a pixel in @out. It is in @state, and
 * is again after: a texture in D3D12_RESOURCE_STATE_COPY_SOURCE is read
 * as it is. */
static void copy_back(ID3D12Resource *from_res, unsigned state, DXGI_FORMAT format, unsigned bytes,
      unsigned w, unsigned h, uint8_t *out)
{
   D3D12_TEXTURE_COPY_LOCATION from, to;
   D3D12_RESOURCE_BARRIER b;
   D3D12_BOX box;
   ID3D12CommandList *lists[1];
   const unsigned pitch = (w * 4 + 255u) & ~255u;
   unsigned y;

   ID3D12CommandAllocator_Reset(allocator);
   ID3D12GraphicsCommandList_Reset(list, allocator, NULL);
   memset(&b, 0, sizeof(b));
   b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
   b.Transition.pResource = from_res;
   b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
   b.Transition.StateBefore = (D3D12_RESOURCE_STATES)state;
   b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
   if (state != D3D12_RESOURCE_STATE_COPY_SOURCE)
      ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &b);
   memset(&from, 0, sizeof(from));
   memset(&to, 0, sizeof(to));
   from.pResource = from_res;
   from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   to.pResource = staging;
   to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   to.PlacedFootprint.Footprint.Format = format;
   to.PlacedFootprint.Footprint.Width = w;
   to.PlacedFootprint.Footprint.Height = h;
   to.PlacedFootprint.Footprint.Depth = 1;
   to.PlacedFootprint.Footprint.RowPitch = pitch;
   box.left = box.top = box.front = 0;
   box.right = w;
   box.bottom = h;
   box.back = 1;
   ID3D12GraphicsCommandList_CopyTextureRegion(list, &to, 0, 0, 0, &from, &box);
   if (state != D3D12_RESOURCE_STATE_COPY_SOURCE)
   {
      b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
      b.Transition.StateAfter = (D3D12_RESOURCE_STATES)state;
      ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &b);
   }
   ID3D12GraphicsCommandList_Close(list);
   lists[0] = (ID3D12CommandList*)list;
   ID3D12CommandQueue_ExecuteCommandLists(queue, 1, lists);
   host_wait();
   for (y = 0; y < h; y++)
      memcpy(out + (size_t)y * w * bytes, staging_map + (size_t)y * pitch, (size_t)w * bytes);
}

/* the frame handed over, copied back as RGBA rows: the texture is in
 * required_state once the core's fence has the value, as a frontend that
 * reads it on its own queue would wait */
static const uint8_t *read_frame(unsigned w, unsigned h)
{
   if (!handed || !handed_new)
      return NULL;
   handed_new = 0;
   if (!staging_for(w, h))
      return NULL;
   if (handed_fence)
      ID3D12CommandQueue_Wait(queue, handed_fence, handed_value);
   copy_back(handed, D3D12_RESOURCE_STATE_COPY_SOURCE, DXGI_FORMAT_R8G8B8A8_UNORM, 4, w, h, frame);
   return frame;
}

/* What the frame brought the upscaler: a line of the log, and in the
 * frames dumped its three images, each read from the state the core says
 * it is in. @n: the frame's number, were it presented. */
static void up_frame(long n, unsigned w, unsigned h)
{
   static FILE *ul;
   if (!ul && getenv("LRHOST_UPSCALER_LOG"))
      ul = fopen(getenv("LRHOST_UPSCALER_LOG"), "w");
   if (ul)
   {
      if (up_have_inputs)
         fprintf(ul, "%ld %ux%u jitter %.6f %.6f flags %u mv %ux%u fmt %u depth %ux%u fmt %u mask %ux%u fmt %u\n",
               n, w, h, up_inputs.jitter_x, up_inputs.jitter_y, up_inputs.flags,
               up_inputs.motion_vectors.width, up_inputs.motion_vectors.height,
               up_log_format(up_inputs.motion_vectors.format),
               up_inputs.depth.width, up_inputs.depth.height, up_log_format(up_inputs.depth.format),
               up_inputs.transparency_mask.width, up_inputs.transparency_mask.height,
               up_log_format(up_inputs.transparency_mask.format));
      else
         fprintf(ul, "%ld %ux%u none\n", n, w, h);
      fflush(ul);
   }
   if (!up_have_inputs)
      return;
   up_frames++;
   if (getenv("LRHOST_DUMPDIR") && n >= dump_from && n <= dump_to && (n - dump_from) % dump_every == 0)
   {
      static const char *names[3] = { "mv", "depth", "mask" };
      const struct retro_hw_upscaler_image *imgs[3];
      unsigned k;
      imgs[0] = &up_inputs.motion_vectors;
      imgs[1] = &up_inputs.depth;
      imgs[2] = &up_inputs.transparency_mask;
      for (k = 0; k < 3; k++)
      {
         const struct retro_hw_upscaler_image *img = imgs[k];
         DXGI_FORMAT format = (DXGI_FORMAT)img->format;
         unsigned bytes = 4;
         char fn[512];
         FILE *df;
         if (!img->image || !staging_for(img->width, img->height))
            continue;
         if (format == DXGI_FORMAT_D32_FLOAT)
            format = DXGI_FORMAT_R32_FLOAT;
         else if (format == DXGI_FORMAT_R8_UNORM)
            bytes = 1;
         else if (format != DXGI_FORMAT_R16G16_FLOAT && format != DXGI_FORMAT_R32_FLOAT)
            continue;
         copy_back((ID3D12Resource*)(uintptr_t)img->image, img->state, format, bytes, img->width, img->height, up_pixels);
         sprintf(fn, "%s/%04ld.%s.raw", getenv("LRHOST_DUMPDIR"), n, names[k]);
         df = fopen(fn, "wb");
         if (df)
         {
            fwrite(up_pixels, 1, (size_t)img->width * img->height * bytes, df);
            fclose(df);
         }
      }
   }
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   const uint8_t *p;
   (void)pitch;
   p = data == RETRO_HW_FRAME_BUFFER_VALID ? read_frame(w, h) : NULL;
   if (up_on)
   {
      /* (after the frame was read: the core's fence has its value) */
      up_frame(frames_presented + 1, w, h);
      up_have_inputs = 0;
   }
   if (!p)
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
/* LRHOST_INPUT="from-to:id,...": RetroPad button <id> held on port 0 over
 * those runs, as lrhost has it */
static int16_t input_state_cb(unsigned port, unsigned dev, unsigned idx, unsigned id)
{
   const char *e = getenv("LRHOST_INPUT");
   if (port != 0 || dev != RETRO_DEVICE_JOYPAD)
      return 0;
   if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
   {
      int held = 0;
      unsigned b;
      for (b = 0; e && b < 16; b++)
         if (input_state_cb(port, dev, idx, b))
            held |= 1 << b;
      return (int16_t)held;
   }
   while (e && *e)
   {
      long from, to;
      unsigned button;
      int n = 0;
      if (sscanf(e, "%ld-%ld:%u%n", &from, &to, &button, &n) != 3)
         break;
      if (run_frame >= from && run_frame <= to && button == id)
         return 1;
      e += n;
      if (*e == ',')
         e++;
   }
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
   D3D12_COMMAND_QUEUE_DESC qd;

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
   up_init();
   if (getenv("LRHOST_D3D12_VERSION")) offer = (unsigned)atoi(getenv("LRHOST_D3D12_VERSION"));
   CreateDirectoryA(system_dir, NULL);

   memset(&qd, 0, sizeof(qd));
   qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
   if (FAILED(D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &iid_device, (void**)&dev))
         || FAILED(ID3D12Device_CreateCommandQueue(dev, &qd, &iid_queue, (void**)&queue))
         || FAILED(ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &iid_allocator, (void**)&allocator))
         || FAILED(ID3D12Device_CreateCommandList(dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, NULL, &iid_list, (void**)&list))
         || FAILED(ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &iid_fence, (void**)&host_fence)))
   {
      fprintf(stderr, "no D3D12 device\n");
      return 1;
   }
   ID3D12GraphicsCommandList_Close(list);
   host_event = CreateEventA(NULL, FALSE, FALSE, NULL);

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
   if (hw.context_type != RETRO_HW_CONTEXT_D3D12)
   {
      fprintf(stderr, "the core asked for no D3D12 context\n");
      return 1;
   }
   iface.interface_type = RETRO_HW_RENDER_INTERFACE_D3D12;
   iface.interface_version = offer >= 2 && wanted >= 2 ? 2 : 1;
   iface.handle = &iface;
   iface.device = dev;
   iface.queue = queue;
   iface.D3DCompile = NULL;
   iface.required_state = D3D12_RESOURCE_STATE_COPY_SOURCE;
   iface.set_texture = set_texture;
   if (getenv("LRHOST_SYNC_SLOTS"))
      sync_slots = (unsigned)atoi(getenv("LRHOST_SYNC_SLOTS"));
   if (sync_slots < 1 || sync_slots > 8)
      sync_slots = 1;
   iface.get_sync_index = get_sync_index;
   iface.get_sync_index_mask = get_sync_index_mask;
   iface.wait_sync_index = wait_sync_index;
   iface.set_texture_fenced = set_texture_fenced;
   up_ready = 1;
   if (hw.context_reset)
      hw.context_reset();

   for (i = 0; i < nframes; i++)
   {
      run_frame = i;
      r_run();
   }
   printf("frames: %ld presented, %ld duped (interface version %u)\n", frames_presented, frames_duped,
         iface.interface_version);
   if (up_on)
      printf("upscaler: asked for in retro_load_game %d, frames with inputs %ld\n", up_announced, up_frames);
   if (hw.context_destroy)
      hw.context_destroy();
   if (handed && offer >= 2 && wanted >= 2)
      fprintf(stderr, "the core left its texture with the frontend\n");
   /* the core's last lists have run before the device goes */
   host_wait();
   r_unload();
   r_deinit();
   return 0;
}
