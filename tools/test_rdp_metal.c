/* Whether Apple's Metal takes parallel-RDP's shaders as spvg_air.c makes
 * them, and computes with them what Vulkan does: every library that
 * tools/test_rdp_air.c left in a folder (on any machine) is given to this
 * Mac's device and a pipeline state made of it, and every case of a kernel
 * there is run on the GPU, from the same buffers and to the same end.
 *
 *   test_rdp_metal <folder>
 *
 * 77 where there is no Metal device. For a Mac. C89. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <objc/message.h>
#include <objc/runtime.h>

#include "rdp_air_case.h"

extern id MTLCreateSystemDefaultDevice(void);
extern id dispatch_data_create(const void *buffer, size_t size, void *queue, void *destructor);

#define SEND(ret, params) ((ret (*) params)objc_msgSend)
#define SEL_OF(name) sel_registerName(name)

typedef struct size3 { unsigned long width, height, depth; } size3;
typedef struct region { unsigned long x, y, z; size3 size; } region;

#define M_MAX_PLACES 32
#define M_PUSH_WORDS 32u
#define M_INPUTS 16u
#define M_INPUT_BUFFER 30u
#define M_FLOAT4 31u /* (MTLVertexFormatFloat4) */
/* spvg_air.h's */
enum { M_BUFFER = 0, M_CONSTANTS, M_PUSH, M_TEXELS, M_TEXTURE };
enum { M_RGBA8_UINT = 73, M_RGBA32_UINT = 123, M_RGBA32_FLOAT = 125 };

static id device_, queue_, buffers_[M_MAX_PLACES];
static uint32_t *contents_[M_MAX_PLACES], before_[RAC_WORDS];

static id send(id o, const char *name) { return SEND(id, (id, SEL))(o, SEL_OF(name)); }

static const char *reason(id error)
{
   return error ? (const char*)send(send(error, "localizedDescription"), "UTF8String") : "no reason given";
}

static id function_of(const char *folder, const char *name, const char *ending)
{
   char path[1200];
   id data, lib, fn, error = NULL;
   void *bytes;
   long size;
   FILE *f;
   sprintf(path, "%.900s/%.200s%.20s", folder, name, ending);
   f = fopen(path, "rb");
   if (!f)
   {
      printf("FAIL %s is not there\n", path);
      return NULL;
   }
   fseek(f, 0, SEEK_END);
   size = ftell(f);
   fseek(f, 0, SEEK_SET);
   bytes = malloc((size_t)size + 1);
   if (fread(bytes, 1, (size_t)size, f) != (size_t)size)
      size = 0;
   fclose(f);
   data = dispatch_data_create(bytes, (size_t)size, NULL, NULL);
   lib  = SEND(id, (id, SEL, id, id*))(device_, SEL_OF("newLibraryWithData:error:"), data, &error);
   free(bytes);
   if (!lib)
   {
      printf("FAIL %s: %s\n", name, reason(error));
      return NULL;
   }
   fn = SEND(id, (id, SEL, id))(lib, SEL_OF("newFunctionWithName:"),
         SEND(id, (id, SEL, const char*))((id)objc_getClass("NSString"), SEL_OF("stringWithUTF8String:"), "main0"));
   if (!fn)
      printf("FAIL %s: it has no function\n", name);
   return fn;
}

/* a line of pairs.txt: a fragment function, its vertex function and what
 * each colour is, f or u */
static int take_pair(const char *folder, const char *fragment, const char *vertex, const char *colors)
{
   id description, attachments, inputs, attributes, layout, state, error = NULL;
   const id v = function_of(folder, vertex, ".metallib"), f = function_of(folder, fragment, ".metallib");
   unsigned long i;
   if (!v || !f)
      return 0;
   description = send((id)objc_getClass("MTLRenderPipelineDescriptor"), "new");
   SEND(void, (id, SEL, id))(description, SEL_OF("setVertexFunction:"), v);
   SEND(void, (id, SEL, id))(description, SEL_OF("setFragmentFunction:"), f);
   /* (what a vertex function takes is floats, from a buffer none has) */
   inputs     = send((id)objc_getClass("MTLVertexDescriptor"), "vertexDescriptor");
   attributes = send(inputs, "attributes");
   for (i = 0; i < M_INPUTS; i++)
   {
      const id to = SEND(id, (id, SEL, unsigned long))(attributes, SEL_OF("objectAtIndexedSubscript:"), i);
      SEND(void, (id, SEL, unsigned long))(to, SEL_OF("setFormat:"), M_FLOAT4);
      SEND(void, (id, SEL, unsigned long))(to, SEL_OF("setOffset:"), i * 16);
      SEND(void, (id, SEL, unsigned long))(to, SEL_OF("setBufferIndex:"), M_INPUT_BUFFER);
   }
   layout = SEND(id, (id, SEL, unsigned long))(send(inputs, "layouts"), SEL_OF("objectAtIndexedSubscript:"), M_INPUT_BUFFER);
   SEND(void, (id, SEL, unsigned long))(layout, SEL_OF("setStride:"), M_INPUTS * 16);
   SEND(void, (id, SEL, id))(description, SEL_OF("setVertexDescriptor:"), inputs);
   attachments = send(description, "colorAttachments");
   for (i = 0; colors[i]; i++)
      SEND(void, (id, SEL, unsigned long))(SEND(id, (id, SEL, unsigned long))(attachments,
               SEL_OF("objectAtIndexedSubscript:"), i), SEL_OF("setPixelFormat:"),
            colors[i] == 'u' ? M_RGBA32_UINT : M_RGBA32_FLOAT);
   state = SEND(id, (id, SEL, id, id*))(device_, SEL_OF("newRenderPipelineStateWithDescriptor:error:"), description, &error);
   if (!state)
      printf("FAIL %s with %s: %s\n", fragment, vertex, reason(error));
   return state != NULL;
}

static uint32_t next_word(FILE *f)
{
   uint32_t v = 0;
   if (fread(&v, 4, 1, f) != 1)
   {
      printf("FAIL a file of cases ends too soon\n");
      exit(1);
   }
   return v;
}

static id make_texture(int is_float)
{
   const id d = SEND(id, (id, SEL, unsigned long, unsigned long, unsigned long, signed char))
      ((id)objc_getClass("MTLTextureDescriptor"),
         SEL_OF("texture2DDescriptorWithPixelFormat:width:height:mipmapped:"), is_float ? M_RGBA32_FLOAT : M_RGBA8_UINT,
         RAC_SIDE, RAC_SIDE, 0);
   SEND(void, (id, SEL, unsigned long))(d, SEL_OF("setUsage:"), 3);
   SEND(void, (id, SEL, unsigned long))(d, SEL_OF("setStorageMode:"), 0);
   return SEND(id, (id, SEL, id))(device_, SEL_OF("newTextureWithDescriptor:"), d);
}

static unsigned long place_bytes(int is_float) { return is_float ? 16 : 4; }

/* the kernel @name and its cases: how many are other than they should be */
static int take_kernel(const char *folder, const char *name, unsigned *ran)
{
   char path[1200];
   uint32_t places[M_MAX_PLACES][3], n_places, n_cases, c, i, k, bad = 0;
   size3 threads, one;
   id state, error = NULL, textures[M_MAX_PLACES];
   const id fn = function_of(folder, name, ".metallib");
   FILE *f;
   if (!fn)
      return 1;
   state = SEND(id, (id, SEL, id, id*))(device_, SEL_OF("newComputePipelineStateWithFunction:error:"), fn, &error);
   if (!state)
   {
      printf("FAIL %s: %s\n", name, reason(error));
      return 1;
   }
   sprintf(path, "%.900s/%.200s.cases", folder, name);
   f = fopen(path, "rb");
   if (!f || next_word(f) != RAC_MAGIC)
   {
      printf("FAIL %s: no cases\n", name);
      return 1;
   }
   threads.width  = next_word(f);
   threads.height = next_word(f);
   threads.depth  = next_word(f);
   one.width = one.height = one.depth = 1;
   if (SEND(unsigned long, (id, SEL))(state, SEL_OF("maxTotalThreadsPerThreadgroup"))
         < threads.width * threads.height * threads.depth)
   {
      printf("FAIL %s: this GPU's threadgroups are too small for it\n", name);
      fclose(f);
      return 1;
   }
   n_places = next_word(f);
   for (i = 0; i < n_places; i++)
   {
      for (k = 0; k < 3; k++)
         places[i][k] = next_word(f);
      textures[i] = places[i][0] == M_TEXTURE ? make_texture(places[i][2] == 2) : NULL;
   }
   n_cases = next_word(f);
   for (c = 0; c < n_cases; c++)
   {
      const uint32_t seed = next_word(f);
      const id commands = send(queue_, "commandBuffer"), encoder = send(commands, "computeCommandEncoder");
      uint32_t push[M_PUSH_WORDS], other = 0;
      SEND(void, (id, SEL, id))(encoder, SEL_OF("setComputePipelineState:"), state);
      for (i = 0; i < n_places; i++)
      {
         const uint32_t kind = places[i][0], index = places[i][1];
         if (kind == M_PUSH)
         {
            rac_fill(push, M_PUSH_WORDS, seed, 31, 1);
            SEND(void, (id, SEL, const void*, unsigned long, unsigned long))(encoder, SEL_OF("setBytes:length:atIndex:"),
                  push, sizeof(push), index);
         }
         else if (kind == M_TEXTURE)
         {
            const int is_float = places[i][2] == 2;
            static uint32_t texels[RAC_SIDE * RAC_SIDE * 4];
            region all;
            uint32_t x, y;
            memset(texels, 0, sizeof(texels));
            for (y = 0; y < RAC_SIDE; y++)
               for (x = 0; x < RAC_SIDE; x++)
                  for (k = 0; k < 4; k++)
                  {
                     const float slope = (float)(x * (k + 1) + y * 3) / 256.0f;
                     if (is_float)
                        memcpy(&texels[(y * RAC_SIDE + x) * 4 + k], &slope, 4);
                     else
                        texels[y * RAC_SIDE + x] |= rac_texel(seed, index, x, y, 0, k) << (8 * k);
                  }
            memset(&all, 0, sizeof(all));
            all.size.width = all.size.height = RAC_SIDE;
            all.size.depth = 1;
            SEND(void, (id, SEL, region, unsigned long, const void*, unsigned long))(textures[i],
                  SEL_OF("replaceRegion:mipmapLevel:withBytes:bytesPerRow:"), all, 0, texels, RAC_SIDE * place_bytes(is_float));
            SEND(void, (id, SEL, id, unsigned long))(encoder, SEL_OF("setTexture:atIndex:"), textures[i], index);
         }
         else if (kind < M_TEXTURE)
         {
            rac_fill(contents_[index], RAC_WORDS, seed, index, kind == M_CONSTANTS);
            SEND(void, (id, SEL, id, unsigned long, unsigned long))(encoder, SEL_OF("setBuffer:offset:atIndex:"),
                  buffers_[index], 0, index);
         }
      }
      SEND(void, (id, SEL, size3, size3))(encoder, SEL_OF("dispatchThreadgroups:threadsPerThreadgroup:"), one, threads);
      send(encoder, "endEncoding");
      send(commands, "commit");
      send(commands, "waitUntilCompleted");
      if (send(commands, "error"))
      {
         printf("FAIL %s, seed %u: %s\n", name, seed, reason(send(commands, "error")));
         other++;
      }
      for (i = 0; i < n_places; i++)
      {
         const uint32_t kind = places[i][0], index = places[i][1];
         if (kind == M_PUSH || kind > M_TEXELS || !places[i][2])
            continue;
         rac_fill(before_, RAC_WORDS, seed, index, 0);
         for (k = next_word(f); k > 0; k--)
         {
            const uint32_t at = next_word(f);
            before_[at & (RAC_WORDS - 1)] = next_word(f);
         }
         for (k = 0; k < RAC_WORDS; k++)
            if (contents_[index][k] != before_[k] && !other++)
               printf("FAIL %s, seed %u: buffer %u, word %u is 0x%08x and 0x%08x on Vulkan\n", name, seed, index, k,
                     contents_[index][k], before_[k]);
      }
      for (i = 0; i < n_places; i++)
         if (places[i][0] == M_TEXTURE && places[i][2])
         {
            const int is_float = places[i][2] == 2;
            static uint32_t got[RAC_SIDE * RAC_SIDE * 4];
            region all;
            memset(&all, 0, sizeof(all));
            all.size.width = all.size.height = RAC_SIDE;
            all.size.depth = 1;
            SEND(void, (id, SEL, void*, unsigned long, region, unsigned long))(textures[i],
                  SEL_OF("getBytes:bytesPerRow:fromRegion:mipmapLevel:"), got, RAC_SIDE * place_bytes(is_float), all, 0);
            for (k = 0; k < RAC_SIDE * RAC_SIDE * 4; k++)
            {
               const uint32_t want = next_word(f), is = is_float ? got[k] : got[k / 4] >> (8 * (k & 3)) & 255u;
               if (want != is && !other++)
                  printf("FAIL %s, seed %u: texel %u, %u has 0x%x and 0x%x on Vulkan\n", name, seed, k / 4 % RAC_SIDE,
                        k / 4 / RAC_SIDE, is, want);
            }
         }
      bad += other != 0;
      (*ran)++;
   }
   fclose(f);
   if (bad)
      printf("FAIL %s: %u of %u cases\n", name, bad, n_cases);
   return bad != 0;
}

int main(int argc, char **argv)
{
   DIR *d;
   struct dirent *e;
   char path[1200], fragment[256], vertex[256], colors[16];
   unsigned kernels = 0, pairs = 0, ran = 0, bad = 0, i;
   FILE *f;
   device_ = MTLCreateSystemDefaultDevice();
   if (!device_)
   {
      printf("there is no Metal device\n");
      return 77;
   }
   if (argc < 2 || !(d = opendir(argv[1])))
   {
      printf("usage: %s <folder of libraries and cases>\n", argv[0]);
      return 2;
   }
   setvbuf(stdout, NULL, _IOLBF, 0);
   queue_ = send(device_, "newCommandQueue");
   for (i = 0; i < M_MAX_PLACES; i++)
   {
      buffers_[i]  = SEND(id, (id, SEL, unsigned long, unsigned long))(device_, SEL_OF("newBufferWithLength:options:"),
            RAC_WORDS * 4, 0);
      contents_[i] = SEND(uint32_t*, (id, SEL))(buffers_[i], SEL_OF("contents"));
   }
   while ((e = readdir(d)) != NULL)
   {
      const size_t n = strlen(e->d_name);
      id pool;
      if (n < 7 || n > 200 || strcmp(e->d_name + n - 6, ".cases"))
         continue;
      e->d_name[n - 6] = 0;
      pool = send((id)objc_getClass("NSAutoreleasePool"), "new");
      bad += take_kernel(argv[1], e->d_name, &ran) ? 1u : 0u;
      kernels++;
      send(pool, "drain");
   }
   closedir(d);
   sprintf(path, "%.900s/pairs.txt", argv[1]);
   f = fopen(path, "r");
   while (f && fscanf(f, "%255s %255s %15s", fragment, vertex, colors) == 3)
   {
      const id pool = send((id)objc_getClass("NSAutoreleasePool"), "new");
      bad += !take_pair(argv[1], fragment, vertex, colors);
      pairs++;
      send(pool, "drain");
   }
   if (f)
      fclose(f);
   {
      /* (told, not held against it: a system before Metal 2.0 is given this) */
      id error = NULL;
      const id fn = function_of(argv[1], RAC_FIRST, "");
      const id state = fn ? SEND(id, (id, SEL, id, id*))(device_,
            SEL_OF("newComputePipelineStateWithFunction:error:"), fn, &error) : NULL;
      printf("::notice::atomics in the AIR of Metal 1.1: %s\n", state ? "taken" : reason(error));
   }
   printf("rdp metal: %u kernels, %u cases, %u fragment shaders with their vertex shaders, %u failed\n", kernels, ran, pairs, bad);
   return bad || !kernels || !pairs;
}
