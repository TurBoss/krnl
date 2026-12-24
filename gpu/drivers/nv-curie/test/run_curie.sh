#!/bin/sh
# Builds and runs the host test of the GeForce FX to 7 driver: run_curie.sh
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
O=objs/curie-test
mkdir -p $O
. scripts/host-objs.sh
flags="-std=c++20 -O1 -g -Wall -Wextra -Werror -fno-rtti -Itests/host/nvdisp-test/mock -Iinclude -Iuser -Igpu -Ii2c -I. -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -MD"
D=gpu/drivers/nv-common
objs="" pids=""
for f in $D/bios.cc $D/init.cc $D/pll.cc $D/ddc.cc gpu/drivers/common/mode.cc i2c/core/core.cc i2c/core/algo_bit.cc \
    tests/host/nvdisp-test/host_usr.cc gpu/drivers/nv-curie/test/curie_test.cc; do
    o=$O/$(echo "$f" | tr / _).o
    objs="$objs $o"
    host_stale "$o" || continue
    ${CXX:-g++} $flags -c "$f" -o "$o" &
    pids="$pids $!"
done
for p in $pids; do wait "$p" || exit 1; done
${CXX:-g++} -fsanitize=address,undefined $objs -o $O/curie_test || exit 1
exec $O/curie_test "$@"
