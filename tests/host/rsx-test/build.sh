#!/bin/sh
# Builds the PS3 RSX channel host test (push ring, wrap jump, fences, M2MF copies) -> objs/host/rsx-test/rsx_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." && O=objs/host/rsx-test && mkdir -p $O && clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror \
  -fsanitize=undefined,bounds -fsanitize-trap=all \
  -Iinclude -Iuser -Igpu tests/host/rsx-test/rsx_test.cc -o $O/rsx_test
