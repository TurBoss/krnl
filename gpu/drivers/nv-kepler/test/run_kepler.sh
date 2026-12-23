#!/bin/sh
# Builds and runs the host test of the NVIDIA Kepler driver on its simulator: run_kepler.sh [seed]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
O=objs/kepler-test
mkdir -p $O
. scripts/host-objs.sh
flags="-std=c++20 -O1 -g -Wall -Wextra -Werror -fno-rtti -Igpu/drivers/nv-kepler/test/shadow -Iinclude -Iuser -Igpu -I. -fsanitize=undefined,bounds -fsanitize-trap=all -fno-omit-frame-pointer -MD"
objs="" pids=""
for f in $(ls gpu/drivers/nv-kepler/*.cc | grep -v grload.cc) gpu/drivers/nv-common/vm_gf100.cc gpu/drivers/nv-common/gr_gf100.cc gpu/drivers/nv-kepler/test/kepler_test.cc; do
    o=$O/$(echo "$f" | tr / _).o
    objs="$objs $o"
    host_stale "$o" || continue
    ${CXX:-clang++} $flags -c "$f" -o "$o" &
    pids="$pids $!"
done
for p in $pids; do wait "$p" || exit 1; done
${CXX:-clang++} $objs -o $O/kepler_test || exit 1
exec $O/kepler_test "$@"
