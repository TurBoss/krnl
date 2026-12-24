#!/bin/sh
# Host test of the vivante-gc pipe hooks on the core model
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/vivante-gc-test
src=gpu/drivers/vivante-gc
mkdir -p $out || exit 1
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -DKRNL_HOST_TEST -Iinclude -isystem user -Igpu $src/test/pipe_test.cc $src/pipe.cc $src/tex.cc $src/batch.cc $src/hwdb.cc \
    -o $out/pipe_test || exit 1
exec $out/pipe_test "$@"
