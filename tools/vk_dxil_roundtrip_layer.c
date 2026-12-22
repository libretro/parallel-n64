/* A Vulkan layer for the tests: every shader a pipeline is made of
 * (compute, vertex, fragment) goes to D3D12 DXIL and back before the
 * driver sees it.
 *
 *   SPIR-V --spvg_dxil.c--> DXIL --dxil-spirv--> SPIR-V
 *
 * spvg_dxil.c is what a D3D12 renderer for parallel-RDP gives the device;
 * dxil-spirv is what vkd3d-proton reads D3D12 shaders with. With the layer
 * on, parallel-RDP on Vulkan computes with shaders that have been through
 * the translator, their specialization constants folded by it, so a frame
 * that differs from one drawn without the layer is the translator's fault
 * (tools/ci/parallel_rdp_dxil.py compares them). No D3D12 device needed.
 *
 * A resource at set S, binding B is register B of space S in the DXIL,
 * which dxil-spirv turns back into set S, binding B; the push constants
 * are cbuffer b0 of space 15 there and a push constant block again here.
 * A vertex shader's position keeps Vulkan's clip space (SPVG_KEEP_CLIP_Y),
 * and a location between a vertex and a fragment shader is one higher in
 * both (TEXCOORD L is row 1 + L).
 *
 * DXIL_ROUNDTRIP_TOOL: the dxil-spirv binary (required).
 * DXIL_ROUNDTRIP_LOG: a file that gets a line per shader translated.
 * A shader the translator refuses, or dxil-spirv fails on, aborts: the
 * test must not go on with the original.
 *
 * One instance and one device: what the test hosts make. Pipelines are
 * built from more than one thread, so the layer's tables and the one
 * translation in progress are behind a mutex (a test tool: POSIX). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>

#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#include "../mupen64plus-video-gliden64/src/Graphics/D3DContext/spvg_dxil.h"

#define RT_MAX_MODULES 256
#define RT_MAX_LAYOUTS 256

static PFN_vkGetInstanceProcAddr rt_next_gipa;
static PFN_vkGetDeviceProcAddr rt_next_gdpa;
static PFN_vkCreateShaderModule rt_create_module;
static PFN_vkDestroyShaderModule rt_destroy_module;
static PFN_vkCreatePipelineLayout rt_create_layout;
static PFN_vkCreateComputePipelines rt_create_compute;
static PFN_vkCreateGraphicsPipelines rt_create_graphics;

static struct { VkShaderModule handle; uint32_t *words; unsigned count; } rt_modules[RT_MAX_MODULES];
static struct { VkPipelineLayout handle; unsigned push_bytes; } rt_layouts[RT_MAX_LAYOUTS];
static unsigned rt_n_modules, rt_n_layouts, rt_translated;
static void *rt_scratch;
static dx_blob rt_blob;
static pthread_mutex_t rt_lock = PTHREAD_MUTEX_INITIALIZER;

static void rt_die(const char *why, unsigned a, unsigned b)
{
   fprintf(stderr, "dxil round trip: %s (%u, %u)\n", why, a, b);
   abort();
}

static VKAPI_ATTR VkResult VKAPI_CALL rt_CreateShaderModule(VkDevice device, const VkShaderModuleCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkShaderModule *module)
{
   const VkResult r = rt_create_module(device, info, alloc, module);
   if (r == VK_SUCCESS)
   {
      unsigned i;
      pthread_mutex_lock(&rt_lock);
      for (i = 0; i < rt_n_modules; i++)
         if (!rt_modules[i].words)
            break;
      if (i == RT_MAX_MODULES)
         rt_die("too many shader modules", i, 0);
      if (i == rt_n_modules)
         rt_n_modules++;
      rt_modules[i].handle = *module;
      rt_modules[i].count = (unsigned)(info->codeSize / 4);
      rt_modules[i].words = (uint32_t*)malloc(info->codeSize);
      if (!rt_modules[i].words)
         rt_die("no memory", 0, 0);
      memcpy(rt_modules[i].words, info->pCode, info->codeSize);
      pthread_mutex_unlock(&rt_lock);
   }
   return r;
}

static VKAPI_ATTR void VKAPI_CALL rt_DestroyShaderModule(VkDevice device, VkShaderModule module,
      const VkAllocationCallbacks *alloc)
{
   unsigned i;
   pthread_mutex_lock(&rt_lock);
   for (i = 0; i < rt_n_modules; i++)
      if (rt_modules[i].words && rt_modules[i].handle == module)
      {
         free(rt_modules[i].words);
         rt_modules[i].words = NULL;
      }
   pthread_mutex_unlock(&rt_lock);
   rt_destroy_module(device, module, alloc);
}

static VKAPI_ATTR VkResult VKAPI_CALL rt_CreatePipelineLayout(VkDevice device, const VkPipelineLayoutCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkPipelineLayout *layout)
{
   const VkResult r = rt_create_layout(device, info, alloc, layout);
   pthread_mutex_lock(&rt_lock);
   if (r == VK_SUCCESS && rt_n_layouts < RT_MAX_LAYOUTS)
   {
      unsigned i, bytes = 0;
      for (i = 0; i < info->pushConstantRangeCount; i++)
         if (info->pPushConstantRanges[i].offset + info->pPushConstantRanges[i].size > bytes)
            bytes = info->pPushConstantRanges[i].offset + info->pPushConstantRanges[i].size;
      rt_layouts[rt_n_layouts].handle = *layout;
      rt_layouts[rt_n_layouts++].push_bytes = bytes;
   }
   pthread_mutex_unlock(&rt_lock);
   return r;
}

/* The module as SPIR-V that has been DXIL: malloc'd, @bytes long. */
static uint32_t *rt_round_trip(const uint32_t *words, unsigned count, const VkSpecializationInfo *spec,
      unsigned push_bytes, size_t *bytes)
{
   const char *tool = getenv("DXIL_ROUNDTRIP_TOOL");
   const char *log = getenv("DXIL_ROUNDTRIP_LOG");
   spvg_spec specs[64];
   unsigned n_specs = 0, i, opcode = 0;
   char in[128], out[128], cmd[1024];
   uint32_t *back;
   long size;
   FILE *f;

   if (!tool)
      rt_die("DXIL_ROUNDTRIP_TOOL is not set", 0, 0);
   if (!rt_scratch && !(rt_scratch = malloc(spvg_scratch_size())))
      rt_die("no memory", 0, 0);
   if (spec)
      for (i = 0; i < spec->mapEntryCount && n_specs < 64; i++)
      {
         uint32_t v = 0;
         if (spec->pMapEntries[i].size > 4)
            rt_die("a specialization constant wider than a word", spec->pMapEntries[i].constantID, 0);
         memcpy(&v, (const char*)spec->pData + spec->pMapEntries[i].offset, spec->pMapEntries[i].size);
         specs[n_specs].id = spec->pMapEntries[i].constantID;
         specs[n_specs++].value = v;
      }
   if (spvg_dxil_from_spirv(rt_scratch, words, count, specs, n_specs, SPVG_KEEP_CLIP_Y, &rt_blob))
   {
      const int line = spvg_refused_at(rt_scratch, &opcode);
      rt_die("the translator refused a shader: line, opcode", (unsigned)line, opcode);
   }
   sprintf(in, "/tmp/dxil_roundtrip_%ld_%u.dxil", (long)getpid(), rt_translated);
   sprintf(out, "/tmp/dxil_roundtrip_%ld_%u.spv", (long)getpid(), rt_translated);
   f = fopen(in, "wb");
   if (!f || fwrite(rt_blob.data, 1, rt_blob.size, f) != rt_blob.size)
      rt_die("could not write the DXIL", 0, 0);
   fclose(f);
   sprintf(cmd, "%s %s --output %s --ssbo-uav --root-constant %d 0 0 %u > /dev/null 2>&1", tool, in, out,
         SPVG_PUSH_SPACE, (push_bytes + 3) / 4);
   if (system(cmd) != 0)
      rt_die("dxil-spirv failed on a shader", rt_translated, count);
   f = fopen(out, "rb");
   if (!f)
      rt_die("dxil-spirv wrote nothing", rt_translated, 0);
   fseek(f, 0, SEEK_END);
   size = ftell(f);
   fseek(f, 0, SEEK_SET);
   back = (uint32_t*)malloc((size_t)size);
   if (!back || fread(back, 1, (size_t)size, f) != (size_t)size)
      rt_die("could not read the SPIR-V back", 0, 0);
   fclose(f);
   remove(in);
   remove(out);
   *bytes = (size_t)size;
   rt_translated++;
   if (log && (f = fopen(log, "a")) != NULL)
   {
      /* (the module by an FNV-1a of its words, then the constants it got) */
      uint32_t h = 2166136261u;
      for (i = 0; i < count; i++)
         h = (h ^ words[i]) * 16777619u;
      fprintf(f, "%08x %u words", (unsigned)h, count);
      for (i = 0; i < n_specs; i++)
         fprintf(f, " %u=%u", (unsigned)specs[i].id, (unsigned)specs[i].value);
      fprintf(f, "\n");
      fclose(f);
   }
   return back;
}

/* The module @stage names, round-tripped with the stage's specialization
 * constants: a new module, the caller's to destroy. */
static VkShaderModule rt_swapped(VkDevice device, const VkPipelineShaderStageCreateInfo *stage, VkPipelineLayout layout)
{
   VkShaderModuleCreateInfo mi;
   VkShaderModule swapped = VK_NULL_HANDLE;
   uint32_t *back;
   size_t bytes = 0;
   unsigned i, push;

   pthread_mutex_lock(&rt_lock);
   for (i = 0; i < rt_n_modules; i++)
      if (rt_modules[i].words && rt_modules[i].handle == stage->module)
         break;
   if (i == rt_n_modules)
      rt_die("a pipeline of a shader module the layer never saw", 0, 0);
   for (push = 0; push < rt_n_layouts; push++)
      if (rt_layouts[push].handle == layout)
         break;
   back = rt_round_trip(rt_modules[i].words, rt_modules[i].count, stage->pSpecializationInfo,
         push < rt_n_layouts ? rt_layouts[push].push_bytes : 0, &bytes);
   pthread_mutex_unlock(&rt_lock);
   memset(&mi, 0, sizeof(mi));
   mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
   mi.codeSize = bytes;
   mi.pCode = back;
   if (rt_create_module(device, &mi, NULL, &swapped) != VK_SUCCESS)
      rt_die("the driver refused the SPIR-V that came back", 0, (unsigned)bytes);
   free(back);
   return swapped;
}

static VKAPI_ATTR VkResult VKAPI_CALL rt_CreateComputePipelines(VkDevice device, VkPipelineCache cache, uint32_t count,
      const VkComputePipelineCreateInfo *infos, const VkAllocationCallbacks *alloc, VkPipeline *pipelines)
{
   VkResult worst = VK_SUCCESS;
   uint32_t k;
   for (k = 0; k < count; k++)
   {
      VkComputePipelineCreateInfo info = infos[k];
      VkResult r;
      info.stage.module = rt_swapped(device, &infos[k].stage, info.layout);
      info.stage.pSpecializationInfo = NULL;
      /* (a pipeline the cache alone must supply would not be there) */
      info.flags &= ~(VkPipelineCreateFlags)VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
      r = rt_create_compute(device, cache, 1, &info, alloc, &pipelines[k]);
      rt_destroy_module(device, info.stage.module, NULL);
      if (r != VK_SUCCESS)
         worst = r;
   }
   return worst;
}

static VKAPI_ATTR VkResult VKAPI_CALL rt_CreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count,
      const VkGraphicsPipelineCreateInfo *infos, const VkAllocationCallbacks *alloc, VkPipeline *pipelines)
{
   VkResult worst = VK_SUCCESS;
   uint32_t k;
   for (k = 0; k < count; k++)
   {
      VkGraphicsPipelineCreateInfo info = infos[k];
      VkPipelineShaderStageCreateInfo stages[2];
      VkResult r;
      uint32_t i;
      if (info.stageCount > 2)
         rt_die("a graphics pipeline of more than a vertex and a fragment shader", info.stageCount, 0);
      for (i = 0; i < info.stageCount; i++)
      {
         stages[i] = infos[k].pStages[i];
         stages[i].module = rt_swapped(device, &infos[k].pStages[i], info.layout);
         stages[i].pSpecializationInfo = NULL;
      }
      info.pStages = stages;
      info.flags &= ~(VkPipelineCreateFlags)VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
      r = rt_create_graphics(device, cache, 1, &info, alloc, &pipelines[k]);
      for (i = 0; i < info.stageCount; i++)
         rt_destroy_module(device, stages[i].module, NULL);
      if (r != VK_SUCCESS)
         worst = r;
   }
   return worst;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL rt_GetDeviceProcAddr(VkDevice device, const char *name)
{
   if (!strcmp(name, "vkGetDeviceProcAddr"))
      return (PFN_vkVoidFunction)rt_GetDeviceProcAddr;
   if (!strcmp(name, "vkCreateShaderModule"))
      return (PFN_vkVoidFunction)rt_CreateShaderModule;
   if (!strcmp(name, "vkDestroyShaderModule"))
      return (PFN_vkVoidFunction)rt_DestroyShaderModule;
   if (!strcmp(name, "vkCreatePipelineLayout"))
      return (PFN_vkVoidFunction)rt_CreatePipelineLayout;
   if (!strcmp(name, "vkCreateComputePipelines"))
      return (PFN_vkVoidFunction)rt_CreateComputePipelines;
   if (!strcmp(name, "vkCreateGraphicsPipelines"))
      return (PFN_vkVoidFunction)rt_CreateGraphicsPipelines;
   return rt_next_gdpa ? rt_next_gdpa(device, name) : NULL;
}

static VKAPI_ATTR VkResult VKAPI_CALL rt_CreateDevice(VkPhysicalDevice gpu, const VkDeviceCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkDevice *device)
{
   VkLayerDeviceCreateInfo *link = (VkLayerDeviceCreateInfo*)info->pNext;
   PFN_vkGetInstanceProcAddr gipa;
   PFN_vkCreateDevice create;
   VkResult r;
   while (link && !(link->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && link->function == VK_LAYER_LINK_INFO))
      link = (VkLayerDeviceCreateInfo*)link->pNext;
   if (!link)
      return VK_ERROR_INITIALIZATION_FAILED;
   gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
   rt_next_gdpa = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
   link->u.pLayerInfo = link->u.pLayerInfo->pNext;
   create = (PFN_vkCreateDevice)gipa(NULL, "vkCreateDevice");
   if (!create)
      return VK_ERROR_INITIALIZATION_FAILED;
   r = create(gpu, info, alloc, device);
   if (r != VK_SUCCESS)
      return r;
   rt_create_module = (PFN_vkCreateShaderModule)rt_next_gdpa(*device, "vkCreateShaderModule");
   rt_destroy_module = (PFN_vkDestroyShaderModule)rt_next_gdpa(*device, "vkDestroyShaderModule");
   rt_create_layout = (PFN_vkCreatePipelineLayout)rt_next_gdpa(*device, "vkCreatePipelineLayout");
   rt_create_compute = (PFN_vkCreateComputePipelines)rt_next_gdpa(*device, "vkCreateComputePipelines");
   rt_create_graphics = (PFN_vkCreateGraphicsPipelines)rt_next_gdpa(*device, "vkCreateGraphicsPipelines");
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL rt_CreateInstance(const VkInstanceCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkInstance *instance)
{
   VkLayerInstanceCreateInfo *link = (VkLayerInstanceCreateInfo*)info->pNext;
   PFN_vkCreateInstance create;
   while (link && !(link->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && link->function == VK_LAYER_LINK_INFO))
      link = (VkLayerInstanceCreateInfo*)link->pNext;
   if (!link)
      return VK_ERROR_INITIALIZATION_FAILED;
   rt_next_gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
   link->u.pLayerInfo = link->u.pLayerInfo->pNext;
   create = (PFN_vkCreateInstance)rt_next_gipa(NULL, "vkCreateInstance");
   return create ? create(info, alloc, instance) : VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL rt_GetInstanceProcAddr(VkInstance instance, const char *name)
{
   if (!strcmp(name, "vkGetInstanceProcAddr"))
      return (PFN_vkVoidFunction)rt_GetInstanceProcAddr;
   if (!strcmp(name, "vkCreateInstance"))
      return (PFN_vkVoidFunction)rt_CreateInstance;
   if (!strcmp(name, "vkCreateDevice"))
      return (PFN_vkVoidFunction)rt_CreateDevice;
   if (!strcmp(name, "vkGetDeviceProcAddr") || !strcmp(name, "vkCreateShaderModule")
         || !strcmp(name, "vkDestroyShaderModule") || !strcmp(name, "vkCreatePipelineLayout")
         || !strcmp(name, "vkCreateComputePipelines") || !strcmp(name, "vkCreateGraphicsPipelines"))
      return rt_GetDeviceProcAddr(NULL, name);
   return rt_next_gipa ? rt_next_gipa(instance, name) : NULL;
}

VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *version);
#if defined(__GNUC__)
__attribute__((visibility("default")))
#endif
VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *version)
{
   if (version->loaderLayerInterfaceVersion > 2)
      version->loaderLayerInterfaceVersion = 2;
   version->pfnGetInstanceProcAddr = rt_GetInstanceProcAddr;
   version->pfnGetDeviceProcAddr = rt_GetDeviceProcAddr;
   version->pfnGetPhysicalDeviceProcAddr = NULL;
   return VK_SUCCESS;
}
