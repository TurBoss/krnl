// Shared MC146818 PC CMOS RTC reader for x86 and x86_64 HALs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>
#include "rtc.h"

namespace hal::x86 {

template <typename InB, typename OutB>
inline uint8_t cmos_read(uint8_t reg, InB inb_fn, OutB outb_fn) {
    outb_fn(0x70u, reg);
    return inb_fn(0x71u);
}

template <typename InB, typename OutB>
inline uint64_t cmos_rtc_read_epoch(InB inb_fn, OutB outb_fn) {
    while ((cmos_read(0x0Au, inb_fn, outb_fn) & 0x80u) != 0) {}
    uint8_t sec   = cmos_read(0x00u, inb_fn, outb_fn);
    uint8_t min   = cmos_read(0x02u, inb_fn, outb_fn);
    uint8_t hour  = cmos_read(0x04u, inb_fn, outb_fn);
    uint8_t day   = cmos_read(0x07u, inb_fn, outb_fn);
    uint8_t month = cmos_read(0x08u, inb_fn, outb_fn);
    uint8_t year  = cmos_read(0x09u, inb_fn, outb_fn);
    const uint8_t reg_b = cmos_read(0x0Bu, inb_fn, outb_fn);
    if ((reg_b & 0x04u) == 0) {
        sec   = hal::bcd_to_bin(sec);
        min   = hal::bcd_to_bin(min);
        hour  = hal::bcd_to_bin(hour & 0x7Fu);
        day   = hal::bcd_to_bin(day);
        month = hal::bcd_to_bin(month);
        year  = hal::bcd_to_bin(year);
    }
    return hal::ymd_to_epoch(2000u + year, month, day, hour, min, sec);
}

} // namespace hal::x86
