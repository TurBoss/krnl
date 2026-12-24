#!/bin/sh
# Host test of the Devicetree property and phandle lookup (kDevMapDtProp, kDevMapDtPhandle): run.sh [random rounds]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
cd "$(dirname "$0")/../../.."
out=objs/fdt-lookup-test
mkdir -p "$out"
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-Iinclude -Iuser -Iscripts hal/common/test/fdt_lookup_test.cc -o "$out/fdt_lookup_test" -pthread
"$out/fdt_lookup_test" "$@"
