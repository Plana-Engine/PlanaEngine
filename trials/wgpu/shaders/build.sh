#!/bin/bash
# Compiles Trial.slang: bindless SPIR-V with SLANGC (2026.12), portable SPIR-V and WGSL with SLC (survey/slc.cpp).
# One file per entry point; without SLC only the bindless ones.
cd "$(dirname "$0")"; mkdir -p bindless portable
while IFS=$'\t' read -r _ file entry stage _; do
  "${SLANGC:-slangc}" "$file" -DBINDLESS -target spirv -profile spirv_1_5 -force-glsl-scalar-layout \
    -fvk-use-entrypoint-name -matrix-layout-column-major -warnings-disable 39001 \
    -entry "$entry" -stage "${stage,,}" -o "bindless/$entry.spv"
done < <(cat entries.tsv ray_entries.tsv)
[ -z "$SLC" ] && exit
$SLC portable spirv < entries.tsv; $SLC portable wgsl -DWGSL_TARGET < entries.tsv
sed -i "s/@interpolate(flat)  /  /" portable/*.wgsl
