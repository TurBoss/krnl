#!/bin/sh
# build.sh: Intel device ID claims host test -> objs/host/intel-ids/ids_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
O=objs/host/intel-ids; mkdir -p $O; rm -f $O/*
F="-Itests/host/intel-ids/mock -std=c++20 -O1 -g -Wall -Wextra -Wno-unused-function -fsanitize=undefined -fsanitize-trap=all -Itests/host/xe-test/mock -Iinclude -Iuser -Igpu -I."
# intel_xe_claims() lives in platform.cc, before the Gen12 integrated parts in driver.cc
XE="gpu/drivers/intel-xe/platform.cc gpu/drivers/intel-xe/mtl.cc"
[ -f gpu/drivers/intel-xe/platform.cc ] || { XE=gpu/drivers/intel-xe/driver.cc; F="$F -DIDS_NO_PLATFORM"; }
for f in tests/host/intel-ids/ids_test.cc tests/host/intel-ids/probe_tu.cc tests/host/intel-ids/gen6_tu.cc tests/host/intel-ids/gen8_tu.cc $XE; do
    X=; [ $f = tests/host/intel-ids/gen6_tu.cc ] && X="-DINTEL_GEN6 -Ii2c"
    [ $f = tests/host/intel-ids/gen8_tu.cc ] && X="-DINTEL_GEN8 -Ii2c"
    clang++ $F $X -c $f -o $O/$(basename $f .cc).o || exit 1
done
# Only the ID tables run: the drivers' other code stays unresolved
clang++ -no-pie -fsanitize=undefined -fsanitize-trap=all -Wl,--unresolved-symbols=ignore-all $O/*.o -o $O/ids_test
