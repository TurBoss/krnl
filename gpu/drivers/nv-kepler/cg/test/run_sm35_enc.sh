#!/bin/sh
# Builds and runs the host test of the SM35 re-encoder against envydis: run_sm35_enc.sh [-e envydis] [-d dir] [-v]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../../.." || exit 1
O=objs/sm35
mkdir -p $O tmp/sm35
. scripts/host-objs.sh
flags="-std=c++20 -O1 -g -Wall -Wextra -Werror -Iinclude -Iuser -Igpu -fsanitize=undefined,bounds -fsanitize-trap=all -MD"
objs="" pids=""
for f in gpu/drivers/nv-kepler/cg/sm35.cc gpu/drivers/nv-kepler/cg/test/sm35_enc_test.cc; do
    o=$O/$(echo "$f" | tr / _).o
    objs="$objs $o"
    host_stale "$o" || continue
    ${CXX:-clang++} $flags -c "$f" -o "$o" &
    pids="$pids $!"
done
for p in $pids; do wait "$p" || exit 1; done
${CXX:-clang++} -fsanitize=undefined,bounds -fsanitize-trap=all $objs -o $O/sm35_enc_test || exit 1
exec $O/sm35_enc_test "$@"
