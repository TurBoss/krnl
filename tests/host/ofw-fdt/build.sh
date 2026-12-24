#!/bin/sh
# build.sh: Open Firmware / Sun PROM v2 flattener against synthetic trees -> objs/host/ofw-fdt/ofw_fdt_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
O=objs/host/ofw-fdt; mkdir -p "$O"; rm -f "${O:?}"/*
clang++ -std=c++20 -O1 -g -Wall -Wextra -fsanitize=undefined -fsanitize-trap=all -Iinclude -I. \
    tests/host/ofw-fdt/ofw_fdt_test.cc -o "$O"/ofw_fdt_test
