#!/bin/sh
# build.sh: AGP GART chipset entries against register models -> objs/host/agp-gart/agp_gart_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
O=objs/host/agp-gart; mkdir -p $O; rm -f $O/*
clang++ -std=c++20 -O1 -g -Wall -Wextra -fsanitize=undefined -fsanitize-trap=all -Iinclude -I. \
    tests/host/agp-gart/agp_gart_test.cc kern/agp.cc kern/agp/intel.cc kern/agp/ali.cc kern/agp/amd_k7.cc -o $O/agp_gart_test
