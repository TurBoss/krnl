#!/bin/sh
# build.sh: init's choice of card 0 and the gpu-srv instances -> objs/host/init-gpu-plan/plan_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
O=objs/host/init-gpu-plan; mkdir -p $O; rm -f $O/*
clang++ -std=c++20 -O1 -g -Wall -Wextra -fsanitize=undefined -fsanitize-trap=all -Iuser tests/host/init-gpu-plan/plan_test.cc -o $O/plan_test
