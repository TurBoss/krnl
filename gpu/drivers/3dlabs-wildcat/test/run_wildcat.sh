#!/bin/sh
# Builds and runs the host test of the Wildcat II driver: run_wildcat.sh [2D rounds [seed]]
# WILDCAT_TRACES names the directory of vendor.raw and trace-mode*.raw (default ~/src/mesa-remeber/tmp/wildcat2)
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
mkdir -p objs/wildcat-test
flags="-std=c++20 -O1 -g -Wall -Wextra -fno-rtti -Igpu/drivers/3dlabs-wildcat/test/shadow -Iinclude -Iuser -Igpu -Ii2c -I. -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
objs=""
for f in gpu/drivers/common/mode.cc gpu/core/pipe.cc i2c/core/algo_bit.cc i2c/core/core.cc gpu/drivers/3dlabs-wildcat/test/wildcat_test.cc; do
    o=objs/wildcat-test/$(echo "$f" | tr / _).o
    objs="$objs $o"
    ${CXX:-g++} $flags -c "$f" -o "$o" || exit 1
done
${CXX:-g++} -fsanitize=address,undefined $objs -o objs/wildcat-test/wildcat_test || exit 1
exec objs/wildcat-test/wildcat_test "$@"
