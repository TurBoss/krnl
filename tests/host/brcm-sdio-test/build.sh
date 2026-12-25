#!/bin/sh
# build.sh: brcmfmac on SDIO against models of the card and both host controllers -> objs/host/brcm-sdio-test/brcm_sdio_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
mkdir -p objs/host/brcm-sdio-test
rm -f objs/host/brcm-sdio-test/brcm_sdio_test
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -DKRNL_HOST_MMIO -fsanitize=undefined -fsanitize-trap=all \
    -I. -Iinclude -Inet -Iuser tests/host/brcm-sdio-test/brcm_sdio_test.cc net/wifi/crypto.cc -o objs/host/brcm-sdio-test/brcm_sdio_test
