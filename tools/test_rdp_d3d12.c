/* parallel-RDP's Vulkan calls on D3D12 (parallel-rdp/d3d12/vk_on_d3d12.c)
 * against Vulkan itself: one sequence of calls, made through a table of
 * functions, runs once on a Vulkan device (vulkan-1.dll) and once on a
 * D3D12 device through vk_on_d3d12.c, and the bytes read back must be the
 * same. Windows; CI runs it under Wine, both on lavapipe (D3D12 through
 * vkd3d-proton).
 *
 * The sequence is what the renderer does to bring its copy of RDRAM up to
 * date, with the two shaders of its bank that do it (which run nowhere in
 * the round trip test, lavapipe's RDRAM being mapped): a device buffer
 * filled by a copy, masked_rdram_resolve over a list of pages, then
 * clear_write_mask over another, once more through an indirect dispatch,
 * a fill, and the copy back. That is memory of both types, buffers at
 * offsets in one buffer, a dynamic uniform buffer at two offsets,
 * specialization constants, descriptor sets written through update
 * templates, barriers and a fence.
 *
 *   test_rdp_d3d12.exe          0: the same bytes, and nothing refused */
#include <windows.h>
#define COBJMACROS
#define CINTERFACE
#include <d3d12.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../mupen64plus-video-paraLLEl/parallel-rdp/d3d12/vk_on_d3d12.h"
#include "shader_bank.h"

#define T12_PAGE   1024u
#define T12_PAGES  64u
#define T12_RDRAM  (T12_PAGE * T12_PAGES)
#define T12_LIST   16384u /* a page list: the shaders' uniform block */

#define T12_FUNCTIONS(X) \
   X(GetPhysicalDeviceMemoryProperties) X(AllocateMemory) X(FreeMemory) X(MapMemory) \
   X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements2) X(BindBufferMemory) \
   X(CreateShaderModule) X(DestroyShaderModule) X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) \
   X(CreatePipelineLayout) X(DestroyPipelineLayout) X(CreateComputePipelines) X(DestroyPipeline) \
   X(CreateDescriptorPool) X(DestroyDescriptorPool) X(AllocateDescriptorSets) \
   X(CreateDescriptorUpdateTemplate) X(DestroyDescriptorUpdateTemplate) X(UpdateDescriptorSetWithTemplate) \
   X(CreateCommandPool) X(DestroyCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) \
   X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdDispatch) X(CmdDispatchIndirect) X(CmdCopyBuffer) \
   X(CmdFillBuffer) X(CmdPipelineBarrier) X(CreateFence) X(DestroyFence) X(WaitForFences) X(QueueSubmit) \
   X(CreatePipelineCache) X(DestroyPipelineCache) X(GetPipelineCacheData) \
   X(CreateImage) X(DestroyImage) X(BindImageMemory)

typedef struct t12_api
{
#define T12_FIELD(n) PFN_vk##n n;
   T12_FUNCTIONS(T12_FIELD)
#undef T12_FIELD
   VkPhysicalDevice gpu;
   VkDevice device;
   VkQueue queue;
   uint32_t family;
} t12_api;

typedef struct t12_buffer
{
   VkBuffer buffer;
   VkDeviceMemory memory;
   uint8_t *mapped;
} t12_buffer;

static int t12_failed;
static int t12_expected;  /* a check is meant to fail: not printed */
#define T12_CHECK(what) do { if (!(what)) { if (!t12_expected) printf("FAIL line %d: %s\n", __LINE__, #what); \
   t12_failed = 1; return 0; } } while (0)

static uint32_t t12_seed;
static uint32_t t12_random(void)
{
   t12_seed ^= t12_seed << 13;
   t12_seed ^= t12_seed >> 17;
   t12_seed ^= t12_seed << 5;
   return t12_seed;
}

/* The host's own memory as the sequence's RDRAM (D3D12 only): where it
 * is, or NULL for a buffer of the device's. */
static void *t12_import;
static PFN_vkGetMemoryHostPointerPropertiesEXT t12_host_pointer_properties;

static int t12_import_buffer(const t12_api *a, VkDeviceSize size, VkBufferUsageFlags usage, t12_buffer *out)
{
   VkExternalMemoryBufferCreateInfo external;
   VkBufferCreateInfo info;
   VkMemoryHostPointerPropertiesEXT host;
   VkPhysicalDeviceMemoryProperties props;
   VkImportMemoryHostPointerInfoEXT import;
   VkMemoryAllocateInfo alloc;
   void *at = NULL;
   uint32_t type;

   memset(&external, 0, sizeof(external));
   external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
   external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   info.pNext = &external;
   info.size = size;
   info.usage = usage;
   T12_CHECK(a->CreateBuffer(a->device, &info, NULL, &out->buffer) == VK_SUCCESS);
   memset(&host, 0, sizeof(host));
   host.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT;
   T12_CHECK(t12_host_pointer_properties(a->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, t12_import,
            &host) == VK_SUCCESS);
   a->GetPhysicalDeviceMemoryProperties(a->gpu, &props);
   for (type = 0; type < props.memoryTypeCount; type++)
      if ((host.memoryTypeBits & (1u << type)) && (props.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
         break;
   T12_CHECK(type < props.memoryTypeCount);
   memset(&import, 0, sizeof(import));
   import.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT;
   import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
   import.pHostPointer = t12_import;
   memset(&alloc, 0, sizeof(alloc));
   alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   alloc.pNext = &import;
   alloc.allocationSize = size;
   alloc.memoryTypeIndex = type;
   T12_CHECK(a->AllocateMemory(a->device, &alloc, NULL, &out->memory) == VK_SUCCESS);
   T12_CHECK(a->BindBufferMemory(a->device, out->buffer, out->memory, 0) == VK_SUCCESS);
   T12_CHECK(a->MapMemory(a->device, out->memory, 0, size, 0, &at) == VK_SUCCESS && at == t12_import);
   out->mapped = (uint8_t*)at;
   return 1;
}

static int t12_make_buffer(const t12_api *a, VkDeviceSize size, VkBufferUsageFlags usage, int host, t12_buffer *out)
{
   VkPhysicalDeviceMemoryProperties props;
   VkBufferCreateInfo info;
   VkBufferMemoryRequirementsInfo2 of;
   VkMemoryRequirements2 req;
   VkMemoryAllocateInfo alloc;
   uint32_t i, type = 0xffffffffu;

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   info.size = size;
   info.usage = usage;
   T12_CHECK(a->CreateBuffer(a->device, &info, NULL, &out->buffer) == VK_SUCCESS);
   memset(&of, 0, sizeof(of));
   of.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2;
   of.buffer = out->buffer;
   memset(&req, 0, sizeof(req));
   req.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
   a->GetBufferMemoryRequirements2(a->device, &of, &req);
   a->GetPhysicalDeviceMemoryProperties(a->gpu, &props);
   /* the host's memory, or the device's own where it has some */
   for (i = 0; i < props.memoryTypeCount; i++)
   {
      const VkMemoryPropertyFlags flags = props.memoryTypes[i].propertyFlags;
      if (!(req.memoryRequirements.memoryTypeBits & (1u << i)))
         continue;
      if (host ? (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0 : !(flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
      {
         type = i;
         break;
      }
   }
   if (type == 0xffffffffu)
      for (i = 0; i < props.memoryTypeCount; i++)
         if (req.memoryRequirements.memoryTypeBits & (1u << i))
         {
            type = i;
            break;
         }
   T12_CHECK(type != 0xffffffffu);
   memset(&alloc, 0, sizeof(alloc));
   alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   alloc.allocationSize = req.memoryRequirements.size;
   alloc.memoryTypeIndex = type;
   T12_CHECK(a->AllocateMemory(a->device, &alloc, NULL, &out->memory) == VK_SUCCESS);
   T12_CHECK(a->BindBufferMemory(a->device, out->buffer, out->memory, 0) == VK_SUCCESS);
   out->mapped = NULL;
   if (host)
   {
      void *at = NULL;
      T12_CHECK(a->MapMemory(a->device, out->memory, 0, size, 0, &at) == VK_SUCCESS);
      out->mapped = (uint8_t*)at;
   }
   return 1;
}

static int t12_layout(const t12_api *a, unsigned count, VkDescriptorType type, VkDescriptorSetLayout *out)
{
   VkDescriptorSetLayoutBinding bindings[4];
   VkDescriptorSetLayoutCreateInfo info;
   unsigned i;
   memset(bindings, 0, sizeof(bindings));
   for (i = 0; i < count; i++)
   {
      bindings[i].binding = i;
      bindings[i].descriptorType = type;
      bindings[i].descriptorCount = 1;
      bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
   }
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
   info.bindingCount = count;
   info.pBindings = bindings;
   T12_CHECK(a->CreateDescriptorSetLayout(a->device, &info, NULL, out) == VK_SUCCESS);
   return 1;
}

/* The two shaders, as the renderer's bank (shader_bank.c) hands them to a
 * device's program cache: each slot is the code it was given. */
typedef struct t12_code
{
   const uint32_t *words;
   size_t bytes;
} t12_code;

static t12_code t12_codes[32];
static unsigned t12_num_codes;
static granite_device_t t12_device;
static rdp_shader_bank_t t12_bank;

bool granite_resource_layout_unserialize(granite_resource_layout_t *layout, const uint8_t *data, size_t size)
{
   (void)layout;
   (void)data;
   (void)size;
   return true;
}

granite_shader_t *granite_program_cache_shader(granite_program_cache_t *cache, const uint32_t *code, size_t size,
      const granite_resource_layout_t *layout)
{
   t12_code *slot;
   (void)cache;
   (void)layout;
   if (t12_num_codes == sizeof(t12_codes) / sizeof(t12_codes[0]))
      return NULL;
   slot = &t12_codes[t12_num_codes++];
   slot->words = code;
   slot->bytes = size;
   return (granite_shader_t*)slot;
}

granite_program_t *granite_program_cache_compute(granite_program_cache_t *cache, const granite_shader_t *compute)
{
   (void)cache;
   return (granite_program_t*)compute;
}

static int t12_define(void *user, const char *name, const char *define)
{
   (void)user;
   (void)name;
   (void)define;
   return 0;
}

/* The pipeline cache the pipelines are made with, and how: only if the
 * cache has them (which, with t12_cache_stale, it must not). */
static VkPipelineCache t12_cache;
static int t12_cache_only, t12_cache_stale;

static int t12_pipeline(const t12_api *a, const granite_program_t *program, VkPipelineLayout layout, VkShaderModule *module,
      VkPipeline *out)
{
   static const uint32_t values[2] = { T12_PAGE / 4, T12_PAGE / 4 };
   VkShaderModuleCreateInfo mi;
   VkSpecializationMapEntry entries[2];
   VkSpecializationInfo spec;
   VkComputePipelineCreateInfo info;
   const t12_code *code = (const t12_code*)program;
   T12_CHECK(code != NULL && code->words[0] == 0x07230203u);
   memset(&mi, 0, sizeof(mi));
   mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
   mi.codeSize = code->bytes;
   mi.pCode = code->words;
   T12_CHECK(a->CreateShaderModule(a->device, &mi, NULL, module) == VK_SUCCESS);
   entries[0].constantID = 0;
   entries[0].offset = 0;
   entries[0].size = 4;
   entries[1].constantID = 1;
   entries[1].offset = 4;
   entries[1].size = 4;
   spec.mapEntryCount = 2;
   spec.pMapEntries = entries;
   spec.dataSize = sizeof(values);
   spec.pData = values;
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
   info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
   info.stage.module = *module;
   info.stage.pName = "main";
   info.stage.pSpecializationInfo = &spec;
   info.layout = layout;
   if (t12_cache_only)
   {
      VkResult vr;
      info.flags = VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
      vr = a->CreateComputePipelines(a->device, t12_cache, 1, &info, NULL, out);
      if (!t12_cache_stale)
      {
         T12_CHECK(vr == VK_SUCCESS && *out != VK_NULL_HANDLE);
         return 1;
      }
      T12_CHECK(vr == VK_PIPELINE_COMPILE_REQUIRED && *out == VK_NULL_HANDLE);
      info.flags = 0;
   }
   T12_CHECK(a->CreateComputePipelines(a->device, t12_cache, 1, &info, NULL, out) == VK_SUCCESS);
   return 1;
}

static int t12_template(const t12_api *a, unsigned count, VkDescriptorType type, VkDescriptorSetLayout set_layout,
      VkPipelineLayout layout, unsigned set, VkDescriptorUpdateTemplate *out)
{
   VkDescriptorUpdateTemplateEntry entries[4];
   VkDescriptorUpdateTemplateCreateInfo info;
   unsigned i;
   memset(entries, 0, sizeof(entries));
   for (i = 0; i < count; i++)
   {
      entries[i].dstBinding = i;
      entries[i].descriptorCount = 1;
      entries[i].descriptorType = type;
      entries[i].offset = i * sizeof(VkDescriptorBufferInfo);
      entries[i].stride = sizeof(VkDescriptorBufferInfo);
   }
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO;
   info.descriptorUpdateEntryCount = count;
   info.pDescriptorUpdateEntries = entries;
   info.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
   info.descriptorSetLayout = set_layout;
   info.pipelineBindPoint = VK_PIPELINE_BIND_POINT_COMPUTE;
   info.pipelineLayout = layout;
   info.set = set;
   T12_CHECK(a->CreateDescriptorUpdateTemplate(a->device, &info, NULL, out) == VK_SUCCESS);
   return 1;
}

static void t12_barrier(const t12_api *a, VkCommandBuffer cb)
{
   VkMemoryBarrier barrier;
   memset(&barrier, 0, sizeof(barrier));
   barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
   barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
   barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT
      | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
   a->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0,
         1, &barrier, 0, NULL, 0, NULL);
}

/* The sequence; what is read back in @out (2 * T12_RDRAM bytes). */
static int t12_run(const t12_api *a, uint8_t *out)
{
   const VkBufferUsageFlags storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT
      | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   t12_buffer rdram, staging, upload, readback, lists, arguments;
   VkDescriptorSetLayout set_resolve, set_clear, set_list;
   VkPipelineLayout layout_resolve, layout_clear;
   VkShaderModule module_resolve, module_clear;
   VkPipeline resolve, clear;
   VkDescriptorUpdateTemplate template_resolve, template_clear, template_list;
   VkDescriptorPoolSize sizes[2];
   VkDescriptorPoolCreateInfo pool_info;
   VkDescriptorPool pool;
   VkDescriptorSetAllocateInfo set_alloc;
   VkDescriptorSetLayout set_layouts[3];
   VkDescriptorSet sets[3];
   VkDescriptorBufferInfo buffers[3];
   VkPipelineLayoutCreateInfo layout_info;
   VkCommandPoolCreateInfo cp_info;
   VkCommandPool command_pool;
   VkCommandBufferAllocateInfo cb_alloc;
   VkCommandBufferBeginInfo begin;
   VkCommandBuffer cb;
   VkBufferCopy copy;
   VkFenceCreateInfo fence_info;
   VkFence fence;
   VkSubmitInfo submit;
   uint32_t offset, *words, i;

   if (t12_import)
      T12_CHECK(t12_import_buffer(a, 2 * T12_RDRAM, storage, &rdram));
   else
      T12_CHECK(t12_make_buffer(a, 2 * T12_RDRAM, storage, 0, &rdram));
   T12_CHECK(t12_make_buffer(a, T12_RDRAM, storage, 1, &staging));
   T12_CHECK(t12_make_buffer(a, 2 * T12_RDRAM, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 1, &upload));
   T12_CHECK(t12_make_buffer(a, 2 * T12_RDRAM, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1, &readback));
   T12_CHECK(t12_make_buffer(a, 2 * T12_LIST, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 1, &lists));
   T12_CHECK(t12_make_buffer(a, 256, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, 1, &arguments));

   /* RDRAM, then its write mask (a word of it all ones, none, or some of
    * its bytes); the host's copy; two lists of pages; a dispatch's size */
   t12_seed = 0x2545f491u;
   words = (uint32_t*)upload.mapped;
   for (i = 0; i < T12_RDRAM / 4; i++)
      words[i] = t12_random();
   for (i = 0; i < T12_RDRAM / 4; i++)
   {
      const uint32_t r = t12_random();
      words[T12_RDRAM / 4 + i] = (r & 3) == 0 ? 0 : (r & 3) == 1 ? 0xffffffffu
         : ((r & 4) ? 0xffu : 0) | ((r & 8) ? 0xff00u : 0) | ((r & 16) ? 0xff0000u : 0) | ((r & 32) ? 0xff000000u : 0);
   }
   words = (uint32_t*)staging.mapped;
   for (i = 0; i < T12_RDRAM / 4; i++)
      words[i] = t12_random();
   memset(lists.mapped, 0, 2 * T12_LIST);
   words = (uint32_t*)lists.mapped;
   for (i = 0; i < 12; i++)
      words[i] = (i * 5 + 3) % T12_PAGES;
   words = (uint32_t*)(lists.mapped + T12_LIST);
   for (i = 0; i < 7; i++)
      words[i] = (i * 9 + 1) % T12_PAGES;
   words = (uint32_t*)arguments.mapped;
   words[0] = 5;
   words[1] = 1;
   words[2] = 1;
   memset(readback.mapped, 0x5a, 2 * T12_RDRAM);

   T12_CHECK(t12_layout(a, 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &set_resolve));
   T12_CHECK(t12_layout(a, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &set_clear));
   T12_CHECK(t12_layout(a, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, &set_list));
   memset(&layout_info, 0, sizeof(layout_info));
   layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
   layout_info.setLayoutCount = 2;
   layout_info.pSetLayouts = set_layouts;
   set_layouts[0] = set_resolve;
   set_layouts[1] = set_list;
   T12_CHECK(a->CreatePipelineLayout(a->device, &layout_info, NULL, &layout_resolve) == VK_SUCCESS);
   set_layouts[0] = set_clear;
   T12_CHECK(a->CreatePipelineLayout(a->device, &layout_info, NULL, &layout_clear) == VK_SUCCESS);
   t12_num_codes = 0;
   rdp_shader_bank_init(&t12_bank, &t12_device, t12_define, NULL);
   T12_CHECK(t12_pipeline(a, t12_bank.masked_rdram_resolve, layout_resolve, &module_resolve, &resolve));
   T12_CHECK(t12_pipeline(a, t12_bank.clear_write_mask, layout_clear, &module_clear, &clear));
   T12_CHECK(t12_template(a, 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, set_resolve, layout_resolve, 0, &template_resolve));
   T12_CHECK(t12_template(a, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, set_clear, layout_clear, 0, &template_clear));
   T12_CHECK(t12_template(a, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, set_list, layout_resolve, 1, &template_list));

   sizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
   sizes[0].descriptorCount = 8;
   sizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
   sizes[1].descriptorCount = 4;
   memset(&pool_info, 0, sizeof(pool_info));
   pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
   pool_info.maxSets = 4;
   pool_info.poolSizeCount = 2;
   pool_info.pPoolSizes = sizes;
   T12_CHECK(a->CreateDescriptorPool(a->device, &pool_info, NULL, &pool) == VK_SUCCESS);
   set_layouts[0] = set_resolve;
   set_layouts[1] = set_clear;
   set_layouts[2] = set_list;
   memset(&set_alloc, 0, sizeof(set_alloc));
   set_alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
   set_alloc.descriptorPool = pool;
   set_alloc.descriptorSetCount = 3;
   set_alloc.pSetLayouts = set_layouts;
   T12_CHECK(a->AllocateDescriptorSets(a->device, &set_alloc, sets) == VK_SUCCESS);

   /* RDRAM, the host's copy, the write mask: as the renderer binds them */
   buffers[0].buffer = rdram.buffer;
   buffers[0].offset = 0;
   buffers[0].range = T12_RDRAM;
   buffers[1].buffer = staging.buffer;
   buffers[1].offset = 0;
   buffers[1].range = T12_RDRAM;
   buffers[2].buffer = rdram.buffer;
   buffers[2].offset = T12_RDRAM;
   buffers[2].range = T12_RDRAM;
   a->UpdateDescriptorSetWithTemplate(a->device, sets[0], template_resolve, buffers);
   a->UpdateDescriptorSetWithTemplate(a->device, sets[1], template_clear, &buffers[2]);
   buffers[0].buffer = lists.buffer;
   buffers[0].offset = 0;
   buffers[0].range = T12_LIST;
   a->UpdateDescriptorSetWithTemplate(a->device, sets[2], template_list, buffers);

   memset(&cp_info, 0, sizeof(cp_info));
   cp_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   cp_info.queueFamilyIndex = a->family;
   T12_CHECK(a->CreateCommandPool(a->device, &cp_info, NULL, &command_pool) == VK_SUCCESS);
   memset(&cb_alloc, 0, sizeof(cb_alloc));
   cb_alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cb_alloc.commandPool = command_pool;
   cb_alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cb_alloc.commandBufferCount = 1;
   T12_CHECK(a->AllocateCommandBuffers(a->device, &cb_alloc, &cb) == VK_SUCCESS);
   memset(&begin, 0, sizeof(begin));
   begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   T12_CHECK(a->BeginCommandBuffer(cb, &begin) == VK_SUCCESS);

   copy.srcOffset = copy.dstOffset = 0;
   copy.size = 2 * T12_RDRAM;
   a->CmdCopyBuffer(cb, upload.buffer, rdram.buffer, 1, &copy);
   t12_barrier(a, cb);

   offset = 0;
   a->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, resolve);
   a->CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout_resolve, 0, 1, &sets[0], 0, NULL);
   a->CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout_resolve, 1, 1, &sets[2], 1, &offset);
   a->CmdDispatch(cb, 12, 1, 1);
   t12_barrier(a, cb);

   offset = T12_LIST;
   a->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, clear);
   a->CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout_clear, 0, 1, &sets[1], 0, NULL);
   a->CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout_clear, 1, 1, &sets[2], 1, &offset);
   a->CmdDispatch(cb, 7, 1, 1);
   t12_barrier(a, cb);

   offset = 0;
   a->CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout_clear, 1, 1, &sets[2], 1, &offset);
   a->CmdDispatchIndirect(cb, arguments.buffer, 0);
   t12_barrier(a, cb);

   a->CmdFillBuffer(cb, rdram.buffer, 4096, 2048, 0xdeadbeefu);
   t12_barrier(a, cb);
   a->CmdCopyBuffer(cb, rdram.buffer, readback.buffer, 1, &copy);
   T12_CHECK(a->EndCommandBuffer(cb) == VK_SUCCESS);

   memset(&fence_info, 0, sizeof(fence_info));
   fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
   T12_CHECK(a->CreateFence(a->device, &fence_info, NULL, &fence) == VK_SUCCESS);
   memset(&submit, 0, sizeof(submit));
   submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit.commandBufferCount = 1;
   submit.pCommandBuffers = &cb;
   T12_CHECK(a->QueueSubmit(a->queue, 1, &submit, fence) == VK_SUCCESS);
   T12_CHECK(a->WaitForFences(a->device, 1, &fence, VK_TRUE, ~(uint64_t)0) == VK_SUCCESS);
   memcpy(out, readback.mapped, 2 * T12_RDRAM);
   /* what went in, for the caller to see something was done */
   memcpy(out + 2 * T12_RDRAM, upload.mapped, 2 * T12_RDRAM);

   a->DestroyFence(a->device, fence, NULL);
   a->DestroyCommandPool(a->device, command_pool, NULL);
   a->DestroyDescriptorPool(a->device, pool, NULL);
   a->DestroyDescriptorUpdateTemplate(a->device, template_resolve, NULL);
   a->DestroyDescriptorUpdateTemplate(a->device, template_clear, NULL);
   a->DestroyDescriptorUpdateTemplate(a->device, template_list, NULL);
   a->DestroyPipeline(a->device, resolve, NULL);
   a->DestroyPipeline(a->device, clear, NULL);
   a->DestroyShaderModule(a->device, module_resolve, NULL);
   a->DestroyShaderModule(a->device, module_clear, NULL);
   a->DestroyPipelineLayout(a->device, layout_resolve, NULL);
   a->DestroyPipelineLayout(a->device, layout_clear, NULL);
   a->DestroyDescriptorSetLayout(a->device, set_resolve, NULL);
   a->DestroyDescriptorSetLayout(a->device, set_clear, NULL);
   a->DestroyDescriptorSetLayout(a->device, set_list, NULL);
#define T12_DROP(b) a->DestroyBuffer(a->device, b.buffer, NULL); a->FreeMemory(a->device, b.memory, NULL)
   T12_DROP(rdram);
   T12_DROP(staging);
   T12_DROP(upload);
   T12_DROP(readback);
   T12_DROP(lists);
   T12_DROP(arguments);
#undef T12_DROP
   return 1;
}

/* Lists begun again while the queue still has them: a command buffer
 * submitted and begun at once, and the image handed over from one state to
 * another every time round, as a frontend that does not wait takes its
 * frames. D3D12 lets an allocator be reset only once what was recorded
 * from it has executed, and a reset before that fails; neither may. */
#define T12_ROUNDS 512
static int t12_begin_again(const t12_api *a)
{
   VkCommandPoolCreateInfo cp_info;
   VkCommandPool command_pool;
   VkCommandBufferAllocateInfo cb_alloc;
   VkCommandBuffer cb;
   VkCommandBufferBeginInfo begin;
   VkSubmitInfo submit;
   VkImageCreateInfo image_info;
   VkImage image;
   VkFenceCreateInfo fence_info;
   VkFence fence;
   unsigned round, refused_begin = 0, refused_hand_over = 0;

   memset(&cp_info, 0, sizeof(cp_info));
   cp_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   cp_info.queueFamilyIndex = a->family;
   T12_CHECK(a->CreateCommandPool(a->device, &cp_info, NULL, &command_pool) == VK_SUCCESS);
   memset(&cb_alloc, 0, sizeof(cb_alloc));
   cb_alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cb_alloc.commandPool = command_pool;
   cb_alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cb_alloc.commandBufferCount = 1;
   T12_CHECK(a->AllocateCommandBuffers(a->device, &cb_alloc, &cb) == VK_SUCCESS);
   memset(&image_info, 0, sizeof(image_info));
   image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   image_info.imageType = VK_IMAGE_TYPE_2D;
   image_info.format = VK_FORMAT_R8G8B8A8_UNORM;
   image_info.extent.width = 64;
   image_info.extent.height = 64;
   image_info.extent.depth = 1;
   image_info.mipLevels = 1;
   image_info.arrayLayers = 1;
   image_info.samples = VK_SAMPLE_COUNT_1_BIT;
   image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
   T12_CHECK(a->CreateImage(a->device, &image_info, NULL, &image) == VK_SUCCESS);
   T12_CHECK(a->BindImageMemory(a->device, image, VK_NULL_HANDLE, 0) == VK_SUCCESS);
   memset(&begin, 0, sizeof(begin));
   begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   memset(&submit, 0, sizeof(submit));
   submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit.commandBufferCount = 1;
   submit.pCommandBuffers = &cb;
   for (round = 0; round < T12_ROUNDS; round++)
   {
      if (a->BeginCommandBuffer(cb, &begin) != VK_SUCCESS)
      {
         refused_begin++;
         continue;
      }
      T12_CHECK(a->EndCommandBuffer(cb) == VK_SUCCESS);
      T12_CHECK(a->QueueSubmit(a->queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);
      if (!vkd12_hand_over(a->device, image, (round & 1) ? D3D12_RESOURCE_STATE_RENDER_TARGET
               : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, NULL, NULL))
         refused_hand_over++;
   }
   memset(&fence_info, 0, sizeof(fence_info));
   fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
   T12_CHECK(a->CreateFence(a->device, &fence_info, NULL, &fence) == VK_SUCCESS);
   T12_CHECK(a->QueueSubmit(a->queue, 0, NULL, fence) == VK_SUCCESS);
   T12_CHECK(a->WaitForFences(a->device, 1, &fence, VK_TRUE, ~(uint64_t)0) == VK_SUCCESS);
   a->DestroyFence(a->device, fence, NULL);
   a->DestroyImage(a->device, image, NULL);
   a->DestroyCommandPool(a->device, command_pool, NULL);
   if (refused_begin || refused_hand_over)
   {
      if (!t12_expected)
         printf("FAIL of %d lists begun again while the queue had them, %u were refused and %u hand-overs\n",
               T12_ROUNDS, refused_begin, refused_hand_over);
      t12_failed = 1;
      return 0;
   }
   return 1;
}

/* ---- Vulkan itself ---- */

static int t12_on_vulkan(uint8_t *out)
{
   HMODULE lib = LoadLibraryA("vulkan-1.dll");
   PFN_vkGetInstanceProcAddr gipa;
   PFN_vkCreateInstance create_instance;
   PFN_vkEnumeratePhysicalDevices enumerate;
   PFN_vkGetPhysicalDeviceQueueFamilyProperties families_of;
   PFN_vkCreateDevice create_device;
   PFN_vkGetDeviceProcAddr gdpa;
   PFN_vkGetDeviceQueue get_queue;
   PFN_vkDestroyDevice destroy_device;
   PFN_vkDestroyInstance destroy_instance;
   VkApplicationInfo app;
   VkInstanceCreateInfo ii;
   VkInstance instance;
   VkPhysicalDevice gpus[8];
   VkQueueFamilyProperties families[16];
   VkDeviceQueueCreateInfo qi;
   VkDeviceCreateInfo di;
   uint32_t n = 8, n_families = 16, i;
   float priority = 1.0f;
   t12_api a;
   int ok;

   T12_CHECK(lib != NULL);
   gipa = (PFN_vkGetInstanceProcAddr)(void(*)(void))GetProcAddress(lib, "vkGetInstanceProcAddr");
   T12_CHECK(gipa != NULL);
   create_instance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
   memset(&app, 0, sizeof(app));
   app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
   app.apiVersion = VK_API_VERSION_1_1;
   memset(&ii, 0, sizeof(ii));
   ii.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
   ii.pApplicationInfo = &app;
   T12_CHECK(create_instance(&ii, NULL, &instance) == VK_SUCCESS);
   enumerate = (PFN_vkEnumeratePhysicalDevices)gipa(instance, "vkEnumeratePhysicalDevices");
   families_of = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)gipa(instance, "vkGetPhysicalDeviceQueueFamilyProperties");
   create_device = (PFN_vkCreateDevice)gipa(instance, "vkCreateDevice");
   gdpa = (PFN_vkGetDeviceProcAddr)gipa(instance, "vkGetDeviceProcAddr");
   destroy_instance = (PFN_vkDestroyInstance)gipa(instance, "vkDestroyInstance");
   T12_CHECK(enumerate(instance, &n, gpus) >= 0 && n > 0);
   memset(&a, 0, sizeof(a));
   a.gpu = gpus[0];
   families_of(a.gpu, &n_families, families);
   for (i = 0; i < n_families; i++)
      if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT)
         break;
   T12_CHECK(i < n_families);
   a.family = i;
   memset(&qi, 0, sizeof(qi));
   qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
   qi.queueFamilyIndex = a.family;
   qi.queueCount = 1;
   qi.pQueuePriorities = &priority;
   memset(&di, 0, sizeof(di));
   di.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
   di.queueCreateInfoCount = 1;
   di.pQueueCreateInfos = &qi;
   T12_CHECK(create_device(a.gpu, &di, NULL, &a.device) == VK_SUCCESS);
   get_queue = (PFN_vkGetDeviceQueue)gdpa(a.device, "vkGetDeviceQueue");
   destroy_device = (PFN_vkDestroyDevice)gdpa(a.device, "vkDestroyDevice");
   get_queue(a.device, a.family, 0, &a.queue);
#define T12_LOAD(n) a.n = (PFN_vk##n)gdpa(a.device, "vk" #n); if (!a.n) a.n = (PFN_vk##n)gipa(instance, "vk" #n); \
   T12_CHECK(a.n != NULL);
   T12_FUNCTIONS(T12_LOAD)
#undef T12_LOAD
   ok = t12_run(&a, out);
   destroy_device(a.device, NULL);
   destroy_instance(instance, NULL);
   return ok;
}

/* ---- the same on D3D12 ---- */

static const GUID t12_iid_device = { 0x189819f1, 0x1db6, 0x4b57, { 0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7 } };
static const GUID t12_iid_queue = { 0x0ec870a6, 0x5d7e, 0x4c22, { 0x8c, 0xfc, 0x5b, 0xaa, 0xe0, 0x76, 0x16, 0xed } };

/* @given: an earlier run's pipeline cache, from which the pipelines must
 * then come, or with @stale must not. @taken: this run's, to free; NULL
 * with @given: it must have nothing to add. */
static int t12_on_d3d12(uint8_t *out, unsigned *refused, const void *given, size_t given_size, int stale,
      void **taken, size_t *taken_size)
{
   VkPipelineCacheCreateInfo ci;
   size_t size = 0;
   ID3D12Device *dev = NULL;
   ID3D12CommandQueue *queue = NULL;
   D3D12_COMMAND_QUEUE_DESC qd;
   vkd12_handles h;
   PFN_vkDestroyDevice destroy_device;
   t12_api a;
   int ok;

   T12_CHECK(SUCCEEDED(D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &t12_iid_device, (void**)&dev)));
   memset(&qd, 0, sizeof(qd));
   qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
   T12_CHECK(SUCCEEDED(ID3D12Device_CreateCommandQueue(dev, &qd, &t12_iid_queue, (void**)&queue)));
   T12_CHECK(vkd12_open((struct ID3D12Device*)dev, (struct ID3D12CommandQueue*)queue, &h));
   memset(&a, 0, sizeof(a));
   a.gpu = h.gpu;
   a.device = h.device;
   a.queue = h.queue;
   a.family = h.queue_family;
#define T12_LOAD(n) a.n = (PFN_vk##n)vkd12_get_instance_proc_addr(h.instance, "vk" #n); T12_CHECK(a.n != NULL);
   T12_FUNCTIONS(T12_LOAD)
#undef T12_LOAD
   destroy_device = (PFN_vkDestroyDevice)vkd12_get_instance_proc_addr(h.instance, "vkDestroyDevice");
   t12_host_pointer_properties = (PFN_vkGetMemoryHostPointerPropertiesEXT)vkd12_get_instance_proc_addr(h.instance,
         "vkGetMemoryHostPointerPropertiesEXT");
   T12_CHECK(t12_host_pointer_properties != NULL);
   memset(&ci, 0, sizeof(ci));
   ci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
   ci.pInitialData = given;
   ci.initialDataSize = given_size;
   T12_CHECK(a.CreatePipelineCache(a.device, &ci, NULL, &t12_cache) == VK_SUCCESS);
   t12_cache_only = given != NULL;
   t12_cache_stale = stale;
   ok = t12_run(&a, out);
   if (ok && !given)
      ok = t12_begin_again(&a);
   T12_CHECK(a.GetPipelineCacheData(a.device, t12_cache, &size, NULL) == VK_SUCCESS);
   if (taken)
   {
      T12_CHECK(size > 32);
      *taken = malloc(size);
      *taken_size = size;
      T12_CHECK(*taken && a.GetPipelineCacheData(a.device, t12_cache, taken_size, *taken) == VK_SUCCESS);
      T12_CHECK(*taken_size == size);
   }
   else if (!stale)
      T12_CHECK(size == 0);
   a.DestroyPipelineCache(a.device, t12_cache, NULL);
   t12_cache = VK_NULL_HANDLE;
   t12_cache_only = t12_cache_stale = 0;
   *refused += vkd12_refusals(h.device);
   destroy_device(h.device, NULL);
   ID3D12CommandQueue_Release(queue);
   ID3D12Device_Release(dev);
   return ok;
}

int main(void)
{
   const size_t bytes = 4 * T12_RDRAM;
   uint8_t *vulkan = (uint8_t*)calloc(1, bytes), *d3d12 = (uint8_t*)calloc(1, bytes);
   uint8_t *again = (uint8_t*)calloc(1, bytes);
   unsigned refused = 0, different = 0, changed = 0, cleared = 0, cached = 0, imported = 0, unimportable = 0;
   void *cache = NULL, *stale = NULL;
   size_t cache_size = 0;
   size_t i;

   if (!vulkan || !d3d12 || !again)
      return 1;
   if (!t12_on_vulkan(vulkan))
   {
      printf("FAIL the sequence did not run on Vulkan\n");
      return 1;
   }
   if (!t12_on_d3d12(d3d12, &refused, NULL, 0, 0, &cache, &cache_size))
   {
      printf("FAIL the sequence did not run on D3D12\n");
      return 1;
   }
   /* again with the pipeline cache that run left: every pipeline out of
    * it, nothing to add to it, and the same bytes */
   if (!t12_on_d3d12(again, &refused, cache, cache_size, 0, NULL, NULL))
   {
      printf("FAIL the sequence did not run from its pipeline cache\n");
      return 1;
   }
   for (i = 0; i < bytes; i++)
      cached += again[i] != d3d12[i];
   /* with the host's own memory as RDRAM, a VirtualAlloc allocation
    * imported: the same bytes read back, and the same bytes there */
   {
      uint8_t *host = (uint8_t*)VirtualAlloc(NULL, 2 * T12_RDRAM, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
      if (!host)
         return 1;
      memset(again, 0, bytes);
      t12_import = host;
      if (!t12_on_d3d12(again, &refused, cache, cache_size, 0, NULL, NULL))
      {
         printf("FAIL the sequence did not run on the host's memory\n");
         return 1;
      }
      t12_import = NULL;
      for (i = 0; i < bytes; i++)
         imported += again[i] != d3d12[i];
      for (i = 0; i < 2 * T12_RDRAM; i++)
         imported += host[i] != d3d12[i];
      /* (memory that is no allocation's beginning is refused, not read) */
      t12_import = host + 65536;
      t12_failed = 0;
      t12_expected = 1;
      if (t12_on_d3d12(again, &unimportable, cache, cache_size, 0, NULL, NULL) || !t12_failed)
      {
         printf("FAIL memory inside an allocation was imported\n");
         return 1;
      }
      t12_import = NULL;
      t12_failed = t12_expected = 0;
      VirtualFree(host, 0, MEM_RELEASE);
   }
   /* and with one another translator wrote: none out of it */
   stale = malloc(cache_size);
   if (!stale)
      return 1;
   memcpy(stale, cache, cache_size);
   ((uint8_t*)stale)[8] ^= 1;
   memset(again, 0, bytes);
   if (!t12_on_d3d12(again, &refused, stale, cache_size, 1, NULL, NULL))
   {
      printf("FAIL the sequence did not run with a stale pipeline cache\n");
      return 1;
   }
   for (i = 0; i < bytes; i++)
      cached += again[i] != d3d12[i];
   for (i = 0; i < 2 * T12_RDRAM; i++)
   {
      different += vulkan[i] != d3d12[i];
      changed += vulkan[i] != vulkan[2 * T12_RDRAM + i];
   }
   for (i = T12_RDRAM; i < 2 * T12_RDRAM; i++)
      cleared += vulkan[i] == 0 && vulkan[2 * T12_RDRAM + i] != 0;
   printf("rdp d3d12: %u of %u bytes differ from Vulkan's; the sequence changed %u bytes, %u of the mask's to zero; %u refused\n",
         different, 2 * T12_RDRAM, changed, cleared, refused);
   printf("rdp d3d12: a pipeline cache of %u bytes; %u bytes differ when the pipelines come from it\n",
         (unsigned)cache_size, cached);
   printf("rdp d3d12: %u bytes differ with the host's memory imported as RDRAM\n", imported);
   /* (the two shaders, the fill and the copies must each have done something) */
   if (different || cached || imported || refused || !changed || !cleared || t12_failed)
   {
      printf("FAIL\n");
      return 1;
   }
   printf("ok\n");
   free(vulkan);
   free(d3d12);
   free(again);
   free(cache);
   free(stale);
   return 0;
}
