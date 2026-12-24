// Vivante GC start-up test of the ring, MMU, events and resolve engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/vivante-gc/selftest.h"
#include "common/klog.h"
#include "drivers/vivante-gc/mem.h"
#include "drivers/vivante-gc/rs.h"

namespace fb::viv {

namespace {

constexpr uint32_t kW = 64, kH = 64;
constexpr uint64_t kWaitUs = 1000000;

bool fail(Device& d, const char* why, uint32_t val = 0) {
    usr::KlogLine(*d.ring).s("vivante-gc: self test failed: ").s(why).s(" 0x").x(val);
    return false;
}

uint32_t pixel(uint32_t x, uint32_t y) { return 0xff000000u | y << 16 | x << 8 | (x ^ y); }

bool run(Device& d, Batch& b, const RsOp& op) {
    Cmds* c = batch_cmds(d, b);
    if (!c || !rs_emit(*c, d.id, op)) return false;
    const uint64_t seq = batch_flush(d, b);
    return seq && wait(d, seq, kWaitUs);
}

} // namespace

bool selftest(Device& d, Batch& b) {
    // Cores with the BLT engine have no resolve engine
    if (d.id.has(Feat::kBltEngine)) return fail(d, "BLT engine not implemented");
    const Tiling t = d.id.has(Feat::kSuperTiled) ? Tiling::kSuperTiled : Tiling::kTiled;
    Surf lin, til;
    if (!surf_init(lin, Tiling::kLinear, 4, kW, kH, d.id.pixel_pipes, true) ||
        !surf_init(til, t, 4, kW, kH, d.id.pixel_pipes, true))
        return fail(d, "layout");
    const uint64_t ts = ts_bytes(til.size, d.id.ts_bits_per_tile(), 1);
    Bo src, dst, status;
    if (!bo_alloc(d, static_cast<uint32_t>(lin.size), src) || !bo_alloc(d, static_cast<uint32_t>(til.size), dst) ||
        !bo_alloc(d, static_cast<uint32_t>(ts), status))
        return bo_free(d, src), bo_free(d, dst), fail(d, "memory");
    bool ok = false;
    const RsImage l{src.gpu, 0, Tiling::kLinear, lin.stride, rs::kFmtA8r8g8b8};
    const RsImage s{dst.gpu, 0, t, til.stride, rs::kFmtA8r8g8b8};
    uint32_t* words = reinterpret_cast<uint32_t*>(src.cpu);
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) words[y * kW + x] = abi::cpu_to_le32(pixel(x, y));
    do {
        // Clear, then linear to tiled: the tiled image must hold the pattern where the CPU computes it
        RsOp clear;
        clear.dst = s, clear.width = kW, clear.height = kH, clear.clear = true, clear.fill = 0x12345678;
        if (!run(d, b, clear)) { fail(d, "clear did not finish"); break; }
        const uint32_t got = abi::le32_to_cpu(*reinterpret_cast<uint32_t*>(dst.cpu + pixel_offset(til, 5, 9)));
        if (got != 0x12345678u) { fail(d, "clear value", got); break; }
        RsOp copy;
        copy.src = l, copy.dst = s, copy.width = kW, copy.height = kH;
        if (!run(d, b, copy)) { fail(d, "copy did not finish"); break; }
        bool same = true;
        for (uint32_t y = 0; y < kH && same; ++y)
            for (uint32_t x = 0; x < kW && same; ++x)
                same = abi::le32_to_cpu(*reinterpret_cast<uint32_t*>(dst.cpu + pixel_offset(til, x, y))) == pixel(x, y);
        if (!same) { fail(d, "tiled layout"); break; }
        // Fast clear: every tile marked cleared, a resolve to linear rows reads the clear value
        if (d.id.has(Feat::kFastClear)) {
            Cmds* c = batch_cmds(d, b);
            if (!c || !rs_ts_clear(*c, d.id, status.gpu, ts)) { fail(d, "fast clear"); break; }
            RsTs st{status.gpu, dst.gpu, 0xff00ff00u};
            RsOp resolve;
            resolve.src = s, resolve.dst = l, resolve.width = kW, resolve.height = kH, resolve.ts = &st;
            if (!rs_emit(*c, d.id, resolve)) { fail(d, "resolve"); break; }
            const uint64_t seq = batch_flush(d, b);
            if (!seq || !wait(d, seq, kWaitUs)) { fail(d, "resolve did not finish"); break; }
            const uint32_t v = abi::le32_to_cpu(words[17 * kW + 33]);
            if (v != 0xff00ff00u) { fail(d, "resolved value", v); break; }
        }
        ok = true;
    } while (false);
    bo_free(d, src), bo_free(d, dst), bo_free(d, status);
    return ok;
}

} // namespace fb::viv
