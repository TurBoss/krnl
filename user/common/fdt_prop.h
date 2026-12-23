// Devicetree properties of the node of a kernel platform device (kDevMapDtProp, kDevMapDtPhandle)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "abi/platform.h"
#include "common/vec.h"
#include "ring_client.h"

namespace usr {

// Asks for the size first, then reads into out sized to fit; returns the length or a kErr code.
inline int32_t dt_query(abi::IoRing& ring, uint32_t op, uint32_t dev, const char* names, size_t names_len,
                        uint32_t entry, Vec<uint8_t>& out) {
    abi::Sqe q = make_sqe(abi::OpCode::kDevMap, 0, 0, 0, op, 160);
    q.offset = entry;
    q.aux[0] = dev;
    q.aux[1] = reinterpret_cast<uintptr_t>(names);
    q.aux[2] = names_len;
    const int32_t size = ring_call(ring, q);
    if (size < 0) return size;
    if (!out.resize(static_cast<size_t>(size))) return abi::kErrNoMem;
    if (size == 0) return 0;
    q.addr = reinterpret_cast<uintptr_t>(out.data());
    q.len = static_cast<uint32_t>(size);
    return ring_call(ring, q);
}

// Raw big-endian value of property `name` of platform device `dev`; an empty property returns 0.
inline int32_t dt_prop(abi::IoRing& ring, uint32_t dev, const char* name, Vec<uint8_t>& out) {
    return dt_query(ring, abi::kDevMapDtProp, dev, name, cstr_len(name), 0, out);
}

inline bool dt_prop_u32(abi::IoRing& ring, uint32_t dev, const char* name, uint32_t& value) {
    Vec<uint8_t> v;
    if (dt_prop(ring, dev, name, v) < 4) return false;
    value = abi::rd_be32(v.data());
    return true;
}

// Entry `entry` of phandle list `prop`; cells_name ("#gpio-cells", "#clock-cells") or null for plain phandles.
inline int32_t dt_phandle(abi::IoRing& ring, uint32_t dev, const char* prop, const char* cells_name, uint32_t entry,
                          abi::DtPhandleTarget& target, Vec<uint32_t>& cells) {
    Vec<char> names;
    if (!names.append(prop, cstr_len(prop))) return abi::kErrNoMem;
    if (cells_name && (!names.push('\0') || !names.append(cells_name, cstr_len(cells_name)))) return abi::kErrNoMem;
    Vec<uint8_t> raw;
    const int32_t rc = dt_query(ring, abi::kDevMapDtPhandle, dev, names.data(), names.size(), entry, raw);
    if (rc < 0) return rc;
    if (raw.size() < sizeof(target)) return abi::kErrInval;
    __builtin_memcpy(&target, raw.data(), sizeof(target));
    if (raw.size() != sizeof(target) + target.cell_count * 4u || !cells.resize(target.cell_count)) return abi::kErrInval;
    if (target.cell_count) __builtin_memcpy(cells.data(), raw.data() + sizeof(target), target.cell_count * 4u);
    return rc;
}

} // namespace usr
