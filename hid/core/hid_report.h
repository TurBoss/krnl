// HID report descriptor parser (HID 1.11), independent of the transport
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"
#include <stddef.h>
#include <stdint.h>

namespace hid {

// Usages are 32-bit: page in the upper half.
constexpr uint32_t usage(uint32_t page, uint32_t id) { return page << 16 | id; }
constexpr uint32_t kPageDesktop = 0x01, kPageKeyboard = 0x07, kPageButton = 0x09, kPageConsumer = 0x0C, kPageDigitizer = 0x0D;

struct UsageRange {
    uint32_t min, max;
};

// One Input item: `count` values of `size` bits each.
struct ReportField {
    uint8_t  id;                    // report ID, 0 in descriptors without IDs
    uint8_t  size;
    bool     array, relative;       // array values select one of the usages
    uint32_t bit, count;            // position in the report without its ID byte
    int32_t  log_min, log_max;
    uint32_t range_at, ranges;      // usages in ReportMap::usages
    uint32_t collection;            // innermost one, an index into ReportMap::collections
    uint32_t value;                 // index of the first value over all fields
};

struct Collection {
    uint32_t usage;
    uint32_t parent;                // own index for an application collection at the top
    uint8_t  type;
};

struct ReportLen {
    uint8_t  id;
    uint32_t bits;
};

struct ReportMap {
    usr::Vec<ReportField> fields;
    usr::Vec<UsageRange>  usages;
    usr::Vec<Collection>  collections;
    usr::Vec<ReportLen>   reports;  // Input reports only
    bool     numbered = false;      // reports start with an ID byte
    uint32_t values = 0;            // of all fields

    // False for a malformed descriptor or without memory.
    bool parse(const uint8_t* desc, size_t len);

    // Usage number n of a field; the last one serves all further values. 0 = none.
    uint32_t usage_at(const ReportField& f, uint32_t n) const;
    // Usage of the application collection around a field.
    uint32_t application(const ReportField& f) const;
    // Bytes of the report starting with `first`, ID included; 0 if there is none.
    uint32_t report_bytes(uint8_t first) const;
};

// Value n of a field; false if the report `data` (without ID byte) ends before it.
bool field_value(const ReportField& f, uint32_t n, const uint8_t* data, size_t len, int32_t* out);

} // namespace hid
