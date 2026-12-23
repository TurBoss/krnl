#!/bin/sh
# Builds the EU instruction layer tests against Mesa's gen and elk libraries (objs/mesa27) and Mesa 21.3.9 (objs/mesa-brw)
# -> objs/host/eu-isa
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=$ROOT/objs/host/eu-isa
M=${MESA27:-$HOME/src/mesa}
B=$ROOT/objs/mesa27
D=$ROOT/gpu/drivers/intel-xe/eu
H=$ROOT/tests/host/xe-test/host_usr.cc
[ -f "$B/nir_stub.o" ] || sh "$HERE/build-mesa27.sh"
[ -f "$ROOT/objs/mesa-brw/libbrwcheck.a" ] || sh "$ROOT/tests/host/eu-test/mesa/build.sh"
mkdir -p "$OUT"
W="-std=c++20 -O1 -g -Wall -Wextra -fsanitize=undefined,bounds -fsanitize-trap=all -fno-sanitize=alignment -I$ROOT/include -I$ROOT/user -I$ROOT/gpu"
for f in gen encode flow swsb msg; do
  clang++ $W -c "$D/$f.cc" -o "$OUT/$f.o"
done
OBJS="$OUT/gen.o $OUT/encode.o $OUT/flow.o $OUT/swsb.o $OUT/msg.o"
MI="-I$M/src/intel/compiler/gen -I$B/src/intel/compiler/gen -I$M/src/intel -I$B/src/intel -I$M/src -I$B/src -I$M/include"
MD="-D_GNU_SOURCE -I/usr/include/libdrm $(grep -oE 'DHAVE_(_BUILTIN|FUNC|PTHREAD|ENDIAN|STRUCT|UINT128)[A-Za-z_0-9]*' "$B/build.ninja" | sort -u | sed 's/^/-/')"
L="-Wl,--start-group $B/src/util/libmesa_util.a $B/src/util/libmesa_util_simd.a $B/src/util/blake3/libblake3.a $B/src/c11/impl/libmesa_util_c11.a $B/src/util/libxmlconfig.a -Wl,--end-group -lz -lzstd -ldrm -lexpat -lpthread -lm"
GEN="$B/src/intel/compiler/gen/libintel_compiler_gen.a $B/src/intel/dev/libintel_dev.a"
K="-std=c++20 -O1 -g -w -I$ROOT/include -I$ROOT/user -I$ROOT/gpu"
for t in isa_test msg_test; do
  clang++ $K $MI $MD "$HERE/$t.cc" $OBJS "$H" $GEN $L -o "$OUT/$t"
done
clang++ $K -I$M/src/intel/compiler/elk $MI $MD "$HERE/elk_test.cc" $OBJS "$H" "$B/nir_stub.o" \
  "$B/src/intel/compiler/elk/libintel_compiler_elk.a" $GEN $L -o "$OUT/elk_test"
clang++ $W -Wno-missing-field-initializers "$HERE/swsb_test.cc" "$OUT/gen.o" "$OUT/encode.o" "$OUT/flow.o" "$OUT/swsb.o" "$H" \
  -lpthread -lm -o "$OUT/swsb_test"
# Xe-LPG code generation validated by Mesa: the compiler and the shader IR besides the instruction layer
S=$ROOT/gpu/core/shader
CG=""
for f in isel stage geom geom60 tess tess75 fp64 compute compute60 ra spill opt sched cg legalize; do CG="$CG $D/$f.cc"; done
clang++ $K $MI $MD "$HERE/mtl_cg_test.cc" $OBJS $CG "$S/ir.cc" "$S/doubles.cc" "$S/spirv.cc" "$ROOT/gpu/core/pipe.cc" "$H" $GEN $L \
  -o "$OUT/mtl_cg_test"
# Against Mesa 21.3.9: control flow and the legacy message descriptors
MB=${MESA:-/home/ai/src/mesa-remeber/mesa}
BB=${MESA_BUILD:-$MB/objs/build-i965-x86-64}
MINC="-I$ROOT/tests/host/eu-test/mesa -I$MB/include -I$MB/src -I$BB/src -I$MB/src/intel -I$MB/src/intel/compiler -I$MB/src/compiler
 -I$BB/src/compiler -I$MB/src/compiler/nir -I$BB/src/compiler/nir -I$MB/src/util -I$MB/src/mesa -I$MB/src/mapi -I$MB/src/gallium/include"
MDEF="-D_GNU_SOURCE -DHAVE_PTHREAD -DHAVE_ENDIAN_H -DHAVE_TIMESPEC_GET"
clang++ -std=c++20 -O1 -g -w -DNDEBUG $MDEF $MINC -I$ROOT/include -I$ROOT/user -I$ROOT/gpu "$HERE/flow_test.cc" "$D/gen.cc" "$D/encode.cc" "$D/flow.cc" "$H" \
  "$ROOT/objs/mesa-brw/libbrwcheck.a" -lpthread -lm -o "$OUT/flow_test"
clang++ -std=c++20 -O1 -g -w $MDEF $MINC -I$ROOT/include -I$ROOT/user -I$ROOT/gpu "$HERE/msg_old_test.cc" "$D/gen.cc" "$D/encode.cc" "$D/msg.cc" "$H" \
  "$ROOT/objs/mesa-brw/libbrwcheck.a" -lpthread -lm -o "$OUT/msg_old_test"
echo "built $OUT"
