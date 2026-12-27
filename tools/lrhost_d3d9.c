/* A headless libretro host with a Direct3D 9 device, for the renderer's
 * D3D9 backend: Windows (CI runs it under Wine with DXVK on lavapipe). It
 * serves retro_hw_render_interface_d3d9, and on every frame handed over
 * copies the texture back, to dump it as lrhost does:
 *
 *   lrhost_d3d9 core.dll rom FRAMES [key=value ...]
 *
 * As a frontend does between the core's turns it leaves the device in a
 * state of its own (LRHOST_D3D9_TIDY=1: as the core left it).
 * LRHOST_D3D9_RESET_EVERY=n loses the device every n frames: the core told
 * by context_destroy, the device reset, which fails where the core has
 * kept anything of it, and context_reset. LRHOST_D3D9_EX=1: a
 * Direct3D9Ex device.
 *
 * LRHOST_D3D9_SM2=2.0 (or 2.b, 2.a: ATI's X800, NVIDIA's FX): the device
 * is one of shader model 2. It says so in its capabilities, and complains
 * of whatever such a one has not: another model's shaders or more of them
 * than it takes, constants past its last, a vertex buffer at an offset,
 * vertex types and render targets it lacks, textures not of powers of two
 * repeated or with levels, a copy from a texture's level. With ",bare"
 * after it, it has no texture of a depth buffer and no float target
 * either.
 *
 * LRHOST_DUMPDIR, LRHOST_DUMP_FROM, LRHOST_DUMP_TO, LRHOST_DUMP_EVERY:
 * frames written as NNNN.raw (RGBA, rows top-down) with NNNN.raw.size, as
 * lrhost_vk writes them, so the two can be compared frame for frame.
 * LRHOST_HASHLOG: a hash of each frame. LRHOST_SYSTEM_DIR: the system,
 * save and assets folder. C89. */
#define COBJMACROS
#define CINTERFACE
#include <initguid.h>
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <libretro.h>
#include <libretro_d3d9.h>

static const char *system_dir = "lrhost-system";
static struct { char key[64]; char val[64]; } opts[64];
static int nopts;
static long run_frame, frames_presented, frames_duped, dump_from = 595, dump_to = 605, dump_every = 1;

static IDirect3DDevice9 *dev;
static D3DPRESENT_PARAMETERS present;
static struct retro_hw_render_callback hw;
static struct retro_hw_render_interface_d3d9 iface;
static int locks, held;
static IDirect3DTexture9 *handed;
static IDirect3DSurface9 *staging;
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
static void set_texture(void *h, IDirect3DTexture9 *t)
{
   (void)h;
   if (locks <= 0)
      fprintf(stderr, "set_texture without the lock\n");
   if (t)
      IDirect3DTexture9_AddRef(t);
   if (handed)
      IDirect3DTexture9_Release(handed);
   handed = t;
}
/* A frontend with threaded video waits here for the device: for ever, where
 * the core left with it */
static void not_held(const char *when)
{
   if (locks <= 0)
      return;
   if (!held++)
      fprintf(stderr, "frame %ld: with the lock held %s\n", run_frame, when);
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

/* ---- a device of shader model 2 ---- */

/* (with those after them that only the driver knows of) */
#define SM2_BEYOND 64
static struct { struct IDirect3DDevice9Vtbl own; void *more[SM2_BEYOND]; } sm2_calls;
static struct { struct IDirect3D9Vtbl own; void *more[SM2_BEYOND]; } sm2_d3d_calls;
#define sm2_vtbl     sm2_calls.own
#define sm2_d3d_vtbl sm2_d3d_calls.own
static const struct IDirect3DDevice9Vtbl *real;
static const struct IDirect3D9Vtbl *real_d3d;
static char sm2_tier;             /* '0', 'b', 'a'; 0: the device as it is */
static int  sm2_bare;
#define SM2_TRACKED 8192
static struct { IDirect3DPixelShader9 *ps; unsigned samplers; } sm2_ps[SM2_TRACKED];
static unsigned sm2_n_ps, sm2_samplers, sm2_made, sm2_drawn;
static struct { DWORD u, v; int odd; } sm2_stage[16];

static void sm2_not(const char *what)
{
   static unsigned told;
   if (told++ < 20)
      fprintf(stderr, "sm2 device: %s\n", what);
}

static int sm2_odd(UINT w, UINT h) { return (w & (w - 1)) || (h & (h - 1)); }

static HRESULT WINAPI sm2_caps(IDirect3DDevice9 *d, D3DCAPS9 *c)
{
   HRESULT hr = real->GetDeviceCaps(d, c);
   c->VertexShaderVersion = D3DVS_VERSION(2, 0);
   c->PixelShaderVersion  = D3DPS_VERSION(2, 0);
   c->MaxVertexShader30InstructionSlots = c->MaxPixelShader30InstructionSlots = 0;
   memset(&c->VS20Caps, 0, sizeof(c->VS20Caps));
   memset(&c->PS20Caps, 0, sizeof(c->PS20Caps));
   c->PS20Caps.NumTemps            = sm2_tier == 'b' ? 32 : sm2_tier == 'a' ? 22 : 12;
   c->PS20Caps.NumInstructionSlots = sm2_tier == '0' ? 96 : 512;
   c->PS20Caps.Caps                = sm2_tier == 'a' ? 31 : sm2_tier == 'b' ? D3DPS20CAPS_NOTEXINSTRUCTIONLIMIT : 0;
   c->NumSimultaneousRTs   = 1;
   c->PrimitiveMiscCaps   &= ~(DWORD)(D3DPMISCCAPS_INDEPENDENTWRITEMASKS | D3DPMISCCAPS_MRTPOSTPIXELSHADERBLENDING);
   c->TextureCaps         |= D3DPTEXTURECAPS_POW2 | D3DPTEXTURECAPS_NONPOW2CONDITIONAL;
   c->DevCaps2            &= ~(DWORD)(D3DDEVCAPS2_STREAMOFFSET | D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES);
   c->DeclTypes            = 0;
   c->MaxVertexShaderConst = 256;
   c->MaxVertexIndex       = 0xffff;
   if (c->MaxTextureWidth > 2048)
      c->MaxTextureWidth = 2048;
   if (c->MaxTextureHeight > 2048)
      c->MaxTextureHeight = 2048;
   return hr;
}

/* its version, and that there is no more of it than the device takes (what
 * the rest of the rules are, test_sm2_shaders holds them to) */
static unsigned sm2_tokens(const DWORD *t, int pixel)
{
   unsigned slots = 0, textures = 0, samplers = 0;
   const unsigned temps = !pixel || sm2_tier == '0' ? 12 : sm2_tier == 'b' ? 32 : 22;
   const int x = *t == 0xffff0201u && sm2_tier != '0';
   if (*t != (pixel ? 0xffff0200u : 0xfffe0200u) && !(pixel && x))
      sm2_not(pixel ? "a pixel shader of another model" : "a vertex shader of another model");
   for (t++; (*t & 0xffffu) != 0xffffu; t += 1 + ((*t >> 24) & 15u))
   {
      const unsigned op = *t & 0xffffu, type = ((t[1] >> 28) & 7u) | ((t[1] >> 8) & 0x18u);
      if (op == 31)
      {
         if (((t[2] >> 28) & 7u) == 2 && ((t[2] >> 11) & 3u) == 1)
            samplers |= 1u << (t[2] & 15u);
         continue;
      }
      if (op == 81)
      {
         if (pixel && (t[1] & 0x7ffu) > 31)
            sm2_not("a constant defined past the last");
         continue;
      }
      if (type == 0 && (t[1] & 0x7ffu) >= temps)
         sm2_not("a register past the last");
      if (op == 65 || op == 66 || op == 93)
         textures++;
      slots += op == 65 || op == 66 ? 0 : op == 90 || op == 91 || op == 92 || op == 93 ? 2 : op == 32 ? 3 : op == 37 ? 8 : 1;
   }
   if (slots > (pixel ? (x ? 512u : 64u) : 256u) || (pixel && textures > (x ? 512u : 32u)))
      sm2_not("a shader of too many instructions");
   return samplers;
}

static HRESULT WINAPI sm2_create_vs(IDirect3DDevice9 *d, const DWORD *t, IDirect3DVertexShader9 **s)
{
   sm2_tokens(t, 0);
   return real->CreateVertexShader(d, t, s);
}

static HRESULT WINAPI sm2_create_ps(IDirect3DDevice9 *d, const DWORD *t, IDirect3DPixelShader9 **s)
{
   const unsigned samplers = sm2_tokens(t, 1);
   sm2_made++;
   HRESULT hr = real->CreatePixelShader(d, t, s);
   unsigned i;
   for (i = 0; i < sm2_n_ps && sm2_ps[i].ps != *s; i++)
      ;
   if (SUCCEEDED(hr) && i < SM2_TRACKED)
   {
      sm2_ps[i].ps       = *s;
      sm2_ps[i].samplers = samplers;
      if (i == sm2_n_ps)
         sm2_n_ps++;
   }
   return hr;
}

static HRESULT WINAPI sm2_set_ps(IDirect3DDevice9 *d, IDirect3DPixelShader9 *s)
{
   unsigned i;
   for (i = 0, sm2_samplers = 0; s && i < sm2_n_ps; i++)
      if (sm2_ps[i].ps == s)
         sm2_samplers = sm2_ps[i].samplers;
   return real->SetPixelShader(d, s);
}

static HRESULT WINAPI sm2_ps_constants(IDirect3DDevice9 *d, UINT first, const float *v, UINT n)
{
   if (first + n > 32)
      sm2_not("a pixel shader's constant past the last");
   return real->SetPixelShaderConstantF(d, first, v, n);
}

static HRESULT WINAPI sm2_stream(IDirect3DDevice9 *d, UINT stream, IDirect3DVertexBuffer9 *b, UINT offset, UINT stride)
{
   if (offset)
      sm2_not("a vertex buffer set at an offset");
   return real->SetStreamSource(d, stream, b, offset, stride);
}

static HRESULT WINAPI sm2_target(IDirect3DDevice9 *d, DWORD i, IDirect3DSurface9 *s)
{
   if (i && s)
      sm2_not("a second render target");
   return real->SetRenderTarget(d, i, s);
}

static HRESULT WINAPI sm2_texture(IDirect3DDevice9 *d, UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT f, D3DPOOL pool,
      IDirect3DTexture9 **t, HANDLE *shared)
{
   if (sm2_odd(w, h) && levels != 1)
      sm2_not("a texture of any size with levels");
   if (w > 2048 || h > 2048)
      sm2_not("a texture larger than the largest");
   if (sm2_bare && ((usage & D3DUSAGE_DEPTHSTENCIL) || (f == D3DFMT_R32F && (usage & D3DUSAGE_RENDERTARGET))))
      return D3DERR_INVALIDCALL;
   return real->CreateTexture(d, w, h, levels, usage, f, pool, t, shared);
}

static HRESULT WINAPI sm2_set_texture(IDirect3DDevice9 *d, DWORD stage, IDirect3DBaseTexture9 *t)
{
   if (stage < 16)
   {
      D3DSURFACE_DESC desc;
      sm2_stage[stage].odd = t && SUCCEEDED(IDirect3DTexture9_GetLevelDesc((IDirect3DTexture9*)t, 0, &desc))
         && sm2_odd(desc.Width, desc.Height);
   }
   return real->SetTexture(d, stage, t);
}

static HRESULT WINAPI sm2_sampler(IDirect3DDevice9 *d, DWORD stage, D3DSAMPLERSTATETYPE s, DWORD v)
{
   if (stage < 16 && s == D3DSAMP_ADDRESSU)
      sm2_stage[stage].u = v;
   if (stage < 16 && s == D3DSAMP_ADDRESSV)
      sm2_stage[stage].v = v;
   return real->SetSamplerState(d, stage, s, v);
}

static HRESULT WINAPI sm2_stretch(IDirect3DDevice9 *d, IDirect3DSurface9 *from, const RECT *fr, IDirect3DSurface9 *to,
      const RECT *tr, D3DTEXTUREFILTERTYPE f)
{
   IDirect3DTexture9 *t = NULL;
   if (SUCCEEDED(IDirect3DSurface9_GetContainer(from, &IID_IDirect3DTexture9, (void**)&t)) && t)
   {
      sm2_not("a copy from a texture's level");
      IDirect3DTexture9_Release(t);
   }
   return real->StretchRect(d, from, fr, to, tr, f);
}

static HRESULT WINAPI sm2_declaration(IDirect3DDevice9 *d, const D3DVERTEXELEMENT9 *e, IDirect3DVertexDeclaration9 **v)
{
   unsigned i;
   for (i = 0; e[i].Stream != 0xff; i++)
      if (e[i].Type > D3DDECLTYPE_D3DCOLOR && e[i].Type != D3DDECLTYPE_SHORT2 && e[i].Type != D3DDECLTYPE_SHORT4)
         sm2_not("a vertex type it lacks");
   return real->CreateVertexDeclaration(d, e, v);
}

static HRESULT WINAPI sm2_indices(IDirect3DDevice9 *d, UINT n, DWORD usage, D3DFORMAT f, D3DPOOL pool, IDirect3DIndexBuffer9 **b,
      HANDLE *shared)
{
   if (f != D3DFMT_INDEX16)
      sm2_not("indices of 32 bits");
   return real->CreateIndexBuffer(d, n, usage, f, pool, b, shared);
}

static void sm2_draws(void)
{
   unsigned i;
   sm2_drawn++;
   for (i = 0; i < 16; i++)
      if (((sm2_samplers >> i) & 1) && sm2_stage[i].odd
            && (sm2_stage[i].u != D3DTADDRESS_CLAMP || sm2_stage[i].v != D3DTADDRESS_CLAMP))
         sm2_not("a texture of any size repeated");
}

static HRESULT WINAPI sm2_draw(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT first, UINT n)
{
   sm2_draws();
   return real->DrawPrimitive(d, t, first, n);
}

static HRESULT WINAPI sm2_draw_indexed(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, INT base, UINT least, UINT vertices, UINT first,
      UINT n)
{
   sm2_draws();
   return real->DrawIndexedPrimitive(d, t, base, least, vertices, first, n);
}

static HRESULT WINAPI sm2_format(IDirect3D9 *d, UINT a, D3DDEVTYPE type, D3DFORMAT mode, DWORD usage, D3DRESOURCETYPE r, D3DFORMAT f)
{
   if (sm2_bare && r == D3DRTYPE_TEXTURE
         && ((usage & D3DUSAGE_DEPTHSTENCIL) || (f == D3DFMT_R32F && (usage & D3DUSAGE_RENDERTARGET))))
      return D3DERR_NOTAVAILABLE;
   return real_d3d->CheckDeviceFormat(d, a, type, mode, usage, r, f);
}

/* the device's calls by way of these, whoever makes them */
static void sm2_wrap(void)
{
   const char *e = getenv("LRHOST_D3D9_SM2");
   IDirect3D9 *d3d = NULL;
   if (!e || strncmp(e, "2.", 2))
      return;
   sm2_tier = e[2];
   sm2_bare = strstr(e, "bare") != NULL;
   real     = dev->lpVtbl;
   memcpy(&sm2_calls, real, sizeof(sm2_calls));
   sm2_vtbl.GetDeviceCaps           = sm2_caps;
   sm2_vtbl.CreateVertexShader      = sm2_create_vs;
   sm2_vtbl.CreatePixelShader       = sm2_create_ps;
   sm2_vtbl.SetPixelShader          = sm2_set_ps;
   sm2_vtbl.SetPixelShaderConstantF = sm2_ps_constants;
   sm2_vtbl.SetStreamSource         = sm2_stream;
   sm2_vtbl.SetRenderTarget         = sm2_target;
   sm2_vtbl.CreateTexture           = sm2_texture;
   sm2_vtbl.SetTexture              = sm2_set_texture;
   sm2_vtbl.SetSamplerState         = sm2_sampler;
   sm2_vtbl.StretchRect             = sm2_stretch;
   sm2_vtbl.CreateVertexDeclaration = sm2_declaration;
   sm2_vtbl.CreateIndexBuffer       = sm2_indices;
   sm2_vtbl.DrawPrimitive           = sm2_draw;
   sm2_vtbl.DrawIndexedPrimitive    = sm2_draw_indexed;
   *(const struct IDirect3DDevice9Vtbl**)dev = &sm2_vtbl;
   if (SUCCEEDED(IDirect3DDevice9_GetDirect3D(dev, &d3d)))
   {
      real_d3d     = d3d->lpVtbl;
      memcpy(&sm2_d3d_calls, real_d3d, sizeof(sm2_d3d_calls));
      sm2_d3d_vtbl.CheckDeviceFormat = sm2_format;
      *(const struct IDirect3D9Vtbl**)d3d = &sm2_d3d_vtbl;
      IDirect3D9_Release(d3d);
   }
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
         *(unsigned*)data = RETRO_HW_CONTEXT_D3D9;
         /* RetroArch with driver switching off (LRHOST_DRIVER_SWITCH=0)
          * names its driver and returns false */
         return !(getenv("LRHOST_DRIVER_SWITCH") && !strcmp(getenv("LRHOST_DRIVER_SWITCH"), "0"));
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
      {
         struct retro_hw_render_callback *cb = (struct retro_hw_render_callback*)data;
         if (cb->context_type != RETRO_HW_CONTEXT_D3D9)
            return false;
         hw = *cb;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         *(const struct retro_hw_render_interface_d3d9**)data = &iface;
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
         return true;
      case RETRO_ENVIRONMENT_SET_GEOMETRY:
      case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
         not_held("while the core sets the picture or the rates");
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
   IDirect3DSurface9 *s = NULL;
   D3DSURFACE_DESC d;
   D3DLOCKED_RECT l;
   unsigned x, y;

   if (!handed || FAILED(IDirect3DTexture9_GetSurfaceLevel(handed, 0, &s)))
      return NULL;
   IDirect3DSurface9_GetDesc(s, &d);
   if (d.Width < w || d.Height < h)
   {
      fprintf(stderr, "a frame of %ux%u in a texture of %ux%u\n", w, h, (unsigned)d.Width, (unsigned)d.Height);
      IDirect3DSurface9_Release(s);
      return NULL;
   }
   if (!staging || staging_w != d.Width || staging_h != d.Height)
   {
      if (staging)
         IDirect3DSurface9_Release(staging);
      staging = NULL;
      if (FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(dev, d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM,
                  &staging, NULL)))
      {
         IDirect3DSurface9_Release(s);
         return NULL;
      }
      staging_w = d.Width;
      staging_h = d.Height;
      free(frame);
      frame = (uint8_t*)malloc((size_t)d.Width * d.Height * 4);
   }
   if (FAILED(IDirect3DDevice9_GetRenderTargetData(dev, s, staging))
         || FAILED(IDirect3DSurface9_LockRect(staging, &l, NULL, D3DLOCK_READONLY)))
   {
      IDirect3DSurface9_Release(s);
      return NULL;
   }
   for (y = 0; y < h; y++)
   {
      const uint8_t *src = (const uint8_t*)l.pBits + (size_t)y * l.Pitch;
      uint8_t *dst = frame + (size_t)y * w * 4;
      for (x = 0; x < w; x++, src += 4, dst += 4)
      {
         dst[0] = src[2];
         dst[1] = src[1];
         dst[2] = src[0];
         dst[3] = src[3];
      }
   }
   IDirect3DSurface9_UnlockRect(staging);
   IDirect3DSurface9_Release(s);
   return frame;
}

/* what a frontend that drew leaves: nothing a core may count on */
static void leave_untidy(void)
{
   IDirect3DSurface9 *back = NULL;
   D3DVIEWPORT9 v;
   RECT s;
   float junk[96 * 4];
   unsigned i;
   if (getenv("LRHOST_D3D9_TIDY"))
      return;
   for (i = 0; i < 96 * 4; i++)
      junk[i] = 0.37f * (float)i;
   IDirect3DDevice9_SetVertexShaderConstantF(dev, 0, junk, 96);
   IDirect3DDevice9_SetPixelShaderConstantF(dev, 0, junk, sm2_tier ? 32 : 96);
   IDirect3DDevice9_SetVertexShader(dev, NULL);
   IDirect3DDevice9_SetPixelShader(dev, NULL);
   IDirect3DDevice9_SetVertexDeclaration(dev, NULL);
   IDirect3DDevice9_SetStreamSource(dev, 0, NULL, 0, 0);
   IDirect3DDevice9_SetIndices(dev, NULL);
   for (i = 0; i < 8; i++)
   {
      IDirect3DDevice9_SetTexture(dev, i, NULL);
      IDirect3DDevice9_SetSamplerState(dev, i, D3DSAMP_ADDRESSU, D3DTADDRESS_BORDER);
      IDirect3DDevice9_SetSamplerState(dev, i, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
      IDirect3DDevice9_SetSamplerState(dev, i, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
      IDirect3DDevice9_SetSamplerState(dev, i, D3DSAMP_SRGBTEXTURE, TRUE);
   }
   IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_CW);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, TRUE);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_BLENDOP, D3DBLENDOP_REVSUBTRACT);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHATESTENABLE, TRUE);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHAFUNC, D3DCMP_NEVER);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, D3DZB_TRUE);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_ZFUNC, D3DCMP_NEVER);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_FOGENABLE, TRUE);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_COLORWRITEENABLE, 1);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_SCISSORTESTENABLE, FALSE);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_FILLMODE, D3DFILL_WIREFRAME);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_SRGBWRITEENABLE, TRUE);
   if (SUCCEEDED(IDirect3DDevice9_GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &back)))
   {
      IDirect3DDevice9_SetRenderTarget(dev, 0, back);
      IDirect3DSurface9_Release(back);
   }
   IDirect3DDevice9_SetDepthStencilSurface(dev, NULL);
   memset(&v, 0, sizeof(v));
   v.Width = v.Height = 16;
   v.MaxZ = 0.5f;
   IDirect3DDevice9_SetViewport(dev, &v);
   s.left = s.top = 0;
   s.right = s.bottom = 8;
   IDirect3DDevice9_SetScissorRect(dev, &s);
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   const uint8_t *p;
   (void)pitch;
   if (locks > 0)
      fprintf(stderr, "video_refresh with the lock held\n");
   frontend_used = 1;
   /* a frontend's frame ends so, and drivers let go of what it used by it */
   IDirect3DDevice9_Present(dev, NULL, NULL, NULL, NULL);
   if (FAILED(IDirect3DDevice9_BeginScene(dev)))
      fprintf(stderr, "video_refresh inside a scene of the core's\n");
   else
      IDirect3DDevice9_EndScene(dev);
   if (data != RETRO_HW_FRAME_BUFFER_VALID || !(p = read_frame(w, h)))
   {
      frames_duped++;
      leave_untidy();
      return;
   }
   leave_untidy();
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
/* LRHOST_INPUT="from-to:id,...": as lrhost has it, RetroPad button <id>
 * of port 0 held over a range of retro_run calls */
static int16_t input_state_cb(unsigned port, unsigned device, unsigned index, unsigned id)
{
   const char *e = getenv("LRHOST_INPUT");
   if (port || device != RETRO_DEVICE_JOYPAD || !e)
      return 0;
   if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
   {
      int16_t m = 0;
      unsigned b;
      for (b = 0; b < 16; b++)
         if (input_state_cb(port, device, index, b))
            m |= (int16_t)(1 << b);
      return m;
   }
   while (*e)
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

static int open_device(void)
{
   HWND w = CreateWindowA("static", "lrhost", WS_POPUP, 0, 0, 640, 480, NULL, NULL, NULL, NULL);
   const DWORD how = D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE;
   memset(&present, 0, sizeof(present));
   present.Windowed         = TRUE;
   present.SwapEffect       = D3DSWAPEFFECT_DISCARD;
   present.BackBufferWidth  = 640;
   present.BackBufferHeight = 480;
   present.BackBufferFormat = D3DFMT_X8R8G8B8;
   present.hDeviceWindow    = w;
   if (getenv("LRHOST_D3D9_EX"))
   {
      IDirect3D9Ex *ex = NULL;
      IDirect3DDevice9Ex *d = NULL;
      if (FAILED(Direct3DCreate9Ex(D3D_SDK_VERSION, &ex))
            || FAILED(IDirect3D9Ex_CreateDeviceEx(ex, 0, D3DDEVTYPE_HAL, w, how, &present, NULL, &d)))
         return 0;
      dev = (IDirect3DDevice9*)d;
   }
   else
   {
      IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
      if (!d3d || FAILED(IDirect3D9_CreateDevice(d3d, 0, D3DDEVTYPE_HAL, w, how, &present, &dev)))
         return 0;
   }
   return 1;
}

/* the device reset, as when it was lost: 0 where it cannot be, with
 * something of the core's still alive */
static int lose_device(void)
{
   HRESULT hr;
   if (hw.context_destroy)
      hw.context_destroy();
   if (handed)
   {
      fprintf(stderr, "context_destroy left a frame handed over\n");
      IDirect3DTexture9_Release(handed);
      handed = NULL;
   }
   if (staging)
      IDirect3DSurface9_Release(staging);
   staging = NULL;
   hr = IDirect3DDevice9_Reset(dev, &present);
   if (FAILED(hr))
   {
      fprintf(stderr, "the device cannot be reset (%08lx): the core keeps something of it\n", (unsigned long)hr);
      return 0;
   }
   frontend_used = 1;
   leave_untidy();
   if (hw.context_reset)
      hw.context_reset();
   not_held("after context_reset");
   return 1;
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
   long reset_every = getenv("LRHOST_D3D9_RESET_EVERY") ? atol(getenv("LRHOST_D3D9_RESET_EVERY")) : 0;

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
   CreateDirectoryA(system_dir, NULL);

   if (!open_device())
   {
      fprintf(stderr, "no Direct3D 9 device\n");
      return 1;
   }
   sm2_wrap();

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
   if (hw.context_type != RETRO_HW_CONTEXT_D3D9)
   {
      fprintf(stderr, "the core asked for no D3D9 context\n");
      return 1;
   }
   iface.interface_type = RETRO_HW_RENDER_INTERFACE_D3D9;
   iface.interface_version = RETRO_HW_RENDER_INTERFACE_D3D9_VERSION;
   iface.handle = &iface;
   iface.device = dev;
   iface.D3DCompile = NULL;
   iface.lock_context = lock_context;
   iface.unlock_context = unlock_context;
   iface.set_texture = set_texture;
   iface.get_sync_index = get_sync_index;
   iface.get_sync_index_mask = get_sync_index_mask;
   iface.wait_sync_index = wait_sync_index;
   leave_untidy();
   if (hw.context_reset)
      hw.context_reset();
   not_held("after context_reset");

   for (i = 0; i < nframes; i++)
   {
      run_frame = i;
      if (reset_every && i && i % reset_every == 0 && !lose_device())
         return 1;
      r_run();
      not_held("after retro_run");
   }
   printf("frames: %ld presented, %ld duped\n", frames_presented, frames_duped);
   if (sm2_tier)
      printf("shader model 2: %u pixel shaders made, %u draws\n", sm2_made, sm2_drawn);
   if (hw.context_destroy)
      hw.context_destroy();
   r_unload();
   r_deinit();
   /* the device goes with its last reference, unless the core kept one
    * (and before the process: Wine kills one that leaves it) */
   if (handed)
      IDirect3DTexture9_Release(handed);
   if (staging)
      IDirect3DSurface9_Release(staging);
   if (IDirect3DDevice9_Release(dev))
   {
      fprintf(stderr, "the core keeps something of the device\n");
      return 1;
   }
   return held != 0;
}
