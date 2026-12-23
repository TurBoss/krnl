#!/bin/sh
# Builds tgsi_check and libtgsirun.a from Mesa's TGSI parser, sanity checker and tgsi_exec (sources used read-only)
# -> objs/host/tgsi-test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
O=$(cd "$HERE/../../.." && pwd)/objs/host/tgsi-test
M=${MESA27:-$HOME/src/mesa}
mkdir -p $O/gen/util/format $O/obj
python3 $M/src/util/format/u_format_table.py $M/src/util/format/u_format.yaml --enums > $O/gen/util/format/u_format_gen.h
C="-O1 -g -std=gnu11 -I$O/gen -I$M/include -I$M/src -I$M/src/gallium/include -I$M/src/gallium/auxiliary -I$M/src/util"
C="$C -DUTIL_ARCH_LITTLE_ENDIAN=1 -DUTIL_ARCH_BIG_ENDIAN=0 -DHAVE_PTHREAD -DHAVE_TIMESPEC_GET -DHAVE_STRUCT_TIMESPEC -D_GNU_SOURCE"
for f in tgsi_text tgsi_build tgsi_info tgsi_strings tgsi_parse tgsi_sanity tgsi_iterate tgsi_util tgsi_dump tgsi_exec; do
  gcc $C -c $M/src/gallium/auxiliary/tgsi/$f.c -o $O/obj/$f.o
done
gcc $C -c $M/src/gallium/auxiliary/cso_cache/cso_hash.c -o $O/obj/cso_hash.o
gcc $C -c $M/src/util/half_float.c -o $O/obj/half_float.o
gcc $C -c $M/src/util/softfloat.c -o $O/obj/softfloat.o
gcc $C -c $HERE/stubs.c -o $O/obj/stubs.o
gcc $C -c $HERE/tgsi_run.c -o $O/obj/tgsi_run.o
rm -f $O/libtgsirun.a
ar rcs $O/libtgsirun.a $O/obj/*.o
gcc $C $HERE/tgsi_check.c $O/libtgsirun.a -lm -o $O/tgsi_check
rm -rf $O/obj
