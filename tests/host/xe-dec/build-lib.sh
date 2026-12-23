#!/bin/sh
# Builds Mesa 21.3.9 intel_batch_decoder (genxml, isl format names) into objs/mesa-dec/libmesadec.a; links with objs/mesa-brw.
# Gfx12.5 decodes with the genxml of a current Mesa tree (MESA_GENXML).
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=$ROOT/objs/mesa-dec
M=${MESA:-/home/ai/src/mesa-remeber/mesa}
B=${MESA_BUILD:-$M/objs/build-i965-x86-64}
rm -rf "$OUT" && mkdir -p "$OUT/obj"
INC="-I$M/include -I$M/src -I$B/src -I$M/src/intel -I$B/src/intel -I$M/src/mesa -I$M/src/mapi -I$M/src/gallium/include
 -I$M/src/util -I$B/src/util -I$M/src/compiler -I$B/src/compiler"
DEF="-D_GNU_SOURCE -DHAVE_PTHREAD -DHAVE_ENDIAN_H -DHAVE_STRTOF -DHAVE_TIMESPEC_GET -DHAVE___BUILTIN_CLZ
 -DHAVE___BUILTIN_CTZ -DHAVE___BUILTIN_POPCOUNT -DHAVE___BUILTIN_FFS -DHAVE___BUILTIN_FFSLL -DHAVE___BUILTIN_EXPECT
 -DHAVE___BUILTIN_UNREACHABLE -DHAVE___BUILTIN_CLZLL -DHAVE_ZLIB -DHAVE___BUILTIN_POPCOUNTLL -DHAVE_FUNC_ATTRIBUTE_PACKED
 -DHAVE_FUNC_ATTRIBUTE_FORMAT -DHAVE_FUNC_ATTRIBUTE_UNUSED -DHAVE_FUNC_ATTRIBUTE_WEAK -DNDEBUG"
for f in intel/common/intel_decoder.c intel/common/intel_batch_decoder.c intel/common/intel_disasm.c \
         intel/isl/isl_format.c \
         util/hash_table.c; do
  clang -std=gnu11 -O1 -g -w -fPIC $DEF $INC -c "$M/src/$f" -o "$OUT/obj/$(basename $f .c).o"
done
clang -std=gnu11 -O1 -g -w -fPIC $DEF $INC -c "$B/src/intel/isl/isl_format_layout.c" -o "$OUT/obj/isl_format_layout.o"
# Gfx12.5 from today's Mesa genxml (21.3 lacks URB_ALLOC and more), flattened, as gen12.xml for intel_spec_load_from_path
G=${MESA_GENXML:-/home/ai/src/mesa/src/intel/genxml}
mkdir -p "$OUT/xml-src" "$OUT/xml125"
cp "$G"/gen*.xml "$OUT/xml-src/"
python3 "$G/genxml_import.py" --quiet --flatten "$OUT/xml-src/gen125.xml"
clang++ -std=c++17 -O2 "$HERE/genxml_old.cc" -o "$OUT/genxml_old"
"$OUT/genxml_old" "$OUT/xml-src/gen125.xml" "$OUT/xml125/gen12.xml" && rm -rf "$OUT/xml-src" "$OUT/genxml_old"
clang -std=gnu11 -O1 -g -Wall -fPIC $DEF $INC -DXE_DEC_XML125="\"$OUT/xml125\"" -I"$HERE" -c "$HERE/dec.c" -o "$OUT/obj/xe_dec.o"
ar rcs "$OUT/libmesadec.a" "$OUT"/obj/*.o
rm -rf "$OUT/obj"
echo "built $OUT/libmesadec.a"
