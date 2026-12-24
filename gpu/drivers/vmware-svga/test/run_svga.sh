#!/bin/sh
# Builds and runs the host test of the VMware SVGA II driver: run_svga.sh [ops per depth [seed]]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
mkdir -p objs/svga-test
. scripts/host-objs.sh
flags="-std=c++20 -O2 -g -Wall -Wextra -fno-rtti -Igpu/drivers/vmware-svga/test/shadow -Iinclude -Iuser -Igpu -I.
       -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
o=objs/svga-test/svga_test.o
if host_stale $o; then
    ${CXX:-g++} $flags -Wno-unused-function -MD -c gpu/drivers/vmware-svga/test/svga_test.cc -o $o || exit 1
fi
${CXX:-g++} -fsanitize=address,undefined $o -o objs/svga-test/svga_test || exit 1
[ $# -gt 0 ] && exec objs/svga-test/svga_test "$@"
objs/svga-test/svga_test 400 1 && objs/svga-test/svga_test 300 7
