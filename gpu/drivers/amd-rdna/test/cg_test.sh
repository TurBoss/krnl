#!/bin/sh
# Host test of RDNA wave32 code generation. Set LLVM_MC for a versioned binary.
# SPDX-License-Identifier: GPL-2.0-only
set -eu
cd "$(dirname "$0")/../../../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
drv=gpu/drivers/amd-rdna
"${CXX:-g++}" -std=c++20 -O1 -Wall -Wextra -Iinclude -Iuser -Igpu -Itests -I. \
    gpu/core/shader/ir.cc gpu/core/shader/spirv.cc gpu/core/shader/glsl/*.cc \
    "$drv"/rdna_cg.cc "$drv"/test/cg_test.cc -o "$tmp/cg_test"
python3 -B "$drv"/test/cg_wave.py "$tmp/cg_test"
