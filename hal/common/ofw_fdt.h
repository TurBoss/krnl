// Shared IEEE 1275 Open Firmware -> Flattened Device Tree (FDT v17) flattener
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"
#include "hal/fdt.h"

namespace hal::ofw {

// Walks an IEEE 1275 Open Firmware device tree using `call(Cell* args)` and
// writes a self-contained FDT v17 blob into `buf[0..cap)`.
// `Cell` is uint32_t on PowerPC (32/64-bit OpenBIOS) and uint64_t on SPARC64.
// Returns the FDT total size in bytes on success, or 0 on failure.
template <typename Cell, typename CallFn>
inline uint32_t flatten_to_fdt(uint8_t* buf, size_t cap, CallFn&& call) {
    constexpr size_t kHdrSize = 40u;
    constexpr size_t kRsvSize = 16u; // 1 empty terminator entry (addr=0, size=0)
    constexpr size_t kStrCap  = 8192u;
    if (!buf || cap <= kHdrSize + kRsvSize + kStrCap + 64u) return 0;

    uint8_t* const st_base = buf + kHdrSize + kRsvSize;
    const size_t   st_cap  = cap - kHdrSize - kRsvSize - kStrCap;
    uint8_t* const str_base = buf + cap - kStrCap;
    size_t st_len = 0;
    size_t str_len = 0;
    bool overflow = false;

    auto put_u32 = [&](uint32_t v) {
        if (overflow || st_len + 4u > st_cap) { overflow = true; return; }
        abi::wr_be32(st_base + st_len, v);
        st_len += 4u;
    };
    auto put_bytes_aligned = [&](const void* src, size_t n) {
        const size_t aligned = (n + 3u) & ~size_t{3u};
        if (overflow || st_len + aligned > st_cap) { overflow = true; return; }
        const auto* p = static_cast<const uint8_t*>(src);
        for (size_t i = 0; i < n; ++i) st_base[st_len + i] = p[i];
        for (size_t i = n; i < aligned; ++i) st_base[st_len + i] = 0;
        st_len += aligned;
    };
    auto intern_str = [&](const char* s) -> uint32_t {
        size_t slen = 0;
        while (s[slen] != '\0') ++slen;
        for (size_t off = 0; off < str_len; ) {
            const char* cur = reinterpret_cast<const char*>(str_base + off);
            size_t clen = 0;
            while (off + clen < str_len && cur[clen] != '\0') ++clen;
            if (clen == slen) {
                bool eq = true;
                for (size_t i = 0; i < slen; ++i) {
                    if (cur[i] != s[i]) { eq = false; break; }
                }
                if (eq) return static_cast<uint32_t>(off);
            }
            off += clen + 1u;
        }
        if (str_len + slen + 1u > kStrCap) { overflow = true; return 0; }
        const uint32_t off = static_cast<uint32_t>(str_len);
        for (size_t i = 0; i <= slen; ++i) str_base[str_len + i] = static_cast<uint8_t>(s[i]);
        str_len += slen + 1u;
        return off;
    };

    auto to_cell = [](const void* p) -> Cell {
        return static_cast<Cell>(reinterpret_cast<uintptr_t>(p));
    };
    auto of_finddevice = [&](const char* path) -> int32_t {
        Cell a[5] = { to_cell("finddevice"), 1, 1, to_cell(path), static_cast<Cell>(-1) };
        call(a);
        return static_cast<int32_t>(a[4]);
    };
    auto of_peer = [&](int32_t ph) -> int32_t {
        Cell a[5] = { to_cell("peer"), 1, 1, static_cast<Cell>(static_cast<uint32_t>(ph)), 0 };
        call(a);
        return static_cast<int32_t>(a[4]);
    };
    auto of_child = [&](int32_t ph) -> int32_t {
        Cell a[5] = { to_cell("child"), 1, 1, static_cast<Cell>(static_cast<uint32_t>(ph)), 0 };
        call(a);
        return static_cast<int32_t>(a[4]);
    };
    auto of_pkg_to_path = [&](int32_t ph, char* out, uint32_t max_len) -> int32_t {
        Cell a[7] = {
            to_cell("package-to-path"), 3, 1,
            static_cast<Cell>(static_cast<uint32_t>(ph)),
            to_cell(out), static_cast<Cell>(max_len), static_cast<Cell>(-1),
        };
        call(a);
        return static_cast<int32_t>(a[6]);
    };
    auto of_nextprop = [&](int32_t ph, const char* prev, char* out) -> int32_t {
        Cell a[7] = {
            to_cell("nextprop"), 3, 1,
            static_cast<Cell>(static_cast<uint32_t>(ph)),
            to_cell(prev), to_cell(out), static_cast<Cell>(-1),
        };
        call(a);
        return static_cast<int32_t>(a[6]);
    };
    auto of_getproplen = [&](int32_t ph, const char* name) -> int32_t {
        Cell a[6] = {
            to_cell("getproplen"), 2, 1,
            static_cast<Cell>(static_cast<uint32_t>(ph)),
            to_cell(name), static_cast<Cell>(-1),
        };
        call(a);
        return static_cast<int32_t>(a[5]);
    };
    auto of_getprop = [&](int32_t ph, const char* name, void* out, uint32_t max_len) -> int32_t {
        Cell a[8] = {
            to_cell("getprop"), 4, 1,
            static_cast<Cell>(static_cast<uint32_t>(ph)),
            to_cell(name), to_cell(out), static_cast<Cell>(max_len), static_cast<Cell>(-1),
        };
        call(a);
        return static_cast<int32_t>(a[7]);
    };

    const int32_t root = of_finddevice("/");
    if (root == 0 || root == -1) return 0;

    // Iterative pre-order DFS over the Open Firmware device tree.
    struct Frame {
        int32_t ph;
        int32_t next_child;
        bool    entered;
    };
    Frame stack[hal::fdt::kMaxDepth]{};
    size_t sp = 0;
    stack[sp++] = Frame{root, 0, false};

    char path_buf[256];
    char prop_name[64];
    char prev_name[64];
    uint8_t prop_val[1024];

    while (sp > 0 && !overflow) {
        Frame& cur = stack[sp - 1u];
        if (!cur.entered) {
            cur.entered = true;

            // Emit FDT_BEGIN_NODE with unit-qualified basename ("" for root).
            const char* node_name = "";
            if (sp > 1u) {
                path_buf[0] = '\0';
                const int32_t plen = of_pkg_to_path(cur.ph, path_buf, sizeof(path_buf) - 1u);
                if (plen > 0) {
                    const size_t n = (static_cast<size_t>(plen) < sizeof(path_buf))
                                         ? static_cast<size_t>(plen)
                                         : (sizeof(path_buf) - 1u);
                    path_buf[n] = '\0';
                    size_t end = n;
                    while (end > 0 && path_buf[end - 1u] == '\0') --end;
                    while (end > 1u && path_buf[end - 1u] == '/') --end;
                    path_buf[end] = '\0';
                    size_t slash = end;
                    while (slash > 0 && path_buf[slash - 1u] != '/') --slash;
                    node_name = path_buf + slash;
                }
            }
            size_t nlen = 0;
            while (node_name[nlen] != '\0') ++nlen;
            put_u32(hal::fdt::kTokBeginNode);
            put_bytes_aligned(node_name, nlen + 1u);

            // Emit all properties of this node.
            prev_name[0] = '\0';
            for (uint32_t pguard = 0; pguard < 128u && !overflow; ++pguard) {
                prop_name[0] = '\0';
                const int32_t nr = of_nextprop(cur.ph, prev_name, prop_name);
                if (nr <= 0 || prop_name[0] == '\0') break;
                size_t k = 0;
                while (k + 1u < sizeof(prev_name) && prop_name[k] != '\0') {
                    prev_name[k] = prop_name[k];
                    ++k;
                }
                prev_name[k] = '\0';

                const int32_t vlen = of_getproplen(cur.ph, prop_name);
                if (vlen < 0) continue;
                uint32_t actual = static_cast<uint32_t>(vlen);
                if (actual > sizeof(prop_val)) actual = sizeof(prop_val);
                if (actual > 0) {
                    const int32_t got = of_getprop(cur.ph, prop_name, prop_val, actual);
                    if (got < 0) continue;
                    if (static_cast<uint32_t>(got) < actual) actual = static_cast<uint32_t>(got);
                }
                const uint32_t nameoff = intern_str(prop_name);
                if (overflow) break;
                put_u32(hal::fdt::kTokProp);
                put_u32(actual);
                put_u32(nameoff);
                if (actual > 0) put_bytes_aligned(prop_val, actual);
            }

            cur.next_child = of_child(cur.ph);
        }

        if (cur.next_child != 0 && cur.next_child != -1 && sp < hal::fdt::kMaxDepth) {
            const int32_t ch = cur.next_child;
            cur.next_child = of_peer(ch);
            stack[sp++] = Frame{ch, 0, false};
        } else {
            put_u32(hal::fdt::kTokEndNode);
            --sp;
        }
    }

    put_u32(hal::fdt::kTokEnd);
    if (overflow) return 0;

    // Compact strings immediately after the struct block and write the FDT v17 header.
    const uint32_t off_rsv    = static_cast<uint32_t>(kHdrSize);
    const uint32_t off_struct = static_cast<uint32_t>(kHdrSize + kRsvSize);
    const uint32_t off_str    = off_struct + static_cast<uint32_t>(st_len);
    const uint32_t total      = (off_str + static_cast<uint32_t>(str_len) + 7u) & ~7u;
    if (total > cap) return 0;

    for (size_t i = 0; i < str_len; ++i) buf[off_str + i] = str_base[i];
    for (size_t i = off_str + str_len; i < total; ++i) buf[i] = 0;

    for (size_t i = 0; i < kRsvSize; ++i) buf[off_rsv + i] = 0;
    abi::wr_be32(buf + 0,  hal::fdt::kMagic);
    abi::wr_be32(buf + 4,  total);
    abi::wr_be32(buf + 8,  off_struct);
    abi::wr_be32(buf + 12, off_str);
    abi::wr_be32(buf + 16, off_rsv);
    abi::wr_be32(buf + 20, 17u); // version
    abi::wr_be32(buf + 24, 16u); // last_comp_version
    abi::wr_be32(buf + 28, 0u);  // boot_cpuid_phys
    abi::wr_be32(buf + 32, static_cast<uint32_t>(str_len));
    abi::wr_be32(buf + 36, static_cast<uint32_t>(st_len));
    return total;
}

} // namespace hal::ofw
