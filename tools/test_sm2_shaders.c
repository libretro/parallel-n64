/* The renderers' SPIR-V as Direct3D 9 shader model 2 (dx9_shaders.c and
 * spv_sm3.c): the vertex shaders, the special shaders and a run of
 * combiners' own ones of GLideN64, Glide64, Rice and glN64, for the plain
 * model (2.0) and for the two devices that had more of it (2.b: ATI's X800,
 * 2.a: NVIDIA's FX).
 *
 * Every one has to come out: a combiner that is more than a device takes is
 * written with less, and what of them is, is counted and printed. Each is
 * then run beside the SPIR-V it is from by two interpreters on the same
 * random inputs, and so is, where nothing was left out, the SPIR-V the
 * other renderers draw with: the short way of writing it is the same
 * shader. The tokens are held to every rule the runtime has for the model,
 * told in its validator's words where one is broken: what is declared, what
 * is read before it is written, swizzles, modifiers, masks, how many
 * constants and inputs an instruction reads, registers, how many
 * instructions of each kind and how deep the texture reads hang on each
 * other.
 *
 * On Windows each is given to a Direct3D 9 device as well, and where
 * D3DCOMPILER_DLL names Microsoft's d3dcompiler_47.dll it is disassembled
 * and assembled by that, whose validator has the rules from the source
 * (Wine's own has none).
 *
 *   test_sm2_shaders [combiners a renderer] */
#ifdef _WIN32
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <d3dcommon.h>
#endif
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_shaders.h"
#include "dx9_shaders.h"
#include "dx_quads.h"
#include "spv_parse.h"
#include "../CombinerValues.h"
#include "../mupen64plus-video-glide64/src/Glitch64/glitch64_vk_shaders.h"
#include "RiceVkShaders.h"
#include "gln64VkShaders.h"

#define T_RUNS     24
#define T_PUSH     0u
#define T_VALUES   8u
#define T_TEXTURE  60u
#define T_POSITION 76u
#define T_SCREEN   77u
#define T_FREE     78u
#define T_UNITS    10u
#define T_NOISE    2u      /* the unit of the noise */

static spv_module module_;
static void *scratch_;
static dx_blob blob_;
static dx_bindings bind_;
#define SPV_RUN_UNIT(binding) bind_.srv[binding]

#include "spv_run.h"

typedef struct job
{
   int kind;                     /* J_* */
   vkr_shader_config cfg;
   vkr_combiner_desc desc;
   int key[20];
   int which;
} job;
enum { J_COMBINER = 0, J_GLIDE64, J_RICE, J_GLN64, J_SPECIAL, J_QUAD, J_GLIDE64_DEPTH };

static const char *const models_[3] = { "2.0", "2.b", "2.a" };
static dx9_two tiers_[3];
static int      model_;
static unsigned checked_, failures_;
static float    worst_;

static const uint32_t *write_job(void *ctx, spv_module *m, unsigned *count)
{
   const job *j = (const job*)ctx;
   switch (j->kind)
   {
      case J_COMBINER: return vkr_write_combiner(m, &j->cfg, &j->desc, 0, count);
      case J_GLIDE64:  return glitch64_vk_fragment(m, 0, j->key, count);
      case J_RICE:     return rice_vk_fragment_own(m, j->key, count);
      case J_GLN64:    return gln64_vk_fragment_own(m, j->key, count);
      case J_SPECIAL:  return vkr_write_special(m, &j->cfg, j->which, count);
      case J_QUAD:     return dxq_write(m, j->which, 1, count);
      default:         break;
   }
   return glitch64_vk_fragment(m, 1, NULL, count);
}

/* ---- the tokens ---- */

static float consts_[256][4];
static float uniforms_[256][4];
static float temps_[32][4];
static float inputs_[16][4];
static float out_pos_[4], out_t_[8][4], out_c_[4], out_depth_;
static const char *broken_;

static uint32_t tok_at(unsigned i)
{
   const uint8_t *d = blob_.data + 4 * i;
   return (uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24;
}

static unsigned type_of(uint32_t t) { return ((t >> 28) & 7u) | ((t >> 8) & 0x18u); }
static float times(float a, float b) { return a == 0.0f || b == 0.0f ? 0.0f : a * b; }

static int one_component(uint32_t t)
{
   const unsigned s = (t >> 16) & 255u;
   return s == 0x00u || s == 0x55u || s == 0xaau || s == 0xffu;
}

/* of arithmetic's swizzles, looked at in the components of @need */
static int has_swizzle(uint32_t t, unsigned need)
{
   static const uint8_t all[8] = { 0xe4, 0x00, 0x55, 0xaa, 0xff, 0xc9, 0xd2, 0x1b };
   unsigned i;
   (void)need;
   for (i = 0; i < 8; i++)
      if (((t >> 16) & 255u) == all[i])
         return 1;
   return 0;
}

enum { OP_BAD = 0, OP_ANY = 1, OP_SCALAR = 2, OP_VERTEX = 4, OP_PIXEL = 8, OP_TEX = 16 };
typedef struct op_info { uint8_t op, args, slots, how; } op_info;
static const op_info ops_[] = {
   { 1, 1, 1, OP_ANY }, { 2, 2, 1, OP_ANY }, { 4, 3, 1, OP_ANY }, { 5, 2, 1, OP_ANY }, { 6, 1, 1, OP_ANY | OP_SCALAR },
   { 8, 2, 1, OP_ANY }, { 9, 2, 1, OP_ANY }, { 10, 2, 1, OP_ANY }, { 11, 2, 1, OP_ANY }, { 12, 2, 1, OP_VERTEX },
   { 13, 2, 1, OP_VERTEX }, { 14, 1, 1, OP_ANY | OP_SCALAR }, { 15, 1, 1, OP_ANY | OP_SCALAR }, { 19, 1, 1, OP_ANY },
   { 32, 2, 3, OP_ANY | OP_SCALAR }, { 35, 1, 1, OP_ANY }, { 37, 3, 8, OP_ANY }, { 66, 2, 0, OP_PIXEL | OP_TEX },
   { 88, 3, 1, OP_PIXEL }, { 90, 3, 2, OP_PIXEL }, { 91, 1, 2, OP_PIXEL }, { 92, 1, 2, OP_PIXEL },
   { 93, 4, 2, OP_PIXEL | OP_TEX }
};

#define BREAK(why) do { if (!broken_) broken_ = (why); } while (0)

static int run_two(int pixel, int x, const sm3_two *two, const sm3_info *info)
{
   static const float series[2][4] = {
      { -1.5500992e-006f, -2.1701389e-005f, 0.0026041667f, 0.00026041668f },
      { -0.020833334f, -0.12500000f, 1.0f, 0.50000000f }
   };
   unsigned at = 1, end = (unsigned)(blob_.size / 4), k, j, slots = 0, textures = 0, deepest = 0, coloured = 0;
   uint8_t  written[32], declared[16], depth[32], before[32];
   unsigned samplers = 0, positioned = 0;
   int killed = 0;
   broken_ = NULL;
   memset(written, 0, sizeof(written));
   memset(declared, 0, sizeof(declared));
   memset(depth, 0, sizeof(depth));
   memset(before, 0, sizeof(before));
   memset(out_t_, 0, sizeof(out_t_));
   if (tok_at(0) != ((pixel ? 0xffff0000u : 0xfffe0000u) | (x ? 0x201u : 0x200u)))
      BREAK("the version");
   while (at < end && !broken_)
   {
      const uint32_t t = tok_at(at), op = t & 0xffffu, len = (t >> 24) & 15u;
      const op_info *o = NULL;
      float    s[3][4], r[4];
      uint32_t d, st[4];
      unsigned mask, consts = 0, creg = 999, vreg = 999, reg, type, unit = 0, sources, from_temp = 0, most = 0, bias;
      if (op == 0xffffu)
      {
         if (at + 1 != end)
            BREAK("something after the end");
         if (slots > (pixel ? two->slots : 256u))
            BREAK("too many arithmetic instruction slots");
         if (textures > two->textures)
            BREAK("too many texture instruction slots");
         if (deepest > two->order)
            BREAK("dependent texture reads too deep");
         if (slots != info->slots || (pixel && (textures != info->textures || deepest != info->order)))
            BREAK("not as many instructions as the translator says");
         if (pixel ? !coloured : positioned != 15)
            BREAK("an output that is not written");
         return broken_ ? 0 : killed;
      }
      if (op == 31)
      {
         const uint32_t usage = tok_at(at + 1);
         d    = tok_at(at + 2);
         type = type_of(d);
         reg  = d & 0x7ffu;
         if (len != 2)
            BREAK("a declaration of another length");
         if (pixel && type == 10)
         {
            if (usage != (0x80000000u | 2u << 27) || reg > 15)
               BREAK("a sampler declared as none");
            samplers |= 1u << reg;
         }
         else if (pixel ? type != 3 || usage != 0x80000000u || reg > 7
                  : type != 1 || (usage & 0xfff0ffffu) != 0x80000005u || reg > 15)
            BREAK("a declaration this model has not");
         else
            declared[reg] = (uint8_t)((d >> 16) & 15u);
         at += 3;
         continue;
      }
      d    = tok_at(at + 1);
      mask = (d >> 16) & 15u;
      reg  = d & 0x7ffu;
      type = type_of(d);
      if (op == 81)
      {
         if (reg >= (pixel ? 32u : 256u) || type != 2)
            BREAK("a constant past the last");
         for (k = 0; k < 4 && !broken_; k++)
         {
            const uint32_t u = tok_at(at + 2 + k);
            memcpy(&consts_[reg][k], &u, 4);
         }
         at += 6;
         continue;
      }
      if (op == 65)
      {
         /* (a register's x, y and z are asked for by the validator, all of
          * it by the documentation) */
         if (!pixel || type != 0 || mask != 15 || reg >= two->temps)
            BREAK("a kill by something else");
         else
         {
            if (written[reg] != 15)
               BREAK("a component read before it is written");
            for (k = 0; k < 4; k++)
               killed |= temps_[reg][k] < 0.0f;
            textures++;
            /* (it counts as written by the kill) */
            depth[reg]++;
            if (depth[reg] > deepest)
               deepest = depth[reg];
         }
         at += 2;
         continue;
      }
      for (k = 0; k < sizeof(ops_) / sizeof(ops_[0]); k++)
         if (ops_[k].op == op)
            o = &ops_[k];
      bias = op == 66 && ((t >> 16) & 255u) == 2;
      if ((((t >> 16) & 255u) && !bias) || !o || !(o->how & (OP_ANY | (pixel ? OP_PIXEL : OP_VERTEX))) || len != 1u + o->args)
      {
         BREAK("an instruction the model has not");
         break;
      }
      if (op >= 91 && op <= 93 && !two->gradients)
         BREAK("a gradient of a device without");
      slots   += o->slots;
      sources  = o->args;
      for (k = 0; k < sources; k++)
         st[k] = tok_at(at + 2 + k);
      if (o->how & OP_TEX)
      {
         textures++;
         unit = st[1] & 15u;
         if (type_of(st[1]) != 10 || !((samplers >> unit) & 1) || ((st[1] >> 16) & 255u) != 0xe4u)
            BREAK("a sampler that is none, or was not declared");
         for (k = 1; k + 1 < sources; k++)
            st[k] = st[k + 1];
         sources--;
         if (mask != 15 || (d & (1u << 20)))
            BREAK("a texture read not to a whole register");
      }
      memset(s, 0, sizeof(s));
      for (k = 0; k < sources; k++)
      {
         const unsigned from = type_of(st[k]), n = st[k] & 0x7ffu, mod = (st[k] >> 24) & 15u;
         unsigned need = op == 8 ? 7u : op == 9 ? 15u : op == 90 ? (k < 2 ? 3u : 1u) : (o->how & OP_TEX) ? (bias ? 11u : 3u)
            : op == 37 ? (k ? 15u : 1u) : (o->how & OP_SCALAR) ? 1u : mask;
         if (!(st[k] & 0x80000000u) || (st[k] & (1u << 13)))
            BREAK("no operand");
         if (mod > 1)
            BREAK("a modifier the model has not");
         if (mod && ((o->how & OP_TEX) || (op == 37 && k)))
            BREAK("a modifier where there may be none");
         if ((o->how & OP_TEX) || (op == 37 && k))
         {
            if (((st[k] >> 16) & 255u) != 0xe4u)
               BREAK("a swizzle where there may be none");
         }
         else if (((o->how & OP_SCALAR) || (op == 90 && k == 2) || op == 37) && !one_component(st[k]))
            BREAK("a scalar that is not one component four times");
         else if (pixel && !two->swizzles && !has_swizzle(st[k], need))
            BREAK("a swizzle the model has not");
         if ((o->how & OP_TEX) && from != 0 && !(from == 3 && k == 0))
            BREAK("coordinates from neither a register nor an input");
         if (from == 2)
         {
            consts++;
            if (creg != 999 && creg != n && op != 37)
               BREAK("two constant registers in an instruction");
            creg = n;
            if (n >= (pixel ? 32u : 256u))
               BREAK("a constant past the last");
         }
         else if (from == (pixel ? 3u : 1u))
         {
            if (vreg != 999 && vreg != n)
               BREAK("two input registers in an instruction");
            vreg = n;
         }
         else if (from != 0)
            BREAK("a source of no known kind");
         else if (n >= (pixel ? two->temps : 12u))
            BREAK("a register past the last");
         else
         {
            from_temp = 1;
            most = depth[n] > most ? depth[n] : most;
         }
         for (j = 0; j < 4 && !broken_; j++)
         {
            const unsigned c = (st[k] >> (16 + 2 * j)) & 3u;
            float v = from == 2 ? consts_[n][c] : from == 0 ? temps_[n][c] : inputs_[n & 15][c];
            if ((need >> j) & 1)
            {
               if (from == 0 && !((written[n] >> c) & 1))
                  BREAK("a component read before it is written");
               if (from != 0 && from != 2 && !((declared[n & 15] >> c) & 1))
                  BREAK("an input's component read that is not declared");
            }
            s[k][j] = mod ? -v : v;
         }
      }
      if (consts > 2 && op != 37)
         BREAK("more than two constants read");
      if (op == 32 && type == 0 && type_of(st[1]) == 0 && (st[1] & 0x7ffu) == reg)
         BREAK("a power written to the register of its exponent");
      if (op == 37 && !broken_)
      {
         if (memcmp(s[1], series[0], 16) || memcmp(s[2], series[1], 16) || type_of(st[1]) != 2 || type_of(st[2]) != 2)
            BREAK("a sine without its series");
         if (mask & ~3u || (type_of(st[0]) == 0 && (st[0] & 0x7ffu) == reg) || type != 0)
            BREAK("a sine written to where it may not be");
         if (fabs(s[0][0]) > 3.1416f)
            BREAK("the sine of an angle out of its range");
      }
      if (broken_)
         break;
      for (k = 0; k < 4; k++)
      {
         const float a = s[0][k], b = s[1][k], c = s[2][k];
         switch (op)
         {
            case 1:  r[k] = a; break;
            case 2:  r[k] = a + b; break;
            case 4:  r[k] = times(a, b) + c; break;
            case 5:  r[k] = times(a, b); break;
            case 6:  r[k] = a == 0.0f ? 3.4e38f : 1.0f / a; break;
            case 8:  r[k] = times(s[0][0], s[1][0]) + times(s[0][1], s[1][1]) + times(s[0][2], s[1][2]); break;
            case 9:  r[k] = times(s[0][0], s[1][0]) + times(s[0][1], s[1][1]) + times(s[0][2], s[1][2])
                        + times(s[0][3], s[1][3]); break;
            case 10: r[k] = a < b ? a : b; break;
            case 11: r[k] = a >= b ? a : b; break;
            case 12: r[k] = a < b ? 1.0f : 0.0f; break;
            case 13: r[k] = a >= b ? 1.0f : 0.0f; break;
            case 14: r[k] = (float)pow(2.0, a); break;
            case 15: r[k] = a == 0.0f ? -3.4e38f : (float)(log(fabs(a)) / log(2.0)); break;
            case 19: r[k] = a - (float)floor(a); break;
            case 32: r[k] = (float)pow(fabs(a), b); break;
            case 35: r[k] = (float)fabs(a); break;
            case 37: r[k] = k == 1 ? coarse_sine(s[0][0]) : (float)cos(s[0][0]); break;
            case 88: r[k] = a >= 0.0f ? b : c; break;
            case 90: r[k] = times(s[0][0], s[1][0]) + times(s[0][1], s[1][1]) + s[2][0]; break;
            case 91: r[k] = slope(a, 0); break;
            case 92: r[k] = slope(a, 1); break;
            default: r[k] = 0.0f; break;
         }
      }
      if (op == 66)
         sample_by_level(unit, unit + VKR_BIND_TEX0, s[0][0], s[0][1], bias ? s[0][3] : 0.0f, r);
      else if (op == 93)
      {
         /* the level its gradients are of */
         float u = s[1][0] * tex_[unit][0], v = s[2][1] * tex_[unit][1];
         if (s[1][1] != 0.0f || s[2][0] != 0.0f || fabs(u - v) > 0.001f * u)
            BREAK("gradients that are no level's");
         sample_at(unit, s[0][0], s[0][1], (float)floor(log(u) / log(2.0) + 0.5), r);
      }
      if (o->how & OP_TEX)
      {
         if (from_temp || before[reg & 31])
            most = (depth[reg & 31] > most ? depth[reg & 31] : most) + 1u;
         deepest = most > deepest ? most : deepest;
      }
      if (d & (1u << 20))
      {
         if (!pixel)
            BREAK("a vertex shader's result clamped");
         for (k = 0; k < 4; k++)
            r[k] = r[k] < 0.0f ? 0.0f : (r[k] > 1.0f ? 1.0f : r[k]);
      }
      if ((d >> 21) & 0x7fu || !(d & 0x80000000u))
         BREAK("a result modifier the model has not");
      if (type == 0)
      {
         if (reg >= (pixel ? two->temps : 12u))
         {
            BREAK("a register past the last");
            break;
         }
         if (op == 37)
            written[reg] &= 8;
         for (k = 0; k < 4; k++)
            if ((mask >> k) & 1)
               temps_[reg][k] = r[k];
         depth[reg]    = (uint8_t)((o->how & OP_TEX) || most > depth[reg] ? most : depth[reg]);
         written[reg] |= (uint8_t)mask;
         before[reg]   = 1;
      }
      else if (pixel)
      {
         if (op != 1 || (d & (1u << 20)) || mask != 15 || ((st[0] >> 24) & 15u))
            BREAK("an output written by more than a move");
         if (type == 8 && reg == 0 && ((st[0] >> 16) & 255u) == 0xe4u)
         {
            memcpy(out_c_, r, sizeof(out_c_));
            coloured = 1;
         }
         else if (type == 9 && reg == 0 && one_component(st[0]))
            out_depth_ = r[0];
         else
            BREAK("an output the model has not, or by a swizzle");
      }
      else if (type == 4 && reg == 0)
      {
         for (k = 0; k < 4; k++)
            if ((mask >> k) & 1)
               out_pos_[k] = r[k];
         positioned |= mask;
      }
      else if (type == 6 && reg < 8)
      {
         for (k = 0; k < 4; k++)
            if ((mask >> k) & 1)
               out_t_[reg][k] = r[k];
      }
      else
         BREAK("an output the model has not");
      at += 1 + len;
   }
   BREAK("no end");
   return 0;
}

/* ---- the devices ---- */

#ifdef _WIN32
typedef HRESULT (WINAPI *assemble_t)(const void*, SIZE_T, const char*, const void*, void*, UINT, ID3DBlob**, ID3DBlob**);
typedef HRESULT (WINAPI *disassemble_t)(const void*, SIZE_T, UINT, const char*, ID3DBlob**);
static IDirect3D9       *d3d_;
static IDirect3DDevice9 *device_;
static assemble_t        assemble_;
static disassemble_t     disassemble_;
static unsigned          assembled_;

static int open_device(void)
{
   D3DPRESENT_PARAMETERS pp;
   D3DCAPS9 caps;
   HWND w = CreateWindowA("static", "sm2", WS_POPUP, 0, 0, 64, 64, NULL, NULL, NULL, NULL);
   if (getenv("D3DCOMPILER_DLL"))
   {
      HMODULE h = LoadLibraryA(getenv("D3DCOMPILER_DLL"));
      if (h)
      {
         *(FARPROC*)&assemble_    = GetProcAddress(h, "D3DAssemble");
         *(FARPROC*)&disassemble_ = GetProcAddress(h, "D3DDisassemble");
      }
      if (!assemble_ || !disassemble_)
      {
         printf("FAIL no assembler in D3DCOMPILER_DLL\n");
         return 0;
      }
   }
   memset(&pp, 0, sizeof(pp));
   pp.Windowed   = TRUE;
   pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
   d3d_ = Direct3DCreate9(D3D_SDK_VERSION);
   if (!d3d_ || FAILED(IDirect3D9_CreateDevice(d3d_, 0, D3DDEVTYPE_HAL, w, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device_)))
      return 0;
   IDirect3DDevice9_GetDeviceCaps(device_, &caps);
   printf("sm2 shaders: a Direct3D 9 device with pixel shaders %x\n", (unsigned)caps.PixelShaderVersion & 0xffffu);
   return 1;
}

static const char *device_takes(int pixel)
{
   static char why[600];
   HRESULT hr;
   if (assemble_)
   {
      /* its disassembly has every rule the tokens could break in it but
       * what they are after: so assembled again they are to be the same */
      ID3DBlob *text = NULL, *again = NULL, *errors = NULL;
      const char *bad = NULL;
      hr = disassemble_(blob_.data, blob_.size, 0, NULL, &text);
      if (FAILED(hr))
         return "Microsoft's disassembler refused it";
      {
         char *t = (char*)ID3D10Blob_GetBufferPointer(text);
         hr = assemble_(t, strlen(t), "sm2", NULL, NULL, 0, &again, &errors);
      }
      if (FAILED(hr))
      {
         sprintf(why, "Microsoft's validator: %.550s", errors ? (const char*)ID3D10Blob_GetBufferPointer(errors) : "refused");
         bad = why;
      }
      else
      {
         /* (a number is printed in fewer digits than it has) */
         const uint32_t *a = (const uint32_t*)ID3D10Blob_GetBufferPointer(again), *b = (const uint32_t*)blob_.data;
         size_t n = ID3D10Blob_GetBufferSize(again) / 4, i;
         for (i = 0; i < n && n == blob_.size / 4; i++)
            if ((b[i] & 0xffffu) == 81 && (b[i] >> 24) == 5)
               i += 5;
            else if (a[i] != b[i])
               break;
         if (i < n)
            bad = "Microsoft's assembler makes other tokens of its disassembly";
         assembled_++;
      }
      if (text)
         ID3D10Blob_Release(text);
      if (again)
         ID3D10Blob_Release(again);
      if (errors)
         ID3D10Blob_Release(errors);
      if (bad)
         return bad;
   }
   if (pixel)
   {
      IDirect3DPixelShader9 *ps = NULL;
      hr = IDirect3DDevice9_CreatePixelShader(device_, (const DWORD*)blob_.data, &ps);
      if (SUCCEEDED(hr))
         IDirect3DPixelShader9_Release(ps);
   }
   else
   {
      IDirect3DVertexShader9 *vs = NULL;
      hr = IDirect3DDevice9_CreateVertexShader(device_, (const DWORD*)blob_.data, &vs);
      if (SUCCEEDED(hr))
         IDirect3DVertexShader9_Release(vs);
   }
   return SUCCEEDED(hr) ? NULL : "the device made no shader of it";
}
#else
static int open_device(void) { return 1; }
static const char *device_takes(int pixel) { (void)pixel; return NULL; }
#endif

/* ---- the comparison ---- */

static void refuse(const char *what, const char *why)
{
   if (failures_++ < 40)
      printf("FAIL %s at %s: %s\n", what, models_[model_], why);
   if (failures_ == 1)
   {
      FILE *f = fopen("sm2_failed.bin", "wb");
      if (f)
      {
         fwrite(blob_.data, 1, blob_.size, f);
         fclose(f);
      }
   }
}

static float tolerance_ = 0.002f;
static int close_to(float a, float b)
{
   float d = (float)fabs(a - b), m = (float)fabs(a);
   if (!(a == a) || m > 1.0e30f)
      return 1;
   d /= m > 1.0f ? m : 1.0f;
   if (d > worst_ && d < 0.002f)
      worst_ = d;
   return d < tolerance_;
}

/* what both are given: @unit and @known as the shader was told of them */
static void random_inputs(int pixel, unsigned linear, const uint8_t *unit, const uint8_t *known, const float (*value)[4],
      const uint8_t *ints)
{
   unsigned i, k, b;
   for (i = 0; i < 16; i++)
      for (k = 0; k < 4; k++)
         in_[i][k] = rnd(4) ? rnd01() * (pixel ? 1.0f : 4.0f) : (float)rnd(pixel ? 2 : 3);
   if (!pixel)
   {
      in_[0][3] = 0.25f + 3.0f * rnd01();
      in_[4][0] = (float)rnd(8);
      for (k = 0; k < 4; k++)
         in_[1][k] = rnd01();
   }
   frag_[0] = (float)rnd(640) + 0.5f;
   frag_[1] = (float)rnd(480) + 0.5f;
   frag_[2] = rnd01();
   scale_   = 0.5f + 4.0f * rnd01();
   level_   = 9.0f * rnd01() - 2.5f;
   steep_   = (float)pow(2.0, rnd(12));
   for (i = 0; i < 16; i++)
   {
      tex_[i][0] = i == T_NOISE ? 640.0f : (float)(1 << (3 + rnd(5)));
      tex_[i][1] = i == T_NOISE ? 580.0f : (float)(1 << (3 + rnd(5)));
      tex_[i][2] = 1.0f / tex_[i][0];
      tex_[i][3] = 1.0f / tex_[i][1];
   }
   memset(uniforms_, 0, sizeof(uniforms_));
   for (b = 0; b < 2; b++)
      for (i = 0; i < (b ? 8u : 52u); i++)
         for (k = 0; k < 4; k++)
         {
            const unsigned reg = (b ? T_PUSH : T_VALUES) + i;
            const int whole = (ints[reg] >> k) & 1;
            int32_t v = rnd(b ? 1 << 12 : 256) - (b ? 0 : 128);
            float   f = rnd(8) || ((unit[reg] >> k) & 1) ? rnd01() : 3.0f * rnd01();
            if ((known[reg] >> k) & 1)
            {
               f = value[reg][k];
               v = (int32_t)f;
            }
            if (whole)
               memcpy(&block_[b][4 * i + k], &v, 4);
            else
               block_[b][4 * i + k] = f;
            uniforms_[reg][k] = whole ? (float)v : f;
         }
   for (i = 0; i < T_UNITS; i++)
      memcpy(uniforms_[T_TEXTURE + i], tex_[i], sizeof(tex_[i]));
   uniforms_[T_POSITION][0] = 0.01f;
   uniforms_[T_POSITION][1] = -0.02f;
   uniforms_[T_POSITION][2] = -1.0f;
   uniforms_[T_POSITION][3] = 0.75f;
   uniforms_[T_SCREEN][0]   = 320.0f;
   uniforms_[T_SCREEN][1]   = -240.0f;
   uniforms_[T_SCREEN][2]   = 320.5f;
   uniforms_[T_SCREEN][3]   = 240.5f;
   for (i = 0; i < 16; i++)
      for (k = 0; k < 4; k++)
         inputs_[i][k] = pixel && ((linear >> i) & 1) ? in_[i][k] * scale_ : in_[i][k];
   if (pixel)
   {
      for (k = 0; k < 3; k++)
         inputs_[7][k] = frag_[k] * scale_;
      inputs_[7][3] = scale_;
   }
}

static const uint8_t none_[256];

/* the outputs of the SPIR-V in parsed_ against those kept of it or the
 * tokens': "" or what is wrong */
static const char *compare(int pixel, int depth, unsigned linear)
{
   static char why[160];
   unsigned i, k;
   for (i = 0; i < parsed_.n_vars; i++)
   {
      const uint32_t v = parsed_.vars[i];
      const spvp_id *s = &parsed_.ids[v];
      float want[4], got[4];
      const unsigned n = s->comps ? s->comps : 1, loc = parsed_.deco[v].location;
      const int bi = (s->flags & SPVP_F_HAS_BUILTIN) ? (int)parsed_.deco[v].builtin : -1;
      if (s->a != SPVP_SC_OUTPUT || bi == SPVP_BI_CLIP_DISTANCE)
         continue;
      for (k = 0; k < 4; k++)
         want[k] = elements_[first_element_[v]].w[k].f;
      memcpy(got, pixel ? out_c_ : out_t_[loc & 7], sizeof(got));
      if (bi == SPVP_BI_FRAG_DEPTH)
         got[0] = out_depth_;
      else if (bi == SPVP_BI_POSITION)
      {
         memcpy(got, out_pos_, sizeof(got));
         if (!close_to(out_t_[7][0], 320.0f * got[0] + 320.5f * got[3]) || !close_to(out_t_[7][1], -240.0f * got[1] + 240.5f * got[3])
               || !close_to(out_t_[7][2], want[2]) || !close_to(out_t_[7][3], want[3]))
            return "the pixel's place is not where it is";
         want[0] = 0.75f * want[0] + 0.01f * want[3];
         want[1] = -want[1] - 0.02f * want[3];
         if (depth == SM3_DEPTH_CLAMP)
            want[2] = want[2] < 0.0f ? 0.0f : (want[2] > want[3] ? want[3] : want[2]);
         else if (depth == SM3_DEPTH_NEAR)
            want[2] = want[2] < 0.0f ? 0.0f : want[2];
         else if (depth == SM3_DEPTH_MIDDLE)
            want[2] = 0.5f * want[3];
      }
      else if (!pixel && ((linear >> loc) & 1))
         for (k = 0; k < n; k++)
            want[k] *= out_t_[7][3];
      for (k = 0; k < n; k++)
         if (!close_to(want[k], got[k]))
         {
            sprintf(why, "output %u.%c is %g and not %g", loc, "xyzw"[k], got[k], want[k]);
            return why;
         }
   }
   return NULL;
}

/* the SPIR-V's outputs in the tokens' place, for another to be held to */
static void keep_spirv(void)
{
   unsigned i, k;
   for (i = 0; i < parsed_.n_vars; i++)
   {
      const uint32_t v = parsed_.vars[i];
      const spvp_id *s = &parsed_.ids[v];
      if (s->a != SPVP_SC_OUTPUT)
         continue;
      for (k = 0; k < 4; k++)
         if ((s->flags & SPVP_F_HAS_BUILTIN) && parsed_.deco[v].builtin == SPVP_BI_FRAG_DEPTH)
            out_depth_ = elements_[first_element_[v]].w[0].f;
         else
            out_c_[k] = elements_[first_element_[v]].w[k].f;
   }
}

static uint8_t unit_[256], known_[256];
static unsigned unit_in_;
static float   value_[256][4];

static void options(sm3_options *o, unsigned linear, int depth)
{
   memset(o, 0, sizeof(*o));
   memcpy(o->sampler, bind_.srv, sizeof(o->sampler));
   o->linear     = (uint16_t)linear;
   o->depth      = (uint8_t)depth;
   o->c_push     = T_PUSH;
   o->c_values   = T_VALUES;
   o->c_texture  = T_TEXTURE;
   o->c_position = T_POSITION;
   o->c_free     = T_FREE;
}

/* what the renderer sends: the uniforms a shader reads and what is worked
 * out of them, side by side */
static void send_constants(const sm3_info *info, int pixel)
{
   static float out[SM3_HOST_OPS][4];
   unsigned k;
   memset(consts_, 0, sizeof(consts_));
   if (!pixel)
   {
      memcpy(consts_, uniforms_, sizeof(consts_));
      return;
   }
   sm3_host_run(sm3_host_of(scratch_)->op, sm3_host_of(scratch_)->count, (const float (*)[4])uniforms_, out);
   for (k = 0; k < info->constants; k++)
      if (info->constant[k] != 0xffffu)
         memcpy(consts_[k], info->constant[k] >= SM3_HOST ? out[info->constant[k] - SM3_HOST] : uniforms_[info->constant[k]], 16);
}

/* how many came out with what, by renderer and model */
enum { G_GLIDEN64 = 0, G_USUAL, G_GLIDE64, G_RICE, G_GLN64, G_SPECIAL, G_COUNT };
static const char *const groups_[G_COUNT] = { "GLideN64, any state", "GLideN64, a game's", "Glide64", "Rice", "glN64", "special" };
static unsigned group_[3][G_COUNT][8], group_slots_[3][G_COUNT], group_most_[3][G_COUNT];

static void check_pixel(job *j, int group, unsigned linear, const char *what)
{
   sm3_options o;
   sm3_info    info;
   dx9_two     two = tiers_[model_];
   const uint32_t *words;
   unsigned less = 0, count = 0, run, off = 0, other = 0, k, step;
   const char *why = NULL, *bad;
   uint8_t ints[256];
   int x = 0;

   checked_++;
   options(&o, linear, 0);
   two.plain.unit  = two.more.unit  = unit_;
   two.plain.unit_in = two.more.unit_in = (uint16_t)unit_in_;
   two.plain.known = two.more.known = known_;
   two.plain.value = two.more.value = (const float (*)[4])value_;
   if (dx9_fit(scratch_, &module_, &o, &two, write_job, j, &blob_, &info, &less, &x))
   {
      char no[80];
      sprintf(no, "no shader (refused at line %d)", sm3_refused_at(scratch_));
      refuse(what, no);
      return;
   }
   for (step = 0; less >> step; step++)
      ;
   group_[model_][group][step]++;
   group_slots_[model_][group] += info.slots;
   if (info.slots > group_most_[model_][group])
      group_most_[model_][group] = info.slots;
   if ((bad = device_takes(1)) != NULL)
   {
      refuse(what, bad);
      return;
   }
   /* (the noise and what is resolved are read by their samplers) */
   nearest_ = 1u << T_NOISE | 1u << (VKR_BIND_MS0 - 1) | 1u << (VKR_BIND_MS1 - 1);
   module_.terse = 1;
   module_.less  = less;
   by_level_     = (less & SPV_LESS_SLOPES) != 0;
   words = write_job(j, &module_, &count);
   module_.terse = 0;
   module_.less  = 0;
   for (k = 0; k < 256; k++)
      ints[k] = (uint8_t)(info.ints[k] | info.asked[k]);
   /* the known ones of a client are floats */
   for (k = 0; k < 256 && j->kind != J_COMBINER; k++)
      ints[k] = info.ints[k];
   {
      static uint8_t all[256];
      static int all_known;
      if (!all_known)
      {
         /* every integer CombinerValues has */
         uint8_t scrap[256];
         memset(scrap, 0, sizeof(scrap));
         dx9_combiner_registers(scrap, all, T_VALUES);
         all[T_VALUES + offsetof(CombinerValues, convertParams) / 16] = 15;
         all[T_VALUES + offsetof(CombinerValues, texturePersp) / 16] |= (uint8_t)(1u << (offsetof(CombinerValues, texturePersp) / 4 % 4));
         all_known = 1;
      }
      if (j->kind == J_COMBINER)
         memcpy(ints, all, sizeof(ints));
   }
   /* (FXAA goes a way along an edge that is one over next to nothing) */
   tolerance_ = j->kind == J_SPECIAL && j->which == VKR_FS_FXAA ? 0.05f : 0.002f;
   for (run = 0; run < T_RUNS; run++)
   {
      int gone, gone9, gone0;
      spvp_parse(&parsed_, words, count);
      random_inputs(1, linear, unit_, known_, (const float (*)[4])value_, ints);
      send_constants(&info, 1);
      gone  = run_spirv();
      gone9 = run_two(1, x, x ? &two.more : &two.plain, &info);
      if (broken_)
      {
         refuse(what, broken_);
         return;
      }
      if (gone != gone9)
      {
         off++;
         why = "killed by one and not by the other";
         continue;
      }
      if (!gone && (bad = compare(1, 0, linear)) != NULL)
      {
         off++;
         why = bad;
      }
      /* (nor where the vertices light) */
      if (less || (j->kind == J_COMBINER && (j->desc.flags & VKR_CF_HWLIGHT)))
         continue;
      /* and as the other renderers write it */
      if (!gone)
         keep_spirv();
      words = write_job(j, &module_, &count);
      spvp_parse(&parsed_, words, count);
      gone0 = run_spirv();
      if (gone0 != gone || (!gone && compare(1, 0, linear)))
         other++;
      module_.terse = 1;
      words = write_job(j, &module_, &count);
      module_.terse = 0;
   }
   tolerance_ = 0.002f;
   nearest_   = 0;
   by_level_  = 0;
   if (off > T_RUNS / 8)
      refuse(what, why);
   else if (other > T_RUNS / 6)
      refuse(what, "written the short way it is another shader");
}

static unsigned longest_;  /* vertex shader */

static void check_vertex(const uint32_t *words, unsigned count, unsigned linear, int depth, unsigned bgra, const char *what)
{
   sm3_options o;
   sm3_info    info;
   sm3_two     two = tiers_[0].plain;
   unsigned    run, off = 0, i;
   const char *why = NULL, *bad;

   checked_++;
   options(&o, linear, depth);
   two.slots    = 256;
   two.screen   = T_SCREEN;
   two.swizzles = 1;
   two.bgra     = (uint16_t)bgra;
   o.two        = &two;
   if (sm3_from_spirv(scratch_, words, count, &o, &blob_, &info))
   {
      char no[80];
      sprintf(no, "no shader (refused at line %d)", sm3_refused_at(scratch_));
      refuse(what, no);
      return;
   }
   if ((bad = device_takes(0)) != NULL)
   {
      refuse(what, bad);
      return;
   }
   spvp_parse(&parsed_, words, count);
   for (run = 0; run < T_RUNS; run++)
   {
      random_inputs(0, linear, none_, none_, NULL, info.ints);
      for (i = 0; i < 16; i++)
         if ((bgra >> i) & 1)
         {
            const float t = inputs_[i][0];
            inputs_[i][0] = inputs_[i][2];
            inputs_[i][2] = t;
         }
      send_constants(&info, 0);
      run_spirv();
      run_two(0, 0, &two, &info);
      if (broken_)
      {
         refuse(what, broken_);
         return;
      }
      if ((bad = compare(0, depth, info.linear)) != NULL)
      {
         off++;
         why = bad;
      }
   }
   if (off > T_RUNS / 10)
      refuse(what, why);
   if (info.slots > longest_)
      longest_ = info.slots;
}

/* as test_sm3_shaders.c */
static void random_stage(int *ops)
{
   int n = rnd(4) + 1, i;
   for (i = 0; i < 4; i++)
      ops[i] = -1;
   if (rnd(4) == 0)
   {
      ops[0] = (4 << 8) | rnd(21);
      ops[1] = rnd(21);
      ops[2] = rnd(21);
      return;
   }
   ops[0] = rnd(21);
   for (i = 1; i < n; i++)
      ops[i] = ((rnd(3) + 1) << 8) | rnd(21);
}

static void set_known(size_t offset, int v)
{
   value_[T_VALUES + offset / 16][offset / 4 % 4] = (float)v;
}
#define SET(N, v) set_known(offsetof(CombinerValues, N), v)

/* a combiner of anything in any state, or as games have them with the
 * options as they come: two cycles or one, each (a - b) * c + d */
static void random_combiner(job *j, int usual)
{
   unsigned i, k;
   memset(j, 0, sizeof(*j));
   memset(unit_, 0, sizeof(unit_));
   memset(known_, 0, sizeof(known_));
   dx9_combiner_registers(unit_, known_, T_VALUES);
   unit_in_ = 1;
   for (i = 0; i < 256; i++)
      for (k = 0; k < 4; k++)
         value_[i][k] = (float)rnd(4);
   SET(maxTile, rnd(8));
   for (k = 0; k < 4; k++)
      random_stage(&j->desc.ops[k * 4]);
   j->cfg.noise_width  = 640;
   j->cfg.noise_height = 580;
   j->cfg.ms_resolved  = 1;
   if (!usual)
   {
      j->desc.flags               = rnd(1 << 12) | (rnd(4) << VKR_CF_CYCLE_SHIFT);
      j->cfg.legacy_blending      = rnd(2);
      j->cfg.noise                = rnd(2);
      j->cfg.fragment_depth_write = rnd(2);
      j->cfg.msaa                 = rnd(2) ? 4 : 0;
      j->cfg.enable_lod           = rnd(2);
      j->cfg.filter_mode          = rnd(4);
      j->cfg.three_point          = (j->cfg.filter_mode & 1) == 0;
      return;
   }
   for (k = 0; k < 4; k++)
   {
      j->desc.ops[4 * k]     = rnd(21);
      j->desc.ops[4 * k + 1] = (1 << 8) | rnd(21);
      j->desc.ops[4 * k + 2] = (2 << 8) | rnd(21);
      j->desc.ops[4 * k + 3] = (3 << 8) | rnd(21);
   }
   j->cfg.noise = j->cfg.fragment_depth_write = j->cfg.enable_lod = j->cfg.three_point = 1;
   j->desc.flags = VKR_CF_TEXTURED | VKR_CF_TILE0 | VKR_CF_BILERP0 | VKR_CF_BILERP1 | (rnd(3) ? 0 : rnd(16))
      | (rnd(2) ? VKR_CF_TILE1 : 0) | (rnd(8) ? 0 : VKR_CF_LOD);
   if (rnd(2))
      j->desc.flags |= VKR_CF_TWO_STAGES | 1 << VKR_CF_CYCLE_SHIFT;
   for (i = 0; i < 2; i++)
   {
      SET(fbMonochrome[i], rnd(12) ? 0 : rnd(4));
      SET(fbFixedAlpha[i], 0);
      SET(textureFormat[i], 0);
   }
   SET(fogUsage, rnd(3));
   SET(forceBlendCycle1, rnd(2));
   SET(forceBlendCycle2, rnd(2));
   SET(alphaCompareMode, rnd(6) ? 1 : 3);
   SET(alphaDitherMode, rnd(8) ? 0 : 2);
   SET(colorDitherMode, rnd(8) ? 0 : 2);
   SET(textureConvert, 0);
   SET(textureFilterMode, rnd(6) ? 2 : 0);
   SET(enableAlphaTest, rnd(3) == 0);
   SET(alphaCvgSel, rnd(2));
   SET(cvgXAlpha, rnd(4) == 0);
   SET(depthSource, rnd(6) == 0);
   SET(renderTarget, rnd(12) ? 0 : rnd(3));
}

static void run_model(int randoms)
{
   char what[80];
   job  j;
   int  i, k;
   unsigned bits;

   for (i = 0; i < randoms * 4; i++)
   {
      const int usual = i >= randoms * 2;
      sprintf(what, "combiner %d", i);
      random_combiner(&j, usual);
      check_pixel(&j, usual ? G_USUAL : G_GLIDEN64, 1, what);
   }
   memset(unit_, 0, sizeof(unit_));
   memset(known_, 0, sizeof(known_));
   memcpy(unit_ + T_VALUES, glitch64_vk_unit, GLITCH64_VK_VEC4S);
   for (i = 0; i < randoms; i++)
   {
      memset(&j, 0, sizeof(j));
      j.kind = J_GLIDE64;
      for (k = 0; k < 16; k++)
         j.key[k] = rnd(GLITCH64_IN_COUNT);
      j.key[16] = (int)((unsigned)(rnd(1 << 10) & ~G64VK_COPY) | (unsigned)rnd(1 << 15) << 17);
      sprintf(what, "glitch64 combiner %d", i);
      check_pixel(&j, G_GLIDE64, 1, what);
   }
   memset(unit_, 0, sizeof(unit_));
   unit_in_ = 0;
   for (i = 0; i < randoms; i++)
   {
      memset(&j, 0, sizeof(j));
      j.kind = J_RICE;
      for (k = 0; k < 16; k++)
         j.key[k] = rnd(2 * RICE_VK_INPUTS);
      j.key[16] = rnd(1 << 8) | (rnd(2) ? RICE_VK_FOG : 0) | (rnd(2) ? RICE_VK_ALPHA : 0);
      sprintf(what, "rice combiner %d", i);
      check_pixel(&j, G_RICE, 0, what);
   }
   memcpy(known_ + T_VALUES, gln64_vk_known, GLN64_VK_FLOATS / 4);
   for (i = 0; i < randoms; i++)
   {
      memset(&j, 0, sizeof(j));
      j.kind = J_GLN64;
      for (k = 0; k < 2; k++)
         value_[T_VALUES + (GLN64_VK_THREE_POINT + k) / 4][(GLN64_VK_THREE_POINT + k) & 3] = (float)rnd(2);
      for (k = 0; k < 16; k++)
         j.key[k] = rnd(GLN64_VK_INPUTS);
      j.key[16] = rnd(1 << 10);
      sprintf(what, "gln64 combiner %d", i);
      check_pixel(&j, G_GLN64, 0, what);
   }
   memset(known_, 0, sizeof(known_));
   for (bits = 0; bits < 4; bits++)
      for (k = 0; k < VKR_FS_COUNT; k++)
      {
         memset(&j, 0, sizeof(j));
         j.kind                     = J_SPECIAL;
         j.which                    = k;
         j.cfg.fragment_depth_write = (bits & 1) != 0;
         j.cfg.three_point          = (bits & 2) != 0;
         sprintf(what, "special %d bits %u", k, bits);
         check_pixel(&j, G_SPECIAL, 0, what);
      }
   for (k = DXQ_VS + 1; k < DXQ_COUNT; k++)
   {
      if (k == DXQ_FS_DEPTH_RESOLVE || k == DXQ_FS_COLOR_RESOLVE)
         continue;
      memset(&j, 0, sizeof(j));
      j.kind  = J_QUAD;
      j.which = k;
      sprintf(what, "d3d quad shader %d", k);
      check_pixel(&j, G_SPECIAL, 0, what);
   }
   memset(&j, 0, sizeof(j));
   j.kind = J_GLIDE64_DEPTH;
   check_pixel(&j, G_SPECIAL, 0, "glitch64 depth image");
}

static void run_vertex(void)
{
   vkr_shader_config cfg;
   unsigned count = 0;
   char what[80];
   int  i, k;
   const uint32_t *w;
   memset(&cfg, 0, sizeof(cfg));
   for (i = 0; i < SM3_DEPTH_COUNT; i++)
   {
      module_.terse = 1;
      for (k = 0; k < VKR_VS_COUNT; k++)
      {
         w = vkr_write_vertex(&module_, &cfg, k, &count);
         sprintf(what, "vertex %d, depth %d", k, i);
         check_vertex(w, count, k <= VKR_VS_RECT, i, 0, what);
         if (k == VKR_VS_TRIANGLE)
            check_vertex(w, count, 1, i, 1u << 3, "vertex 0, its bytes as a colour");
      }
      cfg.vertex_lights = 1;
      w = vkr_write_vertex(&module_, &cfg, VKR_VS_TRIANGLE, &count);
      cfg.vertex_lights = 0;
      check_vertex(w, count, 1, i, 1u << 3, "vertex 0, lit");
      w = glitch64_vk_vertex(&module_, &count);
      check_vertex(w, count, 0, i, 0, "glitch64 vertex");
      w = rice_vk_vertex(&module_, &count);
      check_vertex(w, count, 0, i, 0, "rice vertex");
      for (k = 0; k < 2; k++)
      {
         w = gln64_vk_vertex(&module_, k, &count);
         check_vertex(w, count, 0, i, 0, "gln64 vertex");
      }
      w = dxq_write(&module_, DXQ_VS, 1, &count);
      check_vertex(w, count, 0, i, 0, "d3d quad vertex");
      module_.terse = 0;
   }
}

int main(int argc, char **argv)
{
   int randoms = argc > 1 ? atoi(argv[1]) : 200, k, g, s;

   if (!open_device())
   {
      printf("FAIL no Direct3D 9 device\n");
      return 1;
   }
   if (!spv_init(&module_) || !(scratch_ = malloc(sm3_scratch_size())))
      return 1;
   memset(&bind_, DX_NONE, sizeof(bind_));
   for (k = 0; k < DX_MAX_BINDINGS; k++)
      bind_.srv[k] = (uint8_t)(k ? k - 1 : 15);
   dx9_two_for(&tiers_[0], 0, 12, 96);
   dx9_two_for(&tiers_[1], DX9_ANY_TEXTURES, 32, 512);
   dx9_two_for(&tiers_[2], 31, 22, 512);

   run_vertex();
   for (model_ = 0; model_ < 3; model_++)
   {
      srand(1);
      run_model(randoms);
   }
   model_ = 0;

   printf("sm2 shaders: vertex shaders of %u instructions at most, of 256\n", longest_);
   printf("%-20s %-4s %6s %6s %5s | whole, and without: %s\n", "sm2 shaders", "", "", "slots", "most",
         "slopes  dither  halos   wrap    taps    levels  noise");
   for (g = 0; g < G_COUNT; g++)
      for (k = 0; k < 3; k++)
      {
         unsigned n = 0;
         for (s = 0; s < 8; s++)
            n += group_[k][g][s];
         printf("%-20s %-4s %6u %6u %5u |", k ? "" : groups_[g], models_[k], n, n ? group_slots_[k][g] / n : 0, group_most_[k][g]);
         for (s = 0; s < 8; s++)
            printf(" %6.2f%%", n ? 100.0 * group_[k][g][s] / n : 0.0);
         printf("\n");
      }
   spv_free(&module_);
   dx_blob_free(&blob_);
   free(scratch_);
#ifdef _WIN32
   if (assembled_)
      printf("sm2 shaders: %u taken by Microsoft's validator\n", assembled_);
#endif
   if (failures_)
   {
      printf("sm2 shaders: %u of %u failed\n", failures_, checked_);
      return 1;
   }
   printf("sm2 shaders: %u do what their SPIR-V does (within %g)\n", checked_, worst_);
   return 0;
}
