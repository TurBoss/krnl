#!/bin/sh
# Host test of the USC model's operand forms over the whole register range: form_test.sh [groups]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only

set -eu
cd "$(dirname "$0")/../../../.."
O=objs/pvr-form-test
mkdir -p $O
rm -f $O/form_test
"${CXX:-g++}" -std=c++20 -Wall -Wextra -Werror -O1 -g -fno-rtti -fsanitize=address,undefined -fno-sanitize=vptr \
    -fno-sanitize-recover=undefined -Iinclude -Iuser -Igpu -I. \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    gpu/drivers/pvr-rogue/test/form_test.cc gpu/drivers/pvr-rogue/usc.cc -o $O/form_test
exec $O/form_test "$@"
