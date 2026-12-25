#!/bin/sh
# build.sh: USB Ethernet drivers of the LAN95xx and LAN78xx against models of the chips -> objs/host/usb-lan/usb_lan_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
mkdir -p objs/host/usb-lan
rm -f objs/host/usb-lan/usb_lan_test
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=undefined -fsanitize-trap=all \
    -Itests/host/intel-ids/mock -I. -Iinclude -Iusb -Inet -Iuser \
    tests/host/usb-lan/usb_lan_test.cc net/drivers/usb-net.cc net/drivers/usb-lan.cc net/drivers/usb-smsc95xx/driver.cc \
    net/drivers/usb-lan78xx/driver.cc net/drivers/nic.cc usb/core/usb_desc.cc usb/core/usb_pipe.cc -o objs/host/usb-lan/usb_lan_test
