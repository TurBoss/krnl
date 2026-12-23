#!/bin/sh
# Builds the nv-common display host test (GF100/G80/G94 classes) against the mock nv_mmio.h -> objs/host/nvdisp-test/nvdisp_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." && D=gpu/drivers/nv-common && O=objs/host/nvdisp-test && mkdir -p $O && clang++ -std=c++20 -O1 -g -Wall -Wextra \
  -fsanitize=undefined,bounds -fsanitize-trap=all \
  -Itests/host/nvdisp-test/mock -Iinclude -Iuser -Igpu -Ii2c tests/host/nvdisp-test/nvdisp_test.cc tests/host/nvdisp-test/host_usr.cc \
  gpu/drivers/common/mode.cc i2c/core/core.cc i2c/core/algo_bit.cc \
  $D/bios.cc $D/init.cc $D/pll.cc $D/ddc.cc $D/disp.cc -o $O/nvdisp_test
