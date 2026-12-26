/* A deko3d in software, for tests on a machine that is no Switch: the
 * calls dk_renderer.c makes, answered over plain memory, its shaders'
 * machine code run by maxwell_run.h for every vertex and every pixel.
 *
 * It is made to find what a picture alone would not show:
 *   - what is submitted runs late, two flushes after, or when a fence of it
 *     is waited for, out of the memory it was recorded in: command, vertex
 *     or image memory used again too soon breaks the picture;
 *   - a barrier missing between a draw, a copy or a clear and what depends
 *     on it is reported, by what deko3d and the GPU promise;
 *   - so are the uses deko3d's own debug build refuses, those of the calls
 *     here: alignments, sizes, flags, memory out of a block.
 * dk_software_complaints() counts them.
 *
 * Images are linear here, and layouts only as large and as aligned as
 * theirs are at least. C89. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dk_software.h"

#define SW_MAX_VARYINGS 8
#define SW_LAG 2

static unsigned sw_complaints;
static unsigned sw_most_pieces;     /* a command buffer had */
static int sw_list_copied;          /* the list finished last ends with copies not waited for */

static void sw_complain(const char *what, unsigned long a, unsigned long b)
{
   if (sw_complaints++ < 40)
      fprintf(stderr, "[deko3d] %s (0x%lx, 0x%lx)\n", what, a, b);
}

unsigned dk_software_complaints(void) { return sw_complaints; }

static unsigned long sw_waits;
unsigned long dk_software_waits(void) { return sw_waits; }

static int sw_drawing = 1;
void dk_software_draws(int on) { sw_drawing = on; }

/* ---- memory ---- */

struct tag_DkDevice { DkDeviceMaker maker; };
struct tag_DkMemBlock { uint8_t *mem; void *raw; uint32_t size, flags; DkMemBlock next; };

static DkMemBlock sw_blocks;

DkMemBlock dkMemBlockCreate(DkMemBlockMaker const *m)
{
   DkMemBlock b = (DkMemBlock)calloc(1, sizeof(*b));
   if (!m->size || (m->size & (DK_MEMBLOCK_ALIGNMENT - 1)))
      sw_complain("a memory block of a size not a multiple of a page", m->size, 0);
   /* deko3d ends the process where it can't allocate */
   if (!m->storage || ((uintptr_t)m->storage & (DK_MEMBLOCK_ALIGNMENT - 1)))
      sw_complain("a memory block without storage", m->size, 0);
   b->raw   = malloc((size_t)m->size + 0x20000);
   b->mem   = (uint8_t*)(((uintptr_t)b->raw + 0x1ffff) & ~(uintptr_t)0x1ffff);
   b->size  = m->size;
   b->flags = m->flags;
   /* never what it happens to be */
   memset(b->mem, (m->flags & DkMemBlockFlags_ZeroFillInit) ? 0 : 0xa5, m->size);
   b->next = sw_blocks;
   sw_blocks = b;
   return b;
}

void dkMemBlockDestroy(DkMemBlock b)
{
   DkMemBlock *p = &sw_blocks;
   while (*p && *p != b)
      p = &(*p)->next;
   if (*p)
      *p = b->next;
   free(b->raw);
   free(b);
}

void *dkMemBlockGetCpuAddr(DkMemBlock b)
{
   if (!(b->flags & DkMemBlockFlags_CpuAccessMask))
      return NULL;
   return b->mem;
}

DkGpuAddr dkMemBlockGetGpuAddr(DkMemBlock b)
{
   if (b->flags & DkMemBlockFlags_Code)
      return DK_GPU_ADDR_INVALID;
   return (DkGpuAddr)(uintptr_t)b->mem;
}

uint32_t dkMemBlockGetSize(DkMemBlock b) { return b->size; }

DkResult dkMemBlockFlushCpuCache(DkMemBlock b, uint32_t offset, uint32_t size)
{
   if (offset >= b->size || size > b->size - offset)
      sw_complain("memory range out of bounds", offset, size);
   return DkResult_Success;
}

/* the memory at a GPU address, held to its block */
static uint8_t *sw_at(DkGpuAddr a, uint64_t bytes)
{
   DkMemBlock b;
   uint8_t *p = (uint8_t*)(uintptr_t)a;
   for (b = sw_blocks; b; b = b->next)
      if (p >= b->mem && p < b->mem + b->size)
      {
         if (bytes > (uint64_t)(b->mem + b->size - p))
            break;
         return p;
      }
   sw_complain("a GPU address out of every block", (unsigned long)a, (unsigned long)bytes);
   return NULL;
}

/* ---- images ---- */

typedef struct sw_layout
{
   uint32_t magic, w, h, levels, size, align, flags;
   uint8_t  fmt, bpp;
   uint8_t *base;
} sw_layout;

#define SW_MAGIC 0x4c594f54u

static unsigned sw_bpp(DkImageFormat f)
{
   switch (f)
   {
      case DkImageFormat_R8_Unorm: return 1;
      case DkImageFormat_RG8_Unorm: case DkImageFormat_R16_Float: case DkImageFormat_R16_Uint:
      case DkImageFormat_RGBA4_Unorm: case DkImageFormat_BGR565_Unorm: case DkImageFormat_BGR5A1_Unorm:
      case DkImageFormat_A1BGR5_Unorm: return 2;
      case DkImageFormat_RGBA8_Unorm: case DkImageFormat_BGRA8_Unorm: case DkImageFormat_R32_Float:
      case DkImageFormat_R32_Uint: case DkImageFormat_ZF32: return 4;
      default: break;
   }
   sw_complain("an image format there is none of here", f, 0);
   return 4;
}

static uint32_t sw_dim(uint32_t v, unsigned level) { v >>= level; return v ? v : 1; }

static uint32_t sw_level_offset(const sw_layout *l, unsigned level)
{
   uint32_t at = 0;
   unsigned k;
   for (k = 0; k < level; k++)
      at += sw_dim(l->w, k) * sw_dim(l->h, k) * l->bpp;
   return at;
}

void dkImageLayoutInitialize(DkImageLayout *obj, DkImageLayoutMaker const *m)
{
   sw_layout *l = (sw_layout*)obj;
   memset(obj, 0, sizeof(*obj));
   if (m->type != DkImageType_2D || !m->dimensions[0] || !m->dimensions[1] || !m->mipLevels || m->dimensions[0] > 16384
         || m->dimensions[1] > 16384)
      sw_complain("an image layout that is not right", m->dimensions[0], m->dimensions[1]);
   l->magic  = SW_MAGIC;
   l->w      = m->dimensions[0];
   l->h      = m->dimensions[1];
   l->levels = m->mipLevels;
   l->fmt    = (uint8_t)m->format;
   l->bpp    = (uint8_t)sw_bpp(m->format);
   l->flags  = m->flags;
   l->align  = (m->flags & DkImageFlags_HwCompression) || m->format == DkImageFormat_ZF32 ? 0x10000 : 512;
   l->size   = (sw_level_offset(l, l->levels) + l->align - 1) & ~(l->align - 1);
   if ((m->flags & DkImageFlags_UsageRender) && m->format != DkImageFormat_RGBA8_Unorm && m->format != DkImageFormat_R8_Unorm
         && m->format != DkImageFormat_R32_Float && m->format != DkImageFormat_ZF32)
      sw_complain("specified format does not support DkImageFlags_UsageRender", m->format, 0);
   if ((m->flags & DkImageFlags_UsageLoadStore) && m->format != DkImageFormat_R32_Float)
      sw_complain("specified format does not support DkImageFlags_UsageLoadStore", m->format, 0);
}

uint64_t dkImageLayoutGetSize(DkImageLayout const *obj) { return ((const sw_layout*)obj)->size; }
uint32_t dkImageLayoutGetAlignment(DkImageLayout const *obj) { return ((const sw_layout*)obj)->align; }

void dkImageInitialize(DkImage *obj, DkImageLayout const *layout, DkMemBlock b, uint32_t offset)
{
   sw_layout *l = (sw_layout*)obj;
   memcpy(obj, layout, sizeof(*obj));
   if (offset & (l->align - 1))
      sw_complain("an image not aligned as its layout asks", offset, l->align);
   if (!(b->flags & DkMemBlockFlags_Image))
      sw_complain("DkMemBlock must be created with DkMemBlockFlags_Image", 0, 0);
   if (offset > b->size || l->size > b->size - offset)
      sw_complain("an image out of its memory block", offset, l->size);
   l->base = b->mem + offset;
}

DkGpuAddr dkImageGetGpuAddr(DkImage const *obj) { return (DkGpuAddr)(uintptr_t)((const sw_layout*)obj)->base; }

/* a descriptor: 32 bytes */
typedef struct sw_desc
{
   uint8_t *base;
   uint16_t w, h;
   uint8_t  fmt, levels, storage, bpp;
   uint8_t  swizzle[4];
   uint32_t magic;
} sw_desc;

#define SW_DESC_MAGIC 0x44455343u

void dkImageDescriptorInitialize(DkImageDescriptor *obj, DkImageView const *v, bool storage, bool decay)
{
   const sw_layout *l = (const sw_layout*)v->pImage;
   sw_desc *d = (sw_desc*)obj;
   unsigned k;
   (void)decay;
   memset(obj, 0, sizeof(*obj));
   if (l->magic != SW_MAGIC)
      sw_complain("a descriptor of no image", 0, 0);
   if (storage && !(l->flags & DkImageFlags_UsageLoadStore))
      sw_complain("a storage descriptor of an image without DkImageFlags_UsageLoadStore", l->fmt, 0);
   d->base = l->base;
   d->w = (uint16_t)l->w;
   d->h = (uint16_t)l->h;
   d->fmt = l->fmt;
   d->bpp = l->bpp;
   d->levels = (uint8_t)l->levels;
   d->storage = storage;
   d->magic = SW_DESC_MAGIC;
   for (k = 0; k < 4; k++)
      d->swizzle[k] = (uint8_t)v->swizzle[k];
}

typedef struct sw_sampler
{
   uint8_t mag, min, mip, wrap_s, wrap_t, pad[3];
   float   lod_max;
   uint32_t magic;
} sw_sampler;

void dkSamplerDescriptorInitialize(DkSamplerDescriptor *obj, DkSampler const *s)
{
   sw_sampler *d = (sw_sampler*)obj;
   memset(obj, 0, sizeof(*obj));
   d->mag = (uint8_t)s->magFilter;
   d->min = (uint8_t)s->minFilter;
   d->mip = (uint8_t)s->mipFilter;
   d->wrap_s = (uint8_t)s->wrapMode[0];
   d->wrap_t = (uint8_t)s->wrapMode[1];
   d->lod_max = s->lodClampMax;
   d->magic = SW_DESC_MAGIC;
}

/* ---- shaders ---- */

typedef struct sw_shader
{
   uint32_t magic, stage, gprs, scratch, code_size;
   const uint32_t *code;
   uint32_t id;
} sw_shader;

void dkShaderInitialize(DkShader *obj, DkShaderMaker const *m)
{
   sw_shader *s = (sw_shader*)obj;
   const uint32_t *h = (const uint32_t*)m->control;
   memset(obj, 0, sizeof(*obj));
   if (!(m->codeMem->flags & DkMemBlockFlags_Code))
      sw_complain("DkMemBlock must be created with DkMemBlockFlags_Code", 0, 0);
   if (m->codeOffset & (DK_SHADER_CODE_ALIGNMENT - 1))
      sw_complain("shader code not aligned", m->codeOffset, 0);
   if (!h || h[0] != 0x48534b44u || (h[2] & 255u) || (h[3] & 255u))
   {
      sw_complain("invalid DKSH shader", 0, 0);
      return;
   }
   if (m->codeOffset + h[3] > m->codeMem->size - DK_SHADER_CODE_UNUSABLE_SIZE)
      sw_complain("shader code in the last bytes of its block, or past it", m->codeOffset, h[3]);
   s->magic = SW_MAGIC;
   s->stage = h[6];
   s->gprs  = h[8];
   s->scratch   = h[11];
   s->code      = (const uint32_t*)(m->codeMem->mem + m->codeOffset);
   s->code_size = h[3];
}

bool dkShaderIsValid(DkShader const *obj) { return ((const sw_shader*)obj)->magic == SW_MAGIC; }

/* ---- command lists: recorded in the memory they are given ---- */

enum
{
   SW_END = 0, SW_JUMP, SW_BARRIER, SW_SHADERS, SW_UNIFORMS, SW_TEXTURES, SW_IMAGES, SW_IMAGE_SET, SW_SAMPLER_SET,
   SW_TARGETS, SW_RASTER, SW_COLOR, SW_COLOR_WRITE, SW_BLEND, SW_DEPTH, SW_ATTRIBS, SW_VTX_STATE, SW_VTX, SW_IDX,
   SW_VIEWPORT, SW_SCISSOR, SW_BIAS, SW_LINE_WIDTH, SW_BLEND_CONST, SW_RESTART, SW_PUSH, SW_CLEAR_COLOR, SW_CLEAR_DEPTH,
   SW_DRAW, SW_TO_IMAGE, SW_TO_BUFFER, SW_SWIZZLE, SW_REPLAY
};

typedef struct sw_cmd { uint32_t op, bytes; } sw_cmd;

struct tag_DkCmdBuf
{
   DkCmdBufMaker maker;
   uint8_t *at, *end;
   sw_cmd  *first;
   int      begun;
   unsigned pieces;    /* of deko3d's own memory, since the clear */
   int      copied;    /* since a full barrier */
};

DkCmdBuf dkCmdBufCreate(DkCmdBufMaker const *m)
{
   DkCmdBuf c = (DkCmdBuf)calloc(1, sizeof(*c));
   c->maker = *m;
   return c;
}

void dkCmdBufDestroy(DkCmdBuf c) { free(c); }

void dkCmdBufClear(DkCmdBuf c) { c->first = NULL; c->begun = 0; c->pieces = 0; }

void dkCmdBufAddMemory(DkCmdBuf c, DkMemBlock b, uint32_t offset, uint32_t size)
{
   if (offset & (DK_CMDMEM_ALIGNMENT - 1) || offset > b->size || size > b->size - offset)
      sw_complain("command memory out of its block", offset, size);
   if (c->begun)
   {
      /* the rest goes on there */
      sw_cmd *j = (sw_cmd*)c->at;
      uint8_t *to = b->mem + offset;
      j->op = SW_JUMP;
      c->pieces++;
      j->bytes = sizeof(*j) + sizeof(to);
      memcpy(j + 1, &to, sizeof(to));
   }
   c->at  = b->mem + offset;
   c->end = c->at + size;
}

static void *sw_record(DkCmdBuf c, unsigned op, size_t bytes)
{
   sw_cmd *q;
   /* no smaller than deko3d's own: a kilobyte a draw's state is seldom */
   size_t all = (sizeof(*q) + bytes + 7) & ~(size_t)7;
   if (!c->at || c->at + all + 32 > c->end)
   {
      c->maker.cbAddMem(c->maker.userData, c, all + 32);
      if (!c->at || c->at + all + 32 > c->end)
      {
         sw_complain("add-mem callback did not add enough command memory", (unsigned long)all, 0);
         exit(1);
      }
   }
   q = (sw_cmd*)c->at;
   q->op    = op;
   q->bytes = (uint32_t)all;
   if (!c->begun)
   {
      c->first = q;
      c->begun = 1;
   }
   c->at += all;
   ((sw_cmd*)c->at)->op = SW_END;
   return q + 1;
}

DkCmdList dkCmdBufFinishList(DkCmdBuf c)
{
   sw_cmd *f;
   if (!c->begun)
      return 0;
   ((sw_cmd*)c->at)->op = SW_END;
   /* 16 bytes each, and the list's first and last */
   c->pieces += 3;
   if (c->pieces > sw_most_pieces)
      sw_most_pieces = c->pieces;
   if (c->pieces > 62)
      sw_complain("a command buffer past the kilobyte whose memory dkCmdBufClear keeps", c->pieces, 0);
   sw_list_copied = c->copied;
   c->copied = 0;
   f = c->first;
   c->at += 8;
   c->first = NULL;
   c->begun = 0;
   return (DkCmdList)f;
}

#define SW_REC(type, op, name) type *name = (type*)sw_record(c, op, sizeof(type))

typedef struct sw_barrier { uint32_t mode, flags; } sw_barrier;
void dkCmdBufBarrier(DkCmdBuf c, DkBarrier mode, uint32_t flags)
{
   SW_REC(sw_barrier, SW_BARRIER, q);
   if (mode == DkBarrier_Full)
   {
      c->copied  = 0;
      c->pieces += 2;
   }
   else
      sw_waits++;
   q->mode  = mode;
   q->flags = flags;
}

typedef struct sw_shaders { sw_shader s[2]; uint32_t n; } sw_shaders;
void dkCmdBufBindShaders(DkCmdBuf c, uint32_t mask, DkShader const *const shaders[], uint32_t n)
{
   uint32_t k;
   SW_REC(sw_shaders, SW_SHADERS, q);
   if (mask != DkStageFlag_GraphicsMask || n != 2)
      sw_complain("shaders bound a way there is none of here", mask, n);
   q->n = n;
   for (k = 0; k < 2; k++)
   {
      memcpy(&q->s[k], shaders[k], sizeof(q->s[k]));
      if (q->s[k].magic != SW_MAGIC || q->s[k].stage != k)
         sw_complain("a shader that is none, or of another stage", k, q->s[k].stage);
   }
}

typedef struct sw_uniforms { uint32_t stage, id; DkBufExtents b; } sw_uniforms;
void dkCmdBufBindUniformBuffers(DkCmdBuf c, DkStage stage, uint32_t first, DkBufExtents const b[], uint32_t n)
{
   uint32_t k;
   for (k = 0; k < n; k++)
   {
      SW_REC(sw_uniforms, SW_UNIFORMS, q);
      q->stage = stage;
      q->id = first + k;
      q->b  = b[k];
      if ((b[k].addr & (DK_UNIFORM_BUF_ALIGNMENT - 1)) || (b[k].size & 255u) || b[k].size > DK_UNIFORM_BUF_MAX_SIZE
            || first + k >= DK_NUM_UNIFORM_BUFS)
         sw_complain("a uniform buffer not aligned, or of no size there is", (unsigned long)b[k].addr, b[k].size);
   }
}

typedef struct sw_handles { uint32_t first, n; uint32_t h[32]; } sw_handles;
static void sw_bind_handles(DkCmdBuf c, unsigned op, DkStage stage, uint32_t first, DkResHandle const h[], uint32_t n, uint32_t most)
{
   SW_REC(sw_handles, op, q);
   if (stage != DkStage_Fragment || first + n > most)
   {
      sw_complain("textures or images bound where there are none", first, n);
      n = 0;
   }
   q->first = first;
   q->n = n;
   memcpy(q->h, h, n * sizeof(h[0]));
}
void dkCmdBufBindTextures(DkCmdBuf c, DkStage stage, uint32_t first, DkResHandle const h[], uint32_t n)
{
   sw_bind_handles(c, SW_TEXTURES, stage, first, h, n, DK_NUM_TEXTURE_BINDINGS);
}
void dkCmdBufBindImages(DkCmdBuf c, DkStage stage, uint32_t first, DkResHandle const h[], uint32_t n)
{
   sw_bind_handles(c, SW_IMAGES, stage, first, h, n, DK_NUM_IMAGE_BINDINGS);
}

typedef struct sw_set { DkGpuAddr at; uint32_t n; } sw_set;
void dkCmdBufBindImageDescriptorSet(DkCmdBuf c, DkGpuAddr at, uint32_t n)
{
   SW_REC(sw_set, SW_IMAGE_SET, q);
   if (at & (DK_IMAGE_DESCRIPTOR_ALIGNMENT - 1))
      sw_complain("a descriptor set not aligned", (unsigned long)at, 0);
   q->at = at;
   q->n  = n;
}
void dkCmdBufBindSamplerDescriptorSet(DkCmdBuf c, DkGpuAddr at, uint32_t n)
{
   SW_REC(sw_set, SW_SAMPLER_SET, q);
   if (at & (DK_SAMPLER_DESCRIPTOR_ALIGNMENT - 1))
      sw_complain("a descriptor set not aligned", (unsigned long)at, 0);
   q->at = at;
   q->n  = n;
}

typedef struct sw_targets { sw_layout color, depth; uint32_t has_color, has_depth; } sw_targets;
void dkCmdBufBindRenderTargets(DkCmdBuf c, DkImageView const *const colors[], uint32_t n, DkImageView const *depth)
{
   SW_REC(sw_targets, SW_TARGETS, q);
   memset(q, 0, sizeof(*q));
   if (n > 1)
      sw_complain("more colours than there are here", n, 0);
   if (n)
   {
      memcpy(&q->color, colors[0]->pImage, sizeof(q->color));
      q->has_color = 1;
      if (!(q->color.flags & DkImageFlags_UsageRender) || q->color.fmt == DkImageFormat_ZF32)
         sw_complain("a colour target that cannot be one", q->color.fmt, q->color.flags);
   }
   if (depth)
   {
      memcpy(&q->depth, depth->pImage, sizeof(q->depth));
      q->has_depth = 1;
      if (!(q->depth.flags & DkImageFlags_UsageRender) || q->depth.fmt != DkImageFormat_ZF32)
         sw_complain("a depth target that cannot be one", q->depth.fmt, q->depth.flags);
   }
}

#define SW_STATE(fn, type, op) \
   void fn(DkCmdBuf c, type const *s) { SW_REC(type, op, q); *q = *s; }
SW_STATE(dkCmdBufBindRasterizerState, DkRasterizerState, SW_RASTER)
SW_STATE(dkCmdBufBindColorState, DkColorState, SW_COLOR)
SW_STATE(dkCmdBufBindColorWriteState, DkColorWriteState, SW_COLOR_WRITE)
SW_STATE(dkCmdBufBindDepthStencilState, DkDepthStencilState, SW_DEPTH)

void dkCmdBufBindBlendStates(DkCmdBuf c, uint32_t first, DkBlendState const s[], uint32_t n)
{
   SW_REC(DkBlendState, SW_BLEND, q);
   if (first || n != 1)
      sw_complain("blending of a target there is none of here", first, n);
   *q = s[0];
   /* deko3d 0.5.0's fault: the alpha gets the colour's */
   q->dstAlphaBlendFactor = s[0].dstColorBlendFactor;
}
/* Only what puts that right: the alpha's destination factor, target 0 */
void dkCmdBufReplayCmds(DkCmdBuf c, const uint32_t *words, uint32_t n)
{
   SW_REC(uint32_t, SW_REPLAY, q);
   if (n != 2 || words[0] != 0x20010786u)
      sw_complain("commands replayed there are none of here", words[0], n);
   *q = (words[1] & 0x1fu) | ((words[1] & 0xc000u) ? 0x20u : 0u);
}
void dkCmdBufSetViewportSwizzles(DkCmdBuf c, uint32_t first, DkViewportSwizzle const s[], uint32_t n)
{
   SW_REC(uint32_t, SW_SWIZZLE, q);
   if (first || n != 1 || s[0].x != DkSwizzle_PositiveX || s[0].z != DkSwizzle_PositiveZ
         || s[0].w != DkSwizzle_PositiveW)
      sw_complain("a viewport swizzle there is none of here", first, n);
   *q = s[0].y;
}

typedef struct sw_attribs { uint32_t n; DkVtxAttribState a[32]; } sw_attribs;
void dkCmdBufBindVtxAttribState(DkCmdBuf c, DkVtxAttribState const a[], uint32_t n)
{
   SW_REC(sw_attribs, SW_ATTRIBS, q);
   memset(q, 0, sizeof(*q));
   q->n = n;
   memcpy(q->a, a, n * sizeof(a[0]));
}
void dkCmdBufBindVtxBufferState(DkCmdBuf c, DkVtxBufferState const b[], uint32_t n)
{
   SW_REC(DkVtxBufferState, SW_VTX_STATE, q);
   (void)n;
   *q = b[0];
}
void dkCmdBufBindVtxBuffers(DkCmdBuf c, uint32_t first, DkBufExtents const b[], uint32_t n)
{
   SW_REC(DkBufExtents, SW_VTX, q);
   if (first || n != 1)
      sw_complain("a vertex buffer there is none of here", first, n);
   *q = b[0];
}
typedef struct sw_index { uint32_t format; DkGpuAddr at; } sw_index;
void dkCmdBufBindIdxBuffer(DkCmdBuf c, DkIdxFormat f, DkGpuAddr at)
{
   SW_REC(sw_index, SW_IDX, q);
   q->format = f;
   q->at = at;
}
void dkCmdBufSetViewports(DkCmdBuf c, uint32_t first, DkViewport const v[], uint32_t n)
{
   SW_REC(DkViewport, SW_VIEWPORT, q);
   (void)first;
   (void)n;
   *q = v[0];
}
void dkCmdBufSetScissors(DkCmdBuf c, uint32_t first, DkScissor const s[], uint32_t n)
{
   SW_REC(DkScissor, SW_SCISSOR, q);
   (void)first;
   (void)n;
   *q = s[0];
}
typedef struct sw_floats { float f[4]; } sw_floats;
void dkCmdBufSetDepthBias(DkCmdBuf c, float units, float clamp, float factor)
{
   SW_REC(sw_floats, SW_BIAS, q);
   q->f[0] = units;
   q->f[1] = clamp;
   q->f[2] = factor;
}
void dkCmdBufSetLineWidth(DkCmdBuf c, float w) { SW_REC(sw_floats, SW_LINE_WIDTH, q); q->f[0] = w; }
void dkCmdBufSetBlendConst(DkCmdBuf c, float r, float g, float b, float a)
{
   SW_REC(sw_floats, SW_BLEND_CONST, q);
   q->f[0] = r;
   q->f[1] = g;
   q->f[2] = b;
   q->f[3] = a;
}
void dkCmdBufSetPrimitiveRestart(DkCmdBuf c, bool on, uint32_t index)
{
   SW_REC(uint32_t, SW_RESTART, q);
   (void)index;
   *q = on;
}
typedef struct sw_push { DkGpuAddr at; uint32_t offset, size; } sw_push;
void dkCmdBufPushConstants(DkCmdBuf c, DkGpuAddr ubo, uint32_t ubo_size, uint32_t offset, uint32_t size, const void *data)
{
   sw_push *q = (sw_push*)sw_record(c, SW_PUSH, sizeof(*q) + size);
   if ((ubo & 255u) || (ubo_size & 255u) || (offset & 3u) || (size & 3u) || size > 0x7ffc || offset >= ubo_size
         || offset + size > ubo_size)
      sw_complain("constants pushed past their buffer, or not aligned", offset, size);
   q->at = ubo;
   q->offset = offset;
   q->size = size;
   memcpy(q + 1, data, size);
}
typedef struct sw_clear { float f[4]; uint32_t mask; } sw_clear;
void dkCmdBufClearColor(DkCmdBuf c, uint32_t target, uint32_t mask, const void *data)
{
   SW_REC(sw_clear, SW_CLEAR_COLOR, q);
   (void)target;
   q->mask = mask;
   memcpy(q->f, data, sizeof(q->f));
}
void dkCmdBufClearDepthStencil(DkCmdBuf c, bool depth, float z, uint8_t mask, uint8_t value)
{
   SW_REC(sw_clear, SW_CLEAR_DEPTH, q);
   (void)mask;
   (void)value;
   q->mask = depth;
   q->f[0] = z;
}
typedef struct sw_draw { uint32_t prim, n, first; int32_t offset; uint32_t indexed; } sw_draw;
void dkCmdBufDraw(DkCmdBuf c, DkPrimitive prim, uint32_t n, uint32_t instances, uint32_t first, uint32_t base)
{
   SW_REC(sw_draw, SW_DRAW, q);
   (void)instances;
   (void)base;
   q->prim = prim;
   q->n = n;
   q->first = first;
   q->offset = 0;
   q->indexed = 0;
}
void dkCmdBufDrawIndexed(DkCmdBuf c, DkPrimitive prim, uint32_t n, uint32_t instances, uint32_t first, int32_t offset, uint32_t base)
{
   SW_REC(sw_draw, SW_DRAW, q);
   (void)instances;
   (void)base;
   q->prim = prim;
   q->n = n;
   q->first = first;
   q->offset = offset;
   q->indexed = 1;
}
typedef struct sw_copy { sw_layout image; uint32_t level; DkImageRect rect; DkCopyBuf buf; } sw_copy;
static void sw_copy_record(DkCmdBuf c, unsigned op, DkCopyBuf const *buf, DkImageView const *v, DkImageRect const *rect)
{
   SW_REC(sw_copy, op, q);
   memcpy(&q->image, v->pImage, sizeof(q->image));
   q->level = v->mipLevelOffset;
   q->rect  = *rect;
   q->buf   = *buf;
   if (q->level >= q->image.levels)
      sw_complain("mip level out of bounds", q->level, q->image.levels);
   if (!rect->width || !rect->height || rect->depth != 1 || rect->x + rect->width > sw_dim(q->image.w, q->level)
         || rect->y + rect->height > sw_dim(q->image.h, q->level))
      sw_complain("a rectangle out of its image", rect->width, rect->height);
   c->copied = 1;
}
void dkCmdBufCopyBufferToImage(DkCmdBuf c, DkCopyBuf const *src, DkImageView const *v, DkImageRect const *rect, uint32_t flags)
{
   (void)flags;
   sw_copy_record(c, SW_TO_IMAGE, src, v, rect);
}
void dkCmdBufCopyImageToBuffer(DkCmdBuf c, DkImageView const *v, DkImageRect const *rect, DkCopyBuf const *dst, uint32_t flags)
{
   (void)flags;
   sw_copy_record(c, SW_TO_BUFFER, dst, v, rect);
}

/* ---- the GPU ---- */

typedef struct sw_gpu
{
   sw_shaders   sh;
   DkBufExtents ubo[2][16];
   uint32_t     textures[32], images[8];
   sw_set       image_set, sampler_set;
   sw_targets   rt;
   DkRasterizerState raster;
   DkColorState      color;
   DkColorWriteState color_write;
   DkBlendState      blend;
   DkDepthStencilState depth;
   sw_attribs   attribs;
   DkVtxBufferState vtx_state;
   DkBufExtents vtx;
   sw_index     idx;
   DkViewport   vp;
   DkScissor    sc;
   float        bias[4], line_width, blend_const[4];
} sw_gpu;

static sw_gpu gpu;
static DkDevice sw_device;

/* When each image was last drawn into, read by a fragment, written by a
 * copy: counted in draws, copies and clears. And the barriers. */
typedef struct sw_use { const uint8_t *base; uint32_t drawn, read, copied; } sw_use;
#define SW_USES 65536u
static sw_use sw_uses[SW_USES];
static uint32_t sw_now = 1, sw_fragments_at, sw_full_at, sw_image_at;

static sw_use *sw_use_of(const uint8_t *base)
{
   uint32_t k = (uint32_t)(((uintptr_t)base >> 9) * 2654435761u) % SW_USES;
   while (sw_uses[k].base && sw_uses[k].base != base)
      k = (k + 1) % SW_USES;
   sw_uses[k].base = base;
   return &sw_uses[k];
}

#include "maxwell_glue.h"

/* the pixels' and vertices' inputs, by a[] address over 4 */
static float sw_in[4][256];
static float sw_flat[256];
static int   sw_stage;              /* 0 vertex, 1 fragment */
static uint32_t sw_sampled;         /* the texture units read by the draw */

static uint32_t sw_const(unsigned slot, uint32_t offset)
{
   uint32_t v = 0;
   if (slot >= 2 && slot < 18)
   {
      const DkBufExtents *b = &gpu.ubo[sw_stage][slot - 2];
      if (offset + 4 > b->size)
      {
         sw_complain("a uniform read past its buffer", slot - 2, offset);
         return 0;
      }
      memcpy(&v, (const uint8_t*)(uintptr_t)b->addr + offset, 4);
   }
   else
      sw_complain("a constant buffer of deko3d's own read", slot, offset);
   return v;
}

static float sw_attr(unsigned lane, unsigned address, unsigned mode)
{
   if (sw_stage && mode == 2)
      return sw_flat[(address / 4) & 255];
   return sw_in[lane][(address / 4) & 255];
}

static const sw_desc *sw_texture(unsigned unit, const sw_sampler **smp)
{
   static sw_desc none;
   static sw_sampler none_s;
   uint32_t h = gpu.textures[unit & 31];
   const sw_desc *d;
   uint32_t image = h & 0xfffffu, s = h >> 20;
   sw_sampled |= 1u << (unit & 31);
   *smp = &none_s;
   if (image >= gpu.image_set.n || s >= gpu.sampler_set.n)
   {
      sw_complain("a texture handle out of its descriptor set", image, s);
      return &none;
   }
   d = (const sw_desc*)((uintptr_t)gpu.image_set.at + image * sizeof(DkImageDescriptor));
   *smp = (const sw_sampler*)((uintptr_t)gpu.sampler_set.at + s * sizeof(DkSamplerDescriptor));
   if (d->magic != SW_DESC_MAGIC || (*smp)->magic != SW_DESC_MAGIC)
   {
      sw_complain("a texture read whose descriptor is none", unit, h);
      return &none;
   }
   return d;
}

static float sw_half(uint32_t h)
{
   uint32_t s = h >> 15, e = (h >> 10) & 31u, m = h & 1023u;
   float f = e == 31 ? 65536.0f : e ? (float)ldexp(1024.0 + m, (int)e - 25) : (float)ldexp((double)m, -24);
   return s ? -f : f;
}

/* five bits made eight first, as lavapipe does, which this is compared with:
 * over 31, a combiner that multiplies the texel by itself is 2 steps apart */
#define SW_FIVE(v) ((float)((v) << 3 | (v) >> 2) / 255.0f)

/* a texel's four words: floats, or integers */
static void sw_texel(const sw_desc *d, int x, int y, unsigned level, uint32_t *out)
{
   sw_layout l;
   const uint8_t *p;
   float c[4], q[6];
   uint32_t v = 0, w[6];
   unsigned k;
   int is_uint = d->fmt == DkImageFormat_R32_Uint || d->fmt == DkImageFormat_R16_Uint;
   memset(out, 0, 16);
   if (!d->base || level >= d->levels || x < 0 || y < 0 || x >= (int)sw_dim(d->w, level) || y >= (int)sw_dim(d->h, level))
      return;
   l.w = d->w;
   l.h = d->h;
   l.bpp = d->bpp;
   p = d->base + sw_level_offset(&l, level) + ((size_t)y * sw_dim(d->w, level) + (size_t)x) * d->bpp;
   memcpy(&v, p, d->bpp);
   c[1] = c[2] = 0.0f;
   c[3] = 1.0f;
   switch (d->fmt)
   {
      case DkImageFormat_R8_Unorm: c[0] = (float)v / 255.0f; break;
      case DkImageFormat_RG8_Unorm: c[0] = (float)(v & 255u) / 255.0f; c[1] = (float)(v >> 8) / 255.0f; break;
      case DkImageFormat_RGBA8_Unorm: for (k = 0; k < 4; k++) c[k] = (float)((v >> 8 * k) & 255u) / 255.0f; break;
      case DkImageFormat_BGRA8_Unorm:
         c[0] = (float)((v >> 16) & 255u) / 255.0f; c[1] = (float)((v >> 8) & 255u) / 255.0f;
         c[2] = (float)(v & 255u) / 255.0f; c[3] = (float)(v >> 24) / 255.0f;
         break;
      /* from the lowest bits up: red, green, blue, alpha (A4B4G4R4) */
      case DkImageFormat_RGBA4_Unorm: for (k = 0; k < 4; k++) c[k] = (float)((v >> 4 * k) & 15u) / 15.0f; break;
      case DkImageFormat_BGR565_Unorm:
         c[0] = SW_FIVE((v >> 11)); c[1] = (float)(((v >> 5) & 63u) << 2 | ((v >> 5) & 63u) >> 4) / 255.0f; c[2] = SW_FIVE((v & 31u));
         break;
      case DkImageFormat_BGR5A1_Unorm:
         c[0] = SW_FIVE(((v >> 10) & 31u)); c[1] = SW_FIVE(((v >> 5) & 31u)); c[2] = SW_FIVE((v & 31u));
         c[3] = (float)(v >> 15);
         break;
      case DkImageFormat_A1BGR5_Unorm:
         c[0] = SW_FIVE((v >> 11)); c[1] = SW_FIVE(((v >> 6) & 31u)); c[2] = SW_FIVE(((v >> 1) & 31u));
         c[3] = (float)(v & 1u);
         break;
      case DkImageFormat_R16_Float: c[0] = sw_half(v); break;
      case DkImageFormat_ZF32: memcpy(&c[0], &v, 4); c[1] = c[2] = c[0]; break;
      case DkImageFormat_R32_Float: memcpy(&c[0], &v, 4); break;
      default: break;
   }
   q[0] = 0.0f;
   q[1] = 1.0f;
   memcpy(q + 2, c, sizeof(c));
   memcpy(w, q, sizeof(w));
   if (is_uint)
   {
      w[1] = 1;
      w[2] = v;
      w[3] = w[4] = 0;
      w[5] = 1;
   }
   for (k = 0; k < 4; k++)
      out[k] = w[d->swizzle[k] < 6 ? d->swizzle[k] : 0];
}

static int sw_wrap(int x, int n, unsigned mode)
{
   if (mode == DkWrapMode_Repeat)
   {
      x %= n;
      return x < 0 ? x + n : x;
   }
   if (mode == DkWrapMode_MirroredRepeat)
   {
      x %= 2 * n;
      if (x < 0)
         x += 2 * n;
      return x < n ? x : 2 * n - 1 - x;
   }
   return x < 0 ? 0 : x >= n ? n - 1 : x;
}

static void sw_filter(const sw_desc *d, const sw_sampler *s, float u, float v, unsigned level, int linear, float *rgba)
{
   int w = (int)sw_dim(d->w, level), h = (int)sw_dim(d->h, level);
   float t[4][4];
   unsigned k;
   if (!(u > -1.0e6f && u < 1.0e6f))
      u = 0.0f;
   if (!(v > -1.0e6f && v < 1.0e6f))
      v = 0.0f;
   if (!linear)
   {
      sw_texel(d, sw_wrap((int)floor(u * (float)w), w, s->wrap_s), sw_wrap((int)floor(v * (float)h), h, s->wrap_t), level, (uint32_t*)rgba);
      return;
   }
   {
      /* eight bits of fraction, as GPUs have */
      double x = floor((double)u * w * 256.0 - 128.0 + 0.5) / 256.0, y = floor((double)v * h * 256.0 - 128.0 + 0.5) / 256.0;
      int ix = (int)floor(x), iy = (int)floor(y);
      float fx = (float)(x - ix), fy = (float)(y - iy);
      for (k = 0; k < 4; k++)
         sw_texel(d, sw_wrap(ix + (int)(k & 1), w, s->wrap_s), sw_wrap(iy + (int)(k >> 1), h, s->wrap_t), level, (uint32_t*)t[k]);
      for (k = 0; k < 4; k++)
         rgba[k] = (t[0][k] * (1.0f - fx) + t[1][k] * fx) * (1.0f - fy) + (t[2][k] * (1.0f - fx) + t[3][k] * fx) * fy;
   }
}

static void sw_sample(unsigned mask, unsigned unit, float uv[4][2], unsigned mode, const float *lod, float rgba[4][4])
{
   const sw_sampler *s;
   const sw_desc *d = sw_texture(unit, &s);
   float implicit = 0.0f;
   unsigned k;
   if (!d->base)
   {
      memset(rgba, 0, 16 * sizeof(float));
      return;
   }
   if (mode == 0)
   {
      float dudx = (uv[1][0] - uv[0][0]) * d->w, dvdx = (uv[1][1] - uv[0][1]) * d->h;
      float dudy = (uv[2][0] - uv[0][0]) * d->w, dvdy = (uv[2][1] - uv[0][1]) * d->h;
      float x = dudx * dudx + dvdx * dvdx, y = dudy * dudy + dvdy * dvdy;
      implicit = (float)(0.5 * log(x > y ? (x > 1e-20f ? x : 1e-20f) : (y > 1e-20f ? y : 1e-20f)) / log(2.0));
   }
   for (k = 0; k < 4; k++)
      if (mask & (1u << k))
      {
         float l = mode == 0 ? implicit : mode == 3 ? lod[k] : 0.0f;
         int linear;
         if (!(l < s->lod_max))
            l = s->lod_max;
         if (!(l > 0.0f))
            l = 0.0f;
         linear = (l > 0.0f ? s->min : s->mag) == DkFilter_Linear;
         if (l > (float)(d->levels - 1))
            l = (float)(d->levels - 1);
         if (s->mip == DkMipFilter_Linear && l > 0.0f)
         {
            unsigned a = (unsigned)l, b = a + 1 < d->levels ? a + 1 : a, q;
            float f = l - (float)a, far_[4];
            sw_filter(d, s, uv[k][0], uv[k][1], a, linear, rgba[k]);
            sw_filter(d, s, uv[k][0], uv[k][1], b, linear, far_);
            for (q = 0; q < 4; q++)
               rgba[k][q] += (far_[q] - rgba[k][q]) * f;
         }
         else
            sw_filter(d, s, uv[k][0], uv[k][1], (unsigned)(l + 0.5f), linear, rgba[k]);
      }
}

static void sw_fetch(unsigned unit, int x, int y, int level, void *out)
{
   const sw_sampler *s;
   const sw_desc *d = sw_texture(unit, &s);
   uint32_t v[4];
   sw_texel(d, x, y, (unsigned)level, v);
   memcpy(out, v, sizeof(v));
}

static void sw_size(unsigned unit, int level, int32_t *out)
{
   const sw_sampler *s;
   const sw_desc *d = sw_texture(unit, &s);
   out[0] = (int32_t)sw_dim(d->w, (unsigned)level);
   out[1] = (int32_t)sw_dim(d->h, (unsigned)level);
}

static float *sw_storage(unsigned image, int x, int y)
{
   const sw_desc *d = (const sw_desc*)((uintptr_t)gpu.image_set.at
      + (gpu.images[image & 7] & 0xfffffu) * sizeof(DkImageDescriptor));
   if ((gpu.images[image & 7] & 0xfffffu) >= gpu.image_set.n || d->magic != SW_DESC_MAGIC || !d->storage)
   {
      sw_complain("an image used whose descriptor is none", image, gpu.images[image & 7]);
      return NULL;
   }
   if (x < 0 || y < 0 || x >= d->w || y >= d->h)
      return NULL;
   return (float*)(void*)d->base + (size_t)y * d->w + (size_t)x;
}
static float sw_image_load(unsigned image, int x, int y)
{
   const float *p = sw_storage(image, x, y);
   return p ? *p : 0.0f;
}
static unsigned sw_cover;           /* the pixels that are the triangle's */
static void sw_image_store(unsigned lane, unsigned image, int x, int y, const float *rgba)
{
   float *p = sw_storage(image, x, y);
   if (p && (sw_cover & (1u << lane)))
      *p = rgba[0];
}

/* a shader's code, taken apart once */
typedef struct sw_program { const uint32_t *code; mxr_op *ops; unsigned n; } sw_program;
#define SW_PROGRAMS 16384u
static sw_program sw_programs[SW_PROGRAMS];

static const sw_program *sw_program_of(const sw_shader *s)
{
   uint32_t k = (uint32_t)(((uintptr_t)s->code >> 8) * 2654435761u) % SW_PROGRAMS;
   while (sw_programs[k].code && sw_programs[k].code != s->code)
      k = (k + 1) % SW_PROGRAMS;
   if (!sw_programs[k].code)
   {
      mxr_op *ops = (mxr_op*)malloc(MXR_MAX_OPS * sizeof(mxr_op));
      sw_programs[k].code = s->code;
      sw_programs[k].n    = mxr_program(s->code, s->code_size, ops);
      sw_programs[k].ops  = (mxr_op*)realloc(ops, (sw_programs[k].n + 1) * sizeof(mxr_op));
   }
   return &sw_programs[k];
}

typedef struct sw_vertex { float pos[4], clip, a[SW_MAX_VARYINGS * 4]; } sw_vertex;

static void sw_run(const sw_program *p, unsigned mask)
{
   if (mxr_run(p->ops, p->n, mask) < 0)
   {
      fprintf(stderr, "[deko3d] a shader cannot be run: %s\n", mxr_broken_);
      sw_complaints++;
   }
}

static void sw_attribute(const DkVtxAttribState *a, const uint8_t *v, float *out)
{
   unsigned k;
   uint32_t q[4];
   out[0] = out[1] = out[2] = 0.0f;
   out[3] = 1.0f;
   if (a->isFixed)
   {
      out[3] = 0.0f;
      return;
   }
   v += a->offset;
   if (a->size == DkVtxAttribSize_4x8)
   {
      for (k = 0; k < 4; k++)
      {
         unsigned to = a->isBgra && k < 3 ? 2 - k : k;
         if (a->type == DkVtxAttribType_Unorm)
            out[to] = (float)v[k] / 255.0f;
         else if (a->type == DkVtxAttribType_Snorm)
            out[to] = (int8_t)v[k] < -127 ? -1.0f : (float)(int8_t)v[k] / 127.0f;
         else
         {
            q[0] = v[k];
            memcpy(&out[to], &q[0], 4);
         }
      }
      return;
   }
   memcpy(out, v, 4u * (a->size == DkVtxAttribSize_1x32 ? 1u : a->size == DkVtxAttribSize_2x32 ? 2u : a->size == DkVtxAttribSize_3x32 ? 3u : 4u));
}

static void sw_vertex_run(const sw_program *p, uint32_t index, sw_vertex *out)
{
   const uint8_t *v = NULL;
   unsigned k, n;
   if ((uint64_t)(index + 1) * gpu.vtx_state.stride > gpu.vtx.size)
      sw_complain("a vertex past the vertex buffer", index, gpu.vtx.size);
   else
      v = sw_at(gpu.vtx.addr + (uint64_t)index * gpu.vtx_state.stride, gpu.vtx_state.stride);
   memset(sw_in[0], 0, sizeof(sw_in[0]));
   for (k = 0; k < gpu.attribs.n && v; k++)
      sw_attribute(&gpu.attribs.a[k], v, &sw_in[0][0x80 / 4 + 4 * k]);
   sw_stage = 0;
   memset(mxr_lane_[0].out, 0, sizeof(mxr_lane_[0].out));
   mxr_lane_[0].out[0x2c0 / 4] = 1.0f;
   sw_run(p, 1);
   for (n = 0; n < 4; n++)
      out->pos[n] = mxr_lane_[0].out[0x70 / 4 + n];
   out->clip = mxr_lane_[0].out[0x2c0 / 4];
   memcpy(out->a, &mxr_lane_[0].out[0x80 / 4], sizeof(out->a));
}

/* ---- a triangle ---- */

static float sw_round_unorm(float v) { return !(v > 0.0f) ? 0.0f : v > 1.0f ? 255.0f : (float)floor(v * 255.0f + 0.5f); }

static float sw_factor(unsigned f, const float *src, const float *dst, unsigned k)
{
   switch (f)
   {
      case DkBlendFactor_Zero: return 0.0f;
      case DkBlendFactor_One: return 1.0f;
      case DkBlendFactor_SrcAlpha: return src[3];
      case DkBlendFactor_InvSrcAlpha: return 1.0f - src[3];
      case DkBlendFactor_DstAlpha: return dst[3];
      case DkBlendFactor_InvDstAlpha: return 1.0f - dst[3];
      case DkBlendFactor_ConstAlpha: return gpu.blend_const[3];
      case DkBlendFactor_InvConstAlpha: return 1.0f - gpu.blend_const[3];
      default: break;
   }
   sw_complain("a blend factor there is none of here", f, k);
   return 0.0f;
}

static void sw_write_color(unsigned x, unsigned y, const float *c)
{
   const sw_layout *rt = &gpu.rt.color;
   uint8_t *p = rt->base + ((size_t)y * rt->w + x) * rt->bpp;
   float src[4], dst[4], out[4];
   unsigned k;
   for (k = 0; k < 4; k++)
   {
      src[k] = !(c[k] > 0.0f) ? 0.0f : c[k] > 1.0f ? 1.0f : c[k];
      dst[k] = rt->bpp == 4 ? (float)p[k] / 255.0f : k ? (k == 3 ? 1.0f : 0.0f) : (float)p[0] / 255.0f;
      out[k] = src[k];
   }
   if (gpu.color.blendEnableMask & 1u)
      for (k = 0; k < 4; k++)
      {
         unsigned fs = k == 3 ? (unsigned)gpu.blend.srcAlphaBlendFactor : (unsigned)gpu.blend.srcColorBlendFactor;
         unsigned fd = k == 3 ? (unsigned)gpu.blend.dstAlphaBlendFactor : (unsigned)gpu.blend.dstColorBlendFactor;
         out[k] = src[k] * sw_factor(fs, src, dst, k) + dst[k] * sw_factor(fd, src, dst, k);
      }
   for (k = 0; k < rt->bpp; k++)
      if ((gpu.color_write.masks >> k) & 1u)
         p[k] = (uint8_t)sw_round_unorm(out[k]);
}

static int sw_compare(unsigned op, float a, float b)
{
   switch (op)
   {
      case DkCompareOp_Never: return 0;
      case DkCompareOp_Less: return a < b;
      case DkCompareOp_Equal: return a == b;
      case DkCompareOp_Lequal: return a <= b;
      case DkCompareOp_Greater: return a > b;
      case DkCompareOp_NotEqual: return a != b;
      case DkCompareOp_Gequal: return a >= b;
      default: break;
   }
   return 1;
}

typedef struct sw_pixel_state
{
   const sw_program *fs;
   uint32_t varyings;      /* a bit each scalar the header says is read */
   uint32_t linear;        /* and each it says is not over w */
   unsigned colors, depth_out;
   int x0, y0, x1, y1;     /* what can be written */
} sw_pixel_state;

/* the corners in pixels; attributes over w, and 1 / w */
typedef struct sw_corner { double x, y; float z, w, a[SW_MAX_VARYINGS * 4]; } sw_corner;

/* of three corners, what is the same at all of them exact */
#define SW_PLANE(a, b, c) ((float)((double)(a) + l[1] * ((double)(b) - (double)(a)) + l[2] * ((double)(c) - (double)(a))))

static void sw_triangle(const sw_pixel_state *ps, const sw_corner *a, const sw_corner *b, const sw_corner *c, const float *flat, float bias)
{
   double area = (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y);
   double lo, hi;
   int x0, y0, x1, y1, x, y;
   const sw_corner *v[3];
   double ex[3], ey[3], eo[3];
   int incl[3];
   unsigned k, n;
   if (area == 0.0 || !(area == area))
      return;
   v[0] = a;
   v[1] = area > 0.0 ? b : c;
   v[2] = area > 0.0 ? c : b;
   if (area < 0.0)
      area = -area;
   lo = v[0]->x; hi = v[0]->x;
   for (k = 1; k < 3; k++) { if (v[k]->x < lo) lo = v[k]->x; if (v[k]->x > hi) hi = v[k]->x; }
   x0 = lo < ps->x0 ? ps->x0 : (int)floor(lo);
   x1 = hi > ps->x1 ? ps->x1 : (int)ceil(hi);
   lo = v[0]->y; hi = v[0]->y;
   for (k = 1; k < 3; k++) { if (v[k]->y < lo) lo = v[k]->y; if (v[k]->y > hi) hi = v[k]->y; }
   y0 = lo < ps->y0 ? ps->y0 : (int)floor(lo);
   y1 = hi > ps->y1 ? ps->y1 : (int)ceil(hi);
   for (k = 0; k < 3; k++)
   {
      /* the edge opposite corner k, inside where it is above zero; on it,
       * where it is a top or a left one */
      const sw_corner *p = v[(k + 1) % 3], *q = v[(k + 2) % 3];
      ex[k] = -(q->y - p->y);
      ey[k] = q->x - p->x;
      eo[k] = -(ex[k] * p->x + ey[k] * p->y);
      incl[k] = ex[k] > 0.0 || (ex[k] == 0.0 && ey[k] > 0.0);
   }
   memcpy(sw_flat, flat, sizeof(sw_flat));
   for (y = y0 & ~1; y < y1; y += 2)
      for (x = x0 & ~1; x < x1; x += 2)
      {
         unsigned cover = 0;
         float z[4];
         for (k = 0; k < 4; k++)
         {
            double px = x + (int)(k & 1) + 0.5, py = y + (int)(k >> 1) + 0.5, e[3];
            double l[3];
            unsigned in = 1;
            for (n = 0; n < 3; n++)
            {
               e[n] = ex[n] * px + ey[n] * py + eo[n];
               if (e[n] < 0.0 || (e[n] == 0.0 && !incl[n]))
                  in = 0;
               l[n] = e[n] / area;
            }
            if (in && px >= ps->x0 && px < ps->x1 && py >= ps->y0 && py < ps->y1)
               cover |= 1u << k;
            z[k] = SW_PLANE(v[0]->z, v[1]->z, v[2]->z) + bias;
            sw_in[k][0x70 / 4] = (float)px;
            sw_in[k][0x74 / 4] = (float)py;
            sw_in[k][0x78 / 4] = z[k];
            sw_in[k][0x7c / 4] = SW_PLANE(v[0]->w, v[1]->w, v[2]->w);
            /* what IPA then multiplies by w; what is flat it has from sw_flat */
            for (n = 0; n < SW_MAX_VARYINGS * 4; n++)
               if (ps->linear & (1u << n))
                  sw_in[k][0x80 / 4 + n] = SW_PLANE(v[0]->a[n] / v[0]->w, v[1]->a[n] / v[1]->w, v[2]->a[n] / v[2]->w);
               else if (ps->varyings & (1u << n))
                  sw_in[k][0x80 / 4 + n] = SW_PLANE(v[0]->a[n], v[1]->a[n], v[2]->a[n]);
         }
         if (!cover)
            continue;
         sw_stage = 1;
         sw_cover = cover;
         sw_run(ps->fs, 15);
         for (k = 0; k < 4; k++)
         {
            const mxr_lane *q = &mxr_lane_[k];
            unsigned px = (unsigned)x + (k & 1), py = (unsigned)y + (k >> 1);
            float depth = ps->depth_out ? q->r[ps->depth_out].f : z[k];
            if (!(cover & (1u << k)) || q->gone == 1)
               continue;
            if (depth < 0.0f)
               depth = 0.0f;
            if (depth > 1.0f)
               depth = 1.0f;
            if (gpu.rt.has_depth && gpu.depth.depthTestEnable)
            {
               float *d = (float*)(void*)gpu.rt.depth.base + (size_t)py * gpu.rt.depth.w + px;
               if (!sw_compare(gpu.depth.depthCompareOp, depth, *d))
                  continue;
               if (gpu.depth.depthWriteEnable)
                  *d = depth;
            }
            if (gpu.rt.has_color && ps->colors)
               sw_write_color(px, py, &q->r[0].f);
         }
      }
}

static void sw_mix(sw_vertex *o, const sw_vertex *a, const sw_vertex *b, float t)
{
   unsigned k;
   for (k = 0; k < 4; k++)
      o->pos[k] = a->pos[k] + (b->pos[k] - a->pos[k]) * t;
   o->clip = a->clip + (b->clip - a->clip) * t;
   for (k = 0; k < SW_MAX_VARYINGS * 4; k++)
      o->a[k] = a->a[k] + (b->a[k] - a->a[k]) * t;
}

/* how far inside a clip plane: w above nothing, the clip distance, near, far */
static float sw_inside(const sw_vertex *v, unsigned plane)
{
   switch (plane)
   {
      case 0: return v->pos[3] - 1.0e-6f;
      case 1: return v->clip;
      case 2: return v->pos[2];
      default: break;
   }
   return v->pos[3] - v->pos[2];
}

static int sw_turned;               /* the viewport swizzle turns y over */

static void sw_to_corner(const sw_vertex *v, sw_corner *c)
{
   float w = 1.0f / v->pos[3];
   unsigned k;
   double x = (double)v->pos[0] * w * gpu.vp.width * 0.5 + gpu.vp.x + gpu.vp.width * 0.5;
   /* RetroArch's device: upper left origin, y up, so rows go against y */
   double y = (double)v->pos[1] * w * gpu.vp.height * (sw_turned ? 0.5 : -0.5) + gpu.vp.y + gpu.vp.height * 0.5;
   c->x = floor(x * 256.0 + 0.5) / 256.0;
   c->y = floor(y * 256.0 + 0.5) / 256.0;
   c->z = v->pos[2] * w * (gpu.vp.far - gpu.vp.near) + gpu.vp.near;
   c->w = w;
   for (k = 0; k < SW_MAX_VARYINGS * 4; k++)
      c->a[k] = v->a[k] * w;
}

static void sw_polygon(const sw_pixel_state *ps, const sw_vertex *tri, int is_line)
{
   sw_vertex v[2][12];
   sw_corner c[12];
   float flat[256];
   unsigned n = 3, p, k, at = 0;
   double area;
   int front;
   float bias = 0.0f;
   memcpy(v[0], tri, 3 * sizeof(tri[0]));
   memset(flat, 0, sizeof(flat));
   memcpy(&flat[0x80 / 4], tri[gpu.raster.provokingVertex == DkProvokingVertex_Last ? 2 : 0].a, sizeof(tri[0].a));
   for (p = 0; p < 4; p++)
   {
      unsigned m = 0;
      if (p >= 2 && gpu.raster.depthClampEnable)
         break;
      for (k = 0; k < n; k++)
      {
         const sw_vertex *a = &v[at][k], *b = &v[at][(k + 1) % n];
         float da = sw_inside(a, p), db = sw_inside(b, p);
         if (da >= 0.0f)
            v[at ^ 1][m++] = *a;
         if ((da >= 0.0f) != (db >= 0.0f))
            sw_mix(&v[at ^ 1][m++], a, b, da / (da - db));
      }
      n = m;
      at ^= 1;
      if (n < 3)
         return;
   }
   for (k = 0; k < n; k++)
      sw_to_corner(&v[at][k], &c[k]);
   area = 0.0;
   for (k = 0; k < n; k++)
      area += c[k].x * c[(k + 1) % n].y - c[(k + 1) % n].x * c[k].y;
   /* Counter-clockwise as seen with the origin where the device has it: an
    * upper left one, the first row at the top */
   front = area < 0.0;
   if (gpu.raster.frontFace == DkFrontFace_CW)
      front = !front;
   if (!is_line && ((unsigned)gpu.raster.cullMode & (front ? 1u : 2u)))
      return;
   if (gpu.raster.depthBiasEnableMask & DkPolygonFlag_Fill)
   {
      double x1 = c[1].x - c[0].x, y1 = c[1].y - c[0].y, z1 = c[1].z - c[0].z;
      double x2 = c[2].x - c[0].x, y2 = c[2].y - c[0].y, z2 = c[2].z - c[0].z, q = x1 * y2 - x2 * y1;
      double zx = q != 0.0 ? (z1 * y2 - z2 * y1) / q : 0.0, zy = q != 0.0 ? (z2 * x1 - z1 * x2) / q : 0.0, top = 0.0;
      int e = 0;
      for (k = 0; k < n; k++)
         if (fabs(c[k].z) > top)
            top = fabs(c[k].z);
      frexp(top, &e);
      zx = fabs(zx);
      zy = fabs(zy);
      bias = (float)(gpu.bias[2] * (zx > zy ? zx : zy) + gpu.bias[0] * ldexp(1.0, e - 1 - 23));
   }
   for (k = 1; k + 1 < n; k++)
      sw_triangle(ps, &c[0], &c[k], &c[k + 1], flat, bias);
}

static void sw_line(const sw_pixel_state *ps, const sw_vertex *a, const sw_vertex *b)
{
   /* wide along the axis it goes less along */
   sw_vertex q[4], t[3];
   double dx = ((double)b->pos[0] / b->pos[3] - (double)a->pos[0] / a->pos[3]) * gpu.vp.width;
   double dy = ((double)b->pos[1] / b->pos[3] - (double)a->pos[1] / a->pos[3]) * gpu.vp.height;
   int along_x = fabs(dx) >= fabs(dy);
   double by = gpu.line_width / (along_x ? gpu.vp.height : gpu.vp.width);
   unsigned k;
   if (!(a->pos[3] > 0.0f) || !(b->pos[3] > 0.0f))
      return;
   for (k = 0; k < 4; k++)
   {
      q[k] = (k & 1) ? *b : *a;
      q[k].pos[along_x ? 1 : 0] += (float)(((k & 2) ? by : -by) * q[k].pos[3]);
   }
   t[0] = q[0]; t[1] = q[1]; t[2] = q[2];
   sw_polygon(ps, t, 1);
   t[0] = q[2]; t[1] = q[1]; t[2] = q[3];
   sw_polygon(ps, t, 1);
}

static void sw_needs(uint32_t what, uint32_t barrier, const char *why, const uint8_t *base)
{
   if (what && what >= barrier)
      sw_complain(why, (unsigned long)(uintptr_t)base, what);
}

static void sw_do_draw(const sw_draw *d)
{
   const sw_program *vs, *fs;
   const uint32_t *h;
   sw_pixel_state ps;
   sw_vertex *cache, tri[3];
   uint32_t *index, k, lowest = 0xffffffffu, highest = 0;
   const uint16_t *idx = NULL;
   int w = 16384, hgt = 16384;

   if (gpu.sh.n != 2 || (!gpu.rt.has_color && !gpu.rt.has_depth))
   {
      sw_complain("a draw with no shaders or no targets", gpu.sh.n, 0);
      return;
   }
   if (gpu.line_width < 0.01f && d->prim == DkPrimitive_Lines)
      sw_complain("lines of no width", 0, 0);
   vs = sw_program_of(&gpu.sh.s[0]);
   fs = sw_program_of(&gpu.sh.s[1]);
   h  = gpu.sh.s[1].code + 12; /* the fragment shader's header */
   memset(&ps, 0, sizeof(ps));
   ps.fs = fs;
   for (k = 0; k < 8; k++)
      ps.colors += ((h[18] >> 4 * k) & 15u) != 0;
   if (h[19] & 2u)
      ps.depth_out = ps.colors * 4 + 1;
   for (k = 0; k < SW_MAX_VARYINGS * 4; k++)
   {
      uint32_t kind = (h[6 + k / 16] >> (2 * (k % 16))) & 3u;
      if (kind)
         ps.varyings |= 1u << k;
      if (kind == 3)
         ps.linear |= 1u << k;
   }
   if (gpu.rt.has_color) { w = (int)gpu.rt.color.w; hgt = (int)gpu.rt.color.h; }
   if (gpu.rt.has_depth && (int)gpu.rt.depth.w < w) w = (int)gpu.rt.depth.w;
   if (gpu.rt.has_depth && (int)gpu.rt.depth.h < hgt) hgt = (int)gpu.rt.depth.h;
   ps.x0 = (int)gpu.sc.x;
   ps.y0 = (int)gpu.sc.y;
   ps.x1 = (int)(gpu.sc.x + gpu.sc.width);
   ps.y1 = (int)(gpu.sc.y + gpu.sc.height);
   /* the viewport's rectangle, whose corner below zero is at zero */
   {
      double vx0 = floor(gpu.vp.x), vy0 = floor(gpu.vp.y);
      double vx1 = ceil(gpu.vp.x + gpu.vp.width), vy1 = ceil(gpu.vp.y + gpu.vp.height);
      if (vx0 > ps.x0) ps.x0 = (int)vx0;
      if (vy0 > ps.y0) ps.y0 = (int)vy0;
      if (vx1 < ps.x1) ps.x1 = (int)vx1;
      if (vy1 < ps.y1) ps.y1 = (int)vy1;
   }
   if (ps.x1 > w) ps.x1 = w;
   if (ps.y1 > hgt) ps.y1 = hgt;

   index = (uint32_t*)malloc((d->n + 1) * sizeof(uint32_t));
   if (d->indexed)
      idx = (const uint16_t*)(const void*)sw_at(gpu.idx.at + (uint64_t)d->first * 2, (uint64_t)d->n * 2);
   for (k = 0; k < d->n; k++)
   {
      index[k] = d->indexed ? (idx ? idx[k] : 0u) : d->first + k;
      if (index[k] < lowest) lowest = index[k];
      if (index[k] > highest) highest = index[k];
   }
   if (!d->n || highest - lowest > 65536u)
   {
      free(index);
      return;
   }
   cache = (sw_vertex*)malloc((size_t)(highest - lowest + 1) * sizeof(*cache));
   {
      uint8_t *had = (uint8_t*)calloc(highest - lowest + 1, 1);
      for (k = 0; k < d->n; k++)
         if (!had[index[k] - lowest])
         {
            had[index[k] - lowest] = 1;
            sw_vertex_run(vs, index[k], &cache[index[k] - lowest]);
         }
      free(had);
   }
   sw_sampled = 0;
   if (ps.x1 > ps.x0 && ps.y1 > ps.y0)
      switch (d->prim)
      {
         case DkPrimitive_Triangles:
            for (k = 0; k + 2 < d->n; k += 3)
            {
               tri[0] = cache[index[k] - lowest];
               tri[1] = cache[index[k + 1] - lowest];
               tri[2] = cache[index[k + 2] - lowest];
               sw_polygon(&ps, tri, 0);
            }
            break;
         case DkPrimitive_TriangleStrip:
            for (k = 0; k + 2 < d->n; k++)
            {
               tri[0] = cache[index[k] - lowest];
               tri[1] = cache[index[k + 1 + (k & 1)] - lowest];
               tri[2] = cache[index[k + 2 - (k & 1)] - lowest];
               sw_polygon(&ps, tri, 0);
            }
            break;
         case DkPrimitive_Lines:
            for (k = 0; k + 1 < d->n; k += 2)
               sw_line(&ps, &cache[index[k] - lowest], &cache[index[k + 1] - lowest]);
            break;
         default:
            sw_complain("a primitive there is none of here", d->prim, 0);
            break;
      }
   free(cache);
   free(index);

   /* what it depended on, and what will on it */
   {
      const int writes_depth = gpu.rt.has_depth && gpu.depth.depthTestEnable && gpu.depth.depthWriteEnable;
      sw_use *u;
      for (k = 0; k < 32; k++)
         if (sw_sampled & (1u << k))
         {
            const sw_sampler *s;
            const sw_desc *t = sw_texture(k, &s);
            u = sw_use_of(t->base);
            sw_needs(u->drawn, sw_fragments_at < sw_image_at ? sw_fragments_at : sw_image_at,
                  "a texture read that was drawn into, with no barrier since", t->base);
            sw_needs(u->copied, sw_full_at, "a texture read that was copied into, with no full barrier since", t->base);
            u->read = sw_now;
            if ((gpu.rt.has_color && t->base == gpu.rt.color.base) || (writes_depth && t->base == gpu.rt.depth.base))
               sw_complain("a texture read and written by one draw", k, 0);
         }
      if (gpu.rt.has_color)
      {
         u = sw_use_of(gpu.rt.color.base);
         sw_needs(u->read, sw_fragments_at, "drawn into with a draw that reads it not waited for", u->base);
         sw_needs(u->copied, sw_full_at, "drawn into with a copy not waited for", u->base);
         u->drawn = sw_now;
      }
      if (gpu.rt.has_depth && writes_depth)
      {
         u = sw_use_of(gpu.rt.depth.base);
         sw_needs(u->read, sw_fragments_at, "depth written with a draw that reads it not waited for", u->base);
         sw_needs(u->copied, sw_full_at, "depth written with a copy not waited for", u->base);
         u->drawn = sw_now;
      }
   }
   sw_now++;
}

static void sw_do_clear(const sw_clear *q, int depth)
{
   const sw_layout *t = depth ? &gpu.rt.depth : &gpu.rt.color;
   uint32_t x, y, k;
   sw_use *u;
   if (depth ? !gpu.rt.has_depth : !gpu.rt.has_color)
   {
      sw_complain("a clear of no target", (unsigned long)depth, 0);
      return;
   }
   for (y = gpu.sc.y; y < t->h && y < gpu.sc.y + gpu.sc.height; y++)
      for (x = gpu.sc.x; x < t->w && x < gpu.sc.x + gpu.sc.width; x++)
      {
         uint8_t *p = t->base + ((size_t)y * t->w + x) * t->bpp;
         if (depth || t->fmt == DkImageFormat_R32_Float)
            memcpy(p, &q->f[0], 4);
         else
            for (k = 0; k < t->bpp; k++)
               if (q->mask & (1u << k))
                  p[k] = (uint8_t)sw_round_unorm(q->f[k]);
      }
   u = sw_use_of(t->base);
   sw_needs(u->read, sw_fragments_at, "cleared with a draw that reads it not waited for", u->base);
   sw_needs(u->copied, sw_full_at, "cleared with a copy not waited for", u->base);
   u->drawn = sw_now++;
}

static void sw_do_copy(const sw_copy *q, int to_image)
{
   const sw_layout *l = &q->image;
   uint32_t row = q->buf.rowLength ? q->buf.rowLength : q->rect.width * l->bpp, y;
   uint8_t *buf = sw_at(q->buf.addr, (uint64_t)row * (q->rect.height - 1) + q->rect.width * l->bpp);
   sw_use *u = sw_use_of(l->base);
   if (!buf)
      return;
   for (y = 0; y < q->rect.height; y++)
   {
      uint8_t *p = l->base + sw_level_offset(l, q->level)
         + ((size_t)(q->rect.y + y) * sw_dim(l->w, q->level) + q->rect.x) * l->bpp;
      if (to_image)
         memcpy(p, buf + (size_t)y * row, q->rect.width * l->bpp);
      else
         memcpy(buf + (size_t)y * row, p, q->rect.width * l->bpp);
   }
   sw_needs(u->drawn, sw_full_at, "a copy of an image drawn into, with no full barrier since", u->base);
   if (to_image)
   {
      sw_needs(u->read, sw_full_at, "a copy into an image a draw reads, with no full barrier since", u->base);
      u->copied = sw_now;
   }
   sw_now++;
}

static void sw_execute(const sw_cmd *c)
{
   while (c && c->op != SW_END)
   {
      const void *q = c + 1;
      switch (c->op)
      {
         case SW_JUMP:
         {
            const sw_cmd *to;
            memcpy(&to, q, sizeof(to));
            c = to;
            continue;
         }
         case SW_BARRIER:
         {
            const sw_barrier *b = (const sw_barrier*)q;
            sw_now++;
            if (b->mode >= DkBarrier_Fragments)
               sw_fragments_at = sw_now;
            if (b->mode == DkBarrier_Full)
               sw_full_at = sw_now;
            if (b->flags & DkInvalidateFlags_Image)
               sw_image_at = sw_now;
            break;
         }
         case SW_SHADERS: gpu.sh = *(const sw_shaders*)q; break;
         case SW_UNIFORMS:
         {
            const sw_uniforms *b = (const sw_uniforms*)q;
            sw_at(b->b.addr, b->b.size);
            gpu.ubo[b->stage == DkStage_Fragment][b->id & 15] = b->b;
            break;
         }
         case SW_TEXTURES: case SW_IMAGES:
         {
            const sw_handles *b = (const sw_handles*)q;
            memcpy((c->op == SW_TEXTURES ? gpu.textures : gpu.images) + b->first, b->h, b->n * 4);
            break;
         }
         case SW_IMAGE_SET:
            gpu.image_set = *(const sw_set*)q;
            sw_at(gpu.image_set.at, gpu.image_set.n * sizeof(DkImageDescriptor));
            break;
         case SW_SAMPLER_SET:
            gpu.sampler_set = *(const sw_set*)q;
            sw_at(gpu.sampler_set.at, gpu.sampler_set.n * sizeof(DkSamplerDescriptor));
            break;
         case SW_TARGETS: gpu.rt = *(const sw_targets*)q; break;
         case SW_RASTER: gpu.raster = *(const DkRasterizerState*)q; break;
         case SW_COLOR: gpu.color = *(const DkColorState*)q; break;
         case SW_COLOR_WRITE: gpu.color_write = *(const DkColorWriteState*)q; break;
         case SW_BLEND: gpu.blend = *(const DkBlendState*)q; break;
         case SW_DEPTH: gpu.depth = *(const DkDepthStencilState*)q; break;
         case SW_ATTRIBS: gpu.attribs = *(const sw_attribs*)q; break;
         case SW_VTX_STATE: gpu.vtx_state = *(const DkVtxBufferState*)q; break;
         case SW_VTX: gpu.vtx = *(const DkBufExtents*)q; break;
         case SW_IDX: gpu.idx = *(const sw_index*)q; break;
         case SW_VIEWPORT: gpu.vp = *(const DkViewport*)q; break;
         case SW_SWIZZLE: sw_turned = *(const uint32_t*)q == DkSwizzle_NegativeY; break;
         case SW_REPLAY: gpu.blend.dstAlphaBlendFactor = (DkBlendFactor)*(const uint32_t*)q; break;
         case SW_SCISSOR: gpu.sc = *(const DkScissor*)q; break;
         case SW_BIAS: memcpy(gpu.bias, q, sizeof(gpu.bias)); break;
         case SW_LINE_WIDTH: memcpy(&gpu.line_width, q, 4); break;
         case SW_BLEND_CONST: memcpy(gpu.blend_const, q, sizeof(gpu.blend_const)); break;
         case SW_RESTART: break;
         case SW_PUSH:
         {
            const sw_push *p = (const sw_push*)q;
            uint8_t *to = sw_at(p->at + p->offset, p->size);
            if (to)
               memcpy(to, p + 1, p->size);
            break;
         }
         case SW_CLEAR_COLOR: sw_do_clear((const sw_clear*)q, 0); break;
         case SW_CLEAR_DEPTH: sw_do_clear((const sw_clear*)q, 1); break;
         case SW_DRAW: if (sw_drawing) sw_do_draw((const sw_draw*)q); break;
         case SW_TO_IMAGE: sw_do_copy((const sw_copy*)q, 1); break;
         case SW_TO_BUFFER: sw_do_copy((const sw_copy*)q, 0); break;
         default:
            sw_complain("command memory written over before it was run", c->op, 0);
            exit(1);
      }
      c = (const sw_cmd*)(const void*)((const uint8_t*)c + c->bytes);
   }
}

/* ---- the queue ---- */

#define SW_PENDING 4096
struct tag_DkQueue
{
   DkQueueMaker maker;
   DkCmdList lists[SW_PENDING];
   uint32_t  flush_of[SW_PENDING];
   unsigned  first, n;
   uint32_t  flushes;      /* done: the number of the last */
   uint32_t  executed;     /* and of the last run */
};

typedef struct sw_fence { DkQueue queue; uint32_t flush, magic; } sw_fence;

static DkQueue sw_queue;

DkQueue dkQueueCreate(DkQueueMaker const *m)
{
   DkQueue q = (DkQueue)calloc(1, sizeof(*q));
   if (m->perWarpScratchMemorySize & (DK_PER_WARP_SCRATCH_MEM_ALIGNMENT - 1))
      sw_complain("scratch memory of a size not aligned", m->perWarpScratchMemorySize, 0);
   q->maker  = *m;
   sw_device = m->device;
   sw_queue  = q;
   memset(sw_uses, 0, sizeof(sw_uses));
   return q;
}

static void sw_run_to(DkQueue q, uint32_t flush)
{
   while (q->n && q->flush_of[q->first] <= flush)
   {
      sw_execute((const sw_cmd*)q->lists[q->first]);
      q->first = (q->first + 1) % SW_PENDING;
      q->n--;
   }
   if (q->executed < flush)
      q->executed = flush;
}

void dkQueueSubmitCommands(DkQueue q, DkCmdList list)
{
   unsigned at = (q->first + q->n) % SW_PENDING;
   if (!list)
      return;
   if (q->n == SW_PENDING)
   {
      sw_complain("too much submitted at once", q->n, 0);
      exit(1);
   }
   q->lists[at]    = list;
   q->flush_of[at] = q->flushes + 1;
   q->n++;
}

void dkQueueSignalFence(DkQueue q, DkFence *f, bool flush)
{
   sw_fence *s = (sw_fence*)f;
   (void)flush;
   /* the fence is the 3D engine's, which does not wait for the copy engine */
   if (sw_list_copied)
      sw_complain("a fence behind copies with no full barrier between", q->flushes, 0);
   memset(f, 0, sizeof(*f));
   s->queue = q;
   s->flush = q->flushes + 1;
   s->magic = SW_MAGIC;
}

void dkQueueFlush(DkQueue q)
{
   q->flushes++;
   if (q->flushes > SW_LAG)
      sw_run_to(q, q->flushes - SW_LAG);
}

void dkQueueWaitIdle(DkQueue q)
{
   dkQueueFlush(q);
   sw_run_to(q, q->flushes);
}

void dkQueueDestroy(DkQueue q)
{
   if (q->n)
      sw_complain("a queue destroyed with work in it", q->n, 0);
   fprintf(stderr, "[deko3d] at most %u control entries in a command buffer\n", sw_most_pieces);
   if (sw_queue == q)
      sw_queue = NULL;
   free(q);
}

DkResult dkFenceWait(DkFence *f, int64_t timeout)
{
   sw_fence *s = (sw_fence*)f;
   if (s->magic != SW_MAGIC || s->queue != sw_queue || !sw_queue)
      return DkResult_Success;
   if (s->flush <= s->queue->executed)
      return DkResult_Success;
   if (!timeout)
      return DkResult_Timeout;
   if (s->flush > s->queue->flushes)
      sw_complain("a fence waited for whose queue was never flushed", s->flush, s->queue->flushes);
   sw_run_to(s->queue, s->flush);
   return DkResult_Success;
}

/* ---- the device ---- */

DkDevice dkDeviceCreate(DkDeviceMaker const *m)
{
   DkDevice d = (DkDevice)calloc(1, sizeof(*d));
   d->maker = *m;
   return d;
}

void dkDeviceDestroy(DkDevice d)
{
   if (sw_blocks)
      sw_complain("a device destroyed with memory blocks of it", 0, 0);
   free(d);
}

void dk_software_read(const DkImage *image, DkFence *fence, uint8_t *rgba)
{
   const sw_layout *l = (const sw_layout*)image;
   if (fence)
      dkFenceWait(fence, -1);
   memcpy(rgba, l->base, (size_t)l->w * l->h * 4);
}
