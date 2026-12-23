#!/bin/sh
# Host checks for PowerVR Rogue texture state of the pipe backend
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only

set -eu
cd "$(dirname "$0")/../../../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
"${CXX:-g++}" -std=c++20 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined \
    -fno-sanitize-recover=undefined -ffunction-sections -fdata-sections -Wl,--gc-sections -Iinclude -Iuser -Igpu \
    gpu/drivers/pvr-rogue/test/tex_test.cc gpu/core/pipe.cc -o "$tmp/tex_test"
"$tmp/tex_test"
