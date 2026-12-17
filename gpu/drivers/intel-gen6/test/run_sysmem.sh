#!/bin/sh
# Builds and runs the host test of BOs in system memory: run_sysmem.sh
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
T=gpu/drivers/intel-gen6/test O=objs/gen6-sysmem
mkdir -p $O
${CXX:-g++} -std=c++20 -O2 -g -Wall -Wextra -Wno-missing-field-initializers -DINTEL_GEN6 -I$T/shadow -Iinclude -Iuser -Igpu -I. \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined gpu/drivers/intel-gen6/gtt.cc $T/sysmem_test.cc -o $O/test || exit 1
exec $O/test
