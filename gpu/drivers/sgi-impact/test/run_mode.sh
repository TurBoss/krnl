#!/bin/sh
# Builds and runs the host test of the IMPACT mode setting, VFC and DDC: run_mode.sh
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/impact-mode-test
mkdir -p $out
flags="-std=c++20 -O2 -g -Wall -Wextra -Werror -fno-rtti -Igpu/drivers/sgi-impact/test/shadow -Iinclude -Iuser -Igpu -Ii2c -I. -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
objs="" pids="" n=0
for f in gpu/drivers/sgi-impact/impact_vfc.cc gpu/drivers/sgi-impact/impact_mode.cc gpu/drivers/sgi-impact/impact_ddc.cc \
         gpu/drivers/common/mode.cc i2c/core/core.cc gpu/drivers/sgi-impact/test/mode_test.cc; do
    o=$out/$(echo "$f" | tr / _).o
    objs="$objs $o"
    ${CXX:-g++} $flags -c "$f" -o "$o" &
    pids="$pids $!"
    n=$((n + 1))
    # at most 3 compilers at once
    if [ $n -ge 3 ]; then
        for p in $pids; do wait "$p" || exit 1; done
        pids="" n=0
    fi
done
for p in $pids; do wait "$p" || exit 1; done
${CXX:-g++} -fsanitize=address,undefined $objs -o $out/mode_test || exit 1
exec $out/mode_test "$@"
