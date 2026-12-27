/* mtlsim.c: see mtlsim.h. GNU C, for x86-64. */
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>

#include <objc/message.h>

#include "mtlsim.h"
#include "mtlsim_host.h"

#if !defined(__x86_64__)
#error "mtlsim's objc_msgSend is written for x86-64"
#endif

typedef unsigned long nsuint;
typedef void (*imp_t)(void);

unsigned mtlsim_errors, mtlsim_waits, mtlsim_passes, mtlsim_draws, mtlsim_pipelines, mtlsim_pipelines_elsewhere;

/* Which machine this is (MTLSIM_GPU): "apple", with Apple's formats; "amd",
 * without them; "old", without them and of macOS 10.11, whose device tells
 * less of itself. */
static int gpu_apple(void) { const char *g = getenv("MTLSIM_GPU"); return !g || !strcmp(g, "apple"); }
static int gpu_old(void) { const char *g = getenv("MTLSIM_GPU"); return g && !strcmp(g, "old"); }

/* The core makes pipeline states on a thread of its own: what is shared
 * here - the selectors, the counts, the libraries - is for more than one. */
static pthread_mutex_t shared = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t making = PTHREAD_MUTEX_INITIALIZER;
/* One GPU: command buffers are committed, waited for and run by any thread. */
static pthread_mutex_t gpu = PTHREAD_MUTEX_INITIALIZER;
static pthread_t main_thread;

void mtlsim_error(const char *fmt, ...)
{
   va_list ap;
   if (__sync_fetch_and_add(&mtlsim_errors, 1) >= 24)
      return;
   fputs("mtlsim: ", stderr);
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
   fputc('\n', stderr);
}

/* --- the runtime -------------------------------------------------------- */

#define MAX_SELS 256

struct objc_selector { const char *name; unsigned index; };
static struct objc_selector sels[MAX_SELS];
static unsigned num_sels;

SEL sel_registerName(const char *name)
{
   unsigned i, n = __atomic_load_n(&num_sels, __ATOMIC_ACQUIRE);
   for (i = 0; i < n; i++)
      if (!strcmp(sels[i].name, name))
         return &sels[i];
   pthread_mutex_lock(&shared);
   for (; i < num_sels; i++)
      if (!strcmp(sels[i].name, name))
         break;
   if (i == num_sels)
   {
      if (num_sels == MAX_SELS)
      {
         fprintf(stderr, "mtlsim: too many selectors\n");
         abort();
      }
      sels[i].name  = strdup(name);
      sels[i].index = i;
      __atomic_store_n(&num_sels, i + 1, __ATOMIC_RELEASE);
   }
   pthread_mutex_unlock(&shared);
   return &sels[i];
}

enum
{
   K_CLASS, K_POOL, K_STRING, K_DATA, K_DEVICE, K_QUEUE, K_CMD, K_BLIT, K_RENDER,
   K_BUFFER, K_TEXTURE, K_LIBRARY, K_FUNCTION, K_PSO, K_DSS, K_SAMPLER,
   K_COMPUTE, K_KERNEL,
   K_TEXDESC, K_PSODESC, K_VTXDESC, K_DSDESC, K_SAMPDESC, K_PASSDESC,
   K_PART,        /* an array or an attachment inside a descriptor: its owner's */
   K_COUNT
};
static const char *const kind_name[K_COUNT] =
{
   "class", "autorelease pool", "string", "data", "device", "command queue", "command buffer",
   "blit encoder", "render encoder", "buffer", "texture", "library", "function",
   "pipeline state", "depth state", "sampler state", "compute encoder", "compute pipeline state",
   "texture descriptor",
   "pipeline descriptor", "vertex descriptor", "depth descriptor", "sampler descriptor",
   "pass descriptor", "part of a descriptor"
};

typedef struct sim_class
{
   const char *name;
   imp_t imps[MAX_SELS];
} sim_class_t;

struct objc_object
{
   sim_class_t *isa;
   int kind, refs;         /* refs 0: dead */
   void (*dealloc)(id);
};

static unsigned alive;
unsigned mtlsim_alive(void) { return alive; }

#define NUM_CLASSES 8
static sim_class_t classes[K_COUNT];     /* instances', by kind */
static sim_class_t metas[NUM_CLASSES];   /* the classes' own */
static struct objc_object class_objs[NUM_CLASSES];
static const char *const class_names[NUM_CLASSES] =
{
   "NSAutoreleasePool", "NSString", "MTLTextureDescriptor", "MTLRenderPipelineDescriptor",
   "MTLVertexDescriptor", "MTLDepthStencilDescriptor", "MTLSamplerDescriptor",
   "MTLRenderPassDescriptor"
};
static void sim_setup(void);
static int set_up;

Class objc_getClass(const char *name)
{
   unsigned i;
   sim_setup();
   for (i = 0; i < NUM_CLASSES; i++)
      if (!strcmp(class_names[i], name))
         return &class_objs[i];
   return NULL;
}

static void *nil_imp(void) { return NULL; }

/* what objc_msgSend jumps to */
imp_t mtlsim_lookup(id obj, SEL sel)
{
   imp_t imp;
   if (!obj)
      return (imp_t)nil_imp;
   if (!obj->refs)
   {
      mtlsim_error("%s sent to a %s that was released", sel->name, kind_name[obj->kind]);
      return (imp_t)nil_imp;
   }
   imp = obj->isa->imps[sel->index];
   if (!imp)
   {
      mtlsim_error("a %s does not take %s", obj->isa->name, sel->name);
      return (imp_t)nil_imp;
   }
   return imp;
}

/* The arguments stay where the caller put them, in registers and on the
 * stack, and the method returns to the caller. */
__asm__(
   ".text\n"
   ".globl objc_msgSend\n"
   ".type objc_msgSend,@function\n"
   "objc_msgSend:\n"
   "  pushq %rbp\n"
   "  movq %rsp, %rbp\n"
   "  subq $176, %rsp\n"
   "  movq %rdi, 0(%rsp)\n"
   "  movq %rsi, 8(%rsp)\n"
   "  movq %rdx, 16(%rsp)\n"
   "  movq %rcx, 24(%rsp)\n"
   "  movq %r8, 32(%rsp)\n"
   "  movq %r9, 40(%rsp)\n"
   "  movdqu %xmm0, 48(%rsp)\n"
   "  movdqu %xmm1, 64(%rsp)\n"
   "  movdqu %xmm2, 80(%rsp)\n"
   "  movdqu %xmm3, 96(%rsp)\n"
   "  movdqu %xmm4, 112(%rsp)\n"
   "  movdqu %xmm5, 128(%rsp)\n"
   "  movdqu %xmm6, 144(%rsp)\n"
   "  movdqu %xmm7, 160(%rsp)\n"
   "  call mtlsim_lookup@PLT\n"
   "  movq 0(%rsp), %rdi\n"
   "  movq 8(%rsp), %rsi\n"
   "  movq 16(%rsp), %rdx\n"
   "  movq 24(%rsp), %rcx\n"
   "  movq 32(%rsp), %r8\n"
   "  movq 40(%rsp), %r9\n"
   "  movdqu 48(%rsp), %xmm0\n"
   "  movdqu 64(%rsp), %xmm1\n"
   "  movdqu 80(%rsp), %xmm2\n"
   "  movdqu 96(%rsp), %xmm3\n"
   "  movdqu 112(%rsp), %xmm4\n"
   "  movdqu 128(%rsp), %xmm5\n"
   "  movdqu 144(%rsp), %xmm6\n"
   "  movdqu 160(%rsp), %xmm7\n"
   "  movq %rbp, %rsp\n"
   "  popq %rbp\n"
   "  jmp *%rax\n"
   ".size objc_msgSend, .-objc_msgSend\n");

static void *obj_new(int kind, size_t size, void (*dealloc)(id))
{
   id o = (id)calloc(1, size);
   sim_setup();
   o->isa     = &classes[kind];
   o->kind    = kind;
   o->refs    = 1;
   o->dealloc = dealloc;
   __sync_fetch_and_add(&alive, 1);
   return o;
}

static id m_retain(id o, SEL s)
{
   (void)s;
   if (o->kind != K_CLASS && o->kind != K_PART)
      __sync_fetch_and_add(&o->refs, 1);
   return o;
}

/* The memory of the last so many stays a while, to tell a message to the
 * dead. */
static id graves[4096];
static unsigned num_graves;

static void m_release(id o, SEL s)
{
   unsigned at;
   id old;
   (void)s;
   if (o->kind == K_CLASS || o->kind == K_PART)
      return;
   if (__sync_sub_and_fetch(&o->refs, 1))
      return;
   if (o->dealloc)
      o->dealloc(o);
   __sync_fetch_and_sub(&alive, 1);
   at  = __sync_fetch_and_add(&num_graves, 1) % 4096;
   old = (id)__sync_lock_test_and_set(&graves[at], o);
   free(old);
}

static id keep(void *o) { return o ? m_retain((id)o, NULL) : NULL; }
static void drop(void *o) { if (o) m_release((id)o, NULL); }

static BOOL m_responds(id o, SEL s, SEL which)
{
   (void)s;
   return o->isa->imps[which->index] != NULL;
}

/* the pools */
typedef struct { struct objc_object o; id *held; unsigned n, cap; } sim_pool_t;
static __thread sim_pool_t *pools[16];
static __thread unsigned num_pools;

static id autorelease(void *o)
{
   sim_pool_t *p;
   if (!num_pools)
   {
      mtlsim_error("a %s was handed out with no autorelease pool to hold it", kind_name[((id)o)->kind]);
      return (id)o;
   }
   p = pools[num_pools - 1];
   if (p->n == p->cap)
      p->held = (id *)realloc(p->held, sizeof(id) * (p->cap = p->cap * 2 + 16));
   p->held[p->n++] = (id)o;
   return (id)o;
}

static id pool_new(id cls, SEL s)
{
   sim_pool_t *p = (sim_pool_t *)obj_new(K_POOL, sizeof(*p), NULL);
   (void)cls; (void)s;
   if (num_pools == 16)
      abort();
   pools[num_pools++] = p;
   return &p->o;
}

static void pool_drain(id o, SEL s)
{
   sim_pool_t *p = (sim_pool_t *)o;
   unsigned i;
   if (!num_pools || pools[num_pools - 1] != p)
   {
      mtlsim_error("an autorelease pool drained out of turn");
      return;
   }
   num_pools--;
   for (i = 0; i < p->n; i++)
      drop(p->held[i]);
   free(p->held);
   p->held = NULL;
   m_release(o, s);
}

typedef struct { struct objc_object o; char *text; } sim_string_t;
static void string_dealloc(id o) { free(((sim_string_t *)o)->text); }
static id string_make(const char *text)
{
   sim_string_t *st = (sim_string_t *)obj_new(K_STRING, sizeof(*st), string_dealloc);
   st->text = strdup(text);
   return autorelease(st);
}
static id string_with(id cls, SEL s, const char *text) { (void)cls; (void)s; return string_make(text); }
static const char *string_utf8(id o, SEL s) { (void)s; return ((sim_string_t *)o)->text; }
/* an error is its own description */
static id string_self(id o, SEL s) { (void)s; return o; }

typedef struct { struct objc_object o; unsigned char *bytes; size_t size; } sim_data_t;
static void data_dealloc(id o) { free(((sim_data_t *)o)->bytes); }
id dispatch_data_create(const void *buffer, size_t size, void *queue, void *destructor)
{
   sim_data_t *d = (sim_data_t *)obj_new(K_DATA, sizeof(*d), data_dealloc);
   (void)queue; (void)destructor;
   d->bytes = (unsigned char *)malloc(size);
   memcpy(d->bytes, buffer, size);
   d->size = size;
   return &d->o;
}

/* --- Metal's objects ---------------------------------------------------- */

#define STORAGE_SHARED 0
#define STORAGE_PRIVATE 2
#define STORAGE_MEMORYLESS 3
#define USAGE_READ 1
#define USAGE_WRITE 2
#define USAGE_TARGET 4
#define USAGE_VIEWS 16
#define TYPE_2D 2
#define TYPE_2D_ARRAY 3
#define TYPE_2D_MS 4
#define MAX_LEVELS 15
#define MAX_ATTRS 16
#define MAX_BUFFERS 31
#define MAX_TEXTURES 31
#define MAX_SAMPLERS 16
#define MAX_COLORS 8

/* pixel formats: what mtlsim knows of each */
enum { C_UNORM, C_FLOAT, C_UINT, C_DEPTH };
typedef struct { unsigned format, bytes, cls, apple, blend, filter; const char *name; } sim_format_t;
static const sim_format_t formats[] =
{
   {  10,  1, C_UNORM, 0, 1, 1, "R8Unorm" },
   {  13,  1, C_UINT,  0, 0, 0, "R8Uint" },
   {  23,  2, C_UINT,  0, 0, 0, "R16Uint" },
   {  25,  2, C_FLOAT, 0, 1, 1, "R16Float" },
   {  40,  2, C_UNORM, 1, 1, 1, "B5G6R5Unorm" },
   {  41,  2, C_UNORM, 1, 1, 1, "A1BGR5Unorm" },
   {  42,  2, C_UNORM, 1, 1, 1, "ABGR4Unorm" },
   {  43,  2, C_UNORM, 1, 1, 1, "BGR5A1Unorm" },
   {  53,  4, C_UINT,  0, 0, 0, "R32Uint" },
   {  55,  4, C_FLOAT, 0, 1, 0, "R32Float" },    /* (Apple's do not filter it) */
   {  65,  4, C_FLOAT, 0, 1, 1, "RG16Float" },
   {  70,  4, C_UNORM, 0, 1, 1, "RGBA8Unorm" },
   {  73,  4, C_UINT,  0, 0, 0, "RGBA8Uint" },
   {  80,  4, C_UNORM, 0, 1, 1, "BGRA8Unorm" },
   { 252,  4, C_DEPTH, 0, 0, 0, "Depth32Float" }
};
static const sim_format_t *format_of(unsigned format)
{
   unsigned i;
   for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++)
      if (formats[i].format == format && (!formats[i].apple || gpu_apple()))
         return &formats[i];
   return NULL;
}

typedef struct { nsuint width, height, depth; } mtl_size_t;
typedef struct { nsuint x, y, z; } mtl_origin_t;
typedef struct { nsuint x, y, width, height; } mtl_rect_t;
typedef struct { double red, green, blue, alpha; } mtl_color_t;
typedef struct { double x, y, width, height, znear, zfar; } mtl_viewport_t;

typedef struct { struct objc_object o; unsigned char *bytes; nsuint length; unsigned storage, lent; } sim_buffer_t;
typedef struct sim_texture
{
   struct objc_object o;
   unsigned type, w, h, storage, usage, levels, samples, layers;
   const sim_format_t *f;
   unsigned char *level[MAX_LEVELS];  /* its layers one after another */
   struct sim_texture *of;            /* a view: whose memory it is */
} sim_texture_t;
typedef struct { struct objc_object o; unsigned type, format, w, h, storage, usage, levels, samples, layers; } sim_texdesc_t;
typedef struct { struct objc_object o; const mtlsim_function_t *f; } sim_library_t;
typedef struct { struct objc_object o; const mtlsim_function_t *f; } sim_function_t;
typedef struct { struct objc_object o; unsigned compare, write; } sim_dss_t;
typedef struct { struct objc_object o; unsigned min, mag, mip, wrap[2], aniso; } sim_sampler_t;

typedef struct
{
   struct objc_object o;
   unsigned format, mask, blend, src_rgb, dst_rgb, src_a, dst_a, op_rgb, op_a;
} sim_color_t;
typedef struct { struct objc_object o; unsigned format, offset, buffer; } sim_attr_t;
typedef struct { struct objc_object o; unsigned stride, step; } sim_layout_t;
typedef struct
{
   struct objc_object o;
   struct objc_object attrs, layouts;
   sim_attr_t attr[MAX_ATTRS];
   sim_layout_t layout[MAX_BUFFERS];
} sim_vtxdesc_t;
typedef struct
{
   struct objc_object o;
   struct objc_object colors;
   sim_color_t color[MAX_COLORS];
   sim_function_t *vs, *fs;
   sim_vtxdesc_t *layout;
   unsigned depth_format, samples;
} sim_psodesc_t;
typedef struct
{
   struct objc_object o;
   const mtlsim_function_t *vs, *fs;
   sim_color_t color[MAX_COLORS];
   unsigned depth_format, samples;
   sim_attr_t attr[MAX_ATTRS];
   sim_layout_t layout[MAX_BUFFERS];
   int link[24];           /* a fragment argument's place among the vertex results */
} sim_pso_t;
typedef struct { struct objc_object o; const mtlsim_function_t *f; } sim_kernel_t;
typedef struct
{
   struct objc_object o;
   sim_texture_t *tex, *resolve;
   unsigned load, store, level, slice, is_depth;
   mtl_color_t clear;
   double clear_depth;
} sim_att_t;
typedef struct
{
   struct objc_object o;
   struct objc_object colors;
   sim_att_t color[MAX_COLORS], depth;
} sim_passdesc_t;

typedef struct { sim_buffer_t *b; nsuint off; } sim_bound_t;
typedef struct
{
   sim_bound_t buf[MAX_BUFFERS];
   sim_texture_t *tex[MAX_TEXTURES];
   sim_sampler_t *samp[MAX_SAMPLERS];
} sim_stage_t;

/* what a draw is made with */
typedef struct
{
   sim_pso_t *pso;
   sim_dss_t *dss;
   mtl_viewport_t vp;
   sim_stage_t st[2];               /* vertex, fragment */
   unsigned cull, winding;          /* 0 none, 1 front, 2 back; 0 clockwise */
   mtl_rect_t scissor;
   float constant[4];
   float bias, slope, most_bias;
   unsigned clamp;                  /* depth brought into the range, not cut */
} sim_state_t;

/* what a dispatch is made with */
typedef struct
{
   sim_kernel_t *kernel;
   sim_stage_t st;
   int concurrent;
} sim_dispatch_t;

enum { OP_BEGIN, OP_END, OP_DRAW, OP_BUF_TEX, OP_TEX_TEX, OP_TEX_BUF, OP_BUF_BUF, OP_FILL, OP_DISPATCH, OP_BARRIER };
typedef struct
{
   sim_texture_t *tex, *resolve;
   unsigned load, store, level, slice;
   mtl_color_t clear;
   double clear_depth;
} sim_target_t;
typedef struct { sim_target_t color[MAX_COLORS], depth; unsigned samples, w, h; } sim_pass_t;
typedef struct
{
   int kind;
   sim_state_t *st;                 /* of a draw */
   sim_dispatch_t *dispatch;
   sim_pass_t *pass;                /* of a pass's begin, its end and its draws */
   unsigned prim, indexed;
   nsuint count, first;
   sim_buffer_t *ibuf, *sbuf, *dbuf;
   sim_texture_t *stex, *dtex;
   nsuint ioff, soff, doff, pitch;
   mtl_size_t extent;
   mtl_origin_t from, at;
   unsigned slevel, dlevel, dslice, value;
   mtl_size_t groups, threads;      /* (indirect: the groups are in ibuf) */
} sim_op_t;

struct sim_queue;
typedef struct sim_cmd
{
   struct objc_object o;
   struct sim_queue *queue;
   sim_op_t *ops;
   unsigned num_ops, cap_ops;
   id *held;
   unsigned num_held, cap_held;
   int encoding, status;   /* 0 not committed, 2 committed, 4 completed */
} sim_cmd_t;
typedef struct sim_queue
{
   struct objc_object o;
   sim_cmd_t **pending;
   unsigned num_pending, cap_pending;
} sim_queue_t;
typedef struct
{
   struct objc_object o;
   sim_cmd_t *cmd;
   int ended;
   sim_pass_t *pass;                /* a render encoder's */
   sim_state_t st;
   sim_dispatch_t ds;               /* a compute encoder's */
} sim_encoder_t;

/* --- buffers and textures ---------------------------------------------- */

static void buffer_dealloc(id o)
{
   if (!((sim_buffer_t *)o)->lent)
      free(((sim_buffer_t *)o)->bytes);
   ((sim_buffer_t *)o)->bytes = NULL;
}
static id device_new_buffer(id dev, SEL s, nsuint length, nsuint options)
{
   sim_buffer_t *b;
   (void)dev; (void)s;
   if (!length)
   {
      mtlsim_error("a buffer of no length");
      return NULL;
   }
   b = (sim_buffer_t *)obj_new(K_BUFFER, sizeof(*b), buffer_dealloc);
   b->length  = length;
   b->storage = (unsigned)(options >> 4) & 15;
   b->bytes   = (unsigned char *)malloc(length);
   memset(b->bytes, 0xcd, length);         /* (what nobody wrote shows) */
   return &b->o;
}
/* over the caller's own pages */
static id device_lent_buffer(id dev, SEL s, void *at, nsuint length, nsuint options, void *destructor)
{
   sim_buffer_t *b;
   (void)dev; (void)s;
   if (!at || !length || ((uintptr_t)at | length) & (nsuint)(getpagesize() - 1) || options >> 4 || destructor)
   {
      mtlsim_error("a buffer over %lu bytes at %p: no whole pages, or no shared ones", length, at);
      return NULL;
   }
   b = (sim_buffer_t *)obj_new(K_BUFFER, sizeof(*b), buffer_dealloc);
   b->length  = length;
   b->storage = STORAGE_SHARED;
   b->bytes   = (unsigned char *)at;
   b->lent    = 1;
   return &b->o;
}
static void *buffer_contents(id o, SEL s)
{
   sim_buffer_t *b = (sim_buffer_t *)o;
   (void)s;
   if (b->storage != STORAGE_SHARED)
   {
      mtlsim_error("the contents of a buffer that is the GPU's alone");
      return NULL;
   }
   return b->bytes;
}
static nsuint buffer_length(id o, SEL s) { (void)s; return ((sim_buffer_t *)o)->length; }

static unsigned side_of(unsigned size, unsigned level) { return size >> level ? size >> level : 1; }

static void texture_dealloc(id o)
{
   sim_texture_t *t = (sim_texture_t *)o;
   unsigned i;
   if (t->of)
      drop(t->of);
   else
      for (i = 0; i < MAX_LEVELS; i++)
         free(t->level[i]);
}
static id texdesc_new(id cls, SEL s)
{
   sim_texdesc_t *d = (sim_texdesc_t *)obj_new(K_TEXDESC, sizeof(*d), NULL);
   (void)cls; (void)s;
   d->type    = TYPE_2D;
   d->format  = 70;
   d->storage = 1;         /* managed, as on a Mac */
   d->usage   = USAGE_READ;
   d->levels  = d->samples = d->layers = 1;
   return &d->o;
}
#define SETTER(fn, type, field) \
   static void fn(id o, SEL s, nsuint v) { (void)s; ((type *)o)->field = (unsigned)v; }
SETTER(texdesc_type, sim_texdesc_t, type)
SETTER(texdesc_format, sim_texdesc_t, format)
SETTER(texdesc_width, sim_texdesc_t, w)
SETTER(texdesc_height, sim_texdesc_t, h)
SETTER(texdesc_storage, sim_texdesc_t, storage)
SETTER(texdesc_usage, sim_texdesc_t, usage)
SETTER(texdesc_levels, sim_texdesc_t, levels)
SETTER(texdesc_samples, sim_texdesc_t, samples)
SETTER(texdesc_layers, sim_texdesc_t, layers)

static id device_new_texture(id dev, SEL s, id desc)
{
   sim_texdesc_t *d = (sim_texdesc_t *)desc;
   const sim_format_t *f = d ? format_of(d->format) : NULL;
   sim_texture_t *t;
   unsigned i, most;
   (void)dev; (void)s;
   if (!f)
   {
      mtlsim_error("pixel format %u is not one mtlsim has", d ? d->format : 0);
      return NULL;
   }
   if (!d->w || !d->h || d->w > 16384 || d->h > 16384)
   {
      mtlsim_error("a texture of %ux%u", d->w, d->h);
      return NULL;
   }
   if ((d->type != TYPE_2D && d->type != TYPE_2D_MS && d->type != TYPE_2D_ARRAY) || !d->layers || d->layers > 2048 ||
         (d->type != TYPE_2D_ARRAY && d->layers > 1) || (d->type == TYPE_2D_MS) != (d->samples > 1) ||
         (d->samples != 1 && d->samples != 2 && d->samples != 4))
   {
      mtlsim_error("a texture of type %u with %u samples", d->type, d->samples);
      return NULL;
   }
   if (d->storage != STORAGE_PRIVATE && (d->storage != STORAGE_MEMORYLESS || !gpu_apple() || d->usage != USAGE_TARGET))
      mtlsim_error("a texture that is not the GPU's alone");
   most = d->w > d->h ? d->w : d->h;
   if (!d->levels || d->levels > MAX_LEVELS || (d->levels > 1 && (!(most >> (d->levels - 1)) || d->samples > 1)))
   {
      mtlsim_error("%u levels of a %ux%u texture", d->levels, d->w, d->h);
      return NULL;
   }
   if ((d->samples > 1 || f->cls == C_DEPTH) && !(d->usage & USAGE_TARGET))
      mtlsim_error("a %s texture of %u samples nothing can draw into", f->name, d->samples);
   if (d->usage & ~(unsigned)(USAGE_READ | USAGE_WRITE | USAGE_TARGET | USAGE_VIEWS))
      mtlsim_error("texture usage %u", d->usage);
   t = (sim_texture_t *)obj_new(K_TEXTURE, sizeof(*t), texture_dealloc);
   t->type = d->type; t->w = d->w; t->h = d->h; t->f = f;
   t->storage = d->storage; t->usage = d->usage; t->levels = d->levels; t->samples = d->samples;
   t->layers = d->layers;
   for (i = 0; i < t->levels; i++)
   {
      size_t n = (size_t)side_of(t->w, i) * side_of(t->h, i) * t->samples * f->bytes * t->layers;
      t->level[i] = (unsigned char *)malloc(n);
      if (t->storage != STORAGE_MEMORYLESS)
         memset(t->level[i], 0xa5, n);     /* (nor is a new texture black) */
   }
   return &t->o;
}
static size_t layer_size(const sim_texture_t *t, unsigned level)
{
   return (size_t)side_of(t->w, level) * side_of(t->h, level) * t->samples * t->f->bytes;
}
typedef struct { nsuint location, length; } mtl_range_t;
/* some of a texture's levels and layers, in a format as large as its own */
static id texture_view(id o, SEL s, nsuint format, nsuint type, mtl_range_t levels, mtl_range_t slices)
{
   sim_texture_t *t = (sim_texture_t *)o, *v;
   const sim_format_t *f = format_of((unsigned)format);
   unsigned i;
   (void)s;
   if (!f || f->bytes != t->f->bytes || (f != t->f && !(t->usage & USAGE_VIEWS)) || t->type == TYPE_2D_MS
         || (type != TYPE_2D && type != TYPE_2D_ARRAY) || (type == TYPE_2D && slices.length != 1)
         || !levels.length || levels.location + levels.length > t->levels
         || !slices.length || slices.location + slices.length > t->layers)
   {
      mtlsim_error("a view of a %s texture as format %lu, type %lu", t->f->name, format, type);
      return NULL;
   }
   v = (sim_texture_t *)obj_new(K_TEXTURE, sizeof(*v), texture_dealloc);
   v->type = (unsigned)type; v->f = f; v->storage = t->storage; v->usage = t->usage; v->samples = 1;
   v->w = side_of(t->w, (unsigned)levels.location); v->h = side_of(t->h, (unsigned)levels.location);
   v->levels = (unsigned)levels.length; v->layers = (unsigned)slices.length;
   for (i = 0; i < v->levels; i++)
      v->level[i] = t->level[levels.location + i] + layer_size(t, (unsigned)levels.location + i) * slices.location;
   v->of = (sim_texture_t *)keep(t->of ? t->of : t);
   return &v->o;
}
/* the one memory two textures may have */
static const sim_texture_t *root_of(const sim_texture_t *t) { return t && t->of ? t->of : t; }

static nsuint texture_width(id o, SEL s) { (void)s; return ((sim_texture_t *)o)->w; }
static nsuint texture_height(id o, SEL s) { (void)s; return ((sim_texture_t *)o)->h; }
static nsuint texture_format(id o, SEL s) { (void)s; return ((sim_texture_t *)o)->f->format; }

static float half_float(uint16_t h)
{
   const uint32_t e = (h >> 10) & 31, m = h & 1023;
   float v = e == 31 ? (m ? NAN : INFINITY) : e ? ldexpf((float)(m | 1024), (int)e - 25) : ldexpf((float)m, -24);
   return h & 0x8000 ? -v : v;
}

static float unit(float v) { return v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f; }   /* a NaN is 0 */

/* some bits of a texel, made eight first, as the software driver does that
 * the pictures are compared with */
static float part(unsigned h, unsigned at, unsigned bits)
{
   unsigned v = (h >> at) & ((1u << bits) - 1);
   v = v << (8 - bits) | (bits == 4 ? v : v >> (2 * bits - 8));
   return (float)v * (1.0f / 255.0f);
}

/* A texel as floats, or a uint's bits. */
static void texel_load(unsigned format, const unsigned char *p, void *out)
{
   float *c = (float *)out;
   uint16_t h;
   c[0] = c[1] = c[2] = 0.0f; c[3] = 1.0f;
   memcpy(&h, p, format == 10 || format == 13 ? 1 : 2);
   switch (format)
   {
      case 10: c[0] = p[0] * (1.0f / 255.0f); break;
      case 73:
      {
         uint32_t *u = (uint32_t *)out;
         u[0] = p[0]; u[1] = p[1]; u[2] = p[2]; u[3] = p[3];
         break;
      }
      case 65: c[0] = half_float(h); memcpy(&h, p + 2, 2); c[1] = half_float(h); break;
      case 13:
      case 23:
      case 53:
         memset(out, 0, 16);
         memcpy(out, p, format == 13 ? 1 : format == 23 ? 2 : 4);
         ((uint32_t *)out)[3] = 1;
         break;
      case 25: c[0] = half_float(h); break;
      /* (their names tell the parts from the lowest bits up) */
      case 40: c[0] = part(h, 11, 5); c[1] = part(h, 5, 6);  c[2] = part(h, 0, 5); break;
      case 41: c[0] = part(h, 11, 5); c[1] = part(h, 6, 5);  c[2] = part(h, 1, 5); c[3] = (float)(h & 1); break;
      case 42: c[0] = part(h, 12, 4); c[1] = part(h, 8, 4);  c[2] = part(h, 4, 4); c[3] = part(h, 0, 4); break;
      case 43: c[0] = part(h, 10, 5); c[1] = part(h, 5, 5);  c[2] = part(h, 0, 5); c[3] = (float)(h >> 15); break;
      case 80:
      case 70:
         c[0] = p[format == 80 ? 2 : 0] * (1.0f / 255.0f); c[1] = p[1] * (1.0f / 255.0f);
         c[2] = p[format == 80 ? 0 : 2] * (1.0f / 255.0f); c[3] = p[3] * (1.0f / 255.0f);
         break;
      default: memcpy(c, p, 4); break;
   }
}
/* (into what the renderer draws into) */
static void texel_store(unsigned format, unsigned char *p, const void *in)
{
   const float *c = (const float *)in;
   int i;
   switch (format)
   {
      case 10: p[0] = (unsigned char)(unit(c[0]) * 255.0f + 0.5f); break;
      case 70: for (i = 0; i < 4; i++) p[i] = (unsigned char)(unit(c[i]) * 255.0f + 0.5f); break;
      case 13: p[0] = (unsigned char)(((const uint32_t *)in)[0] > 255 ? 255 : ((const uint32_t *)in)[0]); break;
      case 73:
         for (i = 0; i < 4; i++)
            p[i] = (unsigned char)(((const uint32_t *)in)[i] > 255 ? 255 : ((const uint32_t *)in)[i]);
         break;
      case 53:
      case 252:
      case 55: memcpy(p, in, 4); break;
      default: mtlsim_error("mtlsim draws into no texture of format %u", format); break;
   }
}
static unsigned char *texel_at(const sim_texture_t *t, unsigned level, unsigned x, unsigned y, unsigned sample)
{
   return t->level[level] + (((size_t)y * side_of(t->w, level) + x) * t->samples + sample) * t->f->bytes;
}

int mtlsim_texture_size(id texture, unsigned *w, unsigned *h)
{
   const sim_texture_t *t = (const sim_texture_t *)texture;
   if (!t || t->o.kind != K_TEXTURE || !t->o.refs || t->type != TYPE_2D || !(t->usage & USAGE_READ) ||
         t->levels != 1 || (t->f->format != 70 && t->f->format != 80))
      return 0;
   *w = t->w; *h = t->h;
   return 1;
}
void mtlsim_texture_row(id texture, unsigned y, unsigned w, unsigned char *rgba)
{
   const sim_texture_t *t = (const sim_texture_t *)texture;
   memcpy(rgba, texel_at(t, 0, 0, y, 0), w * 4);
}

/* --- shaders ------------------------------------------------------------ */

/* A library is known by its bytes. One not met before is written to the
 * cache folder (MTLSIM_CACHE) and made this machine's code by air_native.py
 * (MTLSIM_NATIVE says where that is), which takes it apart and checks it. */
#define MAX_KNOWN 4096
static struct { uint64_t hash; size_t size; const mtlsim_function_t *f; } known[MAX_KNOWN];
static unsigned num_known;

static const mtlsim_function_t *library_find(const unsigned char *bytes, size_t size)
{
   const char *folder = getenv("MTLSIM_CACHE") ? getenv("MTLSIM_CACHE") : "mtlsim-cache";
   const char *native = getenv("MTLSIM_NATIVE") ? getenv("MTLSIM_NATIVE") : "tools/metal/air_native.py";
   uint64_t hash = 14695981039346656037ull;
   char lib[1024], so[1024], cmd[4096];
   const mtlsim_function_t *f = NULL;
   void *handle;
   unsigned i;
   size_t n;
   for (n = 0; n < size; n++)
      hash = (hash ^ bytes[n]) * 1099511628211ull;
   for (i = 0; i < num_known; i++)
      if (known[i].hash == hash && known[i].size == size)
         return known[i].f;
   snprintf(so, sizeof(so), "%s/%016llx.so", folder, (unsigned long long)hash);
   if (access(so, R_OK))
   {
      FILE *out;
      mkdir(folder, 0777);
      snprintf(lib, sizeof(lib), "%s/%016llx.%ld.metallib", folder, (unsigned long long)hash, (long)getpid());
      if (!(out = fopen(lib, "wb")))
         return NULL;
      n = fwrite(bytes, 1, size, out);
      if (fclose(out) || n != size)
         return NULL;
      /* (a sanitizer the host runs under is not for the tools) */
      snprintf(cmd, sizeof(cmd), "env -u LD_PRELOAD python3 '%s' '%s' '%s'", native, so, lib);
      if (system(cmd))
      {
         mtlsim_error("a library air_native.py refuses: %s", lib);
         return NULL;
      }
      remove(lib);
   }
   if (!(handle = dlopen(so, RTLD_NOW | RTLD_LOCAL)))
   {
      mtlsim_error("%s", dlerror());
      return NULL;
   }
   f = (const mtlsim_function_t *)dlsym(handle, "mtlsim_functions");
   if (!f || f->lib_hash != hash || f->lib_size != size)
   {
      mtlsim_error("%s is not of this library", so);
      return NULL;
   }
   if (num_known < MAX_KNOWN)
   {
      known[num_known].hash = hash;
      known[num_known].size = size;
      known[num_known++].f  = f;
   }
   return f;
}

static id device_new_library(id dev, SEL s, id data, id *error)
{
   sim_data_t *d = (sim_data_t *)data;
   const mtlsim_function_t *f = NULL;
   sim_library_t *l;
   (void)dev; (void)s;
   if (d && !getenv("MTLSIM_REFUSE"))   /* (a system that takes no library) */
   {
      pthread_mutex_lock(&making);
      f = library_find(d->bytes, d->size);
      pthread_mutex_unlock(&making);
   }
   if (!f)
   {
      mtlsim_error("a library was refused");
      if (error)
         *error = string_make("mtlsim cannot take it");
      return NULL;
   }
   l = (sim_library_t *)obj_new(K_LIBRARY, sizeof(*l), NULL);
   l->f = f;
   return &l->o;
}
static id library_new_function(id o, SEL s, id name)
{
   sim_library_t *l = (sim_library_t *)o;
   sim_function_t *f;
   (void)s;
   if (!name || strcmp(l->f->name, ((sim_string_t *)name)->text))
      return NULL;
   f = (sim_function_t *)obj_new(K_FUNCTION, sizeof(*f), NULL);
   f->f = l->f;
   return &f->o;
}

/* --- descriptors -------------------------------------------------------- */

static void part_init(struct objc_object *o, sim_class_t *cls)
{
   o->isa  = cls;
   o->kind = K_PART;
   o->refs = 1;
}

static sim_class_t cls_color_array, cls_color, cls_attr_array, cls_attr, cls_layout_array, cls_layout;
static sim_class_t cls_pass_array, cls_att;

static void psodesc_dealloc(id o)
{
   sim_psodesc_t *d = (sim_psodesc_t *)o;
   drop(d->vs); drop(d->fs); drop(d->layout);
}
static id psodesc_new(id cls, SEL s)
{
   sim_psodesc_t *d = (sim_psodesc_t *)obj_new(K_PSODESC, sizeof(*d), psodesc_dealloc);
   unsigned i;
   (void)cls; (void)s;
   part_init(&d->colors, &cls_color_array);
   for (i = 0; i < MAX_COLORS; i++)
   {
      part_init(&d->color[i].o, &cls_color);
      d->color[i].mask = 15;
      d->color[i].src_rgb = d->color[i].src_a = 1;
   }
   d->samples = 1;
   return &d->o;
}
#define OWNER(type, member, part) ((type *)((char *)(part) - offsetof(type, member)))
static id psodesc_colors(id o, SEL s) { (void)s; return &((sim_psodesc_t *)o)->colors; }
static id color_array_at(id o, SEL s, nsuint i)
{
   (void)s;
   return i < MAX_COLORS ? &OWNER(sim_psodesc_t, colors, o)->color[i].o : NULL;
}
#define OBJ_SETTER(fn, type, field, ftype) \
   static void fn(id o, SEL s, id v) \
   { ftype **f = &((type *)o)->field; (void)s; keep(v); drop(*f); *f = (ftype *)v; }
OBJ_SETTER(psodesc_vs, sim_psodesc_t, vs, sim_function_t)
OBJ_SETTER(psodesc_fs, sim_psodesc_t, fs, sim_function_t)
OBJ_SETTER(psodesc_layout, sim_psodesc_t, layout, sim_vtxdesc_t)
SETTER(psodesc_depth, sim_psodesc_t, depth_format)
SETTER(psodesc_samples, sim_psodesc_t, samples)
SETTER(color_format, sim_color_t, format)
SETTER(color_mask, sim_color_t, mask)
SETTER(color_src_rgb, sim_color_t, src_rgb)
SETTER(color_dst_rgb, sim_color_t, dst_rgb)
SETTER(color_src_a, sim_color_t, src_a)
SETTER(color_dst_a, sim_color_t, dst_a)
SETTER(color_op_rgb, sim_color_t, op_rgb)
SETTER(color_op_a, sim_color_t, op_a)
static void color_blend(id o, SEL s, BOOL v) { (void)s; ((sim_color_t *)o)->blend = v != 0; }

static id vtxdesc_make(id cls, SEL s)
{
   sim_vtxdesc_t *d = (sim_vtxdesc_t *)obj_new(K_VTXDESC, sizeof(*d), NULL);
   int i;
   (void)cls; (void)s;
   part_init(&d->attrs, &cls_attr_array);
   part_init(&d->layouts, &cls_layout_array);
   for (i = 0; i < MAX_ATTRS; i++)
      part_init(&d->attr[i].o, &cls_attr);
   for (i = 0; i < MAX_BUFFERS; i++)
   {
      part_init(&d->layout[i].o, &cls_layout);
      d->layout[i].step = 1;
   }
   return autorelease(d);
}
static id vtxdesc_attrs(id o, SEL s) { (void)s; return &((sim_vtxdesc_t *)o)->attrs; }
static id vtxdesc_layouts(id o, SEL s) { (void)s; return &((sim_vtxdesc_t *)o)->layouts; }
static id attr_array_at(id o, SEL s, nsuint i)
{
   (void)s;
   return i < MAX_ATTRS ? &OWNER(sim_vtxdesc_t, attrs, o)->attr[i].o : NULL;
}
static id layout_array_at(id o, SEL s, nsuint i)
{
   (void)s;
   return i < MAX_BUFFERS ? &OWNER(sim_vtxdesc_t, layouts, o)->layout[i].o : NULL;
}
SETTER(attr_format, sim_attr_t, format)
SETTER(attr_offset, sim_attr_t, offset)
SETTER(attr_buffer, sim_attr_t, buffer)
SETTER(layout_stride, sim_layout_t, stride)
SETTER(layout_step, sim_layout_t, step)

static id dsdesc_new(id cls, SEL s)
{
   sim_dss_t *d = (sim_dss_t *)obj_new(K_DSDESC, sizeof(*d), NULL);
   (void)cls; (void)s;
   d->compare = 7;
   return &d->o;
}
SETTER(dsdesc_compare, sim_dss_t, compare)
static void dsdesc_write(id o, SEL s, BOOL v) { (void)s; ((sim_dss_t *)o)->write = v != 0; }
static id device_new_dss(id dev, SEL s, id desc)
{
   sim_dss_t *d = (sim_dss_t *)obj_new(K_DSS, sizeof(*d), NULL);
   (void)dev; (void)s;
   d->compare = ((sim_dss_t *)desc)->compare;
   d->write   = ((sim_dss_t *)desc)->write;
   return &d->o;
}

static id sampdesc_new(id cls, SEL s)
{
   sim_sampler_t *d = (sim_sampler_t *)obj_new(K_SAMPDESC, sizeof(*d), NULL);
   (void)cls; (void)s;
   d->aniso = 1;
   return &d->o;
}
SETTER(sampdesc_min, sim_sampler_t, min)
SETTER(sampdesc_mag, sim_sampler_t, mag)
SETTER(sampdesc_mip, sim_sampler_t, mip)
SETTER(sampdesc_s, sim_sampler_t, wrap[0])
SETTER(sampdesc_t, sim_sampler_t, wrap[1])
SETTER(sampdesc_aniso, sim_sampler_t, aniso)
static id device_new_sampler(id dev, SEL s, id desc)
{
   sim_sampler_t *d = (sim_sampler_t *)obj_new(K_SAMPLER, sizeof(*d), NULL);
   const struct objc_object o = d->o;
   (void)dev; (void)s;
   *d   = *(const sim_sampler_t *)desc;
   d->o = o;
   if (d->min > 1 || d->mag > 1 || d->mip > 2 || d->aniso < 1 || d->aniso > 16 ||
         (d->wrap[0] && (d->wrap[0] < 2 || d->wrap[0] > 4)) || (d->wrap[1] && (d->wrap[1] < 2 || d->wrap[1] > 4)))
      mtlsim_error("a sampler of filters %u %u %u, wraps %u %u, anisotropy %u", d->min, d->mag, d->mip,
            d->wrap[0], d->wrap[1], d->aniso);
   return &d->o;
}

static void passdesc_dealloc(id o)
{
   sim_passdesc_t *d = (sim_passdesc_t *)o;
   unsigned i;
   for (i = 0; i < MAX_COLORS; i++)
   {
      drop(d->color[i].tex); drop(d->color[i].resolve);
   }
   drop(d->depth.tex); drop(d->depth.resolve);
}
static id passdesc_make(id cls, SEL s)
{
   sim_passdesc_t *d = (sim_passdesc_t *)obj_new(K_PASSDESC, sizeof(*d), passdesc_dealloc);
   unsigned i;
   (void)cls; (void)s;
   part_init(&d->colors, &cls_pass_array);
   for (i = 0; i < MAX_COLORS; i++)
   {
      part_init(&d->color[i].o, &cls_att);
      d->color[i].store = 1;
   }
   part_init(&d->depth.o, &cls_att);
   d->depth.is_depth = 1;
   d->depth.load = 2;
   d->depth.clear_depth = 1.0;
   return autorelease(d);
}
static id passdesc_colors(id o, SEL s) { (void)s; return &((sim_passdesc_t *)o)->colors; }
static id passdesc_depth(id o, SEL s) { (void)s; return &((sim_passdesc_t *)o)->depth.o; }
static id pass_array_at(id o, SEL s, nsuint i)
{
   (void)s;
   return i < MAX_COLORS ? &OWNER(sim_passdesc_t, colors, o)->color[i].o : NULL;
}
OBJ_SETTER(att_texture, sim_att_t, tex, sim_texture_t)
OBJ_SETTER(att_resolve, sim_att_t, resolve, sim_texture_t)
SETTER(att_load, sim_att_t, load)
SETTER(att_store, sim_att_t, store)
SETTER(att_level, sim_att_t, level)
SETTER(att_slice, sim_att_t, slice)
static void att_clear(id o, SEL s, mtl_color_t c) { (void)s; ((sim_att_t *)o)->clear = c; }
static void att_clear_depth(id o, SEL s, double d) { (void)s; ((sim_att_t *)o)->clear_depth = d; }

/* --- pipeline states ---------------------------------------------------- */

/* a vertex format: how many, of how many bytes, and as what a shader has it */
static int attr_format_of(unsigned format, unsigned *bytes, unsigned *uint)
{
   *uint = 0;
   *bytes = 4;
   switch (format)
   {
      case 3:  *uint = 1; return 4;   /* UChar4 */
      case 9:                         /* UChar4Normalized */
      case 12:                        /* Char4Normalized */
      case 42: return 4;              /* UChar4Normalized_BGRA */
      case 28: return 1;              /* Float to Float4 */
      case 29: *bytes = 8;  return 2;
      case 30: *bytes = 12; return 3;
      case 31: *bytes = 16; return 4;
      case 32:                        /* Int */
      case 36: *uint = 1; return 1;   /* UInt */
      default: break;
   }
   return 0;
}

static id device_new_pso(id dev, SEL s, id desc, id *error)
{
   sim_psodesc_t *d = (sim_psodesc_t *)desc;
   sim_pso_t *p;
   const mtlsim_function_t *vs = d->vs ? d->vs->f : NULL, *fs = d->fs ? d->fs->f : NULL;
   char why[256];
   unsigned i, j, bytes, uint;
   int link[24];
   (void)dev; (void)s;
   why[0] = 0;
   memset(link, 0, sizeof(link));
   if (!vs || vs->stage != 0 || !fs || fs->stage != 1)
      snprintf(why, sizeof(why), "a pipeline state needs a vertex and a fragment function");
   else if (d->depth_format && d->depth_format != 252)
      snprintf(why, sizeof(why), "depth format %u cannot be drawn into", d->depth_format);
   for (i = 0; !why[0] && i < MAX_COLORS; i++)
   {
      const sim_format_t *f = format_of(d->color[i].format);
      if (!d->color[i].format)
         continue;
      if (!f || f->cls == C_DEPTH)
         snprintf(why, sizeof(why), "colour format %u cannot be drawn into", d->color[i].format);
      else if (d->color[i].blend && !f->blend)
         snprintf(why, sizeof(why), "a %s target cannot be blended", f->name);
      for (j = 0; !why[0] && d->color[i].mask && j < fs->num_outs; j++)
         if (fs->outs[j].kind == MTLSIM_TARGET && fs->outs[j].index == (int)i && fs->outs[j].uint != (f->cls == C_UINT))
            snprintf(why, sizeof(why), "%s writes another type than a %s target has", fs->name, f->name);
   }
   for (j = 0; !why[0] && j < fs->num_args; j++)
      if (fs->args[j].kind == MTLSIM_COLOR && (!gpu_apple() || fs->args[j].index >= MAX_COLORS
            || !d->color[fs->args[j].index].format || d->samples != 1))
         snprintf(why, sizeof(why), "%s reads colour %d: not of this GPU, or the pipeline state has none there", fs->name,
               fs->args[j].index);
   for (j = 0; !why[0] && getenv("MTLSIM_NO_FETCH") && j < fs->num_args; j++)
      if (fs->args[j].kind == MTLSIM_COLOR)
      {
         /* (a system that does not take such a function, which is no fault) */
         if (error)
            *error = string_make("not on this system");
         return NULL;
      }
   for (j = 0; !why[0] && j < fs->num_outs; j++)
      if (fs->outs[j].kind == MTLSIM_DEPTH && !d->depth_format)
         snprintf(why, sizeof(why), "a fragment function that gives a depth, and nothing to put it in");
   if (!why[0] && d->samples != 1 && d->samples != 2 && d->samples != 4)
      snprintf(why, sizeof(why), "%u samples", d->samples);
   for (i = 0; !why[0] && i < vs->num_args; i++)
   {
      const mtlsim_arg_t *a = &vs->args[i];
      if (a->kind != MTLSIM_VERTEX_INPUT)
         continue;
      if (!d->layout || a->index >= MAX_ATTRS || !attr_format_of(d->layout->attr[a->index].format, &bytes, &uint))
         snprintf(why, sizeof(why), "%s reads attribute %d, which the vertex descriptor does not have",
               vs->name, a->index);
      else if ((int)uint != a->uint)
         snprintf(why, sizeof(why), "%s: attribute %d is of another type", vs->name, a->index);
      else if (d->layout->attr[a->index].buffer >= MAX_BUFFERS
            || d->layout->layout[d->layout->attr[a->index].buffer].stride < d->layout->attr[a->index].offset + bytes
            || (d->layout->layout[d->layout->attr[a->index].buffer].stride & 3) || (d->layout->attr[a->index].offset & 3))
         snprintf(why, sizeof(why), "%s: attribute %d does not lie in its buffer's stride", vs->name, a->index);
   }
   for (i = 0; !why[0] && i < fs->num_args; i++)
   {
      const mtlsim_arg_t *a = &fs->args[i];
      link[i] = -1;
      if (a->kind != MTLSIM_VARYING)
         continue;
      for (j = 0; j < vs->num_outs; j++)
         if (vs->outs[j].kind == MTLSIM_VARYING && !strcmp(vs->outs[j].name, a->name)
               && vs->outs[j].comps == a->comps && vs->outs[j].uint == a->uint)
            link[i] = (int)j;
      if (link[i] < 0)
         snprintf(why, sizeof(why), "%s reads %s, which %s does not write", fs->name, a->name, vs->name);
   }
   if (why[0])
   {
      mtlsim_error("%s", why);
      if (error)
         *error = string_make(why);
      return NULL;
   }
   p = (sim_pso_t *)obj_new(K_PSO, sizeof(*p), NULL);
   __sync_fetch_and_add(&mtlsim_pipelines, 1);
   if (!pthread_equal(pthread_self(), main_thread))
      __sync_fetch_and_add(&mtlsim_pipelines_elsewhere, 1);
   p->vs = vs;
   p->fs = fs;
   memcpy(p->color, d->color, sizeof(p->color));
   p->depth_format = d->depth_format;
   p->samples = d->samples;
   memcpy(p->link, link, sizeof(link));
   if (d->layout)
   {
      memcpy(p->attr, d->layout->attr, sizeof(p->attr));
      memcpy(p->layout, d->layout->layout, sizeof(p->layout));
   }
   return &p->o;
}

static id device_new_kernel(id dev, SEL s, id function, id *error)
{
   sim_function_t *f = (sim_function_t *)function;
   sim_kernel_t *k;
   (void)dev; (void)s;
   if (!f || f->f->stage != 2)
   {
      mtlsim_error("a compute pipeline state of what is no kernel");
      if (error)
         *error = string_make("no kernel");
      return NULL;
   }
   k = (sim_kernel_t *)obj_new(K_KERNEL, sizeof(*k), NULL);
   k->f = f->f;
   __sync_fetch_and_add(&mtlsim_pipelines, 1);
   if (!pthread_equal(pthread_self(), main_thread))
      __sync_fetch_and_add(&mtlsim_pipelines_elsewhere, 1);
   return &k->o;
}
#define MAX_THREADS 512
static nsuint kernel_most(id o, SEL s) { (void)o; (void)s; return MAX_THREADS; }

/* --- command buffers ---------------------------------------------------- */

static void cmd_hold(sim_cmd_t *c, void *o)
{
   if (!o)
      return;
   if (c->num_held == c->cap_held)
      c->held = (id *)realloc(c->held, sizeof(id) * (c->cap_held = c->cap_held * 2 + 64));
   c->held[c->num_held++] = keep(o);
}

static sim_op_t *cmd_op(sim_cmd_t *c, int kind)
{
   sim_op_t *op;
   if (c->num_ops == c->cap_ops)
      c->ops = (sim_op_t *)realloc(c->ops, sizeof(sim_op_t) * (c->cap_ops = c->cap_ops * 2 + 64));
   op = &c->ops[c->num_ops++];
   memset(op, 0, sizeof(*op));
   op->kind = kind;
   return op;
}

static void cmd_done(sim_cmd_t *c)
{
   unsigned i;
   for (i = 0; i < c->num_ops; i++)
   {
      free(c->ops[i].st);
      free(c->ops[i].dispatch);
      if (c->ops[i].kind == OP_END)
         free(c->ops[i].pass);
   }
   for (i = 0; i < c->num_held; i++)
      drop(c->held[i]);
   free(c->held); free(c->ops);
   c->held = NULL; c->ops = NULL;
   c->num_held = c->num_ops = c->cap_held = c->cap_ops = 0;
}
static void cmd_dealloc(id o)
{
   sim_cmd_t *c = (sim_cmd_t *)o;
   cmd_done(c);
}

static id queue_command_buffer(id o, SEL s)
{
   sim_cmd_t *c = (sim_cmd_t *)obj_new(K_CMD, sizeof(*c), cmd_dealloc);
   (void)s;
   c->queue = (sim_queue_t *)o;
   return autorelease(c);
}
static id device_new_queue(id dev, SEL s)
{
   (void)dev; (void)s;
   return (id)obj_new(K_QUEUE, sizeof(sim_queue_t), NULL);
}

static sim_cmd_t *enc_begin(id cmd, const char *what)
{
   sim_cmd_t *c = (sim_cmd_t *)cmd;
   if (c->status)
      mtlsim_error("%s on a command buffer that was committed", what);
   if (c->encoding)
      mtlsim_error("%s while another encoder of the command buffer is open", what);
   c->encoding = 1;
   return c;
}
static int enc_open(sim_encoder_t *e, const char *what)
{
   if (e->ended)
      mtlsim_error("%s on an encoder that has ended", what);
   return !e->ended;
}
static void enc_end(id o, SEL s)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   (void)s;
   if (enc_open(e, "endEncoding"))
   {
      e->cmd->encoding = 0;
      if (o->kind == K_COMPUTE)
         cmd_op(e->cmd, OP_BARRIER);
      if (e->pass)
      {
         cmd_op(e->cmd, OP_END)->pass = e->pass;
      }
   }
   e->ended = 1;
}
static void enc_dealloc(id o)
{
   if (!((sim_encoder_t *)o)->ended)
      mtlsim_error("an encoder let go of before endEncoding");
}

static id cmd_blit(id cmd, SEL s)
{
   sim_encoder_t *e = (sim_encoder_t *)obj_new(K_BLIT, sizeof(*e), enc_dealloc);
   (void)s;
   e->cmd = enc_begin(cmd, "blitCommandEncoder");
   return autorelease(e);
}

/* buffer to buffer, and one byte over and over: whole words, as on a Mac */
static void blit_buf_buf(id o, SEL s, id src, nsuint soff, id dst, nsuint doff, nsuint size)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_buffer_t *a = (sim_buffer_t *)src, *b = (sim_buffer_t *)dst;
   sim_op_t *op;
   (void)s;
   if (!enc_open(e, "a copy"))
      return;
   if (!a || !b || !size || ((soff | doff | size) & 3) || soff + size > a->length || doff + size > b->length
         || (a == b && soff < doff + size && doff < soff + size))
   {
      mtlsim_error("a copy of %lu bytes from %lu to %lu: outside its buffers, no whole words, or over itself", size, soff, doff);
      return;
   }
   op = cmd_op(e->cmd, OP_BUF_BUF);
   op->sbuf = a; op->dbuf = b; op->soff = soff; op->doff = doff; op->count = size;
   cmd_hold(e->cmd, a); cmd_hold(e->cmd, b);
}
static void blit_fill(id o, SEL s, id dst, mtl_range_t range, unsigned char value)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_buffer_t *b = (sim_buffer_t *)dst;
   sim_op_t *op;
   (void)s;
   if (!enc_open(e, "a fill"))
      return;
   if (!b || !range.length || ((range.location | range.length) & 3) || range.location + range.length > b->length)
   {
      mtlsim_error("a fill of %lu bytes at %lu: outside its buffer, or no whole words", range.length, range.location);
      return;
   }
   op = cmd_op(e->cmd, OP_FILL);
   op->dbuf = b; op->doff = range.location; op->count = range.length; op->value = value;
   cmd_hold(e->cmd, b);
}

static int inside(const sim_texture_t *t, nsuint level, mtl_origin_t at, mtl_size_t size)
{
   return level < t->levels && size.width && size.height && size.depth == 1 && !at.z &&
      at.x + size.width <= side_of(t->w, (unsigned)level) && at.y + size.height <= side_of(t->h, (unsigned)level);
}

static void blit_buf_tex(id o, SEL s, id src, nsuint soff, nsuint pitch, nsuint image,
      mtl_size_t size, id dst, nsuint slice, nsuint level, mtl_origin_t at)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_buffer_t *b = (sim_buffer_t *)src;
   sim_texture_t *t = (sim_texture_t *)dst;
   sim_op_t *op;
   (void)s;
   if (!enc_open(e, "a copy"))
      return;
   if (!b || !t || slice >= t->layers || t->samples > 1 || !inside(t, level, at, size))
   {
      mtlsim_error("a copy to a texture outside it: %lux%lu at %lu,%lu of level %lu", size.width,
            size.height, at.x, at.y, level);
      return;
   }
   if (pitch < size.width * t->f->bytes || pitch % t->f->bytes || image < pitch * size.height
         || soff + pitch * (size.height - 1) + size.width * t->f->bytes > b->length)
   {
      mtlsim_error("a copy to a texture from outside its buffer, or at a pitch that does not fit");
      return;
   }
   op = cmd_op(e->cmd, OP_BUF_TEX);
   op->sbuf = b; op->dtex = t; op->soff = soff; op->pitch = pitch;
   op->dlevel = (unsigned)level; op->at = at; op->extent = size; op->dslice = (unsigned)slice;
   cmd_hold(e->cmd, b); cmd_hold(e->cmd, t);
}

static void blit_tex_tex(id o, SEL s, id src, nsuint sslice, nsuint slevel, mtl_origin_t from,
      mtl_size_t size, id dst, nsuint dslice, nsuint dlevel, mtl_origin_t at)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_texture_t *a = (sim_texture_t *)src, *b = (sim_texture_t *)dst;
   sim_op_t *op;
   (void)s;
   if (!enc_open(e, "a copy"))
      return;
   if (!a || !b || a->f != b->f || a->samples != b->samples)
   {
      mtlsim_error("a copy between textures of different formats or samples, or of none");
      return;
   }
   if (sslice || dslice || !inside(a, slevel, from, size) || !inside(b, dlevel, at, size))
   {
      mtlsim_error("a copy between textures outside them: %lux%lu, %lu,%lu of %ux%u to %lu,%lu of %ux%u",
            size.width, size.height, from.x, from.y, a->w, a->h, at.x, at.y, b->w, b->h);
      return;
   }
   if (a->samples > 1 && (size.width != a->w || size.height != a->h || a->w != b->w || a->h != b->h))
   {
      mtlsim_error("a copy of part of a multisampled texture");
      return;
   }
   if (a == b)
   {
      mtlsim_error("a copy from a texture to itself");
      return;
   }
   op = cmd_op(e->cmd, OP_TEX_TEX);
   op->stex = a; op->dtex = b; op->slevel = (unsigned)slevel; op->dlevel = (unsigned)dlevel;
   op->from = from; op->at = at; op->extent = size;
   cmd_hold(e->cmd, a); cmd_hold(e->cmd, b);
}


static void blit_tex_buf(id o, SEL s, id src, nsuint slice, nsuint level, mtl_origin_t from,
      mtl_size_t size, id dst, nsuint doff, nsuint pitch, nsuint image)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_texture_t *t = (sim_texture_t *)src;
   sim_buffer_t *b = (sim_buffer_t *)dst;
   sim_op_t *op;
   (void)s;
   if (!enc_open(e, "a copy"))
      return;
   if (!t || !b || slice || t->samples > 1 || !inside(t, level, from, size) ||
         pitch < size.width * t->f->bytes || pitch % t->f->bytes || image < pitch * size.height ||
         doff + pitch * (size.height - 1) + size.width * t->f->bytes > b->length)
   {
      mtlsim_error("a copy from a texture outside it or its buffer");
      return;
   }
   op = cmd_op(e->cmd, OP_TEX_BUF);
   op->stex = t; op->dbuf = b; op->doff = doff; op->pitch = pitch; op->slevel = (unsigned)level;
   op->from = from; op->extent = size;
   cmd_hold(e->cmd, t); cmd_hold(e->cmd, b);
}

/* --- the render encoder ------------------------------------------------- */

static void target_take(sim_target_t *t, const sim_att_t *a, sim_pass_t *p, sim_cmd_t *c)
{
   const sim_texture_t *x = a->tex;
   if (!x)
      return;
   if (!(x->usage & USAGE_TARGET) || (x->f->cls == C_DEPTH) != (a->is_depth != 0))
      mtlsim_error("a pass into a %s texture that was not made for that", x->f->name);
   if (a->slice >= x->layers)
   {
      mtlsim_error("a pass into layer %u of %u", a->slice, x->layers);
      return;
   }
   if (a->level >= x->levels)
   {
      mtlsim_error("a pass into level %u of %u", a->level, x->levels);
      return;
   }
   if (p->samples && p->samples != x->samples)
      mtlsim_error("a pass into textures of different samples");
   if (p->samples && x->storage != STORAGE_MEMORYLESS && (p->w != side_of(x->w, a->level) || p->h != side_of(x->h, a->level)))
      mtlsim_error("a pass into textures of different sizes");
   if (x->storage == STORAGE_MEMORYLESS && (a->load == 1 || a->store))
      mtlsim_error("a pass that loads or stores what has no memory");
   /* (what is drawn into is as large as the smallest) */
   if (!p->samples || side_of(x->w, a->level) < p->w)
      p->w = side_of(x->w, a->level);
   if (!p->samples || side_of(x->h, a->level) < p->h)
      p->h = side_of(x->h, a->level);
   p->samples = x->samples;
   if (a->load > 2 || a->store > 1 || a->resolve)
      mtlsim_error("a load or store action this renderer has no use for");
   t->tex = a->tex; t->load = a->load; t->store = a->store; t->level = a->level; t->slice = a->slice;
   t->clear = a->clear; t->clear_depth = a->clear_depth;
   cmd_hold(c, a->tex);
}

static id cmd_render(id cmd, SEL s, id desc)
{
   sim_passdesc_t *d = (sim_passdesc_t *)desc;
   sim_encoder_t *e = (sim_encoder_t *)obj_new(K_RENDER, sizeof(*e), enc_dealloc);
   unsigned i;
   (void)s;
   e->cmd  = enc_begin(cmd, "renderCommandEncoderWithDescriptor:");
   e->pass = (sim_pass_t *)calloc(1, sizeof(*e->pass));
   for (i = 0; i < MAX_COLORS; i++)
      target_take(&e->pass->color[i], &d->color[i], e->pass, e->cmd);
   target_take(&e->pass->depth, &d->depth, e->pass, e->cmd);
   if (!e->pass->samples)
      mtlsim_error("a pass with no attachment");
   e->st.vp.width  = e->pass->w;
   e->st.vp.height = e->pass->h;
   e->st.vp.zfar   = 1.0;
   e->st.scissor.width  = e->pass->w;
   e->st.scissor.height = e->pass->h;
   cmd_op(e->cmd, OP_BEGIN)->pass = e->pass;
   return autorelease(e);
}


static void render_pso(id o, SEL s, id v)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_pso_t *p = (sim_pso_t *)v;
   unsigned i;
   (void)s;
   if (!enc_open(e, "setRenderPipelineState:"))
      return;
   if (!p)
   {
      mtlsim_error("no pipeline state");
      return;
   }
   for (i = 0; i < MAX_COLORS; i++)
      if (p->color[i].format != (e->pass->color[i].tex ? e->pass->color[i].tex->f->format : 0))
      {
         mtlsim_error("a pipeline state for colour format %u in a pass into %u", p->color[i].format,
               e->pass->color[i].tex ? e->pass->color[i].tex->f->format : 0);
         return;
      }
   if (p->depth_format != (e->pass->depth.tex ? 252u : 0u) || p->samples != e->pass->samples)
      mtlsim_error("a pipeline state for depth format %u and %u samples in a pass with %u, %u", p->depth_format,
            p->samples, e->pass->depth.tex ? 252 : 0, e->pass->samples);
   else
      e->st.pso = p;
}
static void render_dss(id o, SEL s, id v) { (void)s; ((sim_encoder_t *)o)->st.dss = (sim_dss_t *)v; }
static void render_viewport(id o, SEL s, mtl_viewport_t vp)
{
   (void)s;
   if (vp.znear < 0.0 || vp.znear > 1.0 || vp.zfar < 0.0 || vp.zfar > 1.0)
      mtlsim_error("a viewport's depth outside 0 to 1");
   ((sim_encoder_t *)o)->st.vp = vp;
}
static void render_scissor(id o, SEL s, mtl_rect_t r)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   (void)s;
   if (!r.width || !r.height || r.x + r.width > e->pass->w || r.y + r.height > e->pass->h)
   {
      mtlsim_error("a scissor rectangle of no size, or outside what is drawn into: %lux%lu at %lu,%lu of %ux%u",
            r.width, r.height, r.x, r.y, e->pass->w, e->pass->h);
      return;
   }
   e->st.scissor = r;
}
static void render_cull(id o, SEL s, nsuint v) { (void)s; if (v > 2) mtlsim_error("a cull mode there is not"); ((sim_encoder_t *)o)->st.cull = (unsigned)v; }
static void render_winding(id o, SEL s, nsuint v) { (void)s; ((sim_encoder_t *)o)->st.winding = v != 0; }
static void render_constant(id o, SEL s, float r, float g, float b, float a)
{
   float *c = ((sim_encoder_t *)o)->st.constant;
   (void)s;
   c[0] = r; c[1] = g; c[2] = b; c[3] = a;
}

static void render_bias(id o, SEL s, float bias, float slope, float most)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   (void)s;
   e->st.bias = bias; e->st.slope = slope; e->st.most_bias = most;
}
static void render_clip(id o, SEL s, nsuint v)
{
   (void)s;
   if (v > 1)
      mtlsim_error("a depth clip mode there is not");
   ((sim_encoder_t *)o)->st.clamp = (unsigned)v;
}

static void bind_buffer(id o, unsigned stage, id b, nsuint off, nsuint i)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   if (i >= MAX_BUFFERS || !b || off >= ((sim_buffer_t *)b)->length)
   {
      mtlsim_error("setBuffer: nothing, or past its end, or index %lu", i);
      return;
   }
   e->st.st[stage].buf[i].b   = (sim_buffer_t *)b;
   e->st.st[stage].buf[i].off = off;
}
static void bind_offset(id o, unsigned stage, nsuint off, nsuint i)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   if (i >= MAX_BUFFERS || !e->st.st[stage].buf[i].b || off >= e->st.st[stage].buf[i].b->length)
      mtlsim_error("setBufferOffset: with no buffer there, or past its end");
   else
      e->st.st[stage].buf[i].off = off;
}
static void bind_texture(id o, unsigned stage, id t, nsuint i)
{
   if (i >= MAX_TEXTURES)
      mtlsim_error("texture index %lu", i);
   else
      ((sim_encoder_t *)o)->st.st[stage].tex[i] = (sim_texture_t *)t;
}
static void bind_sampler(id o, unsigned stage, id t, nsuint i)
{
   if (i >= MAX_SAMPLERS)
      mtlsim_error("sampler index %lu", i);
   else
      ((sim_encoder_t *)o)->st.st[stage].samp[i] = (sim_sampler_t *)t;
}
#define BINDERS(name, stage) \
   static void name##_buf(id o, SEL s, id b, nsuint off, nsuint i) { (void)s; bind_buffer(o, stage, b, off, i); } \
   static void name##_off(id o, SEL s, nsuint off, nsuint i) { (void)s; bind_offset(o, stage, off, i); } \
   static void name##_tex(id o, SEL s, id t, nsuint i) { (void)s; bind_texture(o, stage, t, i); } \
   static void name##_samp(id o, SEL s, id t, nsuint i) { (void)s; bind_sampler(o, stage, t, i); }
BINDERS(vertex, 0)
BINDERS(fragment, 1)

/* a few bytes, copied: a buffer of the encoder's own */
static sim_buffer_t *bytes_buffer(sim_encoder_t *e, const void *bytes, nsuint length)
{
   sim_buffer_t *b;
   if (!bytes || !length || length > 4096)
   {
      mtlsim_error("setBytes: %lu of them", length);
      return NULL;
   }
   b = (sim_buffer_t *)obj_new(K_BUFFER, sizeof(*b), buffer_dealloc);
   b->length = length;
   b->bytes  = (unsigned char *)malloc(length);
   memcpy(b->bytes, bytes, length);
   cmd_hold(e->cmd, b);
   drop(b);
   return b;
}
static void vertex_bytes(id o, SEL s, const void *p, nsuint length, nsuint i)
{
   (void)s;
   bind_buffer(o, 0, (id)bytes_buffer((sim_encoder_t *)o, p, length), 0, i);
}
static void fragment_bytes(id o, SEL s, const void *p, nsuint length, nsuint i)
{
   (void)s;
   bind_buffer(o, 1, (id)bytes_buffer((sim_encoder_t *)o, p, length), 0, i);
}

/* what a function reads and writes is there, and of the kind it says */
static int pass_has(const sim_pass_t *pass, const sim_texture_t *t)
{
   unsigned i;
   for (i = 0; pass && i < MAX_COLORS; i++)
      if (root_of(pass->color[i].tex) == root_of(t))
         return 1;
   return 0;
}
static int bound_ok(const mtlsim_function_t *f, const sim_stage_t *b, const sim_pass_t *pass)
{
   unsigned i;
   for (i = 0; i < f->num_args; i++)
   {
      const mtlsim_arg_t *a = &f->args[i];
      if (a->kind == MTLSIM_BUFFER)
      {
         if (!b->buf[a->index].b || (b->buf[a->index].off & 255))
         {
            mtlsim_error("%s reads buffer %d: none is set, or at an offset that is no multiple of 256", f->name, a->index);
            return 0;
         }
      }
      else if (a->kind == MTLSIM_WORDS)
      {
         if (!b->buf[a->index].b || (b->buf[a->index].off & 3))
         {
            mtlsim_error("%s reads buffer %d: none is set, or at no whole word", f->name, a->index);
            return 0;
         }
      }
      else if (a->kind == MTLSIM_TEXTURE)
      {
         const sim_texture_t *t = b->tex[a->index];
         const char *what = !t ? "none is set"
            : !(t->usage & (a->comps == 3 ? USAGE_WRITE : USAGE_READ)) ? "it was not made for that"
            : t->type != (a->comps == 1 ? TYPE_2D_MS : a->comps == 2 ? TYPE_2D_ARRAY : TYPE_2D) ? "it is of another shape"
            : (t->f->cls == C_UINT) != a->uint ? "it is of another type"
            : pass_has(pass, t) ? "it is what the pass draws into"
            : pass && pass->depth.tex == t ? "it is the pass's depth" : NULL;
         if (what)
         {
            mtlsim_error("%s, texture %d: %s", f->name, a->index, what);
            return 0;
         }
      }
      else if (a->kind == MTLSIM_SAMPLER)
      {
         const sim_texture_t *t = b->tex[a->index];
         const sim_sampler_t *sm = b->samp[a->index];
         if (!sm)
         {
            mtlsim_error("%s reads sampler %d: none is set", f->name, a->index);
            return 0;
         }
         if (t && (sm->min || sm->mag || sm->mip == 2) && !t->f->filter)
         {
            mtlsim_error("%s: a %s texture cannot be filtered", f->name, t->f->name);
            return 0;
         }
      }
   }
   return 1;
}

static void hold_stage(sim_cmd_t *c, const sim_stage_t *b)
{
   unsigned i;
   for (i = 0; i < MAX_BUFFERS; i++)
      cmd_hold(c, b->buf[i].b);
   for (i = 0; i < MAX_TEXTURES; i++)
      cmd_hold(c, b->tex[i]);
   for (i = 0; i < MAX_SAMPLERS; i++)
      cmd_hold(c, b->samp[i]);
}

static sim_op_t *draw_record(sim_encoder_t *e, nsuint prim, nsuint count)
{
   sim_op_t *op;
   const sim_pso_t *p = e->st.pso;
   unsigned i;
   if (!enc_open(e, "a draw"))
      return NULL;
   if (!p)
   {
      mtlsim_error("a draw with no pipeline state");
      return NULL;
   }
   if (e->pass->depth.tex && !e->st.dss)
   {
      mtlsim_error("a draw into a pass with depth and no depth state set");
      return NULL;
   }
   if ((prim != 1 && prim != 3 && prim != 4) || !count)
   {
      mtlsim_error("a draw of %lu vertices as primitive %lu", count, prim);
      return NULL;
   }
   for (i = 0; i < p->vs->num_args; i++)
      if (p->vs->args[i].kind == MTLSIM_VERTEX_INPUT && !e->st.st[0].buf[p->attr[p->vs->args[i].index].buffer].b)
      {
         mtlsim_error("%s reads attribute %d: its buffer is not set", p->vs->name, p->vs->args[i].index);
         return NULL;
      }
   if (!bound_ok(p->vs, &e->st.st[0], e->pass) || !bound_ok(p->fs, &e->st.st[1], e->pass))
      return NULL;
   op = cmd_op(e->cmd, OP_DRAW);
   op->st = (sim_state_t *)malloc(sizeof(*op->st));
   *op->st = e->st;
   op->pass = e->pass;
   op->prim = (unsigned)prim;
   op->count = count;
   cmd_hold(e->cmd, e->st.pso); cmd_hold(e->cmd, e->st.dss);
   hold_stage(e->cmd, &e->st.st[0]); hold_stage(e->cmd, &e->st.st[1]);
   return op;
}
static void render_draw_indexed(id o, SEL s, nsuint prim, nsuint count, nsuint type, id ib, nsuint ioff)
{
   sim_buffer_t *b = (sim_buffer_t *)ib;
   sim_op_t *op;
   (void)s;
   if (type != 0 || !b || (ioff & 1) || ioff + count * 2 > b->length)
   {
      mtlsim_error("a draw of %lu indices from %lu: outside the index buffer, or not of 16 bits", count, ioff);
      return;
   }
   if (!(op = draw_record((sim_encoder_t *)o, prim, count)))
      return;
   op->indexed = 1; op->ibuf = b; op->ioff = ioff;
   cmd_hold(((sim_encoder_t *)o)->cmd, b);
}
static void render_draw(id o, SEL s, nsuint prim, nsuint first, nsuint count)
{
   sim_op_t *op = draw_record((sim_encoder_t *)o, prim, count);
   (void)s;
   if (op)
      op->first = first;
}

/* --- the compute encoder ------------------------------------------------ */

static id compute_encoder(id cmd, int concurrent)
{
   sim_encoder_t *e = (sim_encoder_t *)obj_new(K_COMPUTE, sizeof(*e), enc_dealloc);
   e->cmd = enc_begin(cmd, "computeCommandEncoder");
   e->ds.concurrent = concurrent;
   return autorelease(e);
}
static id cmd_compute(id cmd, SEL s) { (void)s; return compute_encoder(cmd, 0); }
static id cmd_compute_type(id cmd, SEL s, nsuint type)
{
   (void)s;
   if (type > 1)
      mtlsim_error("a dispatch type there is not");
   return compute_encoder(cmd, type == 1);
}
static void compute_state(id o, SEL s, id v)
{
   (void)s;
   if (!v)
      mtlsim_error("no compute pipeline state");
   ((sim_encoder_t *)o)->ds.kernel = (sim_kernel_t *)v;
}
static void compute_buf(id o, SEL s, id b, nsuint off, nsuint i)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   (void)s;
   if (i >= MAX_BUFFERS || !b || off >= ((sim_buffer_t *)b)->length)
   {
      mtlsim_error("setBuffer: nothing, or past its end, or index %lu", i);
      return;
   }
   e->ds.st.buf[i].b   = (sim_buffer_t *)b;
   e->ds.st.buf[i].off = off;
}
static void compute_off(id o, SEL s, nsuint off, nsuint i)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   (void)s;
   if (i >= MAX_BUFFERS || !e->ds.st.buf[i].b || off >= e->ds.st.buf[i].b->length)
      mtlsim_error("setBufferOffset: with no buffer there, or past its end");
   else
      e->ds.st.buf[i].off = off;
}
static void compute_bytes(id o, SEL s, const void *p, nsuint length, nsuint i)
{
   compute_buf(o, s, (id)bytes_buffer((sim_encoder_t *)o, p, length), 0, i);
}
static void compute_tex(id o, SEL s, id t, nsuint i)
{
   (void)s;
   if (i >= MAX_TEXTURES)
      mtlsim_error("texture index %lu", i);
   else
      ((sim_encoder_t *)o)->ds.st.tex[i] = (sim_texture_t *)t;
}
static void compute_samp(id o, SEL s, id t, nsuint i)
{
   (void)s;
   if (i >= MAX_SAMPLERS)
      mtlsim_error("sampler index %lu", i);
   else
      ((sim_encoder_t *)o)->ds.st.samp[i] = (sim_sampler_t *)t;
}
static void compute_barrier(id o, SEL s, nsuint scope)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   (void)s;
   if (!scope || scope > 7)
      mtlsim_error("a barrier of scope %lu", scope);
   if (enc_open(e, "a barrier"))
      cmd_op(e->cmd, OP_BARRIER);
}
static sim_op_t *dispatch_record(sim_encoder_t *e, mtl_size_t threads)
{
   const nsuint n = threads.width * threads.height * threads.depth;
   sim_op_t *op;
   if (!enc_open(e, "a dispatch"))
      return NULL;
   if (!e->ds.kernel || !n || n > MAX_THREADS)
   {
      mtlsim_error("a dispatch with no pipeline state, or of %lu threads a group", n);
      return NULL;
   }
   if (!bound_ok(e->ds.kernel->f, &e->ds.st, NULL))
      return NULL;
   op = cmd_op(e->cmd, OP_DISPATCH);
   op->dispatch = (sim_dispatch_t *)malloc(sizeof(*op->dispatch));
   *op->dispatch = e->ds;
   op->threads = threads;
   cmd_hold(e->cmd, e->ds.kernel);
   hold_stage(e->cmd, &e->ds.st);
   return op;
}
static void compute_dispatch(id o, SEL s, mtl_size_t groups, mtl_size_t threads)
{
   sim_op_t *op;
   (void)s;
   if (!groups.width || !groups.height || !groups.depth)
   {
      mtlsim_error("a dispatch of no groups");
      return;
   }
   if ((op = dispatch_record((sim_encoder_t *)o, threads)))
      op->groups = groups;
}
static void compute_indirect(id o, SEL s, id buffer, nsuint off, mtl_size_t threads)
{
   sim_buffer_t *b = (sim_buffer_t *)buffer;
   sim_op_t *op;
   (void)s;
   if (!b || (off & 3) || off + 12 > b->length)
   {
      mtlsim_error("an indirect dispatch from outside its buffer");
      return;
   }
   if (!(op = dispatch_record((sim_encoder_t *)o, threads)))
      return;
   op->ibuf = b; op->ioff = off;
   cmd_hold(((sim_encoder_t *)o)->cmd, b);
}

/* --- what the shaders call ---------------------------------------------- */

static int discarded;
void mtlsim_discard(void) { discarded = 1; }

/* Which level a sample reads, and what a derivative is, is a matter of the
 * neighbouring pixels. A GPU runs a fragment function for four pixels at
 * once to know; here a pixel is run again where it turns out to need them,
 * after the first of the four and the ones beside and below that, whose
 * values are only noted. */
#define MAX_NOTES 64
enum { RUN_FIRST, RUN_ACROSS, RUN_DOWN, RUN_PIXEL };
static int run_what, quad_known, quad_wanted;
static unsigned note_no, notes[3];
static float noted[4][MAX_NOTES][2];

/* notes a value and gives how it changes to the right and down */
static int note(const float *v, float *dx, float *dy)
{
   const unsigned k = note_no++;
   unsigned i;
   if (k >= MAX_NOTES)
      return 0;
   memcpy(noted[run_what][k], v, 8);
   if (run_what != RUN_PIXEL)
      return 0;
   quad_wanted = 1;
   if (!quad_known || k >= notes[RUN_FIRST] || k >= notes[RUN_ACROSS] || k >= notes[RUN_DOWN])
      return 0;
   for (i = 0; i < 2; i++)
   {
      dx[i] = noted[RUN_ACROSS][k][i] - noted[RUN_FIRST][k][i];
      dy[i] = noted[RUN_DOWN][k][i] - noted[RUN_FIRST][k][i];
   }
   return 1;
}

float mtlsim_derivative(int down, float x)
{
   float v[2], dx[2] = { 0.0f, 0.0f }, dy[2] = { 0.0f, 0.0f };
   v[0] = x; v[1] = 0.0f;
   note(v, dx, dy);
   return down ? dy[0] : dx[0];
}
float mtlsim_sine(float x) { return sinf(x); }
void mtlsim_expect(_Bool is)
{
   if (!is)
      mtlsim_error("a shader asks for something mtlsim does not do");
}

void mtlsim_read(const void *texture, int x, int y, int level, int sample, void *out)
{
   const sim_texture_t *t = (const sim_texture_t *)texture;
   if (level < 0 || (unsigned)level >= t->levels || x < 0 || y < 0 || (unsigned)x >= side_of(t->w, (unsigned)level) ||
         (unsigned)y >= side_of(t->h, (unsigned)level) || (unsigned)sample >= t->samples)
      memset(out, 0, 16);
   else
      texel_load(t->f->format, texel_at(t, (unsigned)level, (unsigned)x, (unsigned)y, (unsigned)sample), out);
}
/* A word of a buffer: past its end is a fault here, whatever a GPU does. */
static const char *running;
uint32_t *mtlsim_word(const mtlsim_words_t *b, int index)
{
   static uint32_t sink;
   if (__builtin_expect((uint32_t)index < b->count, 1))
      return &b->words[(uint32_t)index];
   mtlsim_error("%s: word %d of a buffer of %u", running ? running : "a shader", index, b->count);
   sink = 0;
   return &sink;
}
int mtlsim_element(int index, int count)
{
   if ((unsigned)index < (unsigned)count)
      return index;
   mtlsim_error("%s: element %d of an array of %d", running ? running : "a shader", index, count);
   return 0;
}
void mtlsim_read_layer(const void *texture, int x, int y, int layer, int level, void *out)
{
   const sim_texture_t *t = (const sim_texture_t *)texture;
   if (level < 0 || (unsigned)level >= t->levels || x < 0 || y < 0 || (unsigned)x >= side_of(t->w, (unsigned)level) ||
         (unsigned)y >= side_of(t->h, (unsigned)level) || layer < 0 || (unsigned)layer >= t->layers)
      memset(out, 0, 16);
   else
      texel_load(t->f->format, texel_at(t, (unsigned)level, (unsigned)x, (unsigned)y, 0)
            + layer_size(t, (unsigned)level) * (unsigned)layer, out);
}
void mtlsim_write(const void *texture, int x, int y, int level, const void *in)
{
   const sim_texture_t *t = (const sim_texture_t *)texture;
   if (level < 0 || (unsigned)level >= t->levels || x < 0 || y < 0 || (unsigned)x >= side_of(t->w, (unsigned)level) ||
         (unsigned)y >= side_of(t->h, (unsigned)level))
      return;
   texel_store(t->f->format, texel_at(t, (unsigned)level, (unsigned)x, (unsigned)y, 0), in);
}
int mtlsim_size(const void *texture, int side, int level)
{
   const sim_texture_t *t = (const sim_texture_t *)texture;
   return (int)side_of(side ? t->h : t->w, (unsigned)level);
}

static int wrap(int v, int n, unsigned mode)
{
   if (mode == 2)
   {
      v %= n;
      return v < 0 ? v + n : v;
   }
   if (mode == 3)
   {
      v %= 2 * n;
      v = v < 0 ? v + 2 * n : v;
      return v < n ? v : 2 * n - 1 - v;
   }
   return v < 0 ? 0 : v >= n ? n - 1 : v;
}

static void sample_level(const sim_texture_t *t, const sim_sampler_t *sm, int linear, unsigned level, const float *uv, float *out)
{
   const int size[2] = { (int)side_of(t->w, level), (int)side_of(t->h, level) };
   int lo[2], hi[2] = { 0, 0 }, i, k;
   float a[2] = { 0.0f, 0.0f }, sum[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
   for (i = 0; i < 2; i++)
   {
      float x = uv[i] * (float)size[i];
      if (!(fabsf(x) < 1e9f))
         x = 0.0f;
      if (linear)
         x -= 0.5f;
      lo[i] = (int)floorf(x);
      a[i]  = x - (float)lo[i];
      hi[i] = wrap(lo[i] + 1, size[i], sm->wrap[i]);
      lo[i] = wrap(lo[i], size[i], sm->wrap[i]);
   }
   if (!linear)
   {
      texel_load(t->f->format, texel_at(t, level, (unsigned)lo[0], (unsigned)lo[1], 0), out);
      return;
   }
   for (k = 0; k < 4; k++)
   {
      float c[4], w = (k & 1 ? a[0] : 1.0f - a[0]) * (k & 2 ? a[1] : 1.0f - a[1]);
      if (w == 0.0f)
         continue;
      texel_load(t->f->format, texel_at(t, level, (unsigned)(k & 1 ? hi[0] : lo[0]), (unsigned)(k & 2 ? hi[1] : lo[1]), 0), c);
      for (i = 0; i < 4; i++)
         sum[i] += c[i] * w;
   }
   memcpy(out, sum, 16);
}

/* (more than one sample for anisotropy is the GPU's: here it is as without) */
void mtlsim_sample(const void *texture, const void *sampler, float u, float v, int has_level, float level, void *out)
{
   const sim_texture_t *t = (const sim_texture_t *)texture;
   const sim_sampler_t *sm = (const sim_sampler_t *)sampler;
   const float uv[2] = { u, v };
   const float last = (float)(t->levels - 1);
   int linear;
   if (!has_level)
   {
      level = 0.0f;
      if ((t->levels > 1 && sm->mip) || sm->min != sm->mag)
      {
         float dx[2], dy[2], a;
         int e;
         if (note(uv, dx, dy))
         {
            /* (the larger step, and its logarithm by the bits of a float:
             * as the software driver takes them, which the pictures are
             * compared with) */
            a = fmaxf(fmaxf(fabsf(dx[0]), fabsf(dy[0])) * (float)t->w, fmaxf(fabsf(dx[1]), fabsf(dy[1])) * (float)t->h);
            a = frexpf(a, &e);
            level = a > 0.0f && a < 1.0f ? (float)(e - 1) + (a * 2.0f - 1.0f) : -1.0f;
         }
      }
   }
   linear = level > 0.0f ? sm->min : sm->mag;
   level  = !(level > 0.0f) || !sm->mip ? 0.0f : level > last ? last : level;
   if (sm->mip == 2 && level != floorf(level))
   {
      float c[2][4], f = level - floorf(level);
      int i;
      sample_level(t, sm, linear, (unsigned)level, uv, c[0]);
      sample_level(t, sm, linear, (unsigned)level + 1, uv, c[1]);
      for (i = 0; i < 4; i++)
         ((float *)out)[i] = c[0][i] * (1.0f - f) + c[1][i] * f;
   }
   else
      sample_level(t, sm, linear, (unsigned)(level + (sm->mip == 1 ? 0.5f : 0.0f)), uv, (float *)out);
}

/* --- drawing ------------------------------------------------------------ */

#define MAX_OUTS 16
typedef struct { float v[MAX_OUTS][4]; } sim_vertex_t;    /* a vertex function's results, by their place */

/* the resources of a function, in the order of its arguments */
static void gather(const mtlsim_function_t *f, const sim_stage_t *b, void **ptr, mtlsim_words_t *words)
{
   unsigned i;
   for (i = 0; i < f->num_args; i++)
      if (f->args[i].kind == MTLSIM_WORDS)
      {
         const sim_bound_t *w = &b->buf[f->args[i].index];
         const nsuint n = (w->b->length - w->off) / 4;
         words->words = (uint32_t *)(void *)(w->b->bytes + w->off);
         words->count = n > 0xffffffffu ? 0xffffffffu : (uint32_t)n;
         *ptr++ = words++;
      }
      else if (f->args[i].kind == MTLSIM_BUFFER)
         *ptr++ = b->buf[f->args[i].index].b->bytes + b->buf[f->args[i].index].off;
      else if (f->args[i].kind == MTLSIM_TEXTURE)
         *ptr++ = b->tex[f->args[i].index];
      else if (f->args[i].kind == MTLSIM_SAMPLER)
         *ptr++ = b->samp[f->args[i].index];
}

static void run_vertex(const sim_op_t *op, void *const *ptr, unsigned index, sim_vertex_t *out)
{
   const sim_pso_t *p = op->st->pso;
   const mtlsim_function_t *f = p->vs;
   float in[16][4];
   unsigned i, nin = 0;
   for (i = 0; i < f->num_args; i++)
   {
      const mtlsim_arg_t *a = &f->args[i];
      if (a->kind == MTLSIM_VERTEX_ID)
      {
         memset(in[nin], 0, 16);
         memcpy(in[nin++], &index, 4);
      }
      if (a->kind == MTLSIM_VERTEX_INPUT)
      {
         const sim_attr_t *at = &p->attr[a->index];
         const sim_bound_t *b = &op->st->st[0].buf[at->buffer];
         const nsuint where = b->off + at->offset + (nsuint)p->layout[at->buffer].stride * index;
         unsigned bytes, uint;
         int comps = attr_format_of(at->format, &bytes, &uint), c;
         float *v = in[nin++];
         const unsigned char *from;
         v[0] = v[1] = v[2] = 0.0f; v[3] = 1.0f;
         if (uint)
            ((uint32_t *)v)[3] = 1;
         if (where + bytes > b->b->length)
         {
            mtlsim_error("vertex %u is past the end of its buffer", index);
            continue;
         }
         from = b->b->bytes + where;
         for (c = 0; c < comps; c++)
            switch (at->format)
            {
               case 3:  ((uint32_t *)v)[c] = from[c]; break;
               case 9:  v[c] = from[c] * (1.0f / 255.0f); break;
               case 12: v[c] = fmaxf((float)((const signed char *)from)[c] * (1.0f / 127.0f), -1.0f); break;
               case 42: v[c] = from[c == 3 ? 3 : 2 - c] * (1.0f / 255.0f); break;
               default: memcpy(&v[c], from + 4 * c, 4); break;
            }
      }
   }
   memset(out, 0, sizeof(*out));
   f->run(&in[0][0], ptr, &out->v[0][0]);
}

static int64_t edge(int64_t ax, int64_t ay, int64_t bx, int64_t by, int64_t px, int64_t py)
{
   return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}

static float blend_factor(unsigned f, const float *src, const float *dst, const float *k, int c)
{
   switch (f)
   {
      case 0:  return 0.0f;
      case 2:  return src[c];
      case 3:  return 1.0f - src[c];
      case 4:  return src[3];
      case 5:  return 1.0f - src[3];
      case 6:  return dst[c];
      case 7:  return 1.0f - dst[c];
      case 8:  return dst[3];
      case 9:  return 1.0f - dst[3];
      case 10: return c == 3 ? 1.0f : fminf(src[3], 1.0f - dst[3]);
      case 11: return k[c];
      case 12: return 1.0f - k[c];
      case 13: return k[3];
      case 14: return 1.0f - k[3];
      default: break;
   }
   return 1.0f;
}

static void target_put(const sim_color_t *b, const sim_target_t *t, unsigned x, unsigned y, unsigned sample,
      const float *constant, const float *value)
{
   unsigned char *at = texel_at(t->tex, t->level, x, y, sample) + layer_size(t->tex, t->level) * t->slice;
   float src[4], dst[4], out[4];
   int c;
   if (!b->mask)
      return;
   memcpy(src, value, 16);
   if (t->tex->f->cls != C_UINT)
   {
      if (t->tex->f->cls == C_UNORM)
         for (c = 0; c < 4; c++)
            src[c] = unit(src[c]);
      if (b->blend || b->mask != 15)
         texel_load(t->tex->f->format, at, dst);
      if (b->blend)
      {
         for (c = 0; c < 4; c++)
         {
            const unsigned op = c == 3 ? b->op_a : b->op_rgb;
            const float s = src[c] * blend_factor(c == 3 ? b->src_a : b->src_rgb, src, dst, constant, c);
            const float d = dst[c] * blend_factor(c == 3 ? b->dst_a : b->dst_rgb, src, dst, constant, c);
            out[c] = op == 0 ? s + d : op == 1 ? s - d : op == 2 ? d - s :
               op == 3 ? fminf(src[c], dst[c]) : fmaxf(src[c], dst[c]);
         }
         memcpy(src, out, 16);
      }
      for (c = 0; c < 4; c++)
         if (!(b->mask & (8u >> c)))
            src[c] = dst[c];
   }
   texel_store(t->tex->f->format, at, src);
}

/* where a pixel's samples lie, in 1/16 of it from its corner */
static const unsigned char sample_places[3][4][2] =
{
   { { 8, 8 } },
   { { 12, 12 }, { 4, 4 } },
   { { 6, 2 }, { 14, 6 }, { 2, 10 }, { 10, 14 } }
};

static int depth_passes(unsigned compare, float z, float was)
{
   switch (compare)
   {
      case 0: return 0;
      case 1: return z < was;
      case 2: return z == was;
      case 3: return z <= was;
      case 4: return z > was;
      case 5: return z != was;
      case 6: return z >= was;
      default: break;
   }
   return 1;
}

/* How a value goes over the triangle: worked out in floats, from the first
 * vertex, as the software driver does that the pictures are compared with. */
typedef struct { float a0, dx, dy; } plane_t;
static plane_t plane_of(const float *v, float x0, float y0, const float *e)
{
   plane_t p;
   const float d01 = v[0] - v[1], d20 = v[2] - v[0];
   p.dx = d01 * e[0] - e[1] * d20;
   p.dy = d20 * e[2] - e[3] * d01;
   p.a0 = v[0] - (p.dx * x0 + p.dy * y0);
   return p;
}
static float plane_at(const plane_t *p, float x, float y) { return fmaf(p->dy, y, fmaf(p->dx, x, p->a0)); }

typedef struct
{
   const sim_op_t *op;
   const sim_vertex_t *first;                     /* flat values are the first vertex's */
   void *const *ptr;
   plane_t z, w, var[24][4];
   float at;                                      /* a pixel's centre, from where its values are */
} tri_t;

static void run_fragment(const tri_t *t, int x, int y, float (*out)[4])
{
   const sim_pso_t *p = t->op->st->pso;
   const mtlsim_function_t *f = p->fs;
   float in[24][4];
   const float fx = (float)x + t->at, fy = (float)y + t->at, over_w = plane_at(&t->w, fx, fy), w = 1.0f / over_w;
   unsigned a, nin = 0;
   for (a = 0; a < f->num_args; a++)
   {
      const mtlsim_arg_t *arg = &f->args[a];
      if (arg->kind == MTLSIM_VARYING)
      {
         float *v = in[nin++];
         int c;
         if (arg->index == 1)
            memcpy(v, t->first->v[p->link[a]], 16);
         else
            for (c = 0; c < arg->comps; c++)
               v[c] = plane_at(&t->var[a][c], fx, fy) * (arg->index ? 1.0f : w);
      }
      else if (arg->kind == MTLSIM_POSITION)
      {
         float *v = in[nin++];
         v[0] = (float)x + 0.5f; v[1] = (float)y + 0.5f; v[2] = plane_at(&t->z, fx, fy); v[3] = over_w;
      }
      else if (arg->kind == MTLSIM_COLOR)
      {
         /* (a pixel run only for its neighbour may lie outside) */
         const sim_target_t *c = &t->op->pass->color[arg->index];
         mtlsim_read(c->tex, x, y, (int)c->level, 0, in[nin++]);
      }
   }
   note_no   = 0;
   discarded = 0;
   f->run(&in[0][0], t->ptr, &out[0][0]);
}

/* a pixel, its neighbours first where it asks for them */
static int shade(const tri_t *t, int x, int y, float (*out)[4])
{
   run_what    = RUN_PIXEL;
   quad_known  = quad_wanted = 0;
   run_fragment(t, x, y, out);
   if (quad_wanted)
   {
      for (run_what = RUN_FIRST; run_what < RUN_PIXEL; run_what++)
      {
         run_fragment(t, (x & ~1) | (run_what == RUN_ACROSS), (y & ~1) | (run_what == RUN_DOWN), out);
         notes[run_what] = note_no;
      }
      run_what   = RUN_PIXEL;
      quad_known = 1;
      run_fragment(t, x, y, out);
   }
   return !discarded;
}

static void draw_pixel(const tri_t *t, int x, int y, unsigned covered, const float *zs)
{
   const sim_state_t *st = t->op->st;
   const sim_pso_t *p = st->pso;
   const sim_pass_t *pass = t->op->pass;
   float out[MAX_COLORS][4];
   unsigned s, i;
   int given = -1;
   if (!shade(t, x, y, out))
      return;
   for (i = 0; i < p->fs->num_outs; i++)
      if (p->fs->outs[i].kind == MTLSIM_DEPTH)
         given = (int)i;
   for (s = 0; s < pass->samples; s++)
   {
      if (!(covered & (1u << s)))
         continue;
      if (pass->depth.tex)
      {
         float *z = (float *)texel_at(pass->depth.tex, pass->depth.level, (unsigned)x, (unsigned)y, s);
         const float now = given >= 0 ? unit(out[given][0]) : zs[s];
         if (!depth_passes(st->dss->compare, now, *z))
            continue;
         if (st->dss->write)
            *z = now;
      }
      for (i = 0; i < p->fs->num_outs; i++)
         if (p->fs->outs[i].kind == MTLSIM_TARGET && pass->color[p->fs->outs[i].index].tex)
            target_put(&p->color[p->fs->outs[i].index], &pass->color[p->fs->outs[i].index], (unsigned)x, (unsigned)y,
                  s, st->constant, out[i]);
   }
}

/* what is drawn is inside the viewport and the scissor */
static void bounds(const sim_state_t *st, int *minx, int *miny, int *maxx, int *maxy)
{
   const int x0 = (int)ceil(st->vp.x - 0.5), y0 = (int)ceil(st->vp.y - 0.5);
   const int x1 = (int)ceil(st->vp.x + st->vp.width - 0.5) - 1, y1 = (int)ceil(st->vp.y + st->vp.height - 0.5) - 1;
   if (*minx < x0) *minx = x0;
   if (*miny < y0) *miny = y0;
   if (*maxx > x1) *maxx = x1;
   if (*maxy > y1) *maxy = y1;
   if (*minx < (int)st->scissor.x) *minx = (int)st->scissor.x;
   if (*miny < (int)st->scissor.y) *miny = (int)st->scissor.y;
   if (*maxx > (int)(st->scissor.x + st->scissor.width) - 1)  *maxx = (int)(st->scissor.x + st->scissor.width) - 1;
   if (*maxy > (int)(st->scissor.y + st->scissor.height) - 1) *maxy = (int)(st->scissor.y + st->scissor.height) - 1;
}

/* where a vertex is on the screen */
static int project(const mtl_viewport_t *vp, const float *v, float *sx, float *sy, float *sz, float *rw)
{
   *rw = 1.0f / v[3];
   *sx = v[0] * *rw * (float)(0.5 * vp->width) + (float)(vp->x + 0.5 * vp->width);
   *sy = -v[1] * *rw * (float)(0.5 * vp->height) + (float)(vp->y + 0.5 * vp->height);
   *sz = v[2] * *rw * (float)(vp->zfar - vp->znear) + (float)vp->znear;
   return fabsf(*sx) < 1e6f && fabsf(*sy) < 1e6f;
}

static void draw_triangle(const sim_op_t *op, const sim_vertex_t *const given[3], const sim_vertex_t *first,
      void *const *ptr, int pos)
{
   const sim_state_t *st = op->st;
   const sim_pso_t *p = st->pso;
   const mtlsim_function_t *f = p->fs;
   const sim_pass_t *pass = op->pass;
   const unsigned samples = pass->samples, pattern = samples == 4 ? 2 : samples == 2 ? 1 : 0;
   int64_t X[3], Y[3], area, bias[3];
   float sx[3], sy[3], sz[3], rw[3], e[4], ooa, v3[3];
   int minx, miny, maxx, maxy, x, y, i, c, o[3];
   const int test = pass->depth.tex != NULL;
   /* (where a value is worked out from: the driver does it so) */
   const float centre = samples > 1 ? 0.0f : 0.5f;
   unsigned a, k;
   int late = 0;     /* the function gives the depth: no test before it */
   tri_t t;

   for (k = 0; k < f->num_outs; k++)
      late |= f->outs[k].kind == MTLSIM_DEPTH;

   t.op    = op;
   t.first = first;
   t.ptr   = ptr;
   t.at    = 0.5f - centre;
   for (i = 0; i < 3; i++)
   {
      if (!project(&st->vp, given[i]->v[pos], &sx[i], &sy[i], &sz[i], &rw[i]))
         return;
   }
   for (i = 0; i < 3; i++)
   {
      X[i] = llrintf(sx[i] * 256.0f);
      Y[i] = llrintf(sy[i] * 256.0f);
   }
   area = edge(X[0], Y[0], X[1], Y[1], X[2], Y[2]);
   if (!area)
      return;
   /* on the screen, whose y goes down, a positive area goes clockwise */
   if (st->cull && ((area > 0) == !st->winding) == (st->cull == 1))
      return;
   /* (two orders: the driver works the planes out with the vertices the
    * other way round than the edges here) */
   o[0] = 0; o[1] = area > 0 ? 2 : 1; o[2] = 3 - o[1];
   ooa  = 1.0f / ((sx[0] - sx[o[1]]) * (sy[o[2]] - sy[0]) - (sx[o[2]] - sx[0]) * (sy[0] - sy[o[1]]));
   e[0] = (sy[o[2]] - sy[0]) * ooa; e[1] = (sy[0] - sy[o[1]]) * ooa;
   e[2] = (sx[0] - sx[o[1]]) * ooa; e[3] = (sx[o[2]] - sx[0]) * ooa;
#define PLANE(of) \
   (v3[0] = of(0), v3[1] = of(o[1]), v3[2] = of(o[2]), plane_of(v3, sx[0] - centre, sy[0] - centre, e))
#define OF_Z(i) sz[i]
#define OF_W(i) rw[i]
#define OF_VARYING(i) (given[i]->v[p->link[a]][c] * (f->args[a].index ? 1.0f : rw[i]))
   t.z = PLANE(OF_Z);
   t.w = PLANE(OF_W);
   if (test && (st->bias != 0.0f || st->slope != 0.0f))
   {
      /* of a float depth, in units of what the greatest of the triangle's
       * can tell apart */
      const float most = fmaxf(fabsf(sz[0]), fmaxf(fabsf(sz[1]), fabsf(sz[2])));
      float by;
      int ex;
      frexpf(most, &ex);
      by = st->slope * fmaxf(fabsf(t.z.dx), fabsf(t.z.dy)) + st->bias * ldexpf(1.0f, (most > 0.0f ? ex - 1 : -126) - 23);
      if (st->most_bias > 0.0f)
         by = fminf(by, st->most_bias);
      t.z.a0 += by;
   }
   for (a = 0; a < f->num_args; a++)
      if (f->args[a].kind == MTLSIM_VARYING && f->args[a].index != 1)
         for (c = 0; c < f->args[a].comps; c++)
            t.var[a][c] = PLANE(OF_VARYING);
   if (area < 0)
   {
      int64_t ti = X[1]; X[1] = X[2]; X[2] = ti;
      ti = Y[1]; Y[1] = Y[2]; Y[2] = ti;
      area = -area;
   }
   /* the top left rule: a pixel on an edge is the triangle's whose edge
    * is its top or its left one */
   for (i = 0; i < 3; i++)
   {
      int64_t dx = X[(i + 2) % 3] - X[(i + 1) % 3], dy = Y[(i + 2) % 3] - Y[(i + 1) % 3];
      bias[i] = (dy < 0 || (dy == 0 && dx > 0)) ? 0 : -1;
   }
   minx = (int)floorf(fminf(sx[0], fminf(sx[1], sx[2])));
   maxx = (int)ceilf(fmaxf(sx[0], fmaxf(sx[1], sx[2])));
   miny = (int)floorf(fminf(sy[0], fminf(sy[1], sy[2])));
   maxy = (int)ceilf(fmaxf(sy[0], fmaxf(sy[1], sy[2])));
   bounds(st, &minx, &miny, &maxx, &maxy);

   for (y = miny; y <= maxy; y++)
      for (x = minx; x <= maxx; x++)
      {
         unsigned covered = 0;
         float zs[4];
         for (k = 0; k < samples; k++)
         {
            const int64_t px = (int64_t)x * 256 + sample_places[pattern][k][0] * 16;
            const int64_t py = (int64_t)y * 256 + sample_places[pattern][k][1] * 16;
            if (edge(X[1], Y[1], X[2], Y[2], px, py) + bias[0] < 0 ||
                  edge(X[2], Y[2], X[0], Y[0], px, py) + bias[1] < 0 ||
                  edge(X[0], Y[0], X[1], Y[1], px, py) + bias[2] < 0)
               continue;
            if (test)
            {
               zs[k] = plane_at(&t.z, (float)px / 256.0f - centre, (float)py / 256.0f - centre);
               zs[k] = unit(zs[k]);
               if (!late && !depth_passes(st->dss->compare, zs[k],
                        *(const float *)texel_at(pass->depth.tex, pass->depth.level, (unsigned)x, (unsigned)y, k)))
                  continue;
            }
            covered |= 1u << k;
         }
         if (covered)
            draw_pixel(&t, x, y, covered, zs);
      }
}

/* A line one pixel wide: the pixels it leaves the middle of, along its
 * longer way. */
static void draw_line(const sim_op_t *op, const sim_vertex_t *const given[2], void *const *ptr, int pos)
{
   const sim_state_t *st = op->st;
   const sim_pso_t *p = st->pso;
   const mtlsim_function_t *f = p->fs;
   float sx[2], sy[2], sz[2], rw[2], len;
   int i, c, n, along, minx = -100000, miny = -100000, maxx = 100000, maxy = 100000;
   unsigned a;
   tri_t t;
   for (i = 0; i < 2; i++)
      if (!project(&st->vp, given[i]->v[pos], &sx[i], &sy[i], &sz[i], &rw[i]))
         return;
   memset(&t, 0, sizeof(t));
   t.op = op; t.first = given[0]; t.ptr = ptr; t.at = 0.5f;
   along = fabsf(sx[1] - sx[0]) < fabsf(sy[1] - sy[0]);
   len = along ? sy[1] - sy[0] : sx[1] - sx[0];
   if (len == 0.0f)
      return;
#define LINE_PLANE(pl, v0, v1) do { const float d_ = ((v1) - (v0)) / len; (pl).dx = along ? 0.0f : d_; \
      (pl).dy = along ? d_ : 0.0f; (pl).a0 = (v0) - d_ * (along ? sy[0] : sx[0]); } while (0)
   LINE_PLANE(t.z, sz[0], sz[1]);
   LINE_PLANE(t.w, rw[0], rw[1]);
   for (a = 0; a < f->num_args; a++)
      if (f->args[a].kind == MTLSIM_VARYING && f->args[a].index != 1)
         for (c = 0; c < f->args[a].comps; c++)
         {
            const float k0 = f->args[a].index ? 1.0f : rw[0], k1 = f->args[a].index ? 1.0f : rw[1];
            LINE_PLANE(t.var[a][c], given[0]->v[p->link[a]][c] * k0, given[1]->v[p->link[a]][c] * k1);
         }
   bounds(st, &minx, &miny, &maxx, &maxy);
   {
      const float from = along ? sy[0] : sx[0], to = along ? sy[1] : sx[1];
      const int first = (int)ceilf(fminf(from, to) - 0.5f), last = (int)ceilf(fmaxf(from, to) - 0.5f) - 1;
      const float slope = (along ? sx[1] - sx[0] : sy[1] - sy[0]) / len, base = along ? sx[0] : sy[0];
      for (n = first; n <= last; n++)
      {
         const int m = (int)floorf(base + slope * ((float)n + 0.5f - from));
         const int x = along ? m : n, y = along ? n : m;
         float zs[4];
         unsigned s, covered = 0;
         if (x < minx || x > maxx || y < miny || y > maxy)
            continue;
         for (s = 0; s < op->pass->samples; s++)
         {
            zs[s] = unit(plane_at(&t.z, (float)x + 0.5f, (float)y + 0.5f));
            covered |= 1u << s;
         }
         draw_pixel(&t, x, y, covered, zs);
      }
   }
}

static float clip_dist(const sim_vertex_t *v, int pos, int clip, int plane)
{
   const float *p = v->v[pos];
   switch (plane)
   {
      case 0:  return p[2];            /* near: 0 <= z */
      case 1:  return p[3] - p[2];     /* far: z <= w */
      case 2:  return v->v[clip][0];   /* the shader's own */
      case 4:  return p[3] - p[0];     /* the viewport's sides */
      case 5:  return p[3] + p[0];
      case 6:  return p[3] - p[1];
      case 7:  return p[3] + p[1];
      default: break;
   }
   return p[3] - 1e-6f;                /* (behind the eye) */
}

/* A vertex between two, where a plane cuts them */
static void between(const sim_op_t *op, const sim_vertex_t *a, const sim_vertex_t *b, float t, int pos, sim_vertex_t *x)
{
   const sim_pso_t *p = op->st->pso;
   const float *pa = a->v[pos], *pb = b->v[pos], *px = x->v[pos];
   unsigned i;
   int k, c;
   for (k = 0; k < MAX_OUTS; k++)
      for (c = 0; c < 4; c++)
         x->v[k][c] = a->v[k][c] + (b->v[k][c] - a->v[k][c]) * t;
   /* what goes evenly over the screen is cut there */
   for (i = 0; i < p->fs->num_args; i++)
      if (p->fs->args[i].kind == MTLSIM_VARYING && p->fs->args[i].index == 2)
      {
         float s = t, best = 0.0f;
         for (c = 0; c < 2; c++)
         {
            const float na = pa[c] / pa[3], nb = pb[c] / pb[3];
            if (pa[3] > 0.0f && pb[3] > 0.0f && fabsf(nb - na) > best)
            {
               best = fabsf(nb - na);
               s = (px[c] / px[3] - na) / (nb - na);
            }
         }
         k = p->link[i];
         for (c = 0; c < 4; c++)
            x->v[k][c] = a->v[k][c] + (b->v[k][c] - a->v[k][c]) * s;
      }
}

/* Whether a triangle is cut at the viewport's sides, which no GPU does to one
 * that reaches only a little beyond them. The driver whose pictures these are
 * held to does (llvmpipe's check_linear_rasterizer), but for one colour of
 * eight bits a channel, single-sampled, and no depth; and it gives the
 * corners it makes there a place on the grid of 1/256 of a pixel, as it does
 * any corner. That moves the edge between them by less than one step of it,
 * and a sample as near to the edge as that changes sides. */
static int cuts_sides(const sim_pass_t *p)
{
   const sim_texture_t *t = p->color[0].tex;
   return p->samples > 1 || p->depth.tex || !t || (t->f->format != 70 && t->f->format != 80);
}

/* A triangle or a line, cut to the planes */
static void draw_clipped(const sim_op_t *op, const sim_vertex_t *const *v, int n, void *const *ptr, int pos, int clip)
{
   sim_vertex_t made[24];
   const sim_vertex_t *poly[24], *out[24], *tri[3];
   int i, plane, nmade = 0, m;
   const int line = n == 2;
   for (i = 0; i < n; i++)
      poly[i] = v[i];
   for (plane = !line && cuts_sides(op->pass) ? 7 : 3; plane >= 0 && n >= 2; plane--)
   {
      if ((plane < 2 && op->st->clamp) || (plane == 2 && clip < 0))
         continue;
      for (i = 0, m = 0; i < n; i++)
      {
         const sim_vertex_t *a = poly[i], *b = poly[(i + 1) % n];
         const float da = clip_dist(a, pos, clip, plane), db = clip_dist(b, pos, clip, plane);
         if (da >= 0.0f)
            out[m++] = a;
         if ((da >= 0.0f) != (db >= 0.0f) && !(line && i))
         {
            /* (at a side from the corner beyond it, as the driver does) */
            if (plane > 3 && db < 0.0f)
               between(op, b, a, db / (db - da), pos, &made[nmade]);
            else
               between(op, a, b, da / (da - db), pos, &made[nmade]);
            out[m++] = &made[nmade++];
         }
      }
      memcpy(poly, out, sizeof(out[0]) * (size_t)m);
      n = m;
   }
   if (line)
   {
      if (n == 2)
         draw_line(op, poly, ptr, pos);
      return;
   }
   for (i = 1; i + 1 < n; i++)
   {
      tri[0] = poly[0]; tri[1] = poly[i]; tri[2] = poly[i + 1];
      draw_triangle(op, tri, v[0], ptr, pos);
   }
}

static void run_draw(const sim_op_t *op)
{
   const sim_pso_t *p = op->st->pso;
   const unsigned size = op->prim == 1 ? 2 : 3;
   void *vptr[40], *fptr[80];
   mtlsim_words_t words[2][MAX_BUFFERS];
   sim_vertex_t v[3];
   unsigned cached[3] = { ~0u, ~0u, ~0u };
   nsuint i;
   int pos = 0, clip = -1;
   for (i = 0; i < p->vs->num_outs; i++)
      if (p->vs->outs[i].kind == MTLSIM_POSITION)
         pos = (int)i;
      else if (p->vs->outs[i].kind == MTLSIM_CLIP)
         clip = (int)i;
   gather(p->vs, &op->st->st[0], vptr, words[0]);
   gather(p->fs, &op->st->st[1], fptr, words[1]);
   running = "a drawing shader";
   mtlsim_draws++;
   for (i = 0; i + size <= op->count; i += op->prim == 4 ? 1 : size)
   {
      const sim_vertex_t *tri[3];
      unsigned k;
      for (k = 0; k < size; k++)
      {
         /* (of a strip's odd triangles the second and third are swapped,
          * and the first stays the one flat values come from) */
         const nsuint at = i + (op->prim == 4 && (i & 1) && k ? 3 - k : k);
         unsigned index = (unsigned)(op->first + at);
         if (op->indexed)
         {
            uint16_t h;
            memcpy(&h, op->ibuf->bytes + op->ioff + at * 2, 2);
            index = h;
         }
         if (cached[k] != index)
         {
            run_vertex(op, vptr, index, &v[k]);
            cached[k] = index;
         }
         tri[k] = &v[k];
      }
      draw_clipped(op, tri, (int)size, fptr, pos, clip);
   }
}

/* --- running ------------------------------------------------------------ */

static void target_begin(const sim_target_t *t, const sim_pass_t *p)
{
   /* (of what has no memory only what the pass reaches is there) */
   const int whole = t->tex && t->tex->storage != STORAGE_MEMORYLESS;
   const unsigned w = !t->tex ? 0 : whole ? side_of(t->tex->w, t->level) : p->w;
   const unsigned h = !t->tex ? 0 : whole ? side_of(t->tex->h, t->level) : p->h, samples = p->samples;
   float c[4];
   unsigned x, y, s;
   if (!t->tex || t->load == 1)
      return;
   if (t->tex->f->cls == C_UINT)
   {
      uint32_t u[4] = { (uint32_t)t->clear.red, (uint32_t)t->clear.green, (uint32_t)t->clear.blue, (uint32_t)t->clear.alpha };
      memcpy(c, u, 16);
   }
   else
   {
      c[0] = (float)t->clear.red; c[1] = (float)t->clear.green;
      c[2] = (float)t->clear.blue; c[3] = (float)t->clear.alpha;
   }
   if (t->tex->f->cls == C_DEPTH)
      c[0] = (float)t->clear_depth;
   if (t->load == 0)
   {
      /* what was there is gone: something that shows where it is read */
      c[0] = c[2] = c[3] = 1.0f; c[1] = 0.0f;
      if (t->tex->f->cls == C_UINT)
      {
         const uint32_t u[4] = { 255, 0, 255, 255 };
         memcpy(c, u, 16);
      }
   }
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
         for (s = 0; s < samples; s++)
            texel_store(t->tex->f->format, texel_at(t->tex, t->level, x, y, s) + layer_size(t->tex, t->level) * t->slice, c);
}

static void target_end(const sim_target_t *t, unsigned samples)
{
   if (t->tex && t->store == 0 && t->tex->storage != STORAGE_MEMORYLESS)
      memset(t->tex->level[t->level] + layer_size(t->tex, t->level) * t->slice, 0xe7, (size_t)side_of(t->tex->w, t->level) * side_of(t->tex->h, t->level) *
            samples * t->tex->f->bytes);
}

/* --- running a kernel ---
 * A threadgroup's threads each have a stack, and run one after another up
 * to the next barrier. */
#define THREAD_STACK (256u << 10)
extern void mtlsim_switch(void **from, void *to);
__asm__(
   ".text\n"
   ".globl mtlsim_switch\n"
   ".type mtlsim_switch,@function\n"
   "mtlsim_switch:\n"
   "  pushq %rbp\n  pushq %rbx\n  pushq %r12\n  pushq %r13\n  pushq %r14\n  pushq %r15\n"
   "  movq %rsp, (%rdi)\n"
   "  movq %rsi, %rsp\n"
   "  popq %r15\n  popq %r14\n  popq %r13\n  popq %r12\n  popq %rbx\n  popq %rbp\n"
   "  ret\n"
   ".size mtlsim_switch, .-mtlsim_switch\n");
static struct
{
   const mtlsim_function_t *f;
   void *res[80];
   mtl_size_t threads;
   nsuint group[3];
   void *home, *at[MAX_THREADS];
   unsigned char *stacks, done[MAX_THREADS];
   unsigned thread, arrived;
} kernel;

static void kernel_thread(void)
{
   for (;;)
   {
      const unsigned me = kernel.thread;
      const unsigned size[3] = { (unsigned)kernel.threads.width, (unsigned)kernel.threads.height, (unsigned)kernel.threads.depth };
      uint32_t in[16][4], local[3];
      float out[4];
      unsigned i, k, n = 0;
      local[0] = me % size[0];
      local[1] = me / size[0] % size[1];
      local[2] = me / (size[0] * size[1]);
      memset(in, 0, sizeof(in));
      for (i = 0; i < kernel.f->num_args; i++)
         if (kernel.f->args[i].kind == MTLSIM_THREAD)
         {
            const int what = kernel.f->args[i].index;
            for (k = 0; k < 3; k++)
               in[n][k] = what == 0 ? (uint32_t)kernel.group[k] * size[k] + local[k] : what == 1 ? (uint32_t)kernel.group[k]
                  : what == 2 ? local[k] : me;
            n++;
         }
      kernel.f->run((const float *)in, kernel.res, out);
      kernel.done[me] = 1;
      /* (back here for the next group) */
      mtlsim_switch(&kernel.at[me], kernel.home);
   }
}

void mtlsim_barrier(int memory, int scope)
{
   (void)memory;
   if (scope != 1)
      mtlsim_error("a barrier of scope %d in a shader", scope);
   kernel.arrived++;
   mtlsim_switch(&kernel.at[kernel.thread], kernel.home);
}

static void run_dispatch(const sim_op_t *op)
{
   const unsigned n = (unsigned)(op->threads.width * op->threads.height * op->threads.depth);
   mtlsim_words_t words[MAX_BUFFERS];
   uint32_t groups[3] = { (uint32_t)op->groups.width, (uint32_t)op->groups.height, (uint32_t)op->groups.depth };
   unsigned i;
   if (op->ibuf)
      memcpy(groups, op->ibuf->bytes + op->ioff, 12);
   if (!kernel.stacks)
      kernel.stacks = (unsigned char *)malloc((size_t)THREAD_STACK * MAX_THREADS);
   kernel.f = op->dispatch->kernel->f;
   kernel.threads = op->threads;
   gather(kernel.f, &op->dispatch->st, kernel.res, words);
   running = "a kernel";
   for (i = 0; i < n; i++)
   {
      void **top = (void **)(void *)(kernel.stacks + (size_t)THREAD_STACK * (i + 1) - 64);
      *--top = NULL;                       /* (the stack as after a call) */
      *--top = (void *)(uintptr_t)kernel_thread;
      top -= 6;
      memset(top, 0, 6 * sizeof(*top));
      kernel.at[i] = top;
   }
   for (kernel.group[2] = 0; kernel.group[2] < groups[2]; kernel.group[2]++)
      for (kernel.group[1] = 0; kernel.group[1] < groups[1]; kernel.group[1]++)
         for (kernel.group[0] = 0; kernel.group[0] < groups[0]; kernel.group[0]++)
         {
            unsigned left = n;
            memset(kernel.done, 0, n);
            while (left)
            {
               const unsigned had = left;
               kernel.arrived = 0;
               for (i = 0; i < n; i++)
                  if (!kernel.done[i])
                  {
                     kernel.thread = i;
                     mtlsim_switch(&kernel.home, kernel.at[i]);
                     left -= kernel.done[i];
                  }
               if (kernel.arrived && kernel.arrived != had)
                  mtlsim_error("some threads of a group ended while others were at a barrier");
            }
         }
}

static void cmd_run(sim_cmd_t *c)
{
   unsigned i, k;
   nsuint y;
   for (i = 0; i < c->num_ops; i++)
   {
      const sim_op_t *op = &c->ops[i];
      const size_t bytes = op->stex ? op->stex->f->bytes : op->dtex ? op->dtex->f->bytes : 0;
      switch (op->kind)
      {
         case OP_BEGIN:
            mtlsim_passes++;
            for (k = 0; k < MAX_COLORS; k++)
               target_begin(&op->pass->color[k], op->pass);
            target_begin(&op->pass->depth, op->pass);
            break;
         case OP_END:
            for (k = 0; k < MAX_COLORS; k++)
               target_end(&op->pass->color[k], op->pass->samples);
            target_end(&op->pass->depth, op->pass->samples);
            break;
         case OP_DRAW:
            run_draw(op);
            break;
         case OP_BUF_BUF:
            memmove(op->dbuf->bytes + op->doff, op->sbuf->bytes + op->soff, op->count);
            break;
         case OP_FILL:
            memset(op->dbuf->bytes + op->doff, (int)op->value, op->count);
            break;
         case OP_DISPATCH:
            /* What runs side by side runs here the last first: a barrier
             * that is missing between two shows. */
            for (k = i; op->dispatch->concurrent && c->ops[k + 1].kind == OP_DISPATCH; k++)
               ;
            for (y = k; y + 1 > i; y--)
               run_dispatch(&c->ops[y]);
            i = k;
            break;
         case OP_BUF_TEX:
            for (y = 0; y < op->extent.height; y++)
               memcpy(texel_at(op->dtex, op->dlevel, (unsigned)op->at.x, (unsigned)(op->at.y + y), 0)
                     + layer_size(op->dtex, op->dlevel) * op->dslice, op->sbuf->bytes + op->soff + op->pitch * y, op->extent.width * bytes);
            break;
         case OP_TEX_TEX:
            for (y = 0; y < op->extent.height; y++)
               memcpy(texel_at(op->dtex, op->dlevel, (unsigned)op->at.x, (unsigned)(op->at.y + y), 0),
                     texel_at(op->stex, op->slevel, (unsigned)op->from.x, (unsigned)(op->from.y + y), 0),
                     op->extent.width * bytes * op->stex->samples);
            break;
         case OP_TEX_BUF:
            for (y = 0; y < op->extent.height; y++)
               memcpy(op->dbuf->bytes + op->doff + op->pitch * y,
                     texel_at(op->stex, op->slevel, (unsigned)op->from.x, (unsigned)(op->from.y + y), 0),
                     op->extent.width * bytes);
            break;
         default:
            break;
      }
   }
   c->status = 4;
   cmd_done(c);
}

/* the GPU gets to all but the newest `lag` */
static void advance(id queue, unsigned lag)
{
   sim_queue_t *q = (sim_queue_t *)queue;
   unsigned i, n;
   if (!q || q->num_pending <= lag)
      return;
   n = q->num_pending - lag;
   for (i = 0; i < n; i++)
   {
      cmd_run(q->pending[i]);
      drop(q->pending[i]);
   }
   memmove(q->pending, q->pending + n, sizeof(q->pending[0]) * lag);
   q->num_pending = lag;
}

void mtlsim_advance(id queue, unsigned lag)
{
   pthread_mutex_lock(&gpu);
   advance(queue, lag);
   pthread_mutex_unlock(&gpu);
}

static void cmd_commit(id o, SEL s)
{
   sim_cmd_t *c = (sim_cmd_t *)o;
   sim_queue_t *q = c->queue;
   (void)s;
   if (c->status)
   {
      mtlsim_error("a command buffer committed twice");
      return;
   }
   if (c->encoding)
      mtlsim_error("a command buffer committed with an encoder open");
   pthread_mutex_lock(&gpu);
   c->status = 2;
   if (q->num_pending == q->cap_pending)
      q->pending = (sim_cmd_t **)realloc(q->pending, sizeof(q->pending[0]) * (q->cap_pending = q->cap_pending * 2 + 16));
   q->pending[q->num_pending++] = (sim_cmd_t *)keep(c);
   pthread_mutex_unlock(&gpu);
}
static nsuint cmd_status(id o, SEL s) { (void)s; return (nsuint)((sim_cmd_t *)o)->status; }
static void cmd_wait(id o, SEL s)
{
   sim_cmd_t *c = (sim_cmd_t *)o;
   sim_queue_t *q = c->queue;
   unsigned i;
   (void)s;
   __sync_fetch_and_add(&mtlsim_waits, 1);
   if (!c->status)
   {
      mtlsim_error("waiting for a command buffer that was not committed");
      return;
   }
   pthread_mutex_lock(&gpu);
   for (i = 0; i < q->num_pending; i++)
      if (q->pending[i] == c)
      {
         advance(&q->o, q->num_pending - i - 1);
         break;
      }
   pthread_mutex_unlock(&gpu);
}

static id cmd_error(id o, SEL s) { (void)o; (void)s; return NULL; }

/* --- the device --------------------------------------------------------- */

static BOOL device_family(id dev, SEL s, long family) { (void)dev; (void)s; return family == 2001 || family == 3001 || (gpu_apple() && family >= 1001 && family <= 1007); }
static BOOL device_samples(id dev, SEL s, nsuint n) { (void)dev; (void)s; return n == 1 || n == 2 || n == 4; }
static nsuint device_most(id dev, SEL s) { (void)dev; (void)s; return 2048ul << 20; }
static BOOL device_yes(id dev, SEL s) { (void)dev; (void)s; return 1; }
static nsuint device_longest(id dev, SEL s) { (void)dev; (void)s; return 1024ul << 20; }
/* (only whether it is there is asked: macOS 10.13 has it) */
static nsuint device_tier(id dev, SEL s) { (void)dev; (void)s; return 0; }
static nsuint device_used(id dev, SEL s) { (void)dev; (void)s; return 64ul << 20; }

id mtlsim_device(void)
{
   main_thread = pthread_self();
   return (id)obj_new(K_DEVICE, sizeof(struct objc_object), NULL);
}

static void method(sim_class_t *c, const char *sel, void *imp)
{
   c->imps[sel_registerName(sel)->index] = (imp_t)imp;
}

static void sim_setup(void)
{
   static const char *const part_names[8] =
   {
      "colour attachment array", "colour attachment", "attribute array", "attribute",
      "layout array", "layout", "pass attachment array", "pass attachment"
   };
   sim_class_t *parts[8];
   sim_class_t *c;
   unsigned i;
   if (set_up)
      return;
   set_up = 1;
   parts[0] = &cls_color_array; parts[1] = &cls_color; parts[2] = &cls_attr_array; parts[3] = &cls_attr;
   parts[4] = &cls_layout_array; parts[5] = &cls_layout; parts[6] = &cls_pass_array; parts[7] = &cls_att;
   for (i = 0; i < K_COUNT; i++)
   {
      classes[i].name = kind_name[i];
      method(&classes[i], "retain", m_retain);
      method(&classes[i], "release", m_release);
      method(&classes[i], "respondsToSelector:", m_responds);
   }
   for (i = 0; i < 8; i++)
      parts[i]->name = part_names[i];
   for (i = 0; i < NUM_CLASSES; i++)
   {
      metas[i].name  = class_names[i];
      class_objs[i].isa  = &metas[i];
      class_objs[i].kind = K_CLASS;
      class_objs[i].refs = 1;
   }
   method(&metas[0], "new", pool_new);
   method(&classes[K_POOL], "drain", pool_drain);
   method(&metas[1], "stringWithUTF8String:", string_with);
   method(&classes[K_STRING], "UTF8String", string_utf8);
   method(&classes[K_STRING], "localizedDescription", string_self);
   method(&metas[2], "new", texdesc_new);
   method(&metas[3], "new", psodesc_new);
   method(&metas[4], "vertexDescriptor", vtxdesc_make);
   method(&metas[5], "new", dsdesc_new);
   method(&metas[6], "new", sampdesc_new);
   method(&metas[7], "renderPassDescriptor", passdesc_make);

   c = &classes[K_DEVICE];
   method(c, "newBufferWithLength:options:", device_new_buffer);
   method(c, "newBufferWithBytesNoCopy:length:options:deallocator:", device_lent_buffer);
   method(c, "newComputePipelineStateWithFunction:error:", device_new_kernel);
   method(c, "newTextureWithDescriptor:", device_new_texture);
   method(c, "newLibraryWithData:error:", device_new_library);
   method(c, "newRenderPipelineStateWithDescriptor:error:", device_new_pso);
   method(c, "newDepthStencilStateWithDescriptor:", device_new_dss);
   method(c, "newSamplerStateWithDescriptor:", device_new_sampler);
   method(c, "newCommandQueue", device_new_queue);
   method(c, "supportsTextureSampleCount:", device_samples);
   if (!gpu_old())
   {
      method(c, "supportsFamily:", device_family);
      method(c, "maxBufferLength", device_longest);
      method(c, "argumentBuffersSupport", device_tier);
      if (gpu_apple())
         method(c, "hasUnifiedMemory", device_yes);
      method(c, "recommendedMaxWorkingSetSize", device_most);
      method(c, "currentAllocatedSize", device_used);
   }
   method(&classes[K_LIBRARY], "newFunctionWithName:", library_new_function);
   method(&classes[K_BUFFER], "contents", buffer_contents);
   method(&classes[K_BUFFER], "length", buffer_length);
   c = &classes[K_TEXTURE];
   method(c, "width", texture_width);
   method(c, "height", texture_height);
   method(c, "pixelFormat", texture_format);
   method(c, "newTextureViewWithPixelFormat:textureType:levels:slices:", texture_view);
   method(&classes[K_KERNEL], "maxTotalThreadsPerThreadgroup", kernel_most);

   c = &classes[K_TEXDESC];
   method(c, "setTextureType:", texdesc_type);
   method(c, "setPixelFormat:", texdesc_format);
   method(c, "setWidth:", texdesc_width);
   method(c, "setHeight:", texdesc_height);
   method(c, "setStorageMode:", texdesc_storage);
   method(c, "setUsage:", texdesc_usage);
   method(c, "setMipmapLevelCount:", texdesc_levels);
   method(c, "setSampleCount:", texdesc_samples);
   method(c, "setArrayLength:", texdesc_layers);
   c = &classes[K_PSODESC];
   method(c, "setVertexFunction:", psodesc_vs);
   method(c, "setFragmentFunction:", psodesc_fs);
   method(c, "setVertexDescriptor:", psodesc_layout);
   method(c, "setDepthAttachmentPixelFormat:", psodesc_depth);
   method(c, "setSampleCount:", psodesc_samples);
   method(c, "colorAttachments", psodesc_colors);
   method(&cls_color_array, "objectAtIndexedSubscript:", color_array_at);
   c = &cls_color;
   method(c, "setPixelFormat:", color_format);
   method(c, "setWriteMask:", color_mask);
   method(c, "setBlendingEnabled:", color_blend);
   method(c, "setSourceRGBBlendFactor:", color_src_rgb);
   method(c, "setDestinationRGBBlendFactor:", color_dst_rgb);
   method(c, "setSourceAlphaBlendFactor:", color_src_a);
   method(c, "setDestinationAlphaBlendFactor:", color_dst_a);
   method(c, "setRgbBlendOperation:", color_op_rgb);
   method(c, "setAlphaBlendOperation:", color_op_a);
   c = &classes[K_VTXDESC];
   method(c, "attributes", vtxdesc_attrs);
   method(c, "layouts", vtxdesc_layouts);
   method(&cls_attr_array, "objectAtIndexedSubscript:", attr_array_at);
   method(&cls_layout_array, "objectAtIndexedSubscript:", layout_array_at);
   method(&cls_attr, "setFormat:", attr_format);
   method(&cls_attr, "setOffset:", attr_offset);
   method(&cls_attr, "setBufferIndex:", attr_buffer);
   method(&cls_layout, "setStride:", layout_stride);
   method(&cls_layout, "setStepFunction:", layout_step);
   method(&classes[K_DSDESC], "setDepthCompareFunction:", dsdesc_compare);
   method(&classes[K_DSDESC], "setDepthWriteEnabled:", dsdesc_write);
   c = &classes[K_SAMPDESC];
   method(c, "setMinFilter:", sampdesc_min);
   method(c, "setMagFilter:", sampdesc_mag);
   method(c, "setMipFilter:", sampdesc_mip);
   method(c, "setSAddressMode:", sampdesc_s);
   method(c, "setTAddressMode:", sampdesc_t);
   method(c, "setMaxAnisotropy:", sampdesc_aniso);
   c = &classes[K_PASSDESC];
   method(c, "colorAttachments", passdesc_colors);
   method(c, "depthAttachment", passdesc_depth);
   method(&cls_pass_array, "objectAtIndexedSubscript:", pass_array_at);
   c = &cls_att;
   method(c, "setTexture:", att_texture);
   method(c, "setResolveTexture:", att_resolve);
   method(c, "setLevel:", att_level);
   method(c, "setSlice:", att_slice);
   method(c, "setLoadAction:", att_load);
   method(c, "setStoreAction:", att_store);
   method(c, "setClearColor:", att_clear);
   method(c, "setClearDepth:", att_clear_depth);

   method(&classes[K_QUEUE], "commandBuffer", queue_command_buffer);
   c = &classes[K_CMD];
   method(c, "blitCommandEncoder", cmd_blit);
   method(c, "error", cmd_error);
   method(c, "computeCommandEncoder", cmd_compute);
   if (!gpu_old())
      method(c, "computeCommandEncoderWithDispatchType:", cmd_compute_type);
   method(c, "renderCommandEncoderWithDescriptor:", cmd_render);
   method(c, "commit", cmd_commit);
   method(c, "status", cmd_status);
   method(c, "waitUntilCompleted", cmd_wait);
   c = &classes[K_BLIT];
   method(c, "copyFromBuffer:sourceOffset:toBuffer:destinationOffset:size:", blit_buf_buf);
   method(c, "fillBuffer:range:value:", blit_fill);
   method(c, "copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:"
         "toTexture:destinationSlice:destinationLevel:destinationOrigin:", blit_buf_tex);
   method(c, "copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
         "toTexture:destinationSlice:destinationLevel:destinationOrigin:", blit_tex_tex);
   method(c, "copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
         "toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:", blit_tex_buf);
   method(c, "endEncoding", enc_end);
   c = &classes[K_RENDER];
   method(c, "setRenderPipelineState:", render_pso);
   method(c, "setDepthStencilState:", render_dss);
   method(c, "setViewport:", render_viewport);
   method(c, "setScissorRect:", render_scissor);
   method(c, "setCullMode:", render_cull);
   method(c, "setFrontFacingWinding:", render_winding);
   method(c, "setBlendColorRed:green:blue:alpha:", render_constant);
   method(c, "setVertexBuffer:offset:atIndex:", vertex_buf);
   method(c, "setVertexBufferOffset:atIndex:", vertex_off);
   method(c, "setVertexBytes:length:atIndex:", vertex_bytes);
   method(c, "setFragmentBytes:length:atIndex:", fragment_bytes);
   method(c, "setVertexTexture:atIndex:", vertex_tex);
   method(c, "setVertexSamplerState:atIndex:", vertex_samp);
   method(c, "setFragmentBuffer:offset:atIndex:", fragment_buf);
   method(c, "setFragmentBufferOffset:atIndex:", fragment_off);
   method(c, "setFragmentTexture:atIndex:", fragment_tex);
   method(c, "setFragmentSamplerState:atIndex:", fragment_samp);
   method(c, "drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:", render_draw_indexed);
   method(c, "drawPrimitives:vertexStart:vertexCount:", render_draw);
   method(c, "setDepthBias:slopeScale:clamp:", render_bias);
   method(c, "setDepthClipMode:", render_clip);
   method(c, "endEncoding", enc_end);
   c = &classes[K_COMPUTE];
   method(c, "setComputePipelineState:", compute_state);
   method(c, "setBuffer:offset:atIndex:", compute_buf);
   method(c, "setBufferOffset:atIndex:", compute_off);
   method(c, "setBytes:length:atIndex:", compute_bytes);
   method(c, "setTexture:atIndex:", compute_tex);
   method(c, "setSamplerState:atIndex:", compute_samp);
   method(c, "dispatchThreadgroups:threadsPerThreadgroup:", compute_dispatch);
   method(c, "dispatchThreadgroupsWithIndirectBuffer:indirectBufferOffset:threadsPerThreadgroup:", compute_indirect);
   if (!gpu_old())
      method(c, "memoryBarrierWithScope:", compute_barrier);
   method(c, "endEncoding", enc_end);
}
