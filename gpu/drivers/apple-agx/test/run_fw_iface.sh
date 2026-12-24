#!/bin/sh
# Builds and runs the AGX firmware interface host test against the fake firmware
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/host/apple-agx-fw-iface
src=gpu/drivers/apple-agx
mkdir -p $out/tmp || exit 1
export TMPDIR=$PWD/$out/tmp
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -DKRNL_HOST_TEST -Iinclude -Iuser -I. -Ihal/common -Igpu $src/fwmem.cc $src/fw.cc $src/submit.cc $src/isa.cc $src/scratch.cc \
    $src/test/fw_model.cc $src/test/fw_iface_test.cc -o $out/fw_iface_test || exit 1
exec $out/fw_iface_test "$@"
