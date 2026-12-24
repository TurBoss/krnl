#!/bin/sh
# Host test of Rogue USC code generation on the USC model against the IR interpreter: isa_test.sh [programs] [-v] [-x stop at the first failure]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only

set -eu
cd "$(dirname "$0")/../../../.."
O=objs/pvr-isa-test
mkdir -p $O
. scripts/host-rivr.sh
"${CXX:-g++}" -std=c++20 -Wall -Wextra -Werror -O1 -g -fno-rtti -fsanitize=address,undefined -fno-sanitize=vptr \
    -fno-sanitize-recover=undefined -Iinclude -Iuser -Igpu -I. -isystem rivr -isystem rivr/comp \
    gpu/drivers/pvr-rogue/test/isa_test.cc gpu/drivers/pvr-rogue/usc.cc gpu/core/shader/ir.cc \
    gpu/core/shader/interp.cc gpu/core/shader/jit.cc rivr/build/librivr.a -lpthread -o $O/isa_test
exec $O/isa_test "$@"
