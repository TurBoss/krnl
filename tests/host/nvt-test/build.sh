#!/bin/sh
# Builds the nv-tesla host test (probe, VM, PFIFO, PGRAPH ctxprog vs. nouveau ctxnv50.c, 2D, 3D) against the mock nv_mmio.h
# -> objs/host/nvt-test/nvt_test; ctxnv50.c and ctxnv40.h come from a Linux tree (LINUX)
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
cd "$(dirname "$0")/../../.." && C=gpu/drivers/nv-common T=gpu/drivers/nv-tesla S=tests/host/nvt-test O=objs/host/nvt-test
LX=${LINUX:-/home/ai/src/linux}/drivers/gpu/drm/nouveau/nvkm/engine/gr
[ -f $LX/ctxnv50.c ] || { echo "build.sh: no nouveau ctxnv50.c at $LX (set LINUX)"; exit 1; }
mkdir -p $O/ref && cp $LX/ctxnv50.c $LX/ctxnv40.h $O/ref/
clang -std=gnu11 -O1 -g -w -I$S/shim -c $O/ref/ctxnv50.c -o $O/ref_ctxnv50.o
clang++ -std=c++20 -O1 -g -Wall -Wextra -fsanitize=undefined,bounds -fsanitize-trap=all \
  -Itests/host/nvdisp-test/mock -Iinclude -Iuser -Igpu -Ii2c -Itests $S/nvt_test.cc tests/host/nvdisp-test/host_usr.cc $O/ref_ctxnv50.o \
  gpu/drivers/common/mode.cc i2c/core/core.cc i2c/core/algo_bit.cc \
  $C/bios.cc $C/init.cc $C/pll.cc $C/ddc.cc $C/disp.cc $T/driver.cc $T/vm.cc $T/fifo.cc $T/gr.cc $T/grctx.cc $T/grctx_gene.cc $T/accel.cc $T/accel3d.cc $T/pipe.cc $T/pipe_state.cc $T/pipe_blit.cc $T/compute.cc $T/cg/*.cc \
  gpu/core/util/prim_aa.cc gpu/core/shader/ir.cc gpu/core/shader/spirv.cc gpu/core/pipe.cc gpu/core/shader/glsl/*.cc \
  -o $O/nvt_test
