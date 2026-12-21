#!/bin/sh
# One DXIL container through Microsoft's validator (DirectXShaderCompiler's
# dxv: the module's rules, and each container part against the module),
# then through dxil-spirv, the reader vkd3d-proton runs D3D12 shaders
# with, its SPIR-V passed through spirv-val.
# DXC_TOOLS: the directory of bin/dxv and lib/libdxcompiler.so.
# DXIL_SPIRV_TOOLS: the directory of dxil-spirv; unset, that half is left out.
t=${DXC_TOOLS:?}
out=${TMPDIR:-/tmp}/dxil_check.$$
"$t"/bin/dxv "$1" > "$out" 2>&1
if ! grep -q "Validation succeeded" "$out"; then
   head -20 "$out"
   rm -f "$out"
   exit 1
fi
rm -f "$out"
if [ -n "$DXIL_SPIRV_TOOLS" ]; then
   if ! LD_LIBRARY_PATH="$DXIL_SPIRV_TOOLS" "$DXIL_SPIRV_TOOLS"/dxil-spirv "$1" --output "$out.spv" > "$out" 2>&1 \
         || ! spirv-val --target-env vulkan1.3 "$out.spv" >> "$out" 2>&1; then
      head -20 "$out"
      rm -f "$out" "$out.spv"
      exit 1
   fi
   rm -f "$out" "$out.spv"
fi
exit 0
