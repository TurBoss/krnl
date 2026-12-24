#!/bin/sh
# Builds and runs the AGX UAT, handoff and heap host test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/host/apple-agx-uat-mem
src=gpu/drivers/apple-agx
mkdir -p $out/tmp || exit 1
export TMPDIR=$PWD/$out/tmp
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Iinclude -Iuser -Igpu $src/fwmem.cc $src/test/uat_mem_test.cc -o $out/uat_mem_test || exit 1
exec $out/uat_mem_test "$@"
