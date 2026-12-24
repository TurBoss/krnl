#!/bin/sh
# Builds the host tests of logical volumes, and runs the one that needs no images. scripts/test-lvm.py runs the other one.
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
cd "$(dirname "$0")/../../.."
out=${OUT:-objs/lvm-test}
mkdir -p "$out"
for t in lvm_test raid_test; do
    c++ -std=c++20 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined -DKRNL_HOST_TEST -Iinclude -Iuser -Iblk \
        tests/host/lvm-test/$t.cc blk/blk-srv/lvm2.cc blk/blk-srv/raid.cc -o "$out/$t"
done
"$out/lvm_test"
