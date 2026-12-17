#!/bin/sh
# Builds and runs the host test of the BO handle index
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
mkdir -p objs/bo-index-test
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Iinclude -Iuser -Igpu -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    gpu/gpu-srv/test/bo_index_test.cc -o objs/bo-index-test/test || exit 1
exec objs/bo-index-test/test
