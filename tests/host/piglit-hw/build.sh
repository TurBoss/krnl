#!/bin/sh
# Builds the Piglit hardware runner -> objs/host/piglit-hw/piglit_hw
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." && mkdir -p objs/host/piglit-hw && \
  clang++ -std=c++20 -O2 -Wall -Wextra tests/host/piglit-hw/piglit_hw.cc -o objs/host/piglit-hw/piglit_hw
