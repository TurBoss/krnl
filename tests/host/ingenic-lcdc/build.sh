#!/bin/sh
# JZ4780 LCD controller, DesignWare HDMI and CI20 pixel clock against a register model -> objs/host/ingenic-lcdc/lcdc_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
mkdir -p objs/host/ingenic-lcdc
rm -f objs/host/ingenic-lcdc/lcdc_test
D=gpu/drivers/ingenic-lcdc
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Iinclude -Iuser -Igpu -Ii2c -I. tests/host/ingenic-lcdc/lcdc_test.cc $D/lcdc.cc $D/display.cc \
    gpu/drivers/common/dw_hdmi.cc gpu/drivers/common/mode.cc i2c/core/core.cc -o objs/host/ingenic-lcdc/lcdc_test
