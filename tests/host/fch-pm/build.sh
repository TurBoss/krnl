#!/bin/sh
# build.sh: SB800/FCH PM registers an SMBus driver may use through the kernel -> objs/host/fch-pm/fch_pm_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
O=objs/host/fch-pm; mkdir -p $O; rm -f $O/*
clang++ -std=c++20 -O1 -g -Wall -Wextra -fsanitize=undefined -fsanitize-trap=all -Iinclude tests/host/fch-pm/fch_pm_test.cc -o $O/fch_pm_test
