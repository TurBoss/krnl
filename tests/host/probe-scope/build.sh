#!/bin/sh
# build.sh: gpu-srv instance arguments and the PCI probe of one device -> objs/host/probe-scope/scope_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
O=objs/host/probe-scope; mkdir -p $O; rm -f $O/*
F="-Itests/host/probe-scope/mock -Itests/host/intel-ids/mock -std=c++20 -O1 -g -Wall -Wextra -Wno-unused-function -fsanitize=undefined -fsanitize-trap=all -Iinclude -Iuser -Igpu -I."
clang++ $F -c tests/host/probe-scope/scope_test.cc -o $O/scope_test.o || exit 1
# Only the table walk runs: the drivers stay unresolved
clang++ -no-pie -fsanitize=undefined -fsanitize-trap=all -Wl,--unresolved-symbols=ignore-all $O/scope_test.o -o $O/scope_test
