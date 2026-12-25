/* The vkr_* renderer with more than one backend behind it (HAVE_VKR_D3D,
 * HAVE_DEKO3D_VULKAN or HAVE_VKR_METAL):
 * each call goes to the backend that made the renderer, by a switch on the
 * byte its renderer and its readbacks start with: a direct call each, no
 * table. Builds with Vulkan alone have no dispatch, its functions being
 * vkr_* themselves. C89. */

#if defined(HAVE_VKR_D3D) || defined(HAVE_DEKO3D_VULKAN) || defined(HAVE_VKR_METAL)

#include <stddef.h>
#include <stdint.h>

#include "vk_renderer.h"
#include "vkr_backend.h"
#include "vkr_api.h"

/* NULL goes to Vulkan's, which takes it */
#define VKR_BACKEND_OF(first) ((first) ? *(const uint8_t*)(first) : VKR_BACKEND_VULKAN)

/* each backend's own functions */
#if defined(HAVE_DEKO3D_VULKAN) || defined(HAVE_VKR_METAL)
/* one beside Vulkan's */
#ifdef HAVE_VKR_METAL
#define VKR_OTHER(name) vkr_mtl_##name
#define VKR_BACKEND_OTHER VKR_BACKEND_METAL
#else
#define VKR_OTHER(name) vkr_dk_##name
#define VKR_BACKEND_OTHER VKR_BACKEND_DEKO3D
#endif
#define VKR_DECLARE_FN(name, ret, params, args, first) \
   ret vkr_vk_##name params; ret VKR_OTHER(name) params;
#define VKR_DECLARE_PROC(name, params, args, first) \
   void vkr_vk_##name params; void VKR_OTHER(name) params;
VKR_API(VKR_DECLARE_FN, VKR_DECLARE_PROC)

#define VKR_DISPATCH_FN(name, ret, params, args, first) \
   ret vkr_##name params \
   { \
      if (VKR_BACKEND_OF(first) == VKR_BACKEND_OTHER) \
         return VKR_OTHER(name) args; \
      return vkr_vk_##name args; \
   }
#define VKR_DISPATCH_PROC(name, params, args, first) \
   void vkr_##name params \
   { \
      if (VKR_BACKEND_OF(first) == VKR_BACKEND_OTHER) \
         VKR_OTHER(name) args; \
      else \
         vkr_vk_##name args; \
   }
#else
#ifdef HAVE_VKR_D3D12
#define VKR_DECLARE_FN(name, ret, params, args, first) \
   ret vkr_vk_##name params; ret vkr_d3d9_##name params; ret vkr_d3d11_##name params; ret vkr_d3d12_##name params;
#define VKR_DECLARE_PROC(name, params, args, first) \
   void vkr_vk_##name params; void vkr_d3d9_##name params; void vkr_d3d11_##name params; void vkr_d3d12_##name params;
#define VKR_CASE_D3D12_FN(name, args) case VKR_BACKEND_D3D12: return vkr_d3d12_##name args;
#define VKR_CASE_D3D12_PROC(name, args) case VKR_BACKEND_D3D12: vkr_d3d12_##name args; return;
#else
#define VKR_DECLARE_FN(name, ret, params, args, first) \
   ret vkr_vk_##name params; ret vkr_d3d9_##name params; ret vkr_d3d11_##name params;
#define VKR_DECLARE_PROC(name, params, args, first) \
   void vkr_vk_##name params; void vkr_d3d9_##name params; void vkr_d3d11_##name params;
#define VKR_CASE_D3D12_FN(name, args)
#define VKR_CASE_D3D12_PROC(name, args)
#endif
VKR_API(VKR_DECLARE_FN, VKR_DECLARE_PROC)

#define VKR_DISPATCH_FN(name, ret, params, args, first) \
   ret vkr_##name params \
   { \
      switch (VKR_BACKEND_OF(first)) \
      { \
         case VKR_BACKEND_D3D11: return vkr_d3d11_##name args; \
         case VKR_BACKEND_D3D9: return vkr_d3d9_##name args; \
         VKR_CASE_D3D12_FN(name, args) \
         default: break; \
      } \
      return vkr_vk_##name args; \
   }
#define VKR_DISPATCH_PROC(name, params, args, first) \
   void vkr_##name params \
   { \
      switch (VKR_BACKEND_OF(first)) \
      { \
         case VKR_BACKEND_D3D11: vkr_d3d11_##name args; return; \
         case VKR_BACKEND_D3D9: vkr_d3d9_##name args; return; \
         VKR_CASE_D3D12_PROC(name, args) \
         default: break; \
      } \
      vkr_vk_##name args; \
   }
#endif
VKR_API(VKR_DISPATCH_FN, VKR_DISPATCH_PROC)

#endif
