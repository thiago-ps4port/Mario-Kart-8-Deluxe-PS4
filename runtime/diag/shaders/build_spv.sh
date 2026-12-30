#!/usr/bin/env bash
# Compiles dg_scan.comp into the SPIR-V headers diag/dg_scan*_spv.h, as gfx/framegen/shaders/build_spv.sh does its own.
set -euo pipefail
cd "$(dirname "$0")"
GLS="$(command -v glslangValidator || ls "${VULKAN_SDK:-/c/VulkanSDK/1.4.363.0}"/Bin/glslangValidator* 2>/dev/null | head -1)"
VAL="$(ls "$(dirname "$GLS")"/spirv-val* | head -1)"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
for name in dg_scan_spv dg_scan3d_spv; do
    flags=(-V --target-env vulkan1.1)
    [ $name = dg_scan3d_spv ] && flags+=(-DVOLUME)
    "$GLS" "${flags[@]}" -o "$tmp/$name.spv" dg_scan.comp > "$tmp/log" || { cat "$tmp/log"; exit 1; }
    "$VAL" --target-env vulkan1.1 "$tmp/$name.spv"
    "$GLS" "${flags[@]}" --vn $name -o "../$name.h" dg_scan.comp > /dev/null
    echo "dg_scan.comp -> diag/$name.h"
done
