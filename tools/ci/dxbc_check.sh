#!/bin/sh
# One DXBC container read back: dxbc-spirv (DXVK's DXBC front end)
# disassembles it and compiles it to SPIR-V, which spirv-val must pass.
# DXBC_SPIRV_TOOLS: the directory of its dxbc_disasm and dxbc_compiler.
set -e
t=${DXBC_SPIRV_TOOLS:?}
out=${TMPDIR:-/tmp}/dxbc_check.$$
trap 'rm -f "$out".dis "$out".spv "$out".log' EXIT
if ! "$t"/dxbc_disasm "$1" > "$out".dis 2>&1; then tail -5 "$out".dis; exit 1; fi
if ! "$t"/dxbc_compiler --no-colors --spv "$out".spv "$1" > "$out".log 2>&1; then tail -5 "$out".log; exit 1; fi
spirv-val --target-env vulkan1.3 "$out".spv
