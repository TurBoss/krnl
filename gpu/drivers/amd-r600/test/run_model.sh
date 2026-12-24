#!/bin/sh
# Builds and runs the host test of the card model's draw paths (model_test.cc): run_model.sh
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/r600-model-test
mkdir -p $out
flags="-std=c++20 -O1 -g -Wall -Wextra -fno-rtti -Iinclude -Iuser -Igpu -I. -isystem rivr -isystem rivr/comp -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
src=gpu/drivers/amd-r600/test/model_test.cc
printf '%s/model_test: %s\n\t%s %s -MD -MP %s -o $@\n-include %s/*.d\n' "$out" "$src" "${CXX:-g++}" "$flags" "$src" "$out" > $out/Makefile
nice -n 10 make -s -f $out/Makefile $out/model_test || exit 1
exec $out/model_test "$@"
