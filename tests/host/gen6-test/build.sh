#!/bin/sh
# Builds the Sandy Bridge and Haswell batch tests -> objs/host/gen6-test; Mesa decoder and disassembler libraries from objs/
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
cd "$(dirname "$0")/../../.."
. scripts/host-rivr.sh
L=objs M=${MESA:-/home/ai/src/mesa-remeber/mesa} O=objs/host/gen6-test T=$(pwd)/tests/host/gen6-test
[ -f $L/mesa-brw/libbrwcheck.a ] || sh tests/host/eu-test/mesa/build.sh
[ -f $L/mesa-dec/libmesadec.a ] || sh tests/host/xe-dec/build-lib.sh
B=$M/objs/build-i965-x86-64 C=gpu/drivers/intel-common G=gpu/drivers/intel-gen6 E=gpu/drivers/intel-xe/eu
rm -rf $O && mkdir -p $O
clang -std=gnu11 -O1 -g -w -D_GNU_SOURCE -DHAVE_PTHREAD -DHAVE_ENDIAN_H -DHAVE___BUILTIN_CLZ -DHAVE___BUILTIN_CTZ -DHAVE___BUILTIN_FFS \
  -I$M/include -I$M/src -I$B/src -I$M/src/intel -I$B/src/intel -I$M/src/mesa -I$M/src/mapi -I$M/src/gallium/include -I$M/src/util -c $T/dec60.c -o $O/dec60.o
for t in ${TESTS:-test hsw_test}; do
clang++ -no-pie -std=c++20 -O1 -g -Wall -Wextra -Wno-missing-field-initializers -DINTEL_GEN6 -fsanitize=undefined,bounds -fsanitize-trap=all \
  -Iinclude -Iuser -Igpu -isystem rivr -isystem rivr/comp $T/$t.cc $C/render.cc $C/render_rect.cc $C/render_shadow.cc $C/render_ms.cc $C/render_pipe.cc $C/render_query.cc \
  $C/render_fmt.cc $C/render_native.cc $C/render_hiz.cc $([ -f $C/render_index.cc ] && echo $C/render_index.cc) $G/render_gen.cc $G/render_state.cc $G/render_state60.cc $([ -f $G/render_state70.cc ] && echo $G/render_state70.cc $G/render_compute70.cc) $G/render_compute.cc $G/render_compute60.cc $G/layout.cc $E/*.cc gpu/core/shader/doubles.cc \
  gpu/core/shader/ir.cc $([ -f gpu/core/shader/fragtest.cc ] && echo gpu/core/shader/fragtest.cc) gpu/core/shader/interp.cc gpu/core/shader/jit.cc gpu/core/pipe.cc gpu/core/util/prim_aa.cc $T/../xe-test/host_usr.cc $O/dec60.o \
  $L/mesa-dec/libmesadec.a $L/mesa-brw/libbrwcheck.a rivr/build/librivr.a -lexpat -lz -lpthread -lm -o $O/$t
done
