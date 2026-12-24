#!/bin/sh
# Builds and runs the host test of the tape driver against a model of a SCSI tape drive
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
cd "$(dirname "$0")/../../.."
out=${OUT:-objs/tape-test}
mkdir -p "$out"
c++ -std=c++20 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined -Iinclude -Iuser -Iblk tests/host/tape-test/tape_test.cc -o "$out/tape_test"
"$out/tape_test" "$@"
