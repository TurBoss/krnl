#!/bin/sh
# build.sh: power sequence of the CI20 Wi-Fi chip -> objs/host/ci20-wifi-power/ci20_wifi_power_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
mkdir -p objs/host/ci20-wifi-power
rm -f objs/host/ci20-wifi-power/ci20_wifi_power_test
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=undefined -fsanitize-trap=all \
    -I. -Iinclude tests/host/ci20-wifi-power/ci20_wifi_power_test.cc -o objs/host/ci20-wifi-power/ci20_wifi_power_test
