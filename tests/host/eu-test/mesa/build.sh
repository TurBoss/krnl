#!/bin/sh
# Builds Mesa 21.3.9 brw_disasm/brw_eu_validate into objs/mesa-brw/libbrwcheck.a for Gen12 encoder cross-checks
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
#
# Env: MESA=<mesa 21.3.9 src>, MESA_BUILD=<configured meson dir>, ASSERTS=1 keeps Mesa asserts.
set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../../.." && pwd)
OUT=$ROOT/objs/mesa-brw
M=${MESA:-/home/ai/src/mesa-remeber/mesa}
B=${MESA_BUILD:-$M/objs/build-i965-x86-64}
CC=${CC:-clang}
CXX=${CXX:-clang++}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 4)}

rm -rf "$OUT"
mkdir -p "$OUT/obj" "$OUT/asm"

INC="-I$HERE -I$M/include -I$M/src -I$B/src -I$M/src/intel -I$B/src/intel
 -I$M/src/intel/compiler -I$M/src/compiler -I$B/src/compiler
 -I$M/src/compiler/nir -I$B/src/compiler/nir -I$M/src/util
 -I$M/src/mesa -I$M/src/mapi -I$M/src/gallium/include"

DEF="-D_GNU_SOURCE -DHAVE_PTHREAD -DHAVE_ENDIAN_H -DHAVE_STRTOF -DHAVE_TIMESPEC_GET
 -DHAVE___BUILTIN_BSWAP32 -DHAVE___BUILTIN_BSWAP64 -DHAVE___BUILTIN_CLZ
 -DHAVE___BUILTIN_CLZLL -DHAVE___BUILTIN_CTZ -DHAVE___BUILTIN_EXPECT
 -DHAVE___BUILTIN_FFS -DHAVE___BUILTIN_FFSLL -DHAVE___BUILTIN_POPCOUNT
 -DHAVE___BUILTIN_POPCOUNTLL -DHAVE___BUILTIN_UNREACHABLE
 -DHAVE_FUNC_ATTRIBUTE_CONST -DHAVE_FUNC_ATTRIBUTE_FLATTEN -DHAVE_FUNC_ATTRIBUTE_MALLOC
 -DHAVE_FUNC_ATTRIBUTE_PURE -DHAVE_FUNC_ATTRIBUTE_UNUSED
 -DHAVE_FUNC_ATTRIBUTE_WARN_UNUSED_RESULT -DHAVE_FUNC_ATTRIBUTE_WEAK
 -DHAVE_FUNC_ATTRIBUTE_FORMAT -DHAVE_FUNC_ATTRIBUTE_PACKED
 -DHAVE_FUNC_ATTRIBUTE_RETURNS_NONNULL -DHAVE_FUNC_ATTRIBUTE_NORETURN
 -DHAVE_FUNC_ATTRIBUTE_VISIBILITY -D__STDC_CONSTANT_MACROS -D__STDC_FORMAT_MACROS
 -D__STDC_LIMIT_MACROS -DPACKAGE_VERSION=\"21.3.9\""
[ "$ASSERTS" = 1 ] || DEF="$DEF -DNDEBUG"

CFLAGS="-std=gnu11 -O2 -g -fPIC -w $DEF $INC"
CXXFLAGS="-std=c++14 -O2 -g -fPIC -w $DEF $INC"

# Mesa sources: EU emit/compact/validate/disasm, device tables, minimal util.
CSRC="intel/compiler/brw_disasm.c intel/compiler/brw_disasm_info.c
 intel/compiler/brw_eu_compact.c intel/compiler/brw_eu_validate.c
 intel/compiler/brw_eu_util.c intel/compiler/brw_eu_emit.c
 intel/compiler/brw_reg_type.c intel/compiler/brw_packed_float.c
 intel/dev/intel_device_info.c intel/dev/intel_debug.c
 util/ralloc.c util/half_float.c util/softfloat.c util/debug.c util/log.c
 util/os_misc.c util/os_file.c"
CXXSRC="intel/compiler/brw_eu.cpp util/u_printf.cpp"

compile() { # compiler flags src obj
   echo "  CC $(basename "$3")"
   $1 $2 -c "$3" -o "$4"
}

n=0
for f in $CSRC; do
   compile "$CC" "$CFLAGS" "$M/src/$f" "$OUT/obj/$(basename "$f" .c).o" &
   n=$((n + 1)); [ $((n % JOBS)) -ne 0 ] || wait
done
for f in $CXXSRC; do
   compile "$CXX" "$CXXFLAGS" "$M/src/$f" "$OUT/obj/$(basename "$f" .cpp).o" &
   n=$((n + 1)); [ $((n % JOBS)) -ne 0 ] || wait
done
compile "$CC" "$CFLAGS -Wall" "$HERE/brwcheck.c" "$OUT/obj/brwcheck.o" &
wait

for o in $(echo $CSRC $CXXSRC | tr ' ' '\n' | sed 's,.*/,,; s,\.c$,.o,; s,\.cpp$,.o,') brwcheck.o; do
   [ -f "$OUT/obj/$o" ] || { echo "missing $o" >&2; exit 1; }
done
ar rcs "$OUT/libbrwcheck.a" "$OUT"/obj/*.o
echo "  AR libbrwcheck.a"

# Smoke test links Mesa's own encoder (brw_eu_emit) from the same library.
$CXX $CXXFLAGS -Wall "$HERE/smoke.cc" -o "$OUT/smoke" "$OUT/libbrwcheck.a" -lpthread -lm
echo "  LD smoke"
$CC $CFLAGS -Wall "$HERE/brwdis.c" -o "$OUT/brwdis" "$OUT/libbrwcheck.a" -lstdc++ -lpthread -lm
echo "  LD brwdis"

# i965_asm: Mesa's flex/bison EU assembler (-g tgl for Gen12).
if command -v flex >/dev/null && command -v bison >/dev/null; then
   T=$M/src/intel/tools
   bison -d -o "$OUT/asm/i965_gram.tab.c" "$T/i965_gram.y" 2>"$OUT/asm/bison.log"
   flex -o "$OUT/asm/i965_lex.yy.c" "$T/i965_lex.l"
   AFLAGS="$CFLAGS -I$T -I$OUT/asm"
   $CC $AFLAGS -c "$OUT/asm/i965_gram.tab.c" -o "$OUT/asm/i965_gram.tab.o"
   $CC $AFLAGS -c "$OUT/asm/i965_lex.yy.c" -o "$OUT/asm/i965_lex.yy.o"
   $CC $AFLAGS -c "$T/i965_asm.c" -o "$OUT/asm/i965_asm.o"
   $CXX -o "$OUT/i965_asm" "$OUT"/asm/*.o "$OUT/libbrwcheck.a" -lpthread -lm
   echo "  LD i965_asm"
fi

rm -rf "$OUT/obj" "$OUT/asm"
echo "done: $OUT"
