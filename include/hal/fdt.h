// Shared Flattened Device Tree (FDT v17 / IEEE 1275) parser
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"

namespace hal::fdt {

inline constexpr uint32_t kMagic         = 0xd00dfeedU;
inline constexpr uint32_t kTokBeginNode  = 0x00000001U;
inline constexpr uint32_t kTokEndNode    = 0x00000002U;
inline constexpr uint32_t kTokProp       = 0x00000003U;
inline constexpr uint32_t kTokNop        = 0x00000004U;
inline constexpr uint32_t kTokEnd        = 0x00000009U;

inline constexpr size_t kMaxDepth        = 16;
inline constexpr size_t kMaxPathLen      = 256;
inline constexpr size_t kDefaultMaxSize  = 16u * 1024u * 1024u;

struct Header {
    uint32_t magic;
    uint32_t totalsize;
    uint32_t off_dt_struct;
    uint32_t off_dt_strings;
    uint32_t off_mem_rsvmap;
    uint32_t version;
    uint32_t last_comp_version;
    uint32_t boot_cpuid_phys;
    uint32_t size_dt_strings;
    uint32_t size_dt_struct;
};

namespace detail {

inline bool str_eq(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a++ != *b++) return false;
    }
    return *a == '\0' && *b == '\0';
}

inline bool str_starts_with(const char* s, const char* prefix) {
    if (!s || !prefix) return false;
    while (*prefix) {
        if (*s++ != *prefix++) return false;
    }
    return true;
}

inline uint64_t read_cells(const uint8_t* p, uint32_t cells) {
    uint64_t v = 0;
    for (uint32_t i = 0; i < cells; ++i) {
        v = (v << 32) | static_cast<uint64_t>(abi::rd_be32(p + i * 4u));
    }
    return v;
}

} // namespace detail

// Parsed summary of a single FDT node, delivered to walk() callbacks once all of
// the node's properties have been seen (in pre-order, before visiting children).
struct Node {
    const char*    path              = "/";
    const char*    name              = "";
    uint32_t       depth             = 0;
    uint32_t       offset            = 0; // FDT_BEGIN_NODE token in the structure block
    const Node*    parent            = nullptr;

    // #address-cells and #size-cells inherited from parent (used to decode this node's reg).
    uint32_t       parent_addr_cells = 2;
    uint32_t       parent_size_cells = 1;

    // #address-cells and #size-cells declared on this node (for decoding children's reg/ranges).
    uint32_t       addr_cells        = 2;
    uint32_t       size_cells        = 1;

    // Common IEEE 1275 / Devicetree properties (raw pointers into the FDT blob).
    const char*    compatible_data   = nullptr;
    uint32_t       compatible_len    = 0;

    const uint8_t* reg_data          = nullptr;
    uint32_t       reg_len           = 0;

    const uint8_t* ranges_data       = nullptr;
    uint32_t       ranges_len        = 0;
    bool           has_ranges        = false;

    const uint8_t* dma_ranges_data   = nullptr;
    uint32_t       dma_ranges_len    = 0;
    bool           has_dma_ranges    = false;

    const uint8_t* interrupts_data   = nullptr;
    uint32_t       interrupts_len    = 0;

    uint32_t       interrupt_parent  = 0;
    uint32_t       phandle           = 0;
    uint32_t       cpu               = 0; // phandle a /cpus/cpu-map leaf refers to
    uint32_t       redist_regions    = 1; // GICv3 #redistributor-regions
    uint32_t       irq_count         = 0; // riscv,ndev of a PLIC

    const char*    device_type       = nullptr;
    const char*    status            = nullptr;
    const char*    method            = nullptr;

    // Start of the properties in the blob, for prop().
    const uint8_t* props             = nullptr;
    const uint8_t* props_end         = nullptr;
    const char*    strings           = nullptr;

    // Any other property; null without it. walk() has checked their bounds before it delivers the node.
    const uint8_t* prop(const char* want, uint32_t* len = nullptr) const {
        for (const uint8_t* p = props; p + 12 <= props_end;) {
            const uint32_t tok = abi::rd_be32(p);
            if (tok == kTokNop) {
                p += 4;
                continue;
            }
            if (tok != kTokProp) break;
            const uint32_t n = abi::rd_be32(p + 4);
            if (detail::str_eq(strings + abi::rd_be32(p + 8), want)) {
                if (len) *len = n;
                return p + 12;
            }
            p += 12u + ((n + 3u) & ~3u);
        }
        return nullptr;
    }
    uint32_t prop_u32(const char* want, uint32_t fallback = 0) const {
        uint32_t len = 0;
        const uint8_t* p = prop(want, &len);
        return p && len >= 4u ? abi::rd_be32(p) : fallback;
    }

    uint64_t prop_u64(const char* want, uint64_t fallback = 0) const {
        uint32_t len = 0;
        const uint8_t* p = prop(want, &len);
        if (!p) return fallback;
        if (len >= 8u) return abi::rd_be64(p);
        if (len >= 4u) return abi::rd_be32(p);
        return fallback;
    }

    const char* prop_str(const char* want) const {
        uint32_t len = 0;
        const uint8_t* p = prop(want, &len);
        return (p && len > 0u && p[len - 1u] == 0) ? reinterpret_cast<const char*>(p) : nullptr;
    }

    // Copies 6-byte Ethernet MAC from "local-mac-address" or fallback "mac-address".
    bool copy_mac_address(uint8_t out[6]) const {
        if (!out) return false;
        uint32_t len = 0;
        const uint8_t* mac = prop("local-mac-address", &len);
        if (!mac || len != 6u) mac = prop("mac-address", &len);
        if (!mac || len != 6u) return false;
        for (size_t i = 0; i < 6u; ++i) out[i] = mac[i];
        return true;
    }

    // Status helper: per spec, absent status means "okay".
    bool is_okay() const {
        if (!status || status[0] == '\0') return true;
        return detail::str_eq(status, "okay") || detail::str_eq(status, "ok");
    }

    const char* status_str() const {
        return (status && status[0] != '\0') ? status : "okay";
    }

    // Compatible string-list iteration.
    template <typename Fn>
    void for_each_compatible(Fn&& fn) const {
        if (!compatible_data || compatible_len == 0) return;
        uint32_t pos = 0;
        while (pos < compatible_len) {
            const char* s = compatible_data + pos;
            uint32_t slen = 0;
            while (pos + slen < compatible_len && s[slen] != '\0') ++slen;
            if (slen > 0 && pos + slen < compatible_len) {
                fn(s);
            }
            pos += slen + 1u;
        }
    }

    bool has_compatible(const char* target) const {
        if (!compatible_data || compatible_len == 0 || !target) return false;
        bool matched = false;
        for_each_compatible([&](const char* c) {
            if (!matched && detail::str_eq(c, target)) matched = true;
        });
        return matched;
    }

    const char* first_compatible() const {
        if (!compatible_data || compatible_len == 0) return nullptr;
        // Verify NUL termination within compatible_len.
        for (uint32_t i = 0; i < compatible_len; ++i) {
            if (compatible_data[i] == '\0') {
                return (i > 0) ? compatible_data : nullptr;
            }
        }
        return nullptr;
    }

    // reg tuple helpers using parent's #address-cells / #size-cells.
    size_t reg_count() const {
        if (!reg_data || reg_len == 0) return 0;
        const uint32_t ac = parent_addr_cells;
        const uint32_t sc = parent_size_cells;
        if (ac == 0 || ac > 4 || sc > 2) return 0;
        const uint32_t stride = (ac + sc) * 4u;
        if (stride == 0) return 0;
        return static_cast<size_t>(reg_len / stride);
    }

    bool get_reg(size_t idx, uint64_t& out_addr, uint64_t& out_size) const {
        if (idx >= reg_count()) return false;
        const uint32_t ac = parent_addr_cells;
        const uint32_t sc = parent_size_cells;
        const uint32_t stride = (ac + sc) * 4u;
        const uint8_t* p = reg_data + idx * stride;
        // For 3-cell PCI addresses (phys.hi, phys.mid, phys.lo), take the lower 2 cells for 64-bit addr.
        if (ac == 3) {
            out_addr = detail::read_cells(p + 4u, 2u);
        } else {
            out_addr = detail::read_cells(p, ac > 2 ? 2u : ac);
        }
        out_size = (sc > 0) ? detail::read_cells(p + ac * 4u, sc) : 0u;
        return true;
    }

    // Translate a child bus address upward through ancestor `ranges` properties to a CPU physical address.
    uint64_t translate_addr(uint64_t addr) const {
        for (const Node* p = parent; p != nullptr; p = p->parent) {
            if (!p->has_ranges || p->ranges_len == 0u) continue;
            const size_t n = p->ranges_count();
            for (size_t i = 0; i < n; ++i) {
                uint64_t child = 0, par = 0, sz = 0;
                if (p->get_range(i, child, par, sz) && sz > 0u &&
                    addr >= child && (addr - child) < sz) {
                    addr = par + (addr - child);
                    break;
                }
            }
        }
        return addr;
    }

    bool get_reg_phys(size_t idx, uint64_t& out_addr, uint64_t& out_size) const {
        uint64_t raw = 0;
        if (!get_reg(idx, raw, out_size)) return false;
        out_addr = translate_addr(raw);
        return true;
    }

    // dma-ranges tuple helpers: (dma-bus-address, cpu-parent-address, length).
    size_t dma_ranges_count() const {
        if (!has_dma_ranges || !dma_ranges_data || dma_ranges_len == 0) return 0;
        if (addr_cells == 0 || addr_cells > 4 || parent_addr_cells == 0 ||
            parent_addr_cells > 4 || size_cells == 0 || size_cells > 2) {
            return 0;
        }
        const uint32_t stride = (addr_cells + parent_addr_cells + size_cells) * 4u;
        return stride ? static_cast<size_t>(dma_ranges_len / stride) : 0u;
    }

    bool get_dma_range(size_t idx, uint64_t& out_dma, uint64_t& out_cpu, uint64_t& out_size) const {
        if (idx >= dma_ranges_count()) return false;
        const uint32_t stride = (addr_cells + parent_addr_cells + size_cells) * 4u;
        const uint8_t* p = dma_ranges_data + idx * stride;
        out_dma = (addr_cells == 3) ? detail::read_cells(p + 4u, 2u) : detail::read_cells(p, addr_cells > 2 ? 2u : addr_cells);
        p += addr_cells * 4u;
        out_cpu = (parent_addr_cells == 3) ? detail::read_cells(p + 4u, 2u) : detail::read_cells(p, parent_addr_cells > 2 ? 2u : parent_addr_cells);
        p += parent_addr_cells * 4u;
        out_size = detail::read_cells(p, size_cells);
        return true;
    }

    // Translate a CPU physical address into this device's DMA bus address via ancestor `dma-ranges`.
    uint64_t translate_dma_addr(uint64_t cpu_addr) const {
        for (const Node* p = parent; p != nullptr; p = p->parent) {
            if (!p->has_dma_ranges || p->dma_ranges_len == 0u) continue;
            const size_t n = p->dma_ranges_count();
            for (size_t i = 0; i < n; ++i) {
                uint64_t dma = 0, cpu = 0, sz = 0;
                if (p->get_dma_range(i, dma, cpu, sz) && sz > 0u &&
                    cpu_addr >= cpu && (cpu_addr - cpu) < sz) {
                    cpu_addr = dma + (cpu_addr - cpu);
                    break;
                }
            }
        }
        return cpu_addr;
    }

    // ranges tuple helper: (child-bus-address, parent-bus-address, length).
    size_t ranges_count() const {
        if (!has_ranges || !ranges_data || ranges_len == 0) return 0;
        if (addr_cells == 0 || addr_cells > 4 || parent_addr_cells == 0 ||
            parent_addr_cells > 4 || size_cells == 0 || size_cells > 2) {
            return 0;
        }
        const uint32_t stride = (addr_cells + parent_addr_cells + size_cells) * 4u;
        return stride ? static_cast<size_t>(ranges_len / stride) : 0u;
    }

    bool get_range(size_t idx, uint64_t& out_child, uint64_t& out_parent, uint64_t& out_size) const {
        if (idx >= ranges_count()) return false;
        const uint32_t stride = (addr_cells + parent_addr_cells + size_cells) * 4u;
        const uint8_t* p = ranges_data + idx * stride;
        if (addr_cells == 3) {
            out_child = detail::read_cells(p + 4u, 2u);
        } else {
            out_child = detail::read_cells(p, addr_cells > 2 ? 2u : addr_cells);
        }
        p += addr_cells * 4u;
        if (parent_addr_cells == 3) {
            out_parent = detail::read_cells(p + 4u, 2u);
        } else {
            out_parent = detail::read_cells(p, parent_addr_cells > 2 ? 2u : parent_addr_cells);
        }
        p += parent_addr_cells * 4u;
        out_size = detail::read_cells(p, size_cells);
        return true;
    }

    // Decode first interrupt number from standard 1-cell (PLIC) or 3-cell (ARM GIC) interrupts property.
    bool first_irq(uint32_t& out_irq) const {
        if (!interrupts_data || interrupts_len < 4u) return false;
        if (interrupts_len >= 12u && (interrupts_len % 12u) == 0u) {
            const uint32_t type = abi::rd_be32(interrupts_data);
            const uint32_t num  = abi::rd_be32(interrupts_data + 4u);
            if (type == 0u) { out_irq = num + 32u; return true; } // GIC SPI
            if (type == 1u) { out_irq = num + 16u; return true; } // GIC PPI
        }
        out_irq = abi::rd_be32(interrupts_data);
        return true;
    }
};

class FdtView {
public:
    FdtView() = default;

    static bool is_valid(uintptr_t addr, size_t max_size = kDefaultMaxSize) {
        FdtView v;
        return parse(addr, v, max_size);
    }

    static bool parse(uintptr_t addr, FdtView& out, size_t max_size = kDefaultMaxSize) {
        if (addr == 0) return false;
        const auto* raw = reinterpret_cast<const uint8_t*>(addr);
        Header h{};
        h.magic             = abi::rd_be32(raw + 0);
        if (h.magic != kMagic) return false;

        h.totalsize         = abi::rd_be32(raw + 4);
        h.off_dt_struct     = abi::rd_be32(raw + 8);
        h.off_dt_strings    = abi::rd_be32(raw + 12);
        h.off_mem_rsvmap    = abi::rd_be32(raw + 16);
        h.version           = abi::rd_be32(raw + 20);
        h.last_comp_version = abi::rd_be32(raw + 24);
        h.boot_cpuid_phys   = abi::rd_be32(raw + 28);
        h.size_dt_strings   = abi::rd_be32(raw + 32);
        h.size_dt_struct    = abi::rd_be32(raw + 36);

        if (h.totalsize < 40u || h.totalsize > max_size) return false;
        if (h.version < 16u || h.last_comp_version > 17u) return false;

        if (h.off_dt_struct < 40u || (h.off_dt_struct & 3u) != 0u) return false;
        if (h.off_dt_struct > h.totalsize) return false;
        if (h.size_dt_struct == 0u || h.size_dt_struct > h.totalsize - h.off_dt_struct) return false;

        if (h.off_dt_strings < 40u || h.off_dt_strings > h.totalsize) return false;
        if (h.size_dt_strings > h.totalsize - h.off_dt_strings) return false;

        out.base_ = raw;
        out.hdr_  = h;
        return true;
    }

    bool valid() const { return base_ != nullptr; }
    const Header& header() const { return hdr_; }
    const uint8_t* struct_data() const { return base_ ? base_ + hdr_.off_dt_struct : nullptr; }
    uint32_t struct_size() const { return hdr_.size_dt_struct; }
    const char* strings_data() const { return base_ ? reinterpret_cast<const char*>(base_ + hdr_.off_dt_strings) : nullptr; }
    uint32_t strings_size() const { return hdr_.size_dt_strings; }

    // Walk every node in the FDT in pre-order. Callback signature: `void(const Node&)`.
    // Returns true if the tree terminated cleanly with FDT_END, false on truncation/malformed data.
    template <typename Fn>
    bool walk(Fn&& on_node) const {
        if (!base_) return false;

        const uint8_t* const struct_base = base_ + hdr_.off_dt_struct;
        const uint32_t struct_size       = hdr_.size_dt_struct;
        const char*    const str_base    = reinterpret_cast<const char*>(base_ + hdr_.off_dt_strings);
        const uint32_t str_size          = hdr_.size_dt_strings;

        struct Frame {
            Node   node;
            size_t path_prev_len;
            bool   emitted;
        };

        Frame stack[kMaxDepth]{};
        char  path_buf[kMaxPathLen]{};
        size_t path_len = 0;
        int32_t sp = -1; // index of active frame (-1 = none)

        uint32_t off = 0;
        while (off + 4u <= struct_size) {
            const uint32_t tok = abi::rd_be32(struct_base + off);
            off += 4u;

            if (tok == kTokNop) {
                continue;
            }
            if (tok == kTokEnd) {
                return true;
            }
            if (tok == kTokBeginNode) {
                const uint32_t node_off = off - 4u;
                // Emit parent node before descending into its first child.
                if (sp >= 0 && !stack[sp].emitted) {
                    stack[sp].node.path = path_buf;
                    on_node(stack[sp].node);
                    stack[sp].emitted = true;
                }

                // Read NUL-terminated node name with strict bounds check.
                const char* name = reinterpret_cast<const char*>(struct_base + off);
                uint32_t nlen = 0;
                while (off + nlen < struct_size && name[nlen] != '\0') ++nlen;
                if (off + nlen >= struct_size) return false; // unterminated name
                const uint32_t aligned = (nlen + 1u + 3u) & ~3u;
                if (aligned > struct_size - off) return false;
                off += aligned;

                if (sp + 1 >= static_cast<int32_t>(kMaxDepth)) return false;

                const uint32_t parent_ac = (sp >= 0) ? stack[sp].node.addr_cells : 2u;
                const uint32_t parent_sc = (sp >= 0) ? stack[sp].node.size_cells : 1u;
                const uint32_t parent_ip = (sp >= 0) ? stack[sp].node.interrupt_parent : 0u;

                ++sp;
                Frame& f = stack[sp];
                f = Frame{};
                f.path_prev_len = path_len;
                f.emitted = false;

                // Update path_buf.
                if (sp == 0) {
                    path_buf[0] = '/';
                    path_buf[1] = '\0';
                    path_len = 1;
                } else {
                    if (path_len > 1 && path_len + 1 < kMaxPathLen) {
                        path_buf[path_len++] = '/';
                    }
                    for (uint32_t i = 0; i < nlen && path_len + 1 < kMaxPathLen; ++i) {
                        path_buf[path_len++] = name[i];
                    }
                    path_buf[path_len] = '\0';
                }

                f.node.path              = path_buf;
                f.node.name              = name;
                f.node.depth             = static_cast<uint32_t>(sp);
                f.node.offset            = node_off;
                f.node.parent            = (sp > 0) ? &stack[sp - 1].node : nullptr;
                f.node.parent_addr_cells = parent_ac;
                f.node.parent_size_cells = parent_sc;
                // Per Devicetree spec, default #address-cells = 2, #size-cells = 1.
                f.node.addr_cells        = 2u;
                f.node.size_cells        = 1u;
                f.node.interrupt_parent  = parent_ip;
                f.node.props             = struct_base + off;
                f.node.props_end         = struct_base + struct_size;
                f.node.strings           = str_base;
                continue;
            }
            if (tok == kTokEndNode) {
                if (sp < 0) return false;
                if (!stack[sp].emitted) {
                    stack[sp].node.path = path_buf;
                    on_node(stack[sp].node);
                    stack[sp].emitted = true;
                }
                path_len = stack[sp].path_prev_len;
                path_buf[path_len] = '\0';
                --sp;
                continue;
            }
            if (tok == kTokProp) {
                if (sp < 0) return false;
                if (off + 8u > struct_size) return false;
                const uint32_t plen    = abi::rd_be32(struct_base + off);
                const uint32_t nameoff = abi::rd_be32(struct_base + off + 4u);
                off += 8u;

                if (plen > struct_size - off) return false;
                const uint32_t aligned = (plen + 3u) & ~3u;
                if (aligned > struct_size - off) return false;
                const uint8_t* pdata = struct_base + off;
                off += aligned;

                if (nameoff >= str_size) return false;
                const char* pname = str_base + nameoff;
                // Ensure property name is NUL-terminated within strings block.
                uint32_t pnl = 0;
                while (nameoff + pnl < str_size && pname[pnl] != '\0') ++pnl;
                if (nameoff + pnl >= str_size) return false;

                Node& n = stack[sp].node;
                if (detail::str_eq(pname, "#address-cells") && plen >= 4u) {
                    n.addr_cells = abi::rd_be32(pdata);
                } else if (detail::str_eq(pname, "#size-cells") && plen >= 4u) {
                    n.size_cells = abi::rd_be32(pdata);
                } else if (detail::str_eq(pname, "compatible")) {
                    n.compatible_data = reinterpret_cast<const char*>(pdata);
                    n.compatible_len  = plen;
                } else if (detail::str_eq(pname, "reg")) {
                    n.reg_data = pdata;
                    n.reg_len  = plen;
                } else if (detail::str_eq(pname, "ranges")) {
                    n.ranges_data = pdata;
                    n.ranges_len  = plen;
                    n.has_ranges  = true;
                } else if (detail::str_eq(pname, "dma-ranges")) {
                    n.dma_ranges_data = pdata;
                    n.dma_ranges_len  = plen;
                    n.has_dma_ranges  = true;
                } else if (detail::str_eq(pname, "interrupts")) {
                    n.interrupts_data = pdata;
                    n.interrupts_len  = plen;
                } else if (detail::str_eq(pname, "interrupt-parent") && plen >= 4u) {
                    n.interrupt_parent = abi::rd_be32(pdata);
                } else if ((detail::str_eq(pname, "phandle") ||
                            detail::str_eq(pname, "linux,phandle")) && plen >= 4u) {
                    n.phandle = abi::rd_be32(pdata);
                } else if (detail::str_eq(pname, "#redistributor-regions") && plen == 4u) {
                    n.redist_regions = abi::rd_be32(pdata);
                } else if (detail::str_eq(pname, "riscv,ndev") && plen == 4u) {
                    n.irq_count = abi::rd_be32(pdata);
                } else if (detail::str_eq(pname, "cpu") && plen == 4u) {
                    n.cpu = abi::rd_be32(pdata);
                } else if (detail::str_eq(pname, "device_type") && plen > 0u) {
                    if (pdata[plen - 1u] == '\0') {
                        n.device_type = reinterpret_cast<const char*>(pdata);
                    }
                } else if (detail::str_eq(pname, "method") && plen > 0u && pdata[plen - 1u] == '\0') {
                    n.method = reinterpret_cast<const char*>(pdata);
                } else if (detail::str_eq(pname, "status") && plen > 0u) {
                    if (pdata[plen - 1u] == '\0') {
                        n.status = reinterpret_cast<const char*>(pdata);
                    }
                }
                continue;
            }
            // Unknown token.
            return false;
        }
        return false;
    }

    // Calls fn(base, size) for the memory reservation block and the fixed ranges of /reserved-memory.
    template <typename Fn>
    void for_each_reserved(Fn&& fn) const {
        if (!base_) return;
        for (uint32_t at = hdr_.off_mem_rsvmap; at >= 40u && at <= hdr_.totalsize - 16u; at += 16u) {
            const uint64_t base = abi::rd_be64(base_ + at), size = abi::rd_be64(base_ + at + 8u);
            if (base == 0 && size == 0) break;
            if (size != 0) fn(base, size);
        }
        walk([&](const Node& n) {
            if (n.depth != 2 || !detail::str_starts_with(n.path, "/reserved-memory/") || !n.is_okay()) return;
            for (size_t i = 0; i < n.reg_count(); ++i) {
                uint64_t base = 0, size = 0;
                if (n.get_reg(i, base, size) && size != 0) fn(base, size);
            }
        });
    }

    // Resolve /chosen/stdout-path (stripping ":baud" options and expanding /aliases/<name>) into `out`.
    bool resolve_stdout_path(char* out, size_t cap) const {
        if (!base_ || !out || cap < 2u) return false;
        const char* raw = nullptr;
        walk([&](const Node& n) {
            if (n.depth == 1 && detail::str_eq(n.name, "chosen")) {
                raw = n.prop_str("stdout-path");
                if (!raw) raw = n.prop_str("linux,stdout-path");
            }
        });
        if (!raw || raw[0] == '\0') return false;

        // Copy up to ':' or NUL.
        size_t len = 0;
        while (raw[len] != '\0' && raw[len] != ':' && len + 1u < cap) {
            out[len] = raw[len];
            ++len;
        }
        out[len] = '\0';
        if (len == 0) return false;
        if (out[0] == '/') return true;

        // Expand alias in /aliases.
        const char* resolved = nullptr;
        walk([&](const Node& n) {
            if (n.depth == 1 && detail::str_eq(n.name, "aliases")) {
                resolved = n.prop_str(out);
            }
        });
        if (!resolved || resolved[0] != '/') return false;
        size_t rlen = 0;
        while (resolved[rlen] != '\0' && rlen + 1u < cap) {
            out[rlen] = resolved[rlen];
            ++rlen;
        }
        out[rlen] = '\0';
        return rlen > 0;
    }

private:
    const uint8_t* base_ = nullptr;
    Header         hdr_{};
};

// Kernel command line in /chosen, inside the tree at dtb_addr; null without one.
inline const char* bootargs(uintptr_t dtb_addr) {
    const char* args = nullptr;
    FdtView fdt;
    if (!FdtView::parse(dtb_addr, fdt)) return nullptr;
    fdt.walk([&](const Node& n) {
        uint32_t len = 0;
        const uint8_t* p = n.depth == 1 && detail::str_eq(n.name, "chosen") ? n.prop("bootargs", &len) : nullptr;
        if (p && len && p[len - 1u] == 0) args = reinterpret_cast<const char*>(p);
    });
    return args;
}

inline void copy_bootargs(const FdtView& fdt, char* dst, size_t cap) {
    if (!dst || !cap) return;
    fdt.walk([&](const Node& n) {
        if (n.depth == 1 && detail::str_eq(n.name, "chosen")) {
            uint32_t len = 0;
            if (const auto* s = n.prop("bootargs", &len); s && len) {
                const size_t copy = len < cap ? len : cap - 1u;
                for (size_t i = 0; i < copy; ++i) dst[i] = static_cast<char>(s[i]);
                dst[copy] = '\0';
            }
        }
    });
}

inline bool find_memory(const FdtView& fdt, uint64_t expected_base, uint64_t min_size, uint64_t& out_size) {
    bool found = false;
    fdt.walk([&](const Node& n) {
        if (n.device_type && detail::str_eq(n.device_type, "memory")) {
            uint64_t base = 0, size = 0;
            if (n.get_reg(0, base, size) && base == expected_base && size >= min_size) {
                out_size = size;
                found = true;
            }
        }
    });
    return found;
}

} // namespace hal::fdt
