#!/bin/sh
# Host check of the GCN format maps; unused functions of the driver file are dropped at link time
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
mkdir -p objs/gcn-test
${CXX:-g++} -std=c++20 -O1 -Wall -Wextra -Werror -ffunction-sections -fdata-sections -Wl,--gc-sections -Iinclude -Iuser -Igpu \
    gpu/drivers/amd-gcn/test/fmt_test.cc gpu/drivers/amd-gcn/gcn_pipe_state.cc gpu/core/pipe.cc -o objs/gcn-test/fmt_test || exit 1
exec objs/gcn-test/fmt_test
