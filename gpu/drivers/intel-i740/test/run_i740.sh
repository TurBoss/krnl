#!/bin/sh
# Builds and runs the host test of the Intel i740 driver: run_i740.sh [blitter rounds per depth [seed]]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
O=objs/i740-test
mkdir -p $O
flags="-std=c++20 -O2 -g -Wall -Wextra -fno-rtti -Igpu/drivers/intel-i740/test/shadow -Iinclude -Iuser -Igpu -Ii2c -I. -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
objs="" pids=""
for f in gpu/drivers/common/mode.cc i2c/core/algo_bit.cc i2c/core/core.cc gpu/drivers/intel-i740/test/i740_test.cc; do
    o=$O/$(echo "$f" | tr / _).o
    objs="$objs $o"
    ${CXX:-g++} $flags -c "$f" -o "$o" &
    pids="$pids $!"
done
for p in $pids; do wait "$p" || exit 1; done
${CXX:-g++} -fsanitize=address,undefined $objs -o $O/i740_test || exit 1
exec $O/i740_test "$@"
