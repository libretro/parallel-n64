/* parallel-RDP's shaders as Metal libraries (spvg_air.c, air_writer.c): do
 * they compute what the originals do?
 *
 * Every module of the shader bank that has no 8- and 16-bit storage and no
 * subgroups, the ones outside the bank, and each of those that have
 * specialization constants again with some values of them, is translated. The
 * SPIR-V runs on Vulkan (lavapipe will do) and the AIR as this machine's
 * code (tools/metal/air_native.py, which takes the library apart as Metal
 * would and has LLVM check it), on the same buffers and textures, and every
 * word of every buffer has to come out the same: a kernel's threadgroup at a
 * time, its threads each up to the next barrier; a fragment shader over
 * 16x16 pixels, behind its vertex shader where that hands it something.
 *
 *   test_rdp_air [cases a shader] [folder for the libraries and cases]
 *
 * The folder is then what tools/test_rdp_metal.c asks a Mac about: whether
 * Apple's Metal takes the libraries, and whether its GPU gets the same.
 * Only cases that stay within their buffers go there, as Vulkan (asked to)
 * says what is past a buffer's end and Metal does not.
 *
 * It needs python3, an LLVM of 14 to 18 and a Vulkan driver. gnu89. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dlfcn.h>
#include <sys/stat.h>
#include <ucontext.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "../mupen64plus-video-paraLLEl/parallel-rdp/parallel-rdp/shaders/slangmosh.h"
#include "../mupen64plus-video-paraLLEl/parallel-rdp/parallel-rdp/upscaler_shaders.h"
#include "../mupen64plus-video-paraLLEl/parallel-rdp/d3d12/vk_on_d3d12_shaders.h"
#include "../mupen64plus-video-gliden64/src/Graphics/MetalContext/spvg_air.h"
#include "metal/mtlsim.h"
#include "rdp_air_case.h"

#define T_MAX_JOBS     256
#define T_MAX_SPECS    16
#define T_VARIANTS     6
#define T_MAX_THREADS  256
#define T_CHANGED      400u
#define T_MOST_WORDS   2000000u     /* that a threadgroup asks for */
#define T_SIDE         16u          /* of what a fragment shader draws */
#define T_PUSH_WORDS   32u
#define T_CONST_WORDS  16384u       /* a uniform buffer's: 64 KB */
#define T_STACK        (256u << 10)

static const char *folder_ = "rdp-air";
static unsigned failures_, n_cases_ = 24;

/* The texel buffers, as the renderer makes their views: by the stage and
 * the binding. */
static const spvg_air_texel texels_[] = {
   { 1, 0, 8, 1, 0 },        /* the VI's gamma table */
   { 0, 1, 32, 4, 1 },       /* and its lines */
   { 0, 2, 8, 1, 0 },
   { 1, 10, 8, 1, 0 }        /* the blender's divider */
};
/* span_setup.comp's jobs are at 1, 0 */
static const spvg_air_texel texels_compute_[] = { { 1, 0, 16, 4, 0 }, { 0, 2, 8, 1, 0 }, { 1, 10, 8, 1, 0 } };

typedef struct job
{
   char            name[64];
   const uint32_t *words;
   unsigned        count;
   spvg_spec       specs[T_MAX_SPECS];
   unsigned        n_specs;
   int             pair;             /* the vertex shader's job before it, or -1 */
   spvg_air_info   info;
   const mtlsim_function_t *fn;
   unsigned        ran, clean, changed;
} job;
static job jobs_[T_MAX_JOBS];
static int has_first_;
static unsigned n_jobs_;
static void *scratch_;

/* ---- what the native code asks for ---- */

typedef struct texture
{
   int       is_float, is_written;
   float     f[RAC_LAYERS][RAC_SIDE][RAC_SIDE][4];
   uint32_t  u[RAC_LAYERS][RAC_SIDE][RAC_SIDE][4];
} texture;

static uint32_t     sink_;
static unsigned     outside_;        /* asked for past a buffer's or texture's end */
static int          gone_;
static unsigned     asked_, raced_;
static int          undefined_;     /* an array of the shader's own, past its end */
static volatile int too_long_, in_kernel_;
static ucontext_t   main_, threads_[T_MAX_THREADS];
static unsigned     thread_, n_barriers_;
static uint8_t      done_[T_MAX_THREADS];
static char        *stacks_;

void mtlsim_error(const char *fmt, ...) { (void)fmt; }
void mtlsim_expect(_Bool is)
{
   if (!is)
   {
      printf("FAIL a call that is not as it should be\n");
      failures_++;
   }
}
void mtlsim_discard(void) { gone_ = 1; }
uint32_t *mtlsim_word(const mtlsim_words_t *b, int index)
{
   if (++asked_ > T_MOST_WORDS && !too_long_ && in_kernel_)
   {
      /* a loop over a number that is anything: this case is none */
      too_long_ = 1;
      setcontext(&main_);
   }
   if ((uint32_t)index < b->count)
      return &b->words[(uint32_t)index];
   outside_++;
   /* (where its place in bytes is past 32 bits the driver may take another) */
   if ((uint32_t)index >= 0x40000000u)
      undefined_ = 1;
   sink_ = 0;
   return &sink_;
}
int mtlsim_element(int index, int count)
{
   if ((unsigned)index < (unsigned)count)
      return index;
   undefined_ = 1;
   return 0;
}
void mtlsim_barrier(int memory, int scope)
{
   mtlsim_expect(scope == 1 && memory >= 0 && memory < 8);
   n_barriers_++;
   swapcontext(&threads_[thread_], &main_);
}
static void read_at(const texture *t, int x, int y, int layer, int level, void *out)
{
   if ((unsigned)x >= RAC_SIDE || (unsigned)y >= RAC_SIDE || (unsigned)layer >= RAC_LAYERS || level)
   {
      outside_++;
      memset(out, 0, 16);
   }
   else
      memcpy(out, t->is_float ? (const void*)t->f[layer][y][x] : (const void*)t->u[layer][y][x], 16);
}
void mtlsim_read(const void *t, int x, int y, int level, int sample, void *out)
{
   (void)sample;
   read_at((const texture*)t, x, y, 0, level, out);
}
void mtlsim_read_layer(const void *t, int x, int y, int layer, int level, void *out)
{
   read_at((const texture*)t, x, y, layer, level, out);
}
void mtlsim_write(const void *texture_, int x, int y, int level, const void *in)
{
   texture *t = (texture*)(size_t)texture_;
   if ((unsigned)x >= RAC_SIDE || (unsigned)y >= RAC_SIDE || level)
      outside_++;
   else if (t->is_float)
      memcpy(t->f[0][y][x], in, 16);
   else
   {
      unsigned k;
      for (k = 0; k < 4; k++)
      {
         const uint32_t v = ((const uint32_t*)in)[k];
         t->u[0][y][x][k] = v > 255 ? 255 : v; /* an rgba8ui image clamps */
      }
   }
}
void mtlsim_sample(const void *texture_, const void *sampler, float u, float v, int has_level, float level, void *out)
{
   /* linear, clamped to the edge */
   const texture *t = (const texture*)texture_;
   const float side = (float)RAC_SIDE, x = u * side - 0.5f, y = v * side - 0.5f;
   const float fx = (float)floor(x), fy = (float)floor(y), ax = x - fx, ay = y - fy;
   unsigned k;
#define T_AT(n) (unsigned)((n) < 0 ? 0 : (n) > (float)(RAC_SIDE - 1) ? (float)(RAC_SIDE - 1) : (n))
   const unsigned x0 = T_AT(fx), x1 = T_AT(fx + 1), y0 = T_AT(fy), y1 = T_AT(fy + 1);
   mtlsim_expect(sampler == texture_ && has_level && level == 0);
   for (k = 0; k < 4; k++)
      ((float*)out)[k] = (t->f[0][y0][x0][k] * (1 - ax) + t->f[0][y0][x1][k] * ax) * (1 - ay)
         + (t->f[0][y1][x0][k] * (1 - ax) + t->f[0][y1][x1][k] * ax) * ay;
}
int mtlsim_size(const void *t, int side, int level) { (void)t; (void)side; (void)level; return (int)RAC_SIDE; }
float mtlsim_derivative(int down, float x) { (void)down; (void)x; return 0; }
float mtlsim_sine(float x) { return (float)sin(x); }

/* ---- Vulkan ---- */

#define T_FUNCS(X) \
   X(GetDeviceQueue) X(CreateBuffer) X(GetBufferMemoryRequirements) X(AllocateMemory) X(BindBufferMemory) X(MapMemory) \
   X(CreateBufferView) X(CreateImage) X(GetImageMemoryRequirements) X(BindImageMemory) X(CreateImageView) \
   X(CreateSampler) X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreatePipelineLayout) \
   X(DestroyPipelineLayout) X(CreateShaderModule) X(DestroyShaderModule) X(CreateComputePipelines) \
   X(CreateGraphicsPipelines) X(DestroyPipeline) X(CreateRenderPass) X(DestroyRenderPass) X(CreateFramebuffer) \
   X(DestroyFramebuffer) X(CreateDescriptorPool) X(ResetDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) \
   X(CreateCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) X(QueueSubmit) \
   X(QueueWaitIdle) X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdPushConstants) X(CmdDispatchBase) X(CmdDraw) X(CmdBindVertexBuffers) \
   X(CmdBeginRenderPass) X(CmdEndRenderPass) X(CmdPipelineBarrier) X(CmdCopyBufferToImage) X(CmdCopyImageToBuffer)
#define X(name) static PFN_vk##name vk##name;
T_FUNCS(X)
#undef X

#define T_BUFFERS  16u
#define T_TEXTURES 4u
#define T_TARGETS  2u
#define T_LOCATIONS 16u

static VkDevice         dev_;
static VkQueue          queue_;
static VkCommandBuffer  cb_;
static VkDescriptorPool pool_;
static VkSampler        sampler_;
static uint32_t         memory_type_;
static VkBuffer         buffers_[T_BUFFERS], staging_, corners_;
static uint32_t        *attributes_;    /* four floats for each location, for each of three vertices */
static uint32_t        *mapped_[T_BUFFERS], *staged_;
/* a texture of each kind there is: one or an array of unsigned bytes, and one of floats */
enum { T_UINT = 0, T_UINT_ARRAY, T_FLOAT, T_KINDS };
static VkImage          images_[T_KINDS][T_TEXTURES], targets_[2][T_TARGETS];
static VkImageView      views_[T_KINDS][T_TEXTURES], target_views_[2][T_TARGETS];
static texture          textures_[T_TEXTURES];

#define T_VK(call) do { const VkResult r_ = (call); if (r_ != VK_SUCCESS) { \
   printf("FAIL %s: %d at line %d\n", #call, (int)r_, __LINE__); exit(1); } } while (0)

static VkBuffer make_buffer(VkDeviceSize bytes, VkBufferUsageFlags usage, uint32_t **mapped)
{
   VkBufferCreateInfo bi;
   VkMemoryAllocateInfo ai;
   VkMemoryRequirements need;
   VkDeviceMemory memory;
   VkBuffer b;
   void *p;
   memset(&bi, 0, sizeof(bi));
   bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   bi.size  = bytes;
   bi.usage = usage;
   T_VK(vkCreateBuffer(dev_, &bi, NULL, &b));
   vkGetBufferMemoryRequirements(dev_, b, &need);
   memset(&ai, 0, sizeof(ai));
   ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   ai.allocationSize = need.size;
   ai.memoryTypeIndex = memory_type_;
   T_VK(vkAllocateMemory(dev_, &ai, NULL, &memory));
   T_VK(vkBindBufferMemory(dev_, b, memory, 0));
   T_VK(vkMapMemory(dev_, memory, 0, VK_WHOLE_SIZE, 0, &p));
   *mapped = (uint32_t*)p;
   return b;
}

static VkImage make_image(VkFormat format, unsigned side, unsigned layers, int is_array, VkImageUsageFlags usage, VkImageView *view)
{
   VkImageCreateInfo ii;
   VkImageViewCreateInfo vi;
   VkMemoryAllocateInfo ai;
   VkMemoryRequirements need;
   VkDeviceMemory memory;
   VkImage image;
   memset(&ii, 0, sizeof(ii));
   ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   ii.imageType = VK_IMAGE_TYPE_2D;
   ii.format = format;
   ii.extent.width = ii.extent.height = side;
   ii.extent.depth = 1;
   ii.mipLevels = 1;
   ii.arrayLayers = layers;
   ii.samples = VK_SAMPLE_COUNT_1_BIT;
   ii.usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   T_VK(vkCreateImage(dev_, &ii, NULL, &image));
   vkGetImageMemoryRequirements(dev_, image, &need);
   memset(&ai, 0, sizeof(ai));
   ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   ai.allocationSize = need.size;
   ai.memoryTypeIndex = memory_type_;
   T_VK(vkAllocateMemory(dev_, &ai, NULL, &memory));
   T_VK(vkBindImageMemory(dev_, image, memory, 0));
   memset(&vi, 0, sizeof(vi));
   vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   vi.image = image;
   vi.viewType = is_array ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
   vi.format = format;
   vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   vi.subresourceRange.levelCount = 1;
   vi.subresourceRange.layerCount = layers;
   T_VK(vkCreateImageView(dev_, &vi, NULL, view));
   return image;
}

static void begin(void)
{
   VkCommandBufferBeginInfo bi;
   memset(&bi, 0, sizeof(bi));
   bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   T_VK(vkBeginCommandBuffer(cb_, &bi));
}

static void submit(void)
{
   VkSubmitInfo si;
   T_VK(vkEndCommandBuffer(cb_));
   memset(&si, 0, sizeof(si));
   si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   si.commandBufferCount = 1;
   si.pCommandBuffers = &cb_;
   T_VK(vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE));
   T_VK(vkQueueWaitIdle(queue_));
}

static void everything_waits(VkImage image, unsigned layers, VkImageLayout from, VkImageLayout to)
{
   VkMemoryBarrier mb;
   VkImageMemoryBarrier ib;
   memset(&mb, 0, sizeof(mb));
   mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
   mb.srcAccessMask = mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
   memset(&ib, 0, sizeof(ib));
   ib.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   ib.srcAccessMask = ib.dstAccessMask = mb.srcAccessMask;
   ib.oldLayout = from;
   ib.newLayout = to;
   ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   ib.image = image;
   ib.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   ib.subresourceRange.levelCount = 1;
   ib.subresourceRange.layerCount = layers;
   vkCmdPipelineBarrier(cb_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL,
         image ? 1 : 0, &ib);
}

static int start_vulkan(void)
{
   void *lib = dlopen("libvulkan.so.1", RTLD_NOW);
   PFN_vkGetInstanceProcAddr gipa;
   PFN_vkGetDeviceProcAddr gdpa;
   VkInstance instance;
   VkPhysicalDevice gpu;
   VkPhysicalDeviceMemoryProperties mp;
   VkPhysicalDeviceVulkan13Features features13;
   VkPhysicalDeviceFeatures2 features;
   VkApplicationInfo app;
   VkInstanceCreateInfo ii;
   VkDeviceQueueCreateInfo qi;
   VkDeviceCreateInfo di;
   VkCommandPoolCreateInfo pi;
   VkCommandBufferAllocateInfo ci;
   VkDescriptorPoolSize sizes[5];
   VkDescriptorPoolCreateInfo dpi;
   VkSamplerCreateInfo smi;
   uint32_t n = 1, i, k;
   float priority = 1;
   if (!lib)
      return 0;
   gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
   memset(&app, 0, sizeof(app));
   app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
   app.apiVersion = VK_API_VERSION_1_3;
   memset(&ii, 0, sizeof(ii));
   ii.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
   ii.pApplicationInfo = &app;
   T_VK(((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(&ii, NULL, &instance));
   if (((PFN_vkEnumeratePhysicalDevices)gipa(instance, "vkEnumeratePhysicalDevices"))(instance, &n, &gpu) < 0 || !n)
      return 0;
   ((PFN_vkGetPhysicalDeviceMemoryProperties)gipa(instance, "vkGetPhysicalDeviceMemoryProperties"))(gpu, &mp);
   for (i = 0; i < mp.memoryTypeCount; i++)
      if ((mp.memoryTypes[i].propertyFlags & 7u) == 7u)
         break;
   memory_type_ = i;
   memset(&qi, 0, sizeof(qi));
   qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
   qi.queueCount = 1;
   qi.pQueuePriorities = &priority;
   memset(&features13, 0, sizeof(features13));
   features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
   features13.robustImageAccess = VK_TRUE;
   memset(&features, 0, sizeof(features));
   features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
   features.pNext = &features13;
   features.features.robustBufferAccess = VK_TRUE;
   memset(&di, 0, sizeof(di));
   di.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
   di.pNext = &features;
   di.queueCreateInfoCount = 1;
   di.pQueueCreateInfos = &qi;
   T_VK(((PFN_vkCreateDevice)gipa(instance, "vkCreateDevice"))(gpu, &di, NULL, &dev_));
   gdpa = (PFN_vkGetDeviceProcAddr)gipa(instance, "vkGetDeviceProcAddr");
#define X(name) vk##name = (PFN_vk##name)gdpa(dev_, "vk" #name);
   T_FUNCS(X)
#undef X
   vkGetDeviceQueue(dev_, 0, 0, &queue_);
   memset(&pi, 0, sizeof(pi));
   pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
   memset(&ci, 0, sizeof(ci));
   ci.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   ci.commandBufferCount = 1;
   T_VK(vkCreateCommandPool(dev_, &pi, NULL, &ci.commandPool));
   T_VK(vkAllocateCommandBuffers(dev_, &ci, &cb_));
   sizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
   sizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
   sizes[2].type = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
   sizes[3].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   sizes[4].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
   for (i = 0; i < 5; i++)
      sizes[i].descriptorCount = 32;
   memset(&dpi, 0, sizeof(dpi));
   dpi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
   dpi.maxSets = 8;
   dpi.poolSizeCount = 5;
   dpi.pPoolSizes = sizes;
   T_VK(vkCreateDescriptorPool(dev_, &dpi, NULL, &pool_));
   memset(&smi, 0, sizeof(smi));
   smi.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
   smi.magFilter = smi.minFilter = VK_FILTER_LINEAR;
   smi.addressModeU = smi.addressModeV = smi.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
   T_VK(vkCreateSampler(dev_, &smi, NULL, &sampler_));
   for (i = 0; i < T_BUFFERS; i++)
      buffers_[i] = make_buffer(RAC_WORDS * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
            | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT, &mapped_[i]);
   corners_ = make_buffer(3 * T_LOCATIONS * 16, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &attributes_);
   staging_ = make_buffer(RAC_SIDE * RAC_SIDE * RAC_LAYERS * 16, VK_BUFFER_USAGE_TRANSFER_SRC_BIT
         | VK_BUFFER_USAGE_TRANSFER_DST_BIT, &staged_);
   begin();
   for (i = 0; i < T_TEXTURES; i++)
      for (k = 0; k < T_KINDS; k++)
      {
         images_[k][i] = make_image(k == T_FLOAT ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_R8G8B8A8_UINT, RAC_SIDE,
               k == T_UINT_ARRAY ? RAC_LAYERS : 1, k == T_UINT_ARRAY,
               VK_IMAGE_USAGE_SAMPLED_BIT | (k != T_UINT_ARRAY ? VK_IMAGE_USAGE_STORAGE_BIT : 0), &views_[k][i]);
         everything_waits(images_[k][i], k == T_UINT_ARRAY ? RAC_LAYERS : 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
      }
   for (i = 0; i < T_TARGETS; i++)
      for (k = 0; k < 2; k++)
      {
         targets_[k][i] = make_image(k ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32G32B32A32_SFLOAT, T_SIDE, 1, 0,
               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &target_views_[k][i]);
         everything_waits(targets_[k][i], 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
      }
   submit();
   return 1;
}

/* ---- a shader's pipeline and descriptors ---- */

typedef struct pipe
{
   VkShaderModule        modules[2];
   VkDescriptorSetLayout sets[4];
   VkPipelineLayout      layout;
   VkPipeline            pipeline;
   VkRenderPass          pass;
   VkFramebuffer         framebuffer;
   VkDescriptorSet       bound[4];
   int                   target_uint[T_TARGETS];
   unsigned              target_comps[T_TARGETS];
   unsigned              n_targets;
} pipe;

static int texture_kind(const job *j, const spvg_air_place *p)
{
   unsigned i;
   for (i = 0; i < j->fn->num_args; i++)
      if (j->fn->args[i].kind == MTLSIM_TEXTURE && j->fn->args[i].index == p->index)
         return !j->fn->args[i].uint ? T_FLOAT : j->fn->args[i].comps == 2 ? T_UINT_ARRAY : T_UINT;
   return T_UINT;
}

static int is_buffer(unsigned kind)
{
   return kind == SPVG_AIR_BUFFER || kind == SPVG_AIR_CONSTANTS || kind == SPVG_AIR_TEXELS;
}

static const spvg_air_texel *texel_of(const job *j, const spvg_air_place *p)
{
   const spvg_air_texel *t = j->info.stage == 5 ? texels_compute_ : texels_;
   while (t->set != p->set || t->binding != p->binding)
      t++;
   return t;
}

static VkDescriptorType descriptor_type(const spvg_air_place *p)
{
   return p->kind == SPVG_AIR_BUFFER ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
      : p->kind == SPVG_AIR_CONSTANTS ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
      : p->kind == SPVG_AIR_TEXELS ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER
      : p->is_written ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
}

static VkShaderModule module_of(const job *j)
{
   VkShaderModuleCreateInfo mi;
   VkShaderModule m;
   memset(&mi, 0, sizeof(mi));
   mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
   mi.codeSize = j->count * 4;
   mi.pCode = j->words;
   T_VK(vkCreateShaderModule(dev_, &mi, NULL, &m));
   return m;
}

static void stage_info(const job *j, VkShaderModule m, VkPipelineShaderStageCreateInfo *si, VkSpecializationInfo *spec,
      VkSpecializationMapEntry *entries)
{
   unsigned i;
   for (i = 0; i < j->n_specs; i++)
   {
      entries[i].constantID = j->specs[i].id;
      entries[i].offset = (uint32_t)((const char*)&j->specs[i].value - (const char*)j->specs);
      entries[i].size = 4;
   }
   memset(spec, 0, sizeof(*spec));
   spec->mapEntryCount = j->n_specs;
   spec->pMapEntries = entries;
   spec->dataSize = sizeof(j->specs);
   spec->pData = j->specs;
   memset(si, 0, sizeof(*si));
   si->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   si->stage = j->info.stage == 5 ? VK_SHADER_STAGE_COMPUTE_BIT : j->info.stage ? VK_SHADER_STAGE_FRAGMENT_BIT
      : VK_SHADER_STAGE_VERTEX_BIT;
   si->module = m;
   si->pName = "main";
   si->pSpecializationInfo = spec;
}

static void make_pipe(const job *j, pipe *p)
{
   VkDescriptorSetLayoutBinding bindings[4][SPVG_AIR_MAX_PLACES];
   VkDescriptorSetLayoutCreateInfo li;
   VkPushConstantRange push;
   VkPipelineLayoutCreateInfo pli;
   VkPipelineShaderStageCreateInfo stages[2];
   VkSpecializationInfo specs[2];
   VkSpecializationMapEntry entries[2][T_MAX_SPECS];
   VkDescriptorSetAllocateInfo ai;
   VkDescriptorBufferInfo bi[SPVG_AIR_MAX_PLACES];
   VkDescriptorImageInfo ii[SPVG_AIR_MAX_PLACES];
   static VkBufferView texel_views[T_BUFFERS][4];
   VkBufferView *view[SPVG_AIR_MAX_PLACES];
   VkWriteDescriptorSet writes[SPVG_AIR_MAX_PLACES];
   const job *vertex = j->pair >= 0 ? &jobs_[j->pair] : NULL;
   unsigned counts[4], n = 0, i, k;

   memset(p, 0, sizeof(*p));
   memset(bindings, 0, sizeof(bindings));
   memset(counts, 0, sizeof(counts));
   memset(writes, 0, sizeof(writes));
   T_VK(vkResetDescriptorPool(dev_, pool_, 0));
   for (i = 0; i < j->info.n_places; i++)
   {
      const spvg_air_place *a = &j->info.places[i];
      VkDescriptorSetLayoutBinding *b = &bindings[a->set & 3][counts[a->set & 3]];
      if (a->kind == SPVG_AIR_PUSH || a->kind == SPVG_AIR_SAMPLER)
         continue;
      counts[a->set & 3]++;
      b->binding = a->binding;
      b->descriptorType = descriptor_type(a);
      b->descriptorCount = 1;
      b->stageFlags = VK_SHADER_STAGE_ALL;
   }
   for (i = 0; i < 4; i++)
   {
      memset(&li, 0, sizeof(li));
      li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      li.bindingCount = counts[i];
      li.pBindings = bindings[i];
      T_VK(vkCreateDescriptorSetLayout(dev_, &li, NULL, &p->sets[i]));
   }
   push.stageFlags = VK_SHADER_STAGE_ALL;
   push.offset = 0;
   push.size = T_PUSH_WORDS * 4;
   memset(&pli, 0, sizeof(pli));
   pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
   pli.setLayoutCount = 4;
   pli.pSetLayouts = p->sets;
   pli.pushConstantRangeCount = 1;
   pli.pPushConstantRanges = &push;
   T_VK(vkCreatePipelineLayout(dev_, &pli, NULL, &p->layout));
   memset(&ai, 0, sizeof(ai));
   ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
   ai.descriptorPool = pool_;
   ai.descriptorSetCount = 4;
   ai.pSetLayouts = p->sets;
   T_VK(vkAllocateDescriptorSets(dev_, &ai, p->bound));
   for (i = 0; i < j->info.n_places; i++)
   {
      const spvg_air_place *a = &j->info.places[i];
      VkWriteDescriptorSet *w = &writes[n];
      if (a->kind == SPVG_AIR_PUSH || a->kind == SPVG_AIR_SAMPLER)
         continue;
      w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      w->dstSet = p->bound[a->set & 3];
      w->dstBinding = a->binding;
      w->descriptorCount = 1;
      w->descriptorType = descriptor_type(a);
      if (is_buffer(a->kind))
      {
         bi[n].buffer = buffers_[a->index];
         bi[n].offset = 0;
         bi[n].range = a->kind == SPVG_AIR_CONSTANTS ? T_CONST_WORDS * 4 : VK_WHOLE_SIZE;
         w->pBufferInfo = &bi[n];
         if (a->kind == SPVG_AIR_TEXELS)
         {
            const spvg_air_texel *t = texel_of(j, a);
            const unsigned which = t->bits == 8 ? 0 : t->bits == 16 ? 1 : 2;
            view[n] = &texel_views[a->index][which];
            if (!*view[n])
            {
               VkBufferViewCreateInfo vi;
               memset(&vi, 0, sizeof(vi));
               vi.sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO;
               vi.buffer = buffers_[a->index];
               vi.format = which == 0 ? VK_FORMAT_R8_UINT : which == 1 ? VK_FORMAT_R16G16B16A16_UINT
                  : VK_FORMAT_R32G32B32A32_SINT;
               /* (as many elements as every driver has to take) */
               vi.range = 65536 * (which == 0 ? 1 : which == 1 ? 4 : 4);
               T_VK(vkCreateBufferView(dev_, &vi, NULL, view[n]));
            }
            w->pTexelBufferView = view[n];
         }
      }
      else
      {
         ii[n].sampler = sampler_;
         ii[n].imageView = views_[texture_kind(j, a)][a->index];
         ii[n].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
         w->pImageInfo = &ii[n];
      }
      n++;
   }
   vkUpdateDescriptorSets(dev_, n, writes, 0, NULL);
   p->modules[0] = module_of(j);
   stage_info(j, p->modules[0], &stages[0], &specs[0], entries[0]);
   if (j->info.stage == 5)
   {
      VkComputePipelineCreateInfo ci;
      memset(&ci, 0, sizeof(ci));
      ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
      ci.flags = VK_PIPELINE_CREATE_DISPATCH_BASE_BIT;
      ci.stage = stages[0];
      ci.layout = p->layout;
      T_VK(vkCreateComputePipelines(dev_, VK_NULL_HANDLE, 1, &ci, NULL, &p->pipeline));
   }
   else
   {
      VkGraphicsPipelineCreateInfo gi;
      VkPipelineVertexInputStateCreateInfo input;
      VkVertexInputBindingDescription vertices;
      VkVertexInputAttributeDescription attributes[T_LOCATIONS];
      unsigned n_attributes = 0;
      VkPipelineInputAssemblyStateCreateInfo assembly;
      VkPipelineViewportStateCreateInfo viewport;
      VkPipelineRasterizationStateCreateInfo raster;
      VkPipelineMultisampleStateCreateInfo samples;
      VkPipelineColorBlendStateCreateInfo blend;
      VkPipelineColorBlendAttachmentState attachments[T_TARGETS];
      VkAttachmentDescription described[T_TARGETS];
      VkAttachmentReference refs[T_TARGETS];
      VkSubpassDescription subpass;
      VkRenderPassCreateInfo ri;
      VkFramebufferCreateInfo fi;
      VkImageView target_views[T_TARGETS];
      VkViewport vp;
      VkRect2D scissor;
      memset(attachments, 0, sizeof(attachments));
      memset(described, 0, sizeof(described));
      for (k = 0; k < j->fn->num_outs; k++)
      {
         const unsigned at = (unsigned)j->fn->outs[k].index;
         p->target_uint[at] = j->fn->outs[k].uint;
         p->target_comps[at] = (unsigned)j->fn->outs[k].comps;
         attachments[at].colorWriteMask = 15;
         described[at].format = j->fn->outs[k].uint ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32G32B32A32_SFLOAT;
         described[at].samples = VK_SAMPLE_COUNT_1_BIT;
         described[at].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
         described[at].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
         described[at].initialLayout = described[at].finalLayout = VK_IMAGE_LAYOUT_GENERAL;
         refs[at].attachment = at;
         refs[at].layout = VK_IMAGE_LAYOUT_GENERAL;
         target_views[at] = target_views_[j->fn->outs[k].uint ? 1 : 0][at];
      }
      p->n_targets = j->fn->num_outs;
      memset(&subpass, 0, sizeof(subpass));
      subpass.colorAttachmentCount = p->n_targets;
      subpass.pColorAttachments = refs;
      memset(&ri, 0, sizeof(ri));
      ri.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
      ri.attachmentCount = p->n_targets;
      ri.pAttachments = described;
      ri.subpassCount = 1;
      ri.pSubpasses = &subpass;
      T_VK(vkCreateRenderPass(dev_, &ri, NULL, &p->pass));
      memset(&fi, 0, sizeof(fi));
      fi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
      fi.renderPass = p->pass;
      fi.attachmentCount = p->n_targets;
      fi.pAttachments = target_views;
      fi.width = fi.height = T_SIDE;
      fi.layers = 1;
      T_VK(vkCreateFramebuffer(dev_, &fi, NULL, &p->framebuffer));
      p->modules[1] = module_of(vertex);
      stage_info(vertex, p->modules[1], &stages[1], &specs[1], entries[1]);
      memset(&input, 0, sizeof(input));
      input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
      vertices.binding = 0;
      vertices.stride = T_LOCATIONS * 16;
      vertices.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
      for (k = 0; k < vertex->fn->num_args; k++)
         if (vertex->fn->args[k].kind == MTLSIM_VERTEX_INPUT)
         {
            attributes[n_attributes].location = (uint32_t)vertex->fn->args[k].index;
            attributes[n_attributes].binding = 0;
            attributes[n_attributes].offset = (uint32_t)vertex->fn->args[k].index * 16;
            attributes[n_attributes++].format = vertex->fn->args[k].comps == 1 ? VK_FORMAT_R32_SFLOAT
               : vertex->fn->args[k].comps == 2 ? VK_FORMAT_R32G32_SFLOAT
               : vertex->fn->args[k].comps == 3 ? VK_FORMAT_R32G32B32_SFLOAT : VK_FORMAT_R32G32B32A32_SFLOAT;
         }
      if (n_attributes)
      {
         input.vertexBindingDescriptionCount = 1;
         input.pVertexBindingDescriptions = &vertices;
         input.vertexAttributeDescriptionCount = n_attributes;
         input.pVertexAttributeDescriptions = attributes;
      }
      memset(&assembly, 0, sizeof(assembly));
      assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
      assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      vp.x = vp.y = vp.minDepth = 0;
      vp.width = vp.height = (float)T_SIDE;
      vp.maxDepth = 1;
      scissor.offset.x = scissor.offset.y = 0;
      scissor.extent.width = scissor.extent.height = T_SIDE;
      memset(&viewport, 0, sizeof(viewport));
      viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
      viewport.viewportCount = viewport.scissorCount = 1;
      viewport.pViewports = &vp;
      viewport.pScissors = &scissor;
      memset(&raster, 0, sizeof(raster));
      raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
      raster.lineWidth = 1;
      memset(&samples, 0, sizeof(samples));
      samples.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
      samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
      memset(&blend, 0, sizeof(blend));
      blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
      blend.attachmentCount = p->n_targets;
      blend.pAttachments = attachments;
      memset(&gi, 0, sizeof(gi));
      gi.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
      gi.stageCount = 2;
      gi.pStages = stages;
      gi.pVertexInputState = &input;
      gi.pInputAssemblyState = &assembly;
      gi.pViewportState = &viewport;
      gi.pRasterizationState = &raster;
      gi.pMultisampleState = &samples;
      gi.pColorBlendState = &blend;
      gi.layout = p->layout;
      gi.renderPass = p->pass;
      T_VK(vkCreateGraphicsPipelines(dev_, VK_NULL_HANDLE, 1, &gi, NULL, &p->pipeline));
   }
}

static void drop_pipe(pipe *p)
{
   unsigned i;
   vkDestroyPipeline(dev_, p->pipeline, NULL);
   vkDestroyPipelineLayout(dev_, p->layout, NULL);
   for (i = 0; i < 4; i++)
      vkDestroyDescriptorSetLayout(dev_, p->sets[i], NULL);
   for (i = 0; i < 2; i++)
      if (p->modules[i])
         vkDestroyShaderModule(dev_, p->modules[i], NULL);
   if (p->pass)
   {
      vkDestroyFramebuffer(dev_, p->framebuffer, NULL);
      vkDestroyRenderPass(dev_, p->pass, NULL);
   }
}

/* ---- a case ---- */

static uint32_t        before_[T_BUFFERS][RAC_WORDS], native_[T_BUFFERS][RAC_WORDS], push_[T_PUSH_WORDS];
static uint32_t        written_there_[T_TEXTURES][RAC_SIDE][RAC_SIDE];
static mtlsim_words_t  words_[T_BUFFERS + 1];
static float           drawn_[T_TARGETS][T_SIDE][T_SIDE][4];

/* what each argument that is a pointer is, for the function @j */
static void resources_of(const job *j, void **res)
{
   unsigned i, k, n = 0;
   for (i = 0; i < j->fn->num_args; i++)
   {
      const mtlsim_arg_t *a = &j->fn->args[i];
      if (a->kind == MTLSIM_WORDS)
      {
         for (k = 0; k < j->info.n_places; k++)
            if (j->info.places[k].kind == SPVG_AIR_PUSH && j->info.places[k].index == a->index)
               break;
         res[n++] = k < j->info.n_places ? &words_[T_BUFFERS] : &words_[a->index];
      }
      else if (a->kind == MTLSIM_TEXTURE || a->kind == MTLSIM_SAMPLER)
         res[n++] = &textures_[a->index];
   }
}

typedef struct group_run
{
   const job *j;
   void      *res[64];
   uint32_t   group[3];
} group_run;
static group_run run_;

static void one_thread(void)
{
   const uint32_t *size = run_.j->info.local_size;
   const unsigned me = thread_;
   uint32_t in[16][4], local[3];
   float out[4];
   unsigned i, k, n = 0;
   local[0] = me % size[0];
   local[1] = me / size[0] % size[1];
   local[2] = me / (size[0] * size[1]);
   memset(in, 0, sizeof(in));
   for (i = 0; i < run_.j->fn->num_args; i++)
      if (run_.j->fn->args[i].kind == MTLSIM_THREAD)
      {
         const int what = run_.j->fn->args[i].index;
         for (k = 0; k < 3; k++)
            in[n][k] = what == 0 ? run_.group[k] * size[k] + local[k] : what == 1 ? run_.group[k] : what == 2 ? local[k] : me;
         n++;
      }
   run_.j->fn->run((const float*)in, run_.res, out);
   done_[me] = 1;
}

/* @backwards: the last thread first, which is the same unless one reads
 * or writes over what another writes */
static void native_group(const job *j, const uint32_t *group, int backwards)
{
   unsigned at;
   const unsigned n = j->info.local_size[0] * j->info.local_size[1] * j->info.local_size[2];
   unsigned left = n;
   static unsigned waited;
   waited = 0;
   run_.j = j;
   resources_of(j, run_.res);
   memcpy(run_.group, group, sizeof(run_.group));
   memset(done_, 0, sizeof(done_));
   for (thread_ = 0; thread_ < n; thread_++)
   {
      getcontext(&threads_[thread_]);
      threads_[thread_].uc_stack.ss_sp = stacks_ + (size_t)thread_ * T_STACK;
      threads_[thread_].uc_stack.ss_size = T_STACK;
      threads_[thread_].uc_link = &main_;
      makecontext(&threads_[thread_], one_thread, 0);
   }
   asked_ = 0;
   too_long_ = 0;
   in_kernel_ = 1;
   /* every thread up to the barrier, then every one on from it */
   while (left && !too_long_)
   {
      const unsigned had = left;
      for (at = 0; at < n && !too_long_; at++)
         if (!done_[thread_ = backwards ? n - 1 - at : at])
         {
            swapcontext(&main_, &threads_[thread_]);
            left -= done_[thread_];
         }
      if (left && left != had)
         waited++;
   }
   in_kernel_ = 0;
   if (waited && !too_long_)
   {
      printf("FAIL %s: threads ended while others were at a barrier\n", j->name);
      failures_++;
   }
}

/* A case for what random addresses do: two threads at one word, where who
 * was first shows, has no right answer. Whether this one is none of those;
 * the buffers are then as the threads left them, the first thread first. */
static int in_any_order(const job *j, const uint32_t *group)
{
   static uint32_t kept[T_BUFFERS][RAC_WORDS];
   unsigned i, outside;
   int same = 1;
   native_group(j, group, 1);
   if (too_long_)
      return 0;
   for (i = 0; i < T_BUFFERS; i++)
   {
      memcpy(kept[i], native_[i], sizeof(kept[i]));
      memcpy(native_[i], before_[i], sizeof(kept[i]));
   }
   outside = outside_;
   native_group(j, group, 0);
   for (i = 0; i < T_BUFFERS; i++)
      same &= !memcmp(kept[i], native_[i], sizeof(kept[i]));
   return same && outside == outside_ - outside;
}

/* the triangle of @vertex over the target, @j at each pixel in it */
static void native_draw(const job *j, const job *vertex)
{
   float corners[3][12][4], in[16][4], out[8][4];
   void *res[64], *vertex_res[64];
   unsigned i, k, n, x, y, v;
   double area;
   resources_of(j, res);
   resources_of(vertex, vertex_res);
   for (v = 0; v < 3; v++)
   {
      memset(in, 0, sizeof(in));
      for (i = 0; i < vertex->fn->num_args; i++)
         if (vertex->fn->args[i].kind == MTLSIM_VERTEX_ID)
            memcpy(in[i], &v, 4);
         else if (vertex->fn->args[i].kind == MTLSIM_VERTEX_INPUT)
            memcpy(in[i], &attributes_[(v * T_LOCATIONS + (unsigned)vertex->fn->args[i].index) * 4], 16);
      vertex->fn->run((const float*)in, vertex_res, corners[v][0]);
      /* on the target: Metal's clip space has y up */
      corners[v][0][0] = (corners[v][0][0] / corners[v][0][3] * 0.5f + 0.5f) * (float)T_SIDE;
      corners[v][0][1] = (0.5f - corners[v][0][1] / corners[v][0][3] * 0.5f) * (float)T_SIDE;
   }
   for (i = 0; i < T_TARGETS; i++)
      for (y = 0; y < T_SIDE; y++)
         for (x = 0; x < T_SIDE; x++)
            for (k = 0; k < 4; k++)
               drawn_[i][y][x][k] = 7;
#define T_EDGE(a, b, px, py) (((double)corners[b][0][0] - corners[a][0][0]) * ((py) - corners[a][0][1]) \
      - ((double)corners[b][0][1] - corners[a][0][1]) * ((px) - corners[a][0][0]))
   area = T_EDGE(0, 1, corners[2][0][0], corners[2][0][1]);
   for (y = 0; y < T_SIDE; y++)
      for (x = 0; x < T_SIDE; x++)
      {
         const double px = x + 0.5, py = y + 0.5;
         const double a = T_EDGE(1, 2, px, py) / area, b = T_EDGE(2, 0, px, py) / area, c = 1 - a - b;
         if (!(a >= 0 && b >= 0 && c >= 0))
            continue;
         memset(in, 0, sizeof(in));
         for (i = 0, n = 0; i < j->fn->num_args; i++)
         {
            if (j->fn->args[i].kind == MTLSIM_POSITION)
            {
               in[n][0] = (float)px;
               in[n][1] = (float)py;
               in[n][2] = (float)(a * corners[0][0][2] / corners[0][0][3] + b * corners[1][0][2] / corners[1][0][3]
                     + c * corners[2][0][2] / corners[2][0][3]);
               in[n++][3] = 1;
            }
            else if (j->fn->args[i].kind == MTLSIM_VARYING)
            {
               for (v = 0; v < vertex->fn->num_outs; v++)
                  if (vertex->fn->outs[v].kind == MTLSIM_VARYING && !strcmp(vertex->fn->outs[v].name, j->fn->args[i].name))
                     for (k = 0; k < 4; k++)
                        in[n][k] = (float)(a * corners[0][v][k] + b * corners[1][v][k] + c * corners[2][v][k]);
               n++;
            }
         }
         gone_ = 0;
         j->fn->run((const float*)in, res, out[0]);
         if (gone_)
            continue;
         for (i = 0; i < j->fn->num_outs; i++)
            memcpy(drawn_[j->fn->outs[i].index][y][x], out[i], 16);
      }
}

static void fill(const job *j, uint32_t seed)
{
   unsigned i, x, y, l, k;
   for (i = 0; i < j->info.n_places; i++)
   {
      const spvg_air_place *p = &j->info.places[i];
      if (is_buffer(p->kind))
      {
         rac_fill(before_[p->index], RAC_WORDS, seed, p->index, p->kind == SPVG_AIR_CONSTANTS);
         memcpy(mapped_[p->index], before_[p->index], RAC_WORDS * 4);
         memcpy(native_[p->index], before_[p->index], RAC_WORDS * 4);
         words_[p->index].words = native_[p->index];
         words_[p->index].count = p->kind == SPVG_AIR_CONSTANTS ? T_CONST_WORDS : RAC_WORDS;
         if (p->kind == SPVG_AIR_TEXELS && texel_of(j, p)->bits == 8)
            words_[p->index].count = 65536 / 4;
      }
      else if (p->kind == SPVG_AIR_TEXTURE)
      {
         texture *t = &textures_[p->index];
         const int kind = texture_kind(j, p);
         const unsigned layers = kind == T_UINT_ARRAY ? RAC_LAYERS : 1;
         VkBufferImageCopy copy;
         t->is_float = kind == T_FLOAT;
         for (l = 0; l < layers; l++)
            for (y = 0; y < RAC_SIDE; y++)
               for (x = 0; x < RAC_SIDE; x++)
               {
                  uint32_t packed = 0;
                  for (k = 0; k < 4; k++)
                  {
                     t->u[l][y][x][k] = rac_texel(seed, p->index, x, y, l, k);
                     packed |= t->u[l][y][x][k] << (8 * k);
                     /* (a slope, so where it is read exactly does not show) */
                     t->f[l][y][x][k] = (float)(x * (k + 1) + y * 3) / 256.0f;
                  }
                  if (kind == T_FLOAT)
                     memcpy(&staged_[(y * RAC_SIDE + x) * 4], t->f[l][y][x], 16);
                  else
                     staged_[(l * RAC_SIDE + y) * RAC_SIDE + x] = packed;
               }
         memset(&copy, 0, sizeof(copy));
         copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
         copy.imageSubresource.layerCount = layers;
         copy.imageExtent.width = copy.imageExtent.height = RAC_SIDE;
         copy.imageExtent.depth = 1;
         begin();
         vkCmdCopyBufferToImage(cb_, staging_, images_[kind][p->index], VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
         everything_waits(VK_NULL_HANDLE, 1, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
         submit();
      }
   }
   rac_fill(push_, T_PUSH_WORDS, seed, 31, 1);
   if (j->info.stage != 5 && jobs_[j->pair].fn->num_outs > 1)
   {
      /* What the upscaler's passes are told: an image of this size, the
       * triangle over all of it, whether there is a frame before; then
       * places in it, then small numbers. The first attribute is a
       * triangle over all of it too, and any other one thing for all of a
       * triangle. */
      float f[8];
      f[0] = f[1] = 1.0f / (float)T_SIDE;
      f[2] = (seed & 1u) ? -1.0f : -2.0f;
      f[3] = (float)(seed % 3u);
      for (i = 4; i < 8; i++)
         f[i] = (float)(push_[i] & 31u) / 2.0f;
      if (strncmp(jobs_[j->pair].name, "upscaler", 8))
         for (i = 0; i < 4; i++)
            f[i] = (float)(push_[i] & 63u) / 32.0f + 0.03f;
      memcpy(push_, f, sizeof(f));
      for (l = 0; l < 3; l++)
         for (i = 0; i < T_LOCATIONS; i++)
            for (k = 0; k < 4; k++)
            {
               const float a = i ? (float)(rac_texel(seed, i, 0, 0, 0, k) & 15u) / 4.0f + 0.25f
                  : (l == 1 && k == 0) || (l == 2 && k == 1) ? 2.0f * (float)T_SIDE : k > 1 ? 0.5f : 0.0f;
               memcpy(&attributes_[(l * T_LOCATIONS + i) * 4 + k], &a, 4);
            }
   }
   words_[T_BUFFERS].words = push_;
   words_[T_BUFFERS].count = T_PUSH_WORDS;
}

/* the images the shader wrote or drew, for this side to read */
static void fetch_image(VkImage image, unsigned side)
{
   VkBufferImageCopy copy;
   memset(&copy, 0, sizeof(copy));
   copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   copy.imageSubresource.layerCount = 1;
   copy.imageExtent.width = copy.imageExtent.height = side;
   copy.imageExtent.depth = 1;
   begin();
   vkCmdCopyImageToBuffer(cb_, image, VK_IMAGE_LAYOUT_GENERAL, staging_, 1, &copy);
   submit();
}

static void put32(FILE *f, uint32_t v) { fwrite(&v, 4, 1, f); }

static int compare_kernel(job *j, uint32_t seed, FILE *keep)
{
   unsigned i, k, x, y;
   int same = 1;
   for (i = 0; i < j->info.n_places; i++)
   {
      const spvg_air_place *p = &j->info.places[i];
      unsigned changed = 0;
      if (!is_buffer(p->kind))
         continue;
      for (k = 0; k < RAC_WORDS; k++)
      {
         if (mapped_[p->index][k] != native_[p->index][k] && same)
         {
            printf("FAIL %s, seed %u: set %u binding %u, word %u: 0x%08x is 0x%08x on Vulkan (0x%08x before)\n", j->name, seed,
                  p->set, p->binding, k, native_[p->index][k], mapped_[p->index][k], before_[p->index][k]);
            same = 0;
         }
         changed += mapped_[p->index][k] != before_[p->index][k];
      }
      j->changed += changed;
      if (p->is_written && keep)
      {
         put32(keep, changed);
         for (k = 0; k < RAC_WORDS; k++)
            if (mapped_[p->index][k] != before_[p->index][k])
            {
               put32(keep, k);
               put32(keep, mapped_[p->index][k]);
            }
      }
      if (changed && !p->is_written)
      {
         printf("FAIL %s: set %u binding %u is said to be only read\n", j->name, p->set, p->binding);
         same = 0;
      }
   }
   for (i = 0; i < j->info.n_places; i++)
   {
      const spvg_air_place *p = &j->info.places[i];
      const int kind = texture_kind(j, p);
      if (p->kind != SPVG_AIR_TEXTURE || !p->is_written)
         continue;
      fetch_image(images_[kind][p->index], RAC_SIDE);
      for (y = 0; y < RAC_SIDE; y++)
         for (x = 0; x < RAC_SIDE; x++)
         {
            const uint32_t *u = textures_[p->index].u[0][y][x];
            const uint32_t *there = &staged_[(y * RAC_SIDE + x) * (kind == T_FLOAT ? 4 : 1)];
            const int is = kind == T_FLOAT ? !memcmp(there, textures_[p->index].f[0][y][x], 16)
               : there[0] == (u[0] | u[1] << 8 | u[2] << 16 | u[3] << 24);
            if (!is && same)
            {
               printf("FAIL %s, seed %u: the texture at %u, %u is 0x%08x on Vulkan\n", j->name, seed, x, y, there[0]);
               same = 0;
            }
            if (kind != T_FLOAT)
               j->changed += there[0] != written_there_[p->index][y][x];
            else
               j->changed++;
            if (keep)
               for (k = 0; k < 4; k++)
                  put32(keep, kind == T_FLOAT ? there[k] : there[0] >> (8 * k) & 255u);
         }
   }
   return same;
}

static int compare_drawn(job *j, const pipe *p, uint32_t seed)
{
   unsigned i, x, y, k, other = 0;
   for (i = 0; i < p->n_targets; i++)
   {
      fetch_image(targets_[p->target_uint[i] ? 1 : 0][i], T_SIDE);
      for (y = 0; y < T_SIDE; y++)
         for (x = 0; x < T_SIDE; x++)
            for (k = 0; k < p->target_comps[i]; k++)
            {
               const uint32_t there = staged_[(y * T_SIDE + x) * 4 + k];
               float f;
               int is;
               memcpy(&f, &there, 4);
               if (p->target_uint[i])
               {
                  const uint32_t seven = 7;
                  is = !memcmp(&there, &drawn_[i][y][x][k], 4) || (drawn_[i][y][x][k] == 7.0f && there == seven);
                  j->changed += there != seven;
               }
               else
               {
                  is = fabs(f - drawn_[i][y][x][k]) <= 0.002 + 1e-4 * fabs(f) || f == drawn_[i][y][x][k] || (f != f && drawn_[i][y][x][k] != drawn_[i][y][x][k]);
                  j->changed += f != 7.0f;
               }
               if (!is && !other++)
                  printf("%s, seed %u: target %u at %u, %u component %u: %g is %g (0x%08x) on Vulkan\n", j->name, seed, i,
                        x, y, k, drawn_[i][y][x][k], f, there);
            }
   }
   /* (a pixel on the edge of a triangle can be either's) */
   if (other > (jobs_[j->pair].fn->num_outs > 1 ? T_SIDE * 4 : 0u))
   {
      printf("FAIL %s, seed %u: %u values are others\n", j->name, seed, other);
      return 0;
   }
   return 1;
}

static void run_job(job *j)
{
   char path[512];
   pipe p;
   FILE *keep = NULL;
   unsigned c, i, x, y, bad = 0;
   long at_count = 0;
   if (j->info.stage == 0)
      return;
   make_pipe(j, &p);
   if (j->info.stage == 5)
   {
      sprintf(path, "%.300s/%.100s.cases", folder_, j->name);
      keep = fopen(path, "wb");
      put32(keep, RAC_MAGIC);
      for (i = 0; i < 3; i++)
         put32(keep, j->info.local_size[i]);
      put32(keep, j->info.n_places);
      for (i = 0; i < j->info.n_places; i++)
      {
         put32(keep, j->info.places[i].kind);
         put32(keep, j->info.places[i].index);
         /* (2: a texture of floats) */
         put32(keep, j->info.places[i].is_written && j->info.places[i].kind == SPVG_AIR_TEXTURE
               && texture_kind(j, &j->info.places[i]) == T_FLOAT ? 2 : j->info.places[i].is_written);
      }
      at_count = ftell(keep);
      put32(keep, 0);
   }
   /* (more, where few of them get as far as to write) */
   for (c = 0; (c < n_cases_ || (c < n_cases_ * 48 && j->changed < T_CHANGED)) && bad < 3; c++)
   {
      const uint32_t seed = c * 7u + 1u + (c >> 2);
      uint32_t state = seed, group[3];
      int same, is_kept;
      /* every other one is the first threadgroup, which a Mac can be asked for alone */
      for (i = 0; i < 3; i++)
         group[i] = (c & 1u) ? rac_next(&state) >> 24 & (i < 2 ? 31u : 3u) : 0;
      fill(j, seed);
      for (i = 0; i < T_TEXTURES; i++)
         for (y = 0; y < RAC_SIDE; y++)
            for (x = 0; x < RAC_SIDE; x++)
            {
               const uint32_t *u = textures_[i].u[0][y][x];
               written_there_[i][y][x] = u[0] | u[1] << 8 | u[2] << 16 | u[3] << 24;
            }
      outside_ = 0;
      undefined_ = 0;
      if (j->info.stage != 5)
         native_draw(j, &jobs_[j->pair]);
      else if (!in_any_order(j, group) || too_long_ || undefined_)
      {
         too_long_ = 0;
         raced_++;
         continue;
      }
      begin();
      vkCmdBindDescriptorSets(cb_, j->info.stage == 5 ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS,
            p.layout, 0, 4, p.bound, 0, NULL);
      vkCmdPushConstants(cb_, p.layout, VK_SHADER_STAGE_ALL, 0, sizeof(push_), push_);
      if (j->info.stage == 5)
      {
         vkCmdBindPipeline(cb_, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
         vkCmdDispatchBase(cb_, group[0], group[1], group[2], 1, 1, 1);
      }
      else
      {
         VkRenderPassBeginInfo bi;
         VkClearValue clear[T_TARGETS];
         const VkDeviceSize none = 0;
         for (i = 0; i < T_TARGETS * 4; i++)
            if (p.target_uint[i / 4])
               clear[i / 4].color.uint32[i % 4] = 7;
            else
               clear[i / 4].color.float32[i % 4] = 7;
         memset(&bi, 0, sizeof(bi));
         bi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
         bi.renderPass = p.pass;
         bi.framebuffer = p.framebuffer;
         bi.renderArea.extent.width = bi.renderArea.extent.height = T_SIDE;
         bi.clearValueCount = p.n_targets;
         bi.pClearValues = clear;
         vkCmdBeginRenderPass(cb_, &bi, VK_SUBPASS_CONTENTS_INLINE);
         vkCmdBindPipeline(cb_, VK_PIPELINE_BIND_POINT_GRAPHICS, p.pipeline);
         vkCmdBindVertexBuffers(cb_, 0, 1, &corners_, &none);
         vkCmdDraw(cb_, 3, 1, 0, 0);
         vkCmdEndRenderPass(cb_);
      }
      everything_waits(VK_NULL_HANDLE, 1, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
      submit();
      is_kept = keep && !(c & 1u) && !outside_;
      if (is_kept)
         put32(keep, seed);
      same = j->info.stage == 5 ? compare_kernel(j, seed, is_kept ? keep : NULL) : compare_drawn(j, &p, seed);
      j->ran++;
      j->clean += is_kept;
      bad += !same;
      failures_ += !same;
   }
   if (keep)
   {
      fseek(keep, at_count, SEEK_SET);
      put32(keep, j->clean);
      fclose(keep);
   }
   drop_pipe(&p);
}

/* ---- the shaders ---- */

static unsigned module_words(const uint32_t *w, unsigned left, int *usable)
{
   unsigned at = 5;
   *usable = 1;
   while (at < left && w[at] != 0x07230203u)
   {
      const unsigned op = w[at] & 0xffffu, count = w[at] >> 16;
      if (!count)
         break;
      if (op == 17 && w[at + 1] != 1 && w[at + 1] != 46)
         *usable = 0;
      at += count;
   }
   return at;
}

static unsigned stage_of(const uint32_t *words, unsigned count)
{
   unsigned at;
   for (at = 5; at < count; at += words[at] >> 16)
      if ((words[at] & 0xffffu) == 15)
         return words[at + 1];
   return 5;
}

/* A value for the specialization constant @id of a shader that has @n of
 * them, as the renderer could give: RDRAM's size is an eighth of the
 * buffers here (what is known of its words comes after it), the samples of a pixel are 1 or 4, a format or a scale is small and
 * what the rasterizer has of its state (its constants 2 to 7) is anything. */
static uint32_t spec_value(unsigned stage, unsigned n, uint32_t id, uint32_t standard, int is_size, int is_rasterizer,
      unsigned variant, uint32_t *state)
{
   const uint32_t x = rac_next(state);
   if (is_size)
      return variant == 2 ? 1 : 8;
   if (standard >= 0xfffffffeu)
      return x >> 31;
   if (stage == 5 && id == 0 && (standard == 8388608u || (!standard && n > 2)))
      return RAC_WORDS / 2;
   if (standard == 1 && id == 4)
      return x >> 31 ? 4 : 1;
   if (standard)
      return standard;
   return is_rasterizer || (stage == 4 && id == 1) ? x : x >> 30;
}

/* A shader, and again with other specialization constants. */
static void add(const uint32_t *words, unsigned count, const char *name, int pair)
{
   uint32_t spec_of[4096][2], default_of[T_MAX_SPECS], id_of_spec[T_MAX_SPECS], sizes[3], state = 77;
   unsigned n_spec_of = 0, n = 0, at, v, first, i, k, n_sizes = 0;
   uint32_t size_id = 0;
   const unsigned stage = stage_of(words, count);
   int is_rasterizer = 0;
   for (at = 5; at < count; at += words[at] >> 16)
   {
      const uint32_t *w = &words[at];
      const unsigned op = w[0] & 0xffffu;
      if (op == 71 && w[2] == 1 && n_spec_of < 4096)
      {
         spec_of[n_spec_of][0] = w[1];
         spec_of[n_spec_of++][1] = w[3];
      }
      if (op == 71 && w[2] == 11 && w[3] == 25)
         size_id = w[1];
      if (op == 51 && w[2] == size_id)
         for (n_sizes = 0; n_sizes < 3; n_sizes++)
            sizes[n_sizes] = w[3 + n_sizes];
      if ((op == 48 || op == 49 || op == 50) && n < T_MAX_SPECS)
         for (i = 0; i < n_spec_of; i++)
            if (spec_of[i][0] == w[2])
            {
               id_of_spec[n] = w[2];
               default_of[n] = op == 50 ? w[3] : op == 48 ? 0xfffffffeu : 0xffffffffu;   /* (true, false) */
               jobs_[n_jobs_].specs[n++].id = spec_of[i][1];
               is_rasterizer |= spec_of[i][1] == 5 && op == 50 && !w[3];
            }
   }
   first = n_jobs_;
   for (v = 0; v < (n ? T_VARIANTS : 1u) && n_jobs_ < T_MAX_JOBS; v++)
   {
      job *j = &jobs_[n_jobs_];
      static air_blob blob;
      char path[512];
      FILE *f;
      unsigned op, used = 0;
      for (i = 0; i < 8; i++)
         rac_next(&state);
      if (v)
         memcpy(j->specs, jobs_[first].specs, sizeof(j->specs));
      for (i = 0; v && i < n; i++)
      {
         int is_size = 0;
         for (k = 0; k < n_sizes; k++)
            is_size |= sizes[k] == id_of_spec[i];
         j->specs[used].id = jobs_[first].specs[i].id;
         j->specs[used].value = spec_value(stage, n, j->specs[used].id, default_of[i], is_size, is_rasterizer, v, &state);
         used++;
      }
      if (!v)
      {
         /* (kept for the others to copy the ids of; none is given) */
         j->n_specs = 0;
      }
      else
         j->n_specs = used;
      for (i = first + 1; v && i < n_jobs_; i++)
         if (!memcmp(jobs_[i].specs, j->specs, sizeof(j->specs)))
            break;
      if (v && i < n_jobs_)
         continue;             /* the same again */
      sprintf(j->name, v ? "%.40s_%u" : "%.40s", name, v);
      j->words = words;
      j->count = count;
      j->pair = pair;
      if (spvg_air_from_spirv(scratch_, words, count, AIR_MACOS_10_13, j->specs, j->n_specs,
               stage == 5 ? texels_compute_ : texels_, stage == 5 ? 3 : 4,
               &j->info, &blob))
      {
         const int line = spvg_air_refused_at(scratch_, &op);
         printf("FAIL %s: refused at line %d, opcode %u\n", j->name, line, op);
         failures_++;
         continue;
      }
      sprintf(path, "%.300s/%s.metallib", folder_, j->name);
      f = fopen(path, "wb");
      if (!f || fwrite(blob.air_data, 1, blob.air_size, f) != blob.air_size)
      {
         printf("FAIL %s cannot be written\n", path);
         exit(1);
      }
      fclose(f);
      if (stage == 5 && !has_first_)
      {
         /* one with atomics as a system before Metal 2.0 is given it: whether
          * a newer one takes that is told, too, by tools/test_rdp_metal.c */
         static air_blob first;
         spvg_air_info info;
         if (!spvg_air_from_spirv(scratch_, words, count, AIR_MACOS, j->specs, j->n_specs, texels_compute_, 3, &info, &first)
               && (first.air_size != blob.air_size || memcmp(first.air_data, blob.air_data, first.air_size)))
         {
            sprintf(path, "%.300s/" RAC_FIRST, folder_);
            f = fopen(path, "wb");
            has_first_ = f && fwrite(first.air_data, 1, first.air_size, f) == first.air_size;
            if (f)
               fclose(f);
         }
      }
      n_jobs_++;
   }
}

int main(int argc, char **argv)
{
   const unsigned total = (unsigned)(sizeof(spirv_bank) / sizeof(spirv_bank[0]));
   unsigned at = 0, i, clean = 0, ran = 0;
   int last_vertex = -1, first_vertex = -1;
   char *command;
   size_t length;
   void *lib;
   const mtlsim_function_t *fns;
   FILE *pairs;

   if (argc > 1)
      n_cases_ = (unsigned)atoi(argv[1]);
   if (argc > 2)
      folder_ = argv[2];
   mkdir(folder_, 0777);
   (void)reflection_bank;
   scratch_ = malloc(spvg_air_scratch_size());
   stacks_ = (char*)malloc((size_t)T_MAX_THREADS * T_STACK);
   if (!start_vulkan())
   {
      printf("FAIL there is no Vulkan\n");
      return 1;
   }
   /* (a vertex shader comes before the fragment shaders it is for) */
   while (at < total)
   {
      static const char *const stages[6] = { "vert", "", "", "", "frag", "comp" };
      int usable;
      const unsigned words = module_words(spirv_bank + at, total - at, &usable);
      if (usable)
      {
         const unsigned stage = stage_of(spirv_bank + at, words);
         char name[64];
         sprintf(name, "rdp_%u_%s", at, stages[stage]);
         if (stage == 0)
            last_vertex = (int)n_jobs_;
         if (first_vertex < 0)
            first_vertex = last_vertex; /* (the one over all of the target) */
         add(spirv_bank + at, words, name, stage == 4 ? last_vertex : -1);
      }
      at += words;
   }
#define T_ADD(array, pair) add(array, (unsigned)(sizeof(array) / 4), #array, pair)
   T_ADD(upscaler_color_comp, -1);
   T_ADD(vi_scale_fold_frag, first_vertex);
   last_vertex = (int)n_jobs_;
   T_ADD(vkd12_blit_vert, -1);
   T_ADD(vkd12_blit_frag, last_vertex);
   last_vertex = (int)n_jobs_;
   T_ADD(upscaler_motion_vert, -1);
   T_ADD(upscaler_motion_frag, last_vertex);
   last_vertex = (int)n_jobs_;
   T_ADD(upscaler_outline_vert, -1);
   T_ADD(upscaler_writer_frag, last_vertex);
   T_ADD(upscaler_seen_frag, last_vertex);
   T_ADD(upscaler_steps_frag, last_vertex);

   length = 256;
   command = (char*)malloc(length + n_jobs_ * 512);
   sprintf(command, "python3 tools/metal/air_native.py %.200s/native.so", folder_);
   for (i = 0; i < n_jobs_; i++)
      sprintf(command + strlen(command), " %.300s/%s.metallib", folder_, jobs_[i].name);
   if (system(command))
   {
      printf("FAIL the libraries are not what they should be\n");
      return 1;
   }
   sprintf(command, "%s%.200s/native.so", folder_[0] == '/' ? "" : "./", folder_);
   lib = dlopen(command, RTLD_NOW);
   if (!lib)
   {
      printf("FAIL %s\n", dlerror());
      return 1;
   }
   fns = (const mtlsim_function_t*)dlsym(lib, "mtlsim_functions");
   for (i = 0; i < n_jobs_; i++)
      jobs_[i].fn = &fns[i];
   /* which fragment function goes with which vertex function, for the Mac,
    * and what each of its colours is */
   sprintf(command, "%.200s/pairs.txt", folder_);
   pairs = fopen(command, "w");
   for (i = 0; i < n_jobs_ && pairs; i++)
      if (jobs_[i].info.stage == 4)
      {
         char colors[9];
         unsigned k;
         memset(colors, 0, sizeof(colors));
         for (k = 0; k < jobs_[i].fn->num_outs; k++)
            colors[jobs_[i].fn->outs[k].index & 7] = jobs_[i].fn->outs[k].uint ? 'u' : 'f';
         fprintf(pairs, "%s %s %s\n", jobs_[i].name, jobs_[jobs_[i].pair].name, colors);
      }
   if (pairs)
      fclose(pairs);
   for (i = 0; i < n_jobs_; i++)
   {
      job *j = &jobs_[i];
      run_job(j);
      ran += j->ran;
      clean += j->clean;
      printf("%-28s %3u cases, %3u for a Mac, %u words changed\n", j->name, j->ran, j->clean, j->changed);
      fflush(stdout);
   }
   /* (a shader's own constants can leave it nothing to do, not all of them) */
   for (i = 0; i < n_jobs_; i = at)
   {
      unsigned changed = 0;
      for (at = i; at < n_jobs_ && jobs_[at].words == jobs_[i].words; at++)
         changed += jobs_[at].changed;
      if (!changed && jobs_[i].info.stage)
      {
         printf("FAIL %s: no case changed anything\n", jobs_[i].name);
         failures_++;
      }
   }
   printf("rdp air: %u shaders, %u cases (%u of them for a Mac), %u left out, %u barriers, %u failed\n", n_jobs_, ran, clean, raced_,
         n_barriers_, failures_);
   return failures_ != 0;
}
