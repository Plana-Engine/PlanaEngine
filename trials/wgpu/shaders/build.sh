#!/bin/bash
# Compiles Trial.slang: bindless SPIR-V, portable SPIR-V, portable WGSL (one file per entry point).
cd "$(dirname "$0")"; S=~/w/survey/slc; mkdir -p bindless portable
$S bindless spirv -DBINDLESS < ray_entries.tsv
$S bindless spirv -DBINDLESS < entries.tsv; $S portable spirv < entries.tsv; $S portable wgsl -DWGSL_TARGET < entries.tsv
sed -i "s/@interpolate(flat)  /  /" portable/*.wgsl
