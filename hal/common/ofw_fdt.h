// Shared Open Firmware / Sun PROM v2 -> Flattened Device Tree (FDT v17) flattener
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"
#include "hal/fdt.h"

namespace hal::ofw {

// Core iterative DFS + FDT v17 serializer shared by IEEE 1275 OFW and Sun4m PROM v2/v3.
// `ops` must provide:
//   int32_t root();
//   int32_t peer(int32_t ph);
//   int32_t child(int32_t ph);
//   const char* node_name(int32_t ph, char* buf, size_t cap);
//   bool nextprop(int32_t ph, const char* prev, char* out, size_t cap);
//   int32_t getproplen(int32_t ph, const char* name);
//   int32_t getprop(int32_t ph, const char* name, void* out, uint32_t max_len);
template <typename TreeOps>
inline uint32_t flatten_tree_to_fdt(uint8_t* buf, size_t cap, TreeOps&& ops) {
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

    const int32_t root = ops.root();
    if (root == 0 || root == -1) return 0;

    // Iterative pre-order DFS over the firmware device tree.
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
            const char* node_name = (sp > 1u) ? ops.node_name(cur.ph, path_buf, sizeof(path_buf)) : "";
            if (!node_name) node_name = "";
            size_t nlen = 0;
            while (node_name[nlen] != '\0') ++nlen;
            put_u32(hal::fdt::kTokBeginNode);
            put_bytes_aligned(node_name, nlen + 1u);

            // Emit all properties of this node.
            prev_name[0] = '\0';
            for (uint32_t pguard = 0; pguard < 128u && !overflow; ++pguard) {
                prop_name[0] = '\0';
                if (!ops.nextprop(cur.ph, prev_name, prop_name, sizeof(prop_name)) || prop_name[0] == '\0') break;
                size_t k = 0;
                while (k + 1u < sizeof(prev_name) && prop_name[k] != '\0') {
                    prev_name[k] = prop_name[k];
                    ++k;
                }
                prev_name[k] = '\0';

                const int32_t vlen = ops.getproplen(cur.ph, prop_name);
                if (vlen < 0) continue;
                uint32_t actual = static_cast<uint32_t>(vlen);
                if (actual > sizeof(prop_val)) actual = sizeof(prop_val);
                if (actual > 0) {
                    const int32_t got = ops.getprop(cur.ph, prop_name, prop_val, actual);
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

            cur.next_child = ops.child(cur.ph);
        }

        if (cur.next_child != 0 && cur.next_child != -1 && sp < hal::fdt::kMaxDepth) {
            const int32_t ch = cur.next_child;
            cur.next_child = ops.peer(ch);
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

// Walks an IEEE 1275 Open Firmware device tree using `call(Cell* args)` and
// writes a self-contained FDT v17 blob into `buf[0..cap)`.
// `Cell` is uint32_t on PowerPC (32/64-bit OpenBIOS) and uint64_t on SPARC64.
// Returns the FDT total size in bytes on success, or 0 on failure.
template <typename Cell, typename CallFn>
inline uint32_t flatten_to_fdt(uint8_t* buf, size_t cap, CallFn&& call) {
    struct Ieee1275Ops {
        CallFn& call;
        static Cell to_cell(const void* p) {
            return static_cast<Cell>(reinterpret_cast<uintptr_t>(p));
        }
        int32_t root() {
            Cell a[5] = { to_cell("finddevice"), 1, 1, to_cell("/"), static_cast<Cell>(-1) };
            call(a);
            return static_cast<int32_t>(a[4]);
        }
        int32_t peer(int32_t ph) {
            Cell a[5] = { to_cell("peer"), 1, 1, static_cast<Cell>(static_cast<uint32_t>(ph)), 0 };
            call(a);
            return static_cast<int32_t>(a[4]);
        }
        int32_t child(int32_t ph) {
            Cell a[5] = { to_cell("child"), 1, 1, static_cast<Cell>(static_cast<uint32_t>(ph)), 0 };
            call(a);
            return static_cast<int32_t>(a[4]);
        }
        const char* node_name(int32_t ph, char* out, size_t max_len) {
            out[0] = '\0';
            Cell a[7] = {
                to_cell("package-to-path"), 3, 1,
                static_cast<Cell>(static_cast<uint32_t>(ph)),
                to_cell(out), static_cast<Cell>(max_len - 1u), static_cast<Cell>(-1),
            };
            call(a);
            const int32_t plen = static_cast<int32_t>(a[6]);
            if (plen <= 0) return "";
            const size_t n = (static_cast<size_t>(plen) < max_len) ? static_cast<size_t>(plen) : (max_len - 1u);
            out[n] = '\0';
            size_t end = n;
            while (end > 0 && out[end - 1u] == '\0') --end;
            while (end > 1u && out[end - 1u] == '/') --end;
            out[end] = '\0';
            size_t slash = end;
            while (slash > 0 && out[slash - 1u] != '/') --slash;
            return out + slash;
        }
        bool nextprop(int32_t ph, const char* prev, char* out, size_t) {
            Cell a[7] = {
                to_cell("nextprop"), 3, 1,
                static_cast<Cell>(static_cast<uint32_t>(ph)),
                to_cell(prev), to_cell(out), static_cast<Cell>(-1),
            };
            call(a);
            return static_cast<int32_t>(a[6]) > 0;
        }
        int32_t getproplen(int32_t ph, const char* name) {
            Cell a[6] = {
                to_cell("getproplen"), 2, 1,
                static_cast<Cell>(static_cast<uint32_t>(ph)),
                to_cell(name), static_cast<Cell>(-1),
            };
            call(a);
            return static_cast<int32_t>(a[5]);
        }
        int32_t getprop(int32_t ph, const char* name, void* out, uint32_t max_len) {
            Cell a[8] = {
                to_cell("getprop"), 4, 1,
                static_cast<Cell>(static_cast<uint32_t>(ph)),
                to_cell(name), to_cell(out), static_cast<Cell>(max_len), static_cast<Cell>(-1),
            };
            call(a);
            return static_cast<int32_t>(a[7]);
        }
    };
    return flatten_tree_to_fdt(buf, cap, Ieee1275Ops{call});
}

// Sun4m OpenBOOT PROM v2/v3 linux_nodeops table (romvec->pv_nodeops at offset 0x1C).
struct SunPromNodeOps {
    int32_t (*no_nextnode)(int32_t node);
    int32_t (*no_child)(int32_t node);
    int32_t (*no_proplen)(int32_t node, const char* name);
    int32_t (*no_getprop)(int32_t node, const char* name, char* val);
    int32_t (*no_setprop)(int32_t node, const char* name, char* val, int32_t len);
    const char* (*no_nextprop)(int32_t node, const char* name);
};

// Walks a Sun4m OpenBOOT PROM v2/v3 device tree via `pv_nodeops` into an FDT v17 blob.
inline uint32_t flatten_prom_v2_to_fdt(uint8_t* buf, size_t cap, const SunPromNodeOps* nops) {
    if (!nops || !nops->no_nextnode || !nops->no_child || !nops->no_proplen ||
        !nops->no_getprop || !nops->no_nextprop) {
        return 0;
    }
    struct PromV2Ops {
        const SunPromNodeOps* nops;
        int32_t root() { return nops->no_nextnode(0); }
        int32_t peer(int32_t ph) { return nops->no_nextnode(ph); }
        int32_t child(int32_t ph) { return nops->no_child(ph); }
        const char* node_name(int32_t ph, char* out, size_t max_len) {
            const int32_t len = nops->no_proplen(ph, "name");
            if (len <= 0 || static_cast<size_t>(len) >= max_len) return "";
            if (nops->no_getprop(ph, "name", out) < 0) return "";
            out[len] = '\0';
            return out;
        }
        bool nextprop(int32_t ph, const char* prev, char* out, size_t max_len) {
            const char* nxt = nops->no_nextprop(ph, prev);
            if (!nxt || nxt[0] == '\0') return false;
            size_t i = 0;
            while (i + 1u < max_len && nxt[i] != '\0') {
                out[i] = nxt[i];
                ++i;
            }
            out[i] = '\0';
            return true;
        }
        int32_t getproplen(int32_t ph, const char* name) {
            return nops->no_proplen(ph, name);
        }
        int32_t getprop(int32_t ph, const char* name, void* out, uint32_t max_len) {
            // no_getprop has no length parameter; skip properties larger than our buffer.
            const int32_t len = nops->no_proplen(ph, name);
            if (len < 0 || static_cast<uint32_t>(len) > max_len) return -1;
            return nops->no_getprop(ph, name, static_cast<char*>(out));
        }
    };
    return flatten_tree_to_fdt(buf, cap, PromV2Ops{nops});
}

} // namespace hal::ofw
