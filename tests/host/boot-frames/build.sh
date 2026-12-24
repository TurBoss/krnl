#!/bin/sh
# build.sh: frames of packed boot modules -> objs/host/boot-frames/boot_frames_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
O=objs/host/boot-frames; mkdir -p "$O"; rm -f "${O:?}"/*
clang++ -std=c++20 -O1 -g -Wall -Wextra -fsanitize=undefined -fsanitize-trap=all -Iinclude -I. \
    tests/host/boot-frames/boot_frames_test.cc -o "$O"/boot_frames_test
