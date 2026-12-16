// The byte form of AML values in /acpi/eval, see include/abi/acpi.h
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/acpi.h"
#include "user/common/vec.h"

namespace acpi {

class Writer {
public:
    Writer& num(uint64_t v) { return type(abi::kAcpiInt).put(v, 8); }
    Writer& data(uint8_t t, const void* p, size_t n) {
        type(t).put(n, 4);
        out.append(static_cast<const uint8_t*>(p), n);
        return *this;
    }
    Writer& package(uint32_t count) { return type(abi::kAcpiPackage).put(count, 4); }
    Writer& none() { return type(abi::kAcpiNone); }
    Writer& type(uint8_t t) { return out.push(t), *this; }
    Writer& put(uint64_t v, uint32_t bytes) {
        for (uint32_t i = 0; i < bytes; ++i) out.push(static_cast<uint8_t>(v >> (8 * i)));
        return *this;
    }

    usr::Vec<uint8_t> out;
};

// Walks encoded values. The elements of a package follow its Item; skip() passes over them.
class Reader {
public:
    struct Item {
        uint8_t type = abi::kAcpiNone;
        uint64_t num = 0;              // integer
        const uint8_t* data = nullptr; // string, buffer, reference
        uint32_t len = 0;              // bytes, or elements of a package
    };

    Reader(const uint8_t* p, size_t n) : p_(p), end_(p + n) {}

    bool next(Item& i) {
        i = Item{};
        if (p_ >= end_) return false;
        i.type = *p_++;
        if (i.type == abi::kAcpiNone) return true;
        uint64_t v = 0;
        if (!get(i.type == abi::kAcpiInt ? 8 : 4, v)) return false;
        if (i.type == abi::kAcpiInt) return i.num = v, true;
        i.len = static_cast<uint32_t>(v);
        if (i.type == abi::kAcpiPackage) return i.len <= static_cast<size_t>(end_ - p_); // a byte each at least
        if (i.len > static_cast<size_t>(end_ - p_)) return false;
        i.data = p_, p_ += i.len;
        return true;
    }
    bool next_int(uint64_t& v) {
        Item i;
        if (!next(i) || i.type != abi::kAcpiInt) return false;
        return v = i.num, true;
    }
    bool skip(const Item& i) {
        uint64_t left = i.type == abi::kAcpiPackage ? i.len : 0;
        for (Item k; left; --left) {
            if (!next(k)) return false;
            if (k.type == abi::kAcpiPackage) left += k.len;
        }
        return true;
    }

private:
    bool get(uint32_t bytes, uint64_t& v) {
        if (static_cast<size_t>(end_ - p_) < bytes) return false;
        for (uint32_t i = 0; i < bytes; ++i) v |= static_cast<uint64_t>(*p_++) << (8 * i);
        return true;
    }

    const uint8_t* p_;
    const uint8_t* end_;
};

} // namespace acpi
