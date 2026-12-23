// Register-level host model of the Tegra20/30 GPU blocks: CAR, PMC, MC (SMMU/GART), host1x CDMA, gr2d
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nvidia-tegra/gr2d.h"
#include "drivers/nvidia-tegra/layout.h"
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace emu {

using namespace fb::tegra;

// Block addresses as the driver sees them (the model never dereferences them)
constexpr uintptr_t kHost1x = 0x50000000, kCar = 0x60006000, kPmc = 0x7000e400, kMc = 0x7000f000;
// DRAM: Tegra30 at 2 GiB, Tegra20 at 0 (Linux tegra30-ouya.dts, tegra20.dtsi memory nodes)
constexpr uint64_t kRamBaseT30 = 0x80000000u, kRamBaseT20 = 0;

struct Gr3dWrite {
    uint32_t reg, value;
};

struct Model {
    bool t30 = true;
    uint64_t ram_base = kRamBaseT30;
    std::vector<uint8_t> ram;
    std::map<uintptr_t, uint32_t> regs;
    uint32_t syncpt[32] = {};
    uint32_t gart[gart::kSize / kPage] = {};
    uint32_t pmc_status = 0;
    std::vector<std::string> log; // ordered CAR/PMC/MC events checked by the tests
    std::vector<Gr3dWrite> gr3d;
    std::string error;
    uint64_t next_page = 0; // page allocator: from the top of RAM down
    uint32_t fills = 0, copies = 0;

    explicit Model(size_t ram_bytes = 64u << 20, bool tegra30 = true)
        : t30(tegra30), ram_base(tegra30 ? kRamBaseT30 : kRamBaseT20), ram(ram_bytes), next_page(ram_bytes) {}

    void fail(const std::string& e) {
        if (error.empty()) error = e;
    }

    // System memory
    uint8_t* bus_ptr(uint64_t bus, uint32_t bytes) {
        if (bus < ram_base || bus - ram_base + bytes > ram.size()) {
            fail("bus address out of RAM");
            return nullptr;
        }
        return ram.data() + (bus - ram_base);
    }
    bool alloc_pages(uint32_t bytes, uint8_t*& cpu, uint64_t* bus) {
        const uint32_t pages = bytes / kPage;
        if (next_page < uint64_t{pages} * kPage) return false;
        next_page -= uint64_t{pages} * kPage;
        cpu = ram.data() + next_page;
        for (uint32_t i = 0; i < pages; ++i) bus[i] = ram_base + next_page + uint64_t{i} * kPage;
        return true;
    }

    // Translation as a client sees it: SMMU tables in RAM or the GART entries, else physical
    bool client_enabled(uint32_t reg, uint32_t bit) const {
        auto it = regs.find(kMc + reg);
        return it != regs.end() && (it->second >> bit & 1u);
    }
    uint32_t reg(uintptr_t a) const {
        auto it = regs.find(a);
        return it == regs.end() ? 0u : it->second;
    }
    bool translate(uint32_t iova, uint64_t& bus, uint32_t swgroup_reg, uint32_t client_reg, uint32_t client_bit) {
        if (!t30) {
            if ((reg(kMc + gart::kConfig) & 1u) && iova >= gart::kBase && iova - gart::kBase < gart::kSize) {
                const uint32_t e = gart[(iova - gart::kBase) / kPage];
                if (!(e & gart::kValid)) return fail("GART fault"), false;
                bus = (e & 0x7FFFF000u) | (iova & 0xFFFu);
                return true;
            }
            bus = iova;
            return true;
        }
        const bool on = (reg(kMc + smmu::kConfig) & 1u) && (reg(kMc + swgroup_reg) & smmu::kAsidEnable) &&
                        client_enabled(client_reg, client_bit);
        if (!on) {
            bus = iova;
            return true;
        }
        if ((reg(kMc + swgroup_reg) & 0x7Fu) != 0) return fail("ASID other than 0"), false;
        const uint32_t ptb = ptb_data;
        if (!(ptb & smmu::kRead)) return fail("SMMU without page directory"), false;
        const uint8_t* pd = bus_ptr(uint64_t{ptb & 0x3FFFFFu} << 12, kPage);
        if (!pd) return false;
        uint32_t pde = 0;
        std::memcpy(&pde, pd + (iova >> 22) * 4u, 4);
        if (!(pde & smmu::kNext)) return fail("SMMU PDE fault"), false;
        const uint8_t* pt = bus_ptr(uint64_t{pde & 0x3FFFFFu} << 12, kPage);
        if (!pt) return false;
        uint32_t pte = 0;
        std::memcpy(&pte, pt + ((iova >> 12) & 1023u) * 4u, 4);
        if (!(pte & smmu::kRead)) return fail("SMMU PTE fault"), false;
        bus = uint64_t{pte & 0x3FFFFFu} << 12 | (iova & 0xFFFu);
        return true;
    }
    uint32_t ptb_data = 0;

    // Client memory accesses (byte granular, page by page through the translation)
    bool access(uint32_t iova, void* buf, uint32_t n, bool write, uint32_t sw, uint32_t creg, uint32_t cbit) {
        auto* p = static_cast<uint8_t*>(buf);
        while (n) {
            uint64_t bus = 0;
            if (!translate(iova, bus, sw, creg, cbit)) return false;
            const uint32_t chunk = std::min<uint32_t>(n, kPage - (iova & 0xFFFu));
            uint8_t* m = bus_ptr(bus, chunk);
            if (!m) return false;
            if (write) std::memcpy(m, p, chunk);
            else std::memcpy(p, m, chunk);
            iova += chunk, p += chunk, n -= chunk;
        }
        return true;
    }
    // host1x reads (swgroup HC, client host1xdmar bit 22 of 0x228) and gr2d accesses (G2: g2sr 11, g2dw 0x22c bit 16)
    bool host_read(uint32_t iova, uint32_t& w) { return access(iova, &w, 4, false, 0x250, 0x228, 22); }
    bool g2_read(uint32_t iova, void* b, uint32_t n) { return access(iova, b, n, false, 0x24c, 0x228, 11); }
    bool g2_write(uint32_t iova, const void* b, uint32_t n) {
        return access(iova, const_cast<void*>(b), n, true, 0x24c, 0x22c, 16);
    }

    // host1x channels
    struct Chan {
        uint32_t start = 0, put = 0, get = 0, end = 0, ctrl = 1;
        uint32_t cls = 0;
    };
    Chan ch[8];
    uint32_t g2[0x50] = {};

    void class_write(uint32_t cls, uint32_t r, uint32_t v) {
        if (r == kIncrSyncpt) {
            ++syncpt[v & 31u];
            return;
        }
        if (cls == kClassHost1x) {
            if (r == kHostWaitSyncpt && !syncpt_passed(syncpt[v >> 24 & 31u], v & 0xFFFFFFu)) fail("WAIT_SYNCPT blocks");
            return;
        }
        if (cls == kClassGr2d) {
            if (r >= 0x50) return fail("gr2d register out of range");
            g2[r] = v;
            if (r == g2[gr2d::kTrigger]) gr2d_run();
            return;
        }
        if (cls == kClassGr3d) {
            gr3d.push_back({r, v});
            return;
        }
        fail("write to unknown class");
    }

    // Executes words read by next() until it returns false; GATHER recurses into the gathered words
    void exec(Chan& c, const std::function<bool(uint32_t&)>& next, bool in_gather) {
        uint32_t w = 0;
        auto data = [&](uint32_t& v) { return next(v) || (fail("stream ends inside an opcode"), false); };
        while (error.empty() && next(w)) {
            const uint32_t opc = w >> 28, off = w >> 16 & 0xFFFu;
            switch (opc) {
            case 0: {
                c.cls = w >> 6 & 0x3FFu;
                for (uint32_t m = w & 0x3Fu, i = 0; m; m >>= 1, ++i) {
                    uint32_t v = 0;
                    if ((m & 1u) && data(v)) class_write(c.cls, off + i, v);
                }
                break;
            }
            case 1:
            case 2:
                for (uint32_t i = 0, n = w & 0xFFFFu; i < n; ++i) {
                    uint32_t v = 0;
                    if (!data(v)) break;
                    class_write(c.cls, opc == 1 ? off + i : off, v);
                }
                break;
            case 3:
                for (uint32_t m = w & 0xFFFFu, i = 0; m; m >>= 1, ++i) {
                    uint32_t v = 0;
                    if ((m & 1u) && data(v)) class_write(c.cls, off + i, v);
                }
                break;
            case 4: class_write(c.cls, off, w & 0xFFFFu); break;
            case 5:
                if (in_gather) return fail("RESTART in a gather");
                c.get = (w & 0x0FFFFFFFu) << 4;
                break;
            case 6: {
                if (in_gather) return fail("GATHER in a gather");
                if (w & (1u << 15)) return fail("GATHER with register target not modelled");
                uint32_t at = 0;
                if (!data(at)) break;
                uint32_t left = w & 0x3FFFu;
                exec(c, [&](uint32_t& v) { return left && host_read(at, v) && (at += 4, --left, true); }, true);
                if (left) fail("gather cut short");
                break;
            }
            default: fail("unknown opcode"); return;
            }
        }
    }

    void cdma_run(Chan& c) {
        if (c.ctrl & 1u) return;
        exec(c, [&](uint32_t& v) {
            if (c.get == c.put) return false;
            if (c.get >= c.end) return fail("GET beyond END"), false;
            if (!host_read(c.start + c.get, v)) return false;
            c.get += 4;
            return true;
        }, false);
    }

    // gr2d: fill or copy on the trigger write
    uint32_t px_offset(uint32_t pitch, bool tiled, uint32_t xb, uint32_t y) {
        return tiled ? tiled_offset(pitch, xb, y) : y * pitch + xb;
    }
    void gr2d_run() {
        const uint32_t ctl = g2[gr2d::kControlMain], tile = g2[gr2d::kTileMode];
        const uint32_t cpp = 1u << (ctl >> 16 & 3u);
        const uint32_t w = g2[gr2d::kDstSize] & 0xFFFFu, h = g2[gr2d::kDstSize] >> 16;
        const uint32_t dx = g2[gr2d::kDstPos] & 0xFFFFu, dy = g2[gr2d::kDstPos] >> 16;
        const bool dt = tile & gr2d::kDstTiled, st = tile & gr2d::kSrcTiled;
        const uint32_t dbase = g2[gr2d::kDstBase], dpitch = g2[gr2d::kDstStride];
        if (g2[gr2d::kRopFade] != gr2d::kRopCopy) return fail("rop other than copy");
        if (ctl & gr2d::kSrcSolid) {
            ++fills;
            const uint32_t color = g2[gr2d::kSrcFgColor];
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x)
                    if (!g2_write(dbase + px_offset(dpitch, dt, (dx + x) * cpp, dy + y), &color, cpp)) return;
            return;
        }
        if (!(ctl & gr2d::kSrcSameDepth)) return fail("mono source not modelled");
        ++copies;
        const uint32_t sbase = g2[gr2d::kSrcBase], spitch = g2[gr2d::kSrcStride];
        const uint32_t sx = g2[gr2d::kSrcPos] & 0xFFFFu, sy = g2[gr2d::kSrcPos] >> 16;
        const int xs = (ctl & gr2d::kXDir) ? -1 : 1, ys = (ctl & gr2d::kYDir) ? -1 : 1;
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) {
                const uint32_t ax = static_cast<uint32_t>(static_cast<int>(sx) + xs * static_cast<int>(i));
                const uint32_t ay = static_cast<uint32_t>(static_cast<int>(sy) + ys * static_cast<int>(j));
                const uint32_t bx = static_cast<uint32_t>(static_cast<int>(dx) + xs * static_cast<int>(i));
                const uint32_t by = static_cast<uint32_t>(static_cast<int>(dy) + ys * static_cast<int>(j));
                uint32_t v = 0;
                if (!g2_read(sbase + px_offset(spitch, st, ax * cpp, ay), &v, cpp) ||
                    !g2_write(dbase + px_offset(dpitch, dt, bx * cpp, by), &v, cpp))
                    return;
            }
    }

    // Register accesses of the driver
    uint32_t rd(uintptr_t a) {
        if (a >= kHost1x && a < kHost1x + 0x24000) {
            const uintptr_t off = a - kHost1x;
            if (off >= kSyncOffset && off < kChannelStride) {
                const uintptr_t s = off - kSyncOffset;
                if (s >= 0x400 && s < 0x480) return syncpt[(s - 0x400) / 4];
                return reg(a);
            }
            const Chan& c = ch[off / kChannelStride % 8];
            switch (off % kChannelStride) {
            case 0x14: return c.start;
            case 0x18: return c.put;
            case 0x1c: return c.get;
            case 0x20: return c.end;
            case 0x24: return c.ctrl;
            }
            return 0;
        }
        if (a == kPmc + 0x38) return pmc_status;
        if (a == kPmc + 0x30) return 0; // toggle done at once
        return reg(a);
    }
    void wr(uintptr_t a, uint32_t v) {
        if (a >= kHost1x && a < kHost1x + 0x24000) {
            const uintptr_t off = a - kHost1x;
            if (off >= kSyncOffset && off < kChannelStride) {
                const uintptr_t s = off - kSyncOffset;
                if (s == 0x700) {
                    for (uint32_t i = 0; i < 32; ++i)
                        if (v >> i & 1u) ++syncpt[i];
                    return;
                }
                regs[a] = v;
                return;
            }
            Chan& c = ch[off / kChannelStride % 8];
            switch (off % kChannelStride) {
            case 0x14: c.start = v; break;
            case 0x18:
                c.put = v;
                cdma_run(c);
                break;
            case 0x20: c.end = v; break;
            case 0x24:
                if ((v & 6u) == 6u) c.get = c.put;
                c.ctrl = v;
                cdma_run(c);
                break;
            }
            return;
        }
        if (a >= kCar && a < kCar + 0x1000) {
            char b[64];
            std::snprintf(b, sizeof b, "car %03x=%08x", static_cast<unsigned>(a - kCar), v);
            log.push_back(b);
        }
        if (a >= kPmc && a < kPmc + 0x400) {
            char b[64];
            std::snprintf(b, sizeof b, "pmc %02x=%08x", static_cast<unsigned>(a - kPmc), v);
            log.push_back(b);
            if (a == kPmc + 0x30 && (v & (1u << 8))) pmc_status ^= 1u << (v & 31u);
            return;
        }
        if (a == kMc + smmu::kPtbData) ptb_data = v;
        if (a == kMc + 0x200 || a == kMc + 0x204) {
            char b[64];
            std::snprintf(b, sizeof b, "mc %03x=%08x", static_cast<unsigned>(a - kMc), v);
            log.push_back(b);
            if (a == kMc + 0x200) regs[kMc + 0x204] = v; // flush completes at once
        }
        if (!t30 && a == kMc + gart::kEntryData) {
            const uint32_t at = reg(kMc + gart::kEntryAddr);
            if (at >= gart::kBase && at - gart::kBase < gart::kSize) gart[(at - gart::kBase) / kPage] = v;
        }
        regs[a] = v;
    }
};

// Global hooks onto one model at a time
inline Model* g_model = nullptr;
inline void install(Model& m) {
    g_model = &m;
    fb::tegra::g_io = {[](uintptr_t a) { return g_model->rd(a); }, [](uintptr_t a, uint32_t v) { g_model->wr(a, v); },
                       [](uint32_t) {}};
}
inline fb::tegra::TableAlloc table_alloc(Model& m) {
    return {&m, [](void* ctx, TablePage& out) {
                auto* mm = static_cast<Model*>(ctx);
                uint8_t* cpu = nullptr;
                if (!mm->alloc_pages(kPage, cpu, &out.bus)) return false;
                out.cpu = reinterpret_cast<uint32_t*>(cpu);
                return true;
            }};
}
inline fb::tegra::PageSource page_source(Model& m) {
    return {&m,
            [](void* ctx, uint32_t bytes, uint8_t*& cpu, uint64_t* bus, uint32_t& handle) {
                handle = 1;
                return static_cast<Model*>(ctx)->alloc_pages(bytes, cpu, bus);
            },
            [](void*, uint32_t) {}};
}

} // namespace emu
