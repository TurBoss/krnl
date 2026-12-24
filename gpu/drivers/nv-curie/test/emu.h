// Model of the GeForce FX (NV3x) and GeForce 6/7 (NV4x) for the nv-curie host test: the VBIOS in PROM, instance memory
// and RAMHT, the DMA pusher of channel 0 with REF_CNT, the NV04 2D objects (emu_nv04_2d.h), the VGA windows of both
// heads with DDC on CRTC register pairs, the VPLL and the FP timing generator registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/ddc_eeprom.h"
#include "drivers/nv-common/test/emu_nv04_2d.h"
#include "drivers/nv-common/nv04_vga.h"
#include "drivers/nv-curie/curie_regs.h"
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace emu {

namespace C = fb::curie;

struct Card : Nv04_2d<Card> {
    std::vector<uint8_t> vram, bios;
    std::vector<uint32_t> reg = std::vector<uint32_t>((16u << 20) / 4);
    uint32_t chipset = 0x43, crystal = 27000;
    std::function<void(const std::string&)> error;
    // monitors by the CRTC register that drives their DDC lines
    std::map<uint8_t, DdcSlave*> ddc;
    // VGA: the CRTC and attribute registers of both heads, the sequencer and graphics registers
    struct Head {
        uint8_t cr[256] = {}, ar[32] = {}, cr_i = 0, ar_i = 0;
        bool ar_data = false;
    } head[2];
    uint8_t sr[256] = {}, gr[256] = {}, misc = 0, sr_i = 0, gr_i = 0, pel_mask = 0;
    uint32_t palette[256] = {}, pal_at = 0, status_reads = 0;
    // DMA pusher: GET and PUT in bytes, a method whose data words are still to come
    uint32_t get = 0, put = 0, pend_subc = 0, pend_mthd = 0, pend_left = 0, push_lo = 0, push_hi = 0;
    uint32_t sub_inst[8] = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u};
    uint64_t kicks = 0, words = 0, prom_reads = 0, script_marks = 0;
    std::vector<uint32_t> ctxprog; // the NV4x PGRAPH context program as uploaded
    uint64_t timer = 0;

    bool nv40() const { return chipset >= 0x40; }
    uint32_t ramin_size() const { return 512u << 10; }

    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char s[200];
        snprintf(s, sizeof(s), f, a, b);
        if (error) error(s);
    }
    uint32_t load(uint32_t at, uint32_t n) {
        if (uint64_t{at} + n > vram.size()) return fail("read beyond memory at %x", at), 0;
        uint32_t v = 0;
        for (uint32_t i = 0; i < n; ++i) v |= uint32_t{vram[at + i]} << 8 * i;
        return v;
    }
    void store(uint32_t at, uint32_t v, uint32_t n) {
        if (uint64_t{at} + n > vram.size()) return fail("write beyond memory at %x", at);
        if (at < push_hi && at + n > push_lo) fail("drawing into the push buffer at %x", at);
        if (at + n > vram.size() - C::kRaminTop) fail("drawing into the instance memory reserve at %x", at);
        for (uint32_t i = 0; i < n; ++i) vram[at + i] = static_cast<uint8_t>(v >> 8 * i);
    }
    // Instance memory: NV3x reaches it from the end of video memory down, NV4x linearly below the end. The driver must
    // not depend on either, the model takes both.
    uint32_t ramin_at(uint32_t off) {
        if (off >= ramin_size()) return fail("instance memory offset %x", off), 0;
        if (!nv40()) return static_cast<uint32_t>(vram.size()) - 4 - (off & ~3u);
        return static_cast<uint32_t>(vram.size()) - ramin_size() + (off & ~3u);
    }
    uint32_t inst(uint32_t off) { return load(ramin_at(off), 4); }

    uint32_t read(uint32_t off) {
        if (off & 3) return fail("unaligned read of %x", off), 0;
        if (off >= 0x300000 && off < 0x400000) {
            const uint32_t mirror = chipset < 0x40 ? 0x001850 : 0x088050;
            if (reg[mirror / 4] & 1) fail("PROM read with the ROM shadow on, at %x", off);
            ++prom_reads;
            uint32_t v = 0;
            for (uint32_t i = 0; i < 4; ++i) v |= uint32_t{off - 0x300000 + i < bios.size() ? bios[off - 0x300000 + i] : 0u} << 8 * i;
            return v;
        }
        if (off >= C::kPramin && off < C::kPramin + ramin_size()) return inst(off - C::kPramin);
        if (off == 0x009400) return static_cast<uint32_t>(timer += 1000);
        if (off == 0x009410) return static_cast<uint32_t>(timer >> 32);
        if (off == C::kGrStatus) return 0;
        if (off == C::kUser + C::kUserGet) return get;
        return reg[off / 4];
    }
    void write(uint32_t off, uint32_t v) {
        if (off & 3 || off >= reg.size() * 4) return fail("write of %x", off);
        if (off >= C::kPramin && off < C::kPramin + ramin_size()) {
            const uint32_t at = ramin_at(off - C::kPramin);
            for (uint32_t i = 0; i < 4; ++i) vram[at + i] = static_cast<uint8_t>(v >> 8 * i);
            return;
        }
        if (off >= C::kGrClipMinX && off <= C::kGrClipMaxY) uclip[(off - C::kGrClipMinX) / 4] = v;
        if (off == C::kCache1DmaPut || off == C::kCache1DmaGet) get = put = v;
        if (off == C::kUser + C::kUserPut) return kick(v);
        if (off == C::kPcrtcStart && (v & 31)) fail("start address %x", v);
        if (off == kScriptMark) ++script_marks;
        if (off == C::kGrCpIndex) ctxprog.clear();
        if (off == C::kGrCpData) ctxprog.push_back(v);
        reg[off / 4] = v;
    }
    static constexpr uint32_t kScriptMark = 0x00680c00; // a register the TMDS script of the test VBIOS writes

    // --- VGA ---
    uint32_t owner() const { return head[0].cr[0x44] ? 1 : 0; }
    bool locked(const Head& h) const { return h.cr[0x1f] != 0x57; }
    // The VGA window of a BAR0 byte offset: unit base, head, port (0x3c0 + register)
    void decode(uint32_t off, uint32_t& unit, uint32_t& hd, uint32_t& port) {
        for (const uint32_t u : {C::kPrmcio, C::kPrmdio, C::kPrmvio})
            if (off >= u && off < u + 2 * C::kHeadStride) {
                unit = u, hd = (off - u) / C::kHeadStride, port = (off - u) % C::kHeadStride;
                if (hd && u == C::kPrmvio && !nv40()) fail("NV3x has one PRMVIO, at %x", off);
                return;
            }
        unit = hd = port = 0;
    }
    uint8_t read8(uint32_t off) {
        uint32_t unit = 0, hd = 0, port = 0;
        decode(off, unit, hd, port);
        Head& h = head[hd];
        if (unit == C::kPrmcio && port == 0x3d5) {
            for (const auto& [drive, slave] : ddc)
                if (h.cr_i == drive - 1) return static_cast<uint8_t>((slave->scl ? 4 : 0) | (slave->line_sda() ? 8 : 0));
            return h.cr[h.cr_i];
        }
        if (unit == C::kPrmcio && port == 0x3d4) return h.cr_i;
        if (unit == C::kPrmcio && port == 0x3da) {
            h.ar_data = false;
            return static_cast<uint8_t>(++status_reads & 4 ? 8 : 0);
        }
        if (unit == C::kPrmcio && port == 0x3c1) return h.ar[h.ar_i & 31];
        if (unit == C::kPrmvio && port == 0x3c5) return sr[sr_i];
        if (unit == C::kPrmvio && port == 0x3cf) return gr[gr_i];
        if (unit == C::kPrmvio && port == 0x3cc) return misc;
        if (unit == C::kPrmdio && port == 0x3c6) return pel_mask;
        return fail("VGA read of %x", off), 0;
    }
    void write8(uint32_t off, uint8_t v) {
        uint32_t unit = 0, hd = 0, port = 0;
        decode(off, unit, hd, port);
        Head& h = head[hd];
        if (unit == C::kPrmcio && port == 0x3d4) return void(h.cr_i = v);
        if (unit == C::kPrmcio && port == 0x3d5) {
            const bool ext = h.cr_i >= 0x19 && h.cr_i != 0x1f;
            if (ext && locked(h)) return fail("extended CRTC register %x written while locked", h.cr_i);
            if (h.cr_i < 8 && (h.cr[0x11] & 0x80)) return fail("CRTC register %x written while protected", h.cr_i);
            if (const auto it = ddc.find(h.cr_i); it != ddc.end()) it->second->update(v & 0x20, v & 0x10);
            h.cr[h.cr_i] = v;
            if (h.cr_i == 0x1f) h.cr[0x1f] = v == 0x57 ? 0x57 : 0;
            if (h.cr_i == 0x44 && hd) fail("CR44 written on head B");
            return;
        }
        if (unit == C::kPrmcio && port == 0x3c0) {
            if (!h.ar_data) h.ar_i = v;
            else h.ar[h.ar_i & 31] = v;
            h.ar_data = !h.ar_data;
            return;
        }
        if (hd && (unit == C::kPrmdio || unit == C::kPrmvio)) return fail("head B VGA write of %x", off);
        if (unit == C::kPrmvio && port == 0x3c2) return void(misc = v);
        if (unit == C::kPrmvio && port == 0x3c4) return void(sr_i = v);
        if (unit == C::kPrmvio && port == 0x3c5) return void(sr[sr_i] = v);
        if (unit == C::kPrmvio && port == 0x3ce) return void(gr_i = v);
        if (unit == C::kPrmvio && port == 0x3cf) return void(gr[gr_i] = v);
        if (unit == C::kPrmdio && port == 0x3c6) return void(pel_mask = v);
        if (unit == C::kPrmdio && port == 0x3c8) return void(pal_at = v * 3u);
        if (unit == C::kPrmdio && port == 0x3c9 && pal_at < 768) {
            const uint32_t i = pal_at / 3, k = pal_at % 3;
            palette[i] = (palette[i] & ~(0xffu << (16 - 8 * k))) | uint32_t{v} << (16 - 8 * k), ++pal_at;
            return;
        }
        fail("VGA write of %x", off);
    }

    // The pixel clock of head A from VPLL1 (nouveau setPLL_double_highregs): N1/M1, the second stage unless bypassed,
    // divided by 2^P
    uint32_t vpll_khz() const {
        const uint32_t p1 = reg[C::kPramdacVpll / 4], p2 = reg[C::kRamdacVpllB / 4];
        const uint32_t p = p1 >> 16 & 7, n1 = p1 >> 8 & 0xff, m1 = p1 & 0xff;
        if (!m1) return 0;
        uint64_t f = uint64_t{crystal} * n1 / m1;
        if (chipset == 0x30 || chipset == 0x35) {
            const uint32_t n2 = (p1 >> 21 & 0x18) | (p1 >> 19 & 7), m2 = p1 >> 4 & 7;
            if ((p1 & 0x80) && m2) f = f * n2 / m2;
        } else if (!(chipset > 0x40 && (reg[C::kRamdac580 / 4] & 0x100)) && (p2 & 0x80000000u) && (p2 & 0xff)) {
            f = f * (p2 >> 8 & 0xff) / (p2 & 0xff);
        }
        return static_cast<uint32_t>(f >> p);
    }

    // --- DMA pusher ---
    void kick(uint32_t v) {
        ++kicks;
        const uint32_t push1 = nv40() ? C::kPush1Dma40 : C::kPush1Dma30;
        if (reg[C::kFifoCaches / 4] != 1 || reg[C::kCache1DmaPush / 4] != 1 || reg[C::kCache1Push1 / 4] != push1 || reg[C::kCache1Pull0 / 4] != 1)
            return fail("PUT %x with the channel off", v);
        const uint32_t obj = reg[C::kCache1DmaInstance / 4] * 16, dw0 = inst(obj), limit = inst(obj + 4), dw2 = inst(obj + 8);
        if ((dw0 & 0x00033fffu) != 0x3002 || !(dw2 & 2)) return fail("push buffer DMA object %x %x", dw0, dw2);
        const uint32_t base = (dw2 & ~0xfffu) | dw0 >> 20;
        if (v & 3 || v > limit) return fail("PUT %x beyond the push buffer, limit %x", v, limit);
        if (uint64_t{base} + limit + 1 > vram.size() - C::kRaminTop) fail("push buffer %x in the instance memory reserve", base);
        push_lo = base, push_hi = base + limit + 1;
        put = v;
        for (uint32_t n = 0; get != put; ++n) {
            if (n > (1u << 24)) return fail("pusher loops at %x", get);
            if (get > limit) return fail("GET %x beyond the push buffer", get);
            const uint32_t w = load(base + get, 4);
            get += 4, ++words;
            if (pend_left) {
                method(pend_subc, pend_mthd, w);
                pend_mthd += 4, --pend_left;
                continue;
            }
            if ((w & 0xe0000003u) == C::kPushJump) {
                get = w & 0x1ffffffcu;
                continue;
            }
            if (w & 0xe0000003u) return fail("push buffer word %x at %x", w, get - 4);
            pend_subc = w >> 13 & 7, pend_mthd = w & 0x1ffc, pend_left = w >> 18 & 0x7ff;
        }
    }

    // RAMHT context words: NV3x as NV04 (valid, channel, engine 1 in bits 16-17), NV4x engine 1 in bits 20-22 and no
    // valid bit (xf86-video-nv); the instance in the low 16 bits
    uint32_t lookup(uint32_t handle) {
        const uint32_t h = fb::nv04::ramht_hash(handle, C::kRamhtBits);
        if (reg[C::kFifoRamht / 4] != C::kRamhtReg) fail("RAMHT register %x", reg[C::kFifoRamht / 4]);
        for (uint32_t i = 0; i < 16; ++i) {
            const uint32_t e = C::kRamht + ((h + i) & ((1u << C::kRamhtBits) - 1)) * 8;
            if (inst(e) != handle || !inst(e + 4)) continue;
            const uint32_t ctx = inst(e + 4);
            const bool ok = nv40() ? (ctx & 0xffff0000u) == C::kCtxGraph40 : (ctx & 0xffff0000u) == (C::kCtxValid | C::kCtxGraph04);
            if (!ok) fail("handle %x: context %x", handle, ctx);
            return ctx;
        }
        return fail("handle %x not in RAMHT", handle), 0;
    }
    uint32_t object_class(uint32_t at) { return inst(at) & (nv40() ? 0xffff : 0xfff); }
    void method(uint32_t subc, uint32_t m, uint32_t v) {
        if (m == C::kMthdObject) {
            const uint32_t at = (lookup(v) & 0xffff) * 16, c = object_class(at);
            if (!is_2d(c) || c == C::kClsSurf2d04 || c == C::kClsBlit04) return fail("class %x on this chipset", c);
            const uint32_t flags = inst(at) & ~(nv40() ? 0xffffu : 0xfffu);
            if (flags != (nv40() ? C::kObjFlags40 : C::kObjFlags30)) fail("object %x: context %x", v, inst(at));
            sub_inst[subc] = at;
            return;
        }
        if (m == 0x0050) return void(reg[0x003248 / 4] = v); // REF_CNT
        if (sub_inst[subc] == ~0u) return fail("method %x on an empty subchannel %u", m, subc);
        const uint32_t c = object_class(sub_inst[subc]);
        if (m >= 0x180 && m < 0x200) return dma_method(subc, c, m, v);
        method_2d(c, inst(sub_inst[subc]), m, v);
    }
    // The surfaces and the blit take the video memory DMA object
    void dma_method(uint32_t, uint32_t c, uint32_t m, uint32_t v) {
        const uint32_t at = (lookup(v) & 0xffff) * 16;
        const bool vram_dma = (inst(at) & 0x00033fffu) == 0x3000 && inst(at + 4) + 1 == vram.size() - 0;
        if (!vram_dma) fail("object method %x of class %x: DMA object %x", m, c);
    }
    // --- 2D (emu_nv04_2d.h) ---
    bool rop_and(uint32_t dw0) const { return nv40() ? (dw0 & ~0xffffu) == C::kObjFlags40 : (dw0 >> 15 & 7) == 1 && (dw0 & 0x01000000u); }
    static bool clip_on(uint32_t dw0) { return dw0 & 0x2000; }
};

} // namespace emu
