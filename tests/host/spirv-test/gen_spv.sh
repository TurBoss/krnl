#!/bin/sh
# gen_spv.sh outdir: SPIR-V of corpus/ (glslang default, glslang -Os, glslc -O) and bad/ (spirv-as)
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
mkdir -p "$1" && out=$(realpath "$1") && cd "$(dirname "$0")" || exit 1
for f in corpus/*; do
  b=$(basename $f)
  glslangValidator -V --target-env vulkan1.0 -o $out/$b.spv $f >/dev/null 2>&1 || { echo "glslang failed: $f"; exit 1; }
  glslangValidator -V --target-env vulkan1.0 -Os -o $out/$b.Os.spv $f >/dev/null 2>&1 || exit 1
  glslc --target-env=vulkan1.0 -O -o $out/$b.glslc.spv $f || exit 1
done
for f in bad/*.spvasm; do
  b=$(basename $f .spvasm)
  spirv-as --target-env vulkan1.0 -o $out/$b.spv $f || exit 1
done
