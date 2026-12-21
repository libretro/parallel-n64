#!/bin/sh
# One DXIL container through Microsoft's validator (DirectXShaderCompiler's
# dxv): the module's rules, and each container part against the module.
# DXC_TOOLS: the directory of its bin/dxv and lib/libdxcompiler.so.
t=${DXC_TOOLS:?}
out=${TMPDIR:-/tmp}/dxil_check.$$
"$t"/bin/dxv "$1" > "$out" 2>&1
if grep -q "Validation succeeded" "$out"; then rm -f "$out"; exit 0; fi
head -20 "$out"
rm -f "$out"
exit 1
