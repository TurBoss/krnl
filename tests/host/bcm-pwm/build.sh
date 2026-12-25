#!/bin/sh
# build.sh: headphone jack of the Raspberry Pi 1 to 4 against models of the PWM block, DMA and clock manager -> objs/host/bcm-pwm/bcm_pwm_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
mkdir -p objs/host/bcm-pwm
rm -f objs/host/bcm-pwm/bcm_pwm_test
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -DKRNL_HOST_MMIO -fsanitize=undefined -fsanitize-trap=all \
    -I. -Iinclude -Isnd -Iuser tests/host/bcm-pwm/bcm_pwm_test.cc snd/drivers/bcm-pwm/player.cc -o objs/host/bcm-pwm/bcm_pwm_test
