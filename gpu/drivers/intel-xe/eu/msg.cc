// Intel EU message descriptors for the shared functions shaders use
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "msg.h"

namespace fb::xe::eu {

namespace {

constexpr const char* kNoMsg = "message does not exist on this generation";
constexpr const char* kBadSimd = "execution size not supported by this message";
constexpr const char* kBadSize = "data size not supported by this message";

Msg fail(const char* why) {
    Msg m;
    m.err = why;
    return m;
}

constexpr int32_t log2_of(uint32_t v) { return v && !(v & (v - 1)) ? __builtin_ctz(v) : -1; }
constexpr bool fits(int32_t v, uint32_t bits) { return v >= -(1 << (bits - 1)) && v < 1 << (bits - 1); }
constexpr uint32_t field(int32_t v, uint32_t bits) { return static_cast<uint32_t>(v) & ((1u << bits) - 1); }

// --- sampler message numbers ---

struct SampleRow {
    Sample op;
    uint8_t hw;
    uint16_t from, to; // verx10 range
};
constexpr uint16_t kEnd = 0xffff;
constexpr SampleRow kSampleRows[] = {
    {Sample::kSample, 0, 50, kEnd}, {Sample::kBias, 1, 50, kEnd}, {Sample::kLod, 2, 50, kEnd},
    {Sample::kCompare, 3, 50, kEnd}, {Sample::kDerivs, 4, 50, kEnd}, {Sample::kBiasCompare, 5, 50, kEnd},
    {Sample::kLodCompare, 6, 50, kEnd}, {Sample::kLd, 7, 50, kEnd}, {Sample::kGather4, 8, 60, kEnd},
    {Sample::kQueryLod, 9, 50, kEnd}, {Sample::kResinfo, 10, 50, kEnd}, {Sample::kSampleInfo, 11, 60, kEnd},
    {Sample::kGather4C, 16, 70, kEnd}, {Sample::kGather4Po, 17, 70, 125}, {Sample::kGather4Po, 40, 200, kEnd},
    {Sample::kGather4PoC, 18, 70, 125}, {Sample::kGather4PoC, 48, 200, kEnd}, {Sample::kDerivCompare, 20, 75, kEnd},
    {Sample::kLz, 24, 90, kEnd}, {Sample::kCompareLz, 25, 90, kEnd}, {Sample::kLdLz, 26, 90, kEnd},
    {Sample::kLd2dmsW, 28, 90, kEnd}, {Sample::kLdMcs, 29, 70, kEnd}, {Sample::kLd2dms, 30, 70, kEnd},
    {Sample::kLd2dss, 31, 70, kEnd},
};

int32_t sample_code(Sample op, const Gen& g) {
    for (const SampleRow& r : kSampleRows)
        if (r.op == op && g.verx10 >= r.from && g.verx10 <= r.to) return r.hw;
    return -1;
}

// --- legacy data port ---

Msg dp(uint8_t sfid, uint32_t type, uint32_t ctrl, uint8_t bti, const Gen& g, uint32_t from, uint32_t to = 125) {
    if (g.verx10 < from || g.verx10 > to) return fail(kNoMsg);
    Msg m;
    m.sfid = sfid, m.desc = type << 14 | ctrl << 8 | bti;
    return m;
}
// Gfx6 data port: the type field sits a bit lower
Msg dp6(uint32_t type, uint32_t ctrl, uint8_t bti) {
    Msg m;
    m.sfid = kSfidRenderCache, m.desc = type << 13 | ctrl << 8 | bti;
    return m;
}
constexpr uint32_t skip_mask(uint32_t channels) { return 0xfu << channels & 0xf; } // set bits are not transferred
constexpr uint32_t simd_mode(uint32_t simd) { return simd == 16 ? 1 : 2; }
constexpr bool simd_ok(uint32_t simd) { return simd == 8 || simd == 16; }
constexpr bool channels_ok(uint32_t n) { return n >= 1 && n <= 4; }

// Block length code for 1, 2, 4, 8 or 16 OWORDs.
int32_t block_code(uint32_t owords, const Gen& g) {
    const int32_t l = log2_of(owords);
    if (l < 0 || l > (g.verx10 >= 120 ? 4 : 3)) return -1;
    return l ? l + 1 : 0;
}

uint32_t rt_subtype(const RtMsg& m, const Gen& g) {
    if (g.verx10 >= 200) return m.dual_source ? 2 : m.simd == 32 ? 1 : 0;
    if (m.replicated) return 1;
    if (m.dual_source) return m.group % 16 ? 3 : 2;
    return m.simd == 16 ? 0 : 4;
}

} // namespace

bool set_msg(Inst& i, const Msg& m, uint32_t mlen, uint32_t ex_mlen, uint32_t rlen, bool header, const Gen& g) {
    const bool old = g.verx10 < 50;
    if (m.err || mlen > 15 || rlen > (old ? 15u : 31u) || ex_mlen > (g.verx10 >= 120 ? 31u : 15u)) return false;
    if ((header && old) || (ex_mlen && g.verx10 < 90)) return false;
    i.sfid = m.sfid, i.ex_desc = m.ex_desc, i.ex_extra = m.ex_extra;
    if (ex_mlen && g.verx10 < 120) i.op = i.op == Op::kSendc ? Op::kSendsc : Op::kSends; // Gfx9-11: a second payload is SENDS
    i.desc = m.desc | (old ? mlen << 20 | rlen << 16 : msg_desc(mlen, rlen, header));
    i.src1_len = 0;
    if (m.ex_desc & msg_ex_desc(31)) { // a surface state index fills the length field: the caller passes it in a0
        i.ex_desc_reg = true, i.src1_len = static_cast<uint8_t>(ex_mlen);
    } else {
        i.ex_desc |= msg_ex_desc(ex_mlen);
    }
    return true;
}

// --- sampler ------------------------------------------------------------------------------------------------------

Msg sampler(const SamplerMsg& s, const Gen& g) {
    const int32_t type = sample_code(s.op, g);
    if (type < 0 || g.verx10 < 60) return fail(kNoMsg);
    if (s.sampler > 15) return fail("sampler index needs a header");
    if ((s.half_coords || s.half_return) && g.verx10 < 110) return fail("16-bit sampler messages need Gfx11");
    const uint32_t base = g.verx10 >= 200 ? 16 : 8;
    if (s.simd != base && s.simd != 2 * base) return fail(kBadSimd);
    Msg m;
    m.sfid = kSfidSampler;
    const uint32_t t = static_cast<uint32_t>(type), mode = s.simd == base ? 1 : 2;
    m.desc = s.bti | static_cast<uint32_t>(s.sampler) << 8 | (t & 0x1f) << 12 | mode << (g.verx10 < 70 ? 16 : 17) |
             (s.half_coords ? 1u << 29 : 0) | (s.half_return ? 1u << 30 : 0) | t >> 5 << 31;
    return m;
}

// Gfx5 and 6: u, v, r and ai first, the level of a fetch in place of ai
static bool sampler_params_gfx5(Sample op, uint32_t coords, bool array, gpu::Vec<Param>& out) {
    const bool compare = op == Sample::kCompare || op == Sample::kBiasCompare || op == Sample::kLodCompare;
    const bool bias = op == Sample::kBias || op == Sample::kBiasCompare, lod = op == Sample::kLod || op == Sample::kLodCompare;
    const bool ld = op == Sample::kLd, derivs = op == Sample::kDerivs;
    if (ld && coords > 3) return false;
    const Param xyz[] = {Param::kU, Param::kV, Param::kR, Param::kAi};
    const uint32_t places = ld ? 3 : compare || bias || lod || derivs ? 4 : coords;
    for (uint32_t k = 0; k < places; ++k) out.push(k < coords ? xyz[k] : Param::kPad);
    if (compare) out.push(Param::kRef);
    if (bias) out.push(Param::kBias);
    if (lod || ld) out.push(Param::kLod);
    const Param d[][2] = {{Param::kDudx, Param::kDudy}, {Param::kDvdx, Param::kDvdy}, {Param::kDrdx, Param::kDrdy}};
    for (uint32_t k = 0; derivs && k < coords - array; ++k) out.push(d[k][0]), out.push(d[k][1]);
    return !out.failed();
}

bool sampler_params(Sample op, uint32_t coords, bool array, bool min_lod, gpu::Vec<Param>& out, const Gen& g) {
    out.clear();
    if (op == Sample::kSampleInfo) return true; // the header alone
    if (op == Sample::kResinfo) return out.push(Param::kLod);
    if (coords < 1 || coords > 4 || (array && coords < 2)) return false;
    if (g.verx10 < 70) return !min_lod && sample_code(op, g) >= 0 && sampler_params_gfx5(op, coords, array, out);
    const Param xyz[] = {Param::kU, Param::kV, Param::kR, Param::kAi};
    auto coord = [&](uint32_t k) { return k < coords ? xyz[k] : Param::kPad; };
    const bool ld = op == Sample::kLd || op == Sample::kLdLz;
    const bool compare = op == Sample::kCompare || op == Sample::kBiasCompare || op == Sample::kLodCompare ||
                         op == Sample::kDerivCompare || op == Sample::kCompareLz || op == Sample::kGather4C ||
                         op == Sample::kGather4PoC;
    if (compare) out.push(Param::kRef);
    uint32_t done = 0;
    if (op == Sample::kBias || op == Sample::kBiasCompare) out.push(Param::kBias);
    if (op == Sample::kLod || op == Sample::kLodCompare) out.push(Param::kLod);
    if (op == Sample::kDerivs || op == Sample::kDerivCompare) {
        // cube arrays have derivatives for u, v and r only; a 1D or 2D array index has none either
        const Param d[][2] = {{Param::kDudx, Param::kDudy}, {Param::kDvdx, Param::kDvdy}, {Param::kDrdx, Param::kDrdy}};
        const uint32_t grads = array ? coords - 1 : coords;
        for (; done < coords; ++done) {
            out.push(coord(done));
            if (done < grads) out.push(d[done][0]), out.push(d[done][1]);
        }
        if (min_lod)
            for (uint32_t k = coords; k < 4; ++k) out.push(Param::kPad);
        if (min_lod)
            for (uint32_t k = grads; k < 3; ++k) out.push(Param::kPad), out.push(Param::kPad);
    } else if (ld) { // the lod is the second parameter before Gfx9 and the third one since
        if (coords > 3) return false;
        out.push(coord(0)), done = 1;
        if (g.verx10 >= 90) out.push(coord(1)), done = 2;
        if (op == Sample::kLd) out.push(Param::kLod);
    } else if (op == Sample::kLd2dmsW || op == Sample::kLd2dms || op == Sample::kLd2dss) {
        out.push(Param::kSi);
        if (op != Sample::kLd2dss) out.push(Param::kMcsLow);
        if (op == Sample::kLd2dmsW) out.push(Param::kMcsHigh);
    } else if (op == Sample::kGather4Po || op == Sample::kGather4PoC) {
        if (coords < 2 || g.verx10 >= 200) return false; // Xe2 packs the offsets: see docs
        out.push(Param::kU), out.push(Param::kV), out.push(Param::kOffU), out.push(Param::kOffV);
        done = 2;
    }
    if (op != Sample::kDerivs && op != Sample::kDerivCompare) {
        for (; done < coords; ++done) out.push(coord(done));
        if (min_lod)
            for (; done < 4; ++done) out.push(Param::kPad);
    }
    if (min_lod) {
        if (op != Sample::kSample && op != Sample::kCompare && op != Sample::kBias && op != Sample::kBiasCompare &&
            op != Sample::kDerivs && op != Sample::kDerivCompare)
            return false;
        out.push(Param::kMinLod);
    }
    return !out.failed();
}

// --- legacy data port ---------------------------------------------------------------------------------------------

// Gfx7 has the untyped messages in data cache 0 and the typed ones in the render cache (IVB vol. 4 part 1 p.229-230)
Msg hdc_untyped(bool write, uint8_t bti, uint32_t channels, uint32_t simd, const Gen& g) {
    if (!simd_ok(simd)) return fail(kBadSimd);
    if (!channels_ok(channels)) return fail(kBadSize);
    const uint32_t ctrl = skip_mask(channels) | simd_mode(simd) << 4;
    if (g.verx10 == 70) return dp(kSfidDataCache, write ? 13 : 5, ctrl, bti, g, 70);
    return dp(kSfidDataCache1, write ? 9 : 1, ctrl, bti, g, 75);
}
Msg hdc_untyped_atomic(Atomic op, uint8_t bti, uint32_t simd, bool ret, const Gen& g) {
    if (!simd_ok(simd)) return fail(kBadSimd);
    const uint32_t ctrl = static_cast<uint32_t>(op) | (simd == 8 ? 0x10u : 0) | (ret ? 0x20u : 0);
    if (g.verx10 == 70) return dp(kSfidDataCache, 6, ctrl, bti, g, 70);
    return dp(kSfidDataCache1, 2, ctrl, bti, g, 75);
}
Msg hdc_untyped_atomic(FloatAtomic op, uint8_t bti, uint32_t simd, bool ret, const Gen& g) {
    if (!simd_ok(simd)) return fail(kBadSimd);
    if (op == FloatAtomic::kAdd) return fail("float add needs the load/store cache");
    return dp(kSfidDataCache1, 0x1b, static_cast<uint32_t>(op) | (simd == 8 ? 0x10u : 0) | (ret ? 0x20u : 0), bti, g, 90);
}
Msg hdc_typed(bool write, uint8_t bti, uint32_t channels, uint32_t group, const Gen& g) {
    if (!channels_ok(channels)) return fail(kBadSize);
    if (g.verx10 == 70) return dp(kSfidRenderCache, write ? 13 : 5, skip_mask(channels) | (group / 8 % 2) << 5, bti, g, 70);
    return dp(kSfidDataCache1, write ? 13 : 5, skip_mask(channels) | (1 + group / 8 % 2) << 4, bti, g, 75);
}
Msg hdc_typed_atomic(Atomic op, uint8_t bti, uint32_t group, bool ret, const Gen& g) {
    const uint32_t ctrl = static_cast<uint32_t>(op) | (group / 8 % 2) << 4 | (ret ? 0x20u : 0);
    return dp(g.verx10 == 70 ? kSfidRenderCache : kSfidDataCache1, 6, ctrl, bti, g, 70);
}
Msg hdc_byte_scattered(bool write, uint8_t bti, uint32_t bits, uint32_t simd, const Gen& g) {
    if (!simd_ok(simd)) return fail(kBadSimd);
    if (bits != 8 && bits != 16 && bits != 32) return fail(kBadSize);
    const uint32_t size = static_cast<uint32_t>(log2_of(bits / 8));
    return dp(kSfidDataCache, write ? 12 : 4, (simd == 16 ? 1u : 0) | size << 2, bti, g, 70);
}
Msg hdc_dword_scattered(bool write, uint8_t bti, uint32_t simd, const Gen& g) {
    if (!simd_ok(simd)) return fail(kBadSimd);
    const uint32_t ctrl = 2 | (simd == 16 ? 1u : 0);
    if (g.verx10 == 60) return dp6(write ? 11 : 6, ctrl, bti);
    return dp(kSfidDataCache, write ? 11 : 3, ctrl, bti, g, 70);
}
Msg hdc_dword_atomic(Atomic op, uint8_t bti, const Gen& g) {
    if (g.verx10 != 60) return fail(kNoMsg);
    constexpr int8_t kOp[] = {-1, 8, 9, 10, 6, 2, 3, 0, 1, -1, 12, 11, 5, 4, 7, -1}; // by Atomic
    const int32_t code = kOp[static_cast<uint32_t>(op)];
    if (code < 0) return fail("no such atomic operation on Gfx6");
    return dp6(7, static_cast<uint32_t>(code) | (op == Atomic::kCmpWr ? 1u << 4 : 0), bti); // bit 4: two operands
}
Msg hdc_oword_block(bool write, uint8_t bti, uint32_t owords, bool aligned, const Gen& g) {
    const int32_t n = block_code(owords, g);
    if (n < 0 || (write && !aligned)) return fail(kBadSize);
    if (g.verx10 == 60) return dp6(write ? 8 : aligned ? 0 : 5, static_cast<uint32_t>(n), bti);
    return dp(kSfidDataCache, write ? 8 : aligned ? 0 : 1, static_cast<uint32_t>(n), bti, g, 70);
}
Msg hdc_constant_block(uint8_t bti, uint32_t owords, bool aligned, const Gen& g) {
    Msg m = hdc_oword_block(false, bti, owords, aligned, g);
    if (!m.err) m.sfid = kSfidConstCache; // on Gfx6, too
    return m;
}
Msg a64_untyped(bool write, uint32_t channels, uint32_t simd, const Gen& g) {
    if (!simd_ok(simd)) return fail(kBadSimd);
    if (!channels_ok(channels)) return fail(kBadSize);
    return dp(kSfidDataCache1, write ? 0x19 : 0x11, skip_mask(channels) | simd_mode(simd) << 4, kBtiStateless, g, 80);
}
Msg a64_byte_scattered(bool write, uint32_t bits, uint32_t simd, const Gen& g) {
    if (!simd_ok(simd)) return fail(kBadSimd);
    if (bits != 8 && bits != 16 && bits != 32 && bits != 64) return fail(kBadSize);
    const uint32_t size = static_cast<uint32_t>(log2_of(bits / 8));
    return dp(kSfidDataCache1, write ? 0x1a : 0x10, size << 2 | (simd == 16 ? 0x10u : 0), kBtiStateless, g, write ? 80 : 90);
}
Msg a64_oword_block(bool write, uint32_t owords, bool aligned, const Gen& g) {
    const int32_t n = block_code(owords, g);
    if (n < 0 || (write && !aligned)) return fail(kBadSize);
    return dp(kSfidDataCache1, write ? 0x15 : 0x14, static_cast<uint32_t>(n) | (aligned ? 0 : 1u << 3), kBtiStateless, g, 90);
}
Msg a64_atomic(Atomic op, uint32_t bits, bool ret, const Gen& g) {
    if (bits != 16 && bits != 32 && bits != 64) return fail(kBadSize);
    return dp(kSfidDataCache1, bits == 16 ? 0x13 : 0x12,
              static_cast<uint32_t>(op) | (bits == 64 ? 0x10u : 0) | (ret ? 0x20u : 0), kBtiStateless, g,
              bits == 16 ? 120 : 80);
}
Msg a64_atomic(FloatAtomic op, uint32_t bits, bool ret, const Gen& g) {
    if (bits != 16 && bits != 32) return fail(kBadSize);
    if (op == FloatAtomic::kAdd) return fail("float add needs the load/store cache");
    return dp(kSfidDataCache1, bits == 16 ? 0x1e : 0x1d, static_cast<uint32_t>(op) | (ret ? 0x20u : 0), kBtiStateless, g,
              bits == 16 ? 120 : 90);
}
Msg hdc_fence(bool commit, uint8_t bti, const Gen& g) {
    if (bti && g.verx10 < 110) return fail("one fence covers SLM and the data cache before Gfx11");
    return dp(kSfidDataCache, 7, commit ? 0x20 : 0, bti, g, 70, 120);
}
Msg render_fence(bool commit, const Gen& g) { return dp(kSfidRenderCache, 7, commit ? 0x20 : 0, 0, g, 70, 120); }

// --- load/store cache ---------------------------------------------------------------------------------------------

Msg lsc(const LscMsg& m, const Gen& g) {
    if (!g.has_lsc) return fail(kNoMsg);
    const bool xe2 = g.verx10 >= 200, block2d = m.op == Lsc::kLoad2d || m.op == Lsc::kStore2d;
    const bool cmask = m.op == Lsc::kLoadCmask || m.op == Lsc::kStoreCmask;
    if (m.sfid != kSfidUgm && m.sfid != kSfidSlm && m.sfid != kSfidTgm && !(xe2 && m.sfid == kSfidUrb))
        return fail("not a load/store cache function");
    if ((m.offset || m.offset_y) && !xe2) return fail("address offsets need Xe2");
    if (m.cache > (xe2 ? 15 : 7)) return fail("bad cache override");
    Msg r;
    r.sfid = m.sfid;
    r.desc = static_cast<uint32_t>(m.op) | static_cast<uint32_t>(m.size) << 9 |
             static_cast<uint32_t>(m.cache) << (xe2 ? 16 : 17) | static_cast<uint32_t>(m.addr) << 29;
    if (m.transpose) {
        if (m.op != Lsc::kLoad && m.op != Lsc::kStore && m.op != Lsc::kLoad2d) return fail("operation cannot transpose");
        r.desc |= 1u << 15;
    }
    if (block2d) {
        if (!xe2 || m.addr != LscAddr::kFlat) return fail("2D blocks need Xe2 and flat addresses");
        if (m.vnni && m.op != Lsc::kLoad2d) return fail("only 2D loads pack VNNI");
        if (!fits(m.offset, 10) || !fits(m.offset_y, 10)) return fail("2D block offset out of range");
        r.desc |= m.vnni ? 1u << 7 : 0;
        r.ex_desc = field(m.offset, 10) << 12 | field(m.offset_y, 10) << 22;
        return r;
    }
    const int32_t a = log2_of(m.addr_bits / 8);
    if (a < 1 || a > 3 || m.vnni || m.offset_y) return fail("bad address size or block option");
    r.desc |= static_cast<uint32_t>(a) << 7;
    if (cmask) {
        if (!m.elems || m.elems > 15) return fail("bad channel mask");
        r.desc |= m.elems << 12;
    } else {
        const int32_t v = m.elems == 3 ? 2 : m.elems <= 2 ? static_cast<int32_t>(m.elems) - 1 : log2_of(m.elems) + 1;
        if (v < 0 || m.elems > 64 || (m.elems > 4 && log2_of(m.elems) < 0)) return fail("bad vector length");
        r.desc |= static_cast<uint32_t>(v) << 12;
    }
    switch (m.addr) {
    case LscAddr::kFlat:
        if (!fits(m.offset, 20)) return fail("address offset out of range");
        r.ex_desc = field(m.offset, 20) << 12;
        break;
    case LscAddr::kBti:
        if (m.surface > 255 || !fits(m.offset, 12)) return fail("address offset out of range");
        r.ex_desc = m.surface << 24 | field(m.offset, 12) << 12;
        break;
    default: { // the index comes in a0 with the low bits left to the extended descriptor
        if (m.surface >> 26 || !fits(m.offset, 17)) return fail("address offset out of range");
        const uint32_t o = field(m.offset, 17);
        r.ex_desc = m.surface << 6, r.ex_extra = o >> 4 << 19 | (o & 0xf) << 12;
        break;
    }
    }
    return r;
}

Msg scratch_lsc(bool write, const Gen& g) {
    if (!g.scratch_lsc) return fail(kNoMsg);
    LscMsg m;
    m.op = write ? Lsc::kStore : Lsc::kLoad, m.addr = LscAddr::kSurfaceState;
    return lsc(m, g);
}

void use_scratch_a0(Inst& i, uint32_t ex_mlen) { i.ex_desc_reg = true, i.ex_desc_sub = scratch_a0(ex_mlen); }

Msg lsc_fence(uint8_t sfid, LscFenceScope scope, LscFlush flush, bool route_to_lsc, const Gen& g) {
    if (!g.has_lsc) return fail(kNoMsg);
    Msg m;
    m.sfid = sfid;
    m.desc = 31 | 2u << 7 | static_cast<uint32_t>(scope) << 9 | static_cast<uint32_t>(flush) << 12 |
             (route_to_lsc ? 1u << 18 : 0);
    return m;
}

// --- render target ------------------------------------------------------------------------------------------------

Msg rt_write(const RtMsg& m, const Gen& g) {
    const bool xe2 = g.verx10 >= 200;
    if (g.verx10 < 60) return fail(kNoMsg);
    if (xe2 ? m.simd != 16 && m.simd != 32 : !simd_ok(m.simd)) return fail(kBadSimd);
    if (m.dual_source && m.simd != (xe2 ? 16 : 8)) return fail("dual source writes are SIMD8 (Xe2: SIMD16)");
    if (m.replicated && (xe2 || m.simd != 16)) return fail("replicated data needs SIMD16");
    if (m.coarse && g.verx10 < 110) return fail("no coarse pixel writes");
    if (m.index > 7) return fail("render target index out of range");
    // sample masks need SIMD16, so threads that have both run for single samples
    if (g.verx10 < 70 && m.depth && !m.omask && m.simd != 8) return fail("depth writes are SIMD8 on Gfx6");
    if (g.verx10 < 70 && m.omask && m.simd != 16) return fail("sample masks are SIMD16 on Gfx6");
    Msg r = g.verx10 < 70 ? dp6(12, rt_subtype(m, g), m.bti) : dp(kSfidRenderCache, 12, rt_subtype(m, g), m.bti, g, 70, kEnd);
    if (m.last) r.desc |= 1u << 12;
    if (m.group >= 16) r.desc |= 1u << 11; // slot group of SIMD32 threads
    if (m.coarse) r.desc |= 1u << 18;
    if (xe2) {
        r.ex_desc = static_cast<uint32_t>(m.index) << 21 | (m.null_rt ? 1u << 20 : 0) | (m.src0_alpha ? 1u << 15 : 0) |
                    (m.stencil ? 1u << 14 : 0) | (m.depth ? 1u << 13 : 0) | (m.omask ? 1u << 12 : 0);
    } else if (g.verx10 >= 110) {
        r.ex_desc = static_cast<uint32_t>(m.index) << 12 | (m.null_rt ? 1u << 20 : 0) | (m.src0_alpha ? 1u << 15 : 0);
    } else if (m.null_rt) {
        return fail("null render targets are surfaces before Gfx11");
    } else if ((m.index || m.src0_alpha) && !m.header) {
        return fail("index and source 0 alpha travel in the header before Gfx11");
    }
    return r;
}

Msg rt_read(const RtMsg& m, const Gen& g) {
    if (!simd_ok(m.simd)) return fail(kBadSimd);
    Msg r = dp(kSfidRenderCache, 13, m.simd == 8 ? 1 : 0, m.bti, g, 90, 125);
    if (m.group >= 16) r.desc |= 1u << 11;
    if (m.per_sample) r.desc |= 1u << 13;
    return r;
}

// --- fixed functions ----------------------------------------------------------------------------------------------

Msg urb(Urb op, uint32_t offset, bool per_slot, bool channel_mask, const Gen& g) {
    if (g.verx10 < 80 || g.verx10 > 125 || (op == Urb::kFence && g.verx10 != 125)) return fail(kNoMsg);
    if (offset > 0x7ff) return fail("URB offset out of range");
    Msg m;
    m.sfid = kSfidUrb;
    m.desc = static_cast<uint32_t>(op) | offset << 4 | (channel_mask ? 1u << 15 : 0) | (per_slot ? 1u << 17 : 0);
    return m;
}

Msg urb_vec4(const UrbVec4Msg& u, const Gen& g) {
    if (g.verx10 < 60 || g.verx10 > 75 || (g.verx10 < 70 && (u.read || u.per_slot || u.oword || u.single))) return fail(kNoMsg);
    if (u.offset > (g.verx10 < 70 ? 0x3fu : 0x7ffu)) return fail("URB offset out of range");
    Msg m;
    m.sfid = kSfidUrb;
    if (g.verx10 < 70) { // the entry stays in use
        m.desc = u.offset << 4 | 1u << 10 | 1u << 14 | (u.complete ? 1u << 15 : 0);
        return m;
    }
    m.desc = (u.read ? 2u : 0) | (u.oword ? 1u : 0) | u.offset << 3 | (u.single ? 0 : 1u << 14) | (u.complete ? 1u << 15 : 0) |
             (u.per_slot ? 1u << 16 : 0);
    return m;
}

Msg urb_atomic(Urb op, const Gen& g) {
    if (g.verx10 != 75 || (op != Urb::kAtomicMov && op != Urb::kAtomicInc)) return fail(kNoMsg);
    Msg m;
    m.sfid = kSfidUrb, m.desc = static_cast<uint32_t>(op);
    return m;
}

// Bits 13 allocate, 14 used, 15 complete
Msg urb_vertex(uint32_t offset, bool next, const Gen& g) {
    if (g.verx10 != 60) return fail(kNoMsg);
    if (offset > 0x3f) return fail("URB offset out of range");
    Msg m;
    m.sfid = kSfidUrb, m.desc = offset << 4 | 1u << 14 | (next ? 1u << 13 | 1u << 15 : 0);
    return m;
}
Msg urb_release(const Gen& g) {
    if (g.verx10 != 60) return fail(kNoMsg);
    Msg m;
    m.sfid = kSfidUrb, m.desc = 1u << 15;
    return m;
}
Msg ff_sync(const Gen& g) {
    if (g.verx10 != 60) return fail(kNoMsg);
    Msg m;
    m.sfid = kSfidUrb, m.desc = 1u | 1u << 13;
    return m;
}
Msg svb_write(uint8_t bti, bool commit, const Gen& g) {
    if (g.verx10 != 60) return fail(kNoMsg);
    Msg m = dp6(13, 0, bti);
    if (commit) m.desc |= 1u << 17;
    return m;
}

Msg pixel_interp(Interp mode, uint32_t data, bool noperspective, bool coarse, uint32_t simd, uint32_t group, const Gen& g) {
    if (g.verx10 < 70 || g.verx10 > 125) return fail(kNoMsg);
    if (!simd_ok(simd)) return fail(kBadSimd);
    if (data > 255 || (coarse && g.verx10 < 110)) return fail("bad interpolation request");
    Msg m;
    m.sfid = kSfidPixelInterp;
    m.desc = data | (group >= 16 ? 1u << 11 : 0) | static_cast<uint32_t>(mode) << 12 | (noperspective ? 1u << 14 : 0) |
             (coarse ? 1u << 15 : 0) | (simd == 16 ? 1u << 16 : 0);
    return m;
}

Msg gateway(Gateway op, const Gen& g) {
    if (g.verx10 < 60) return fail(kNoMsg);
    Msg m;
    m.sfid = kSfidGateway, m.desc = static_cast<uint32_t>(op) | (g.verx10 < 70 ? 1u << 15 : 0); // counts on n0
    return m;
}

uint32_t barrier_id_mask(const Gen& g) {
    if (g.verx10 < 60 || g.verx10 >= 125) return 0;
    return g.verx10 >= 110 ? 0x7f000000 : g.verx10 >= 90 ? 0x8f000000 : 0x0f000000;
}

Msg thread_end(const Gen& g) {
    if (g.verx10 < 60) return fail(kNoMsg);
    Msg m;
    m.sfid = g.verx10 >= 125 ? kSfidGateway : kSfidThreadSpawner;
    m.desc = g.verx10 < 110 ? 1u << 4 : 0; // the fixed function unit releases the URB entry
    return m;
}

} // namespace fb::xe::eu
