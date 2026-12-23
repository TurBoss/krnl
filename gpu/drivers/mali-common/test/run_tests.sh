#!/bin/sh
# Host tests of the shared Mali code: page tables, and mali-bifrost's register trace against the recorded one
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only

set -eu
cd "$(dirname "$0")/../../../.."
out=tmp/mali-common-test
mkdir -p "$out"
cxx() { "${CXX:-g++}" -std=c++20 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined \
    -fno-sanitize-recover=undefined -Iinclude -isystem user -Igpu -Iscripts "$@"; }
cxx gpu/drivers/mali-common/test/mmu_test.cc -o "$out/mmu_test"
"$out/mmu_test"
cxx -DMALI_MMIO_HOST -DBIFROST_SOURCE='"drivers/mali-bifrost/driver.cc"' \
    gpu/drivers/mali-common/test/bifrost_trace_test.cc -o "$out/bifrost_trace_test"
"$out/bifrost_trace_test" gpu/drivers/mali-common/test/bifrost_trace.txt
