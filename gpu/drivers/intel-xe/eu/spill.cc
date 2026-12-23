// Intel EU register spilling: values in scratch memory behind a small block-local register cache
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Spilled registers move with OWORD block messages (Mesa brw_fs_reg_allocate.cpp emit_spill), on Gfx12.5 with per-lane LSC
// dword messages of up to 16 lanes. Writes store the dwords of enabled channels only, reads fill the whole register. The
// messages are built in the last message registers where the generation has them.

#include "drivers/intel-xe/eu/cg_int.h"
#include "drivers/intel-xe/eu/msg.h"

namespace fb::xe::eu::cg {
namespace {

struct Entry {
    uint32_t v = kNoV, age = 0;
    bool whole = false; // channels outside the execution mask are valid too
    bool busy = false;  // operand of the current instruction
};

// Every enabled channel reads or writes its own dword and nothing else
bool per_channel(const Inst& i, const Reg& r, bool dst, uint32_t size) {
    const bool lanes = dst ? r.hstride == 1 : r.hstride == 1 && r.vstride == r.width && !i.align16;
    return !i.nomask && !i.group && !r.nr && !r.subnr && i.exec == 8 * size && type_size(r.type) == 4 && lanes;
}

struct Spiller {
    const Vec<VReg>& regs;
    const Spill& sp;
    const Gen& g;
    Vec<VInst> out;
    Entry e[Spill::kEntries];
    uint32_t clock = 0, header_at = kNoV;
    const char* err = nullptr;

    uint32_t reg(uint32_t k) const { return sp.first + k * sp.unit; }
    // Message register k: the header, then the data of writes
    Reg msg(uint32_t k, uint32_t subnr = 0) const {
        Reg r = grf(g.mrfs ? g.mrfs - Spill::kMrfs + k : sp.first + Spill::kEntries * sp.unit + k, Type::kUD, subnr);
        if (g.mrfs) r.file = File::kMrf;
        return r;
    }

    void push(const Inst& i) {
        VInst v;
        v.i = i;
        out.push(v);
    }
    Reg lanes() const { return grf(sp.first + (Spill::kEntries + 1) * sp.unit, Type::kUD); }
    // a0 descriptors as isel.cc plan_scratch, and the byte offsets of the lanes
    void start_lsc() {
        Inst i;
        i.op = Op::kAnd, i.exec = 1, i.nomask = true, i.dst = msg(0);
        i.src[0] = scalar(grf(0, Type::kUD, 20)), i.src[1] = imm_ud(0xfffffc00u);
        push(i);
        for (uint32_t n = 0; n < kScratchA0Lens; ++n) {
            i.op = Op::kOr, i.dst = scalar(arf(kArfAddr, Type::kUD, scratch_a0(n)));
            i.src[0] = scalar(msg(0)), i.src[1] = imm_ud(kSfidUgm | msg_ex_desc(n));
            push(i);
        }
        i.op = Op::kMov, i.exec = 8, i.dst = retype(msg(0), Type::kUW), i.src[0] = retype(imm_ud(0x76543210u), Type::kUV);
        push(i);
        i.op = Op::kShl, i.dst = lanes(), i.src[0] = retype(msg(0), Type::kUW), i.src[1] = imm_ud(2);
        push(i);
        i.op = Op::kAdd, i.dst = offset(lanes(), kGrfBytes), i.src[0] = lanes(), i.src[1] = imm_ud(32);
        push(i);
    }
    void transfer_lsc(bool write, uint32_t k, bool nomask) {
        const uint32_t n = regs[e[k].v].size, at = sp.base + sp.slot[e[k].v];
        for (uint32_t j = 0; j < n; j += 2) {
            const uint32_t c = n - j < 2 ? n - j : 2;
            Inst a;
            a.op = Op::kAdd, a.exec = static_cast<uint8_t>(8 * c), a.nomask = true;
            a.dst = msg(0), a.src[0] = lanes(), a.src[1] = imm_ud(at + j * kGrfBytes);
            push(a);
            Inst s;
            s.op = Op::kSend, s.exec = static_cast<uint8_t>(8 * c), s.nomask = nomask;
            s.src[0] = msg(0), s.src[1] = write ? grf(reg(k) + j, Type::kUD) : null_reg();
            s.dst = write ? null_reg() : grf(reg(k) + j, Type::kUD);
            if (!set_msg(s, scratch_lsc(write, g), c, write ? c : 0, write ? 0 : c, false, g)) err = "spill message";
            use_scratch_a0(s, write ? c : 0);
            push(s);
        }
    }
    void start() {
        if (g.scratch_lsc) return start_lsc();
        Inst z;
        z.op = Op::kMov, z.nomask = true, z.dst = msg(0), z.src[0] = g.mrfs ? grf(0, Type::kUD) : imm_ud(0);
        push(z);
        if (g.scratch_surface) { // OWORDs to the part of the thread, in bits without a meaning here
            Inst i;
            i.op = Op::kAnd, i.exec = 1, i.nomask = true, i.dst = msg(0, 12);
            i.src[0] = scalar(grf(0, Type::kUD, 20)), i.src[1] = imm_ud(0xfffffc00u);
            push(i);
            i.op = Op::kShr, i.src[0] = scalar(msg(0, 12)), i.src[1] = imm_ud(4);
            return push(i);
        }
        for (uint32_t dw = 3; dw <= 5 && !g.mrfs; dw += 2) {
            Inst i;
            i.op = Op::kAnd, i.exec = 1, i.nomask = true;
            i.dst = msg(0, dw * 4), i.src[0] = scalar(grf(0, Type::kUD, dw * 4));
            i.src[1] = imm_ud(dw == 3 ? 0xfu : 0xfffffc00u);
            push(i);
        }
    }
    void transfer(bool write, uint32_t k, bool nomask) {
        if (g.scratch_lsc) return transfer_lsc(write, k, nomask);
        const uint32_t n = regs[e[k].v].size, at = sp.base + sp.slot[e[k].v];
        if (header_at != at) {
            Inst a;
            a.op = Op::kMov, a.exec = 1, a.nomask = true;
            a.dst = msg(0, 8), a.src[0] = imm_ud(at / 16);
            if (g.scratch_surface) a.op = Op::kAdd, a.src[1] = a.src[0], a.src[0] = scalar(msg(0, 12));
            push(a);
            header_at = at;
        }
        const bool split = write && g.split_send;
        if (write && !split) {
            Inst m;
            m.op = Op::kMov, m.exec = static_cast<uint8_t>(8 * n), m.nomask = true;
            m.dst = msg(1), m.src[0] = grf(reg(k), Type::kUD);
            push(m);
        }
        Inst s;
        s.op = Op::kSend, s.exec = static_cast<uint8_t>(8 * n), s.nomask = nomask;
        s.src[0] = msg(0), s.src[1] = split ? grf(reg(k), Type::kUD) : null_reg();
        s.dst = write ? null_reg() : grf(reg(k), Type::kUD);
        const Msg d = hdc_oword_block(write, g.scratch_bti, 2 * n, true, g);
        if (!set_msg(s, d, write && !split ? 1 + n : 1, split ? n : 0, write ? 0 : n, true, g)) err = "spill message";
        push(s);
    }
    uint32_t find(uint32_t v) const {
        uint32_t k = 0;
        while (k < Spill::kEntries && e[k].v != v) ++k;
        return k;
    }
    uint32_t take(uint32_t v) { // the cached entry or the least recently used free one
        uint32_t k = find(v);
        if (k == Spill::kEntries) {
            for (uint32_t j = 0; j < Spill::kEntries; ++j)
                if (!e[j].busy && (k == Spill::kEntries || e[j].age < e[k].age)) k = j;
            e[k] = Entry{v, 0, false, false};
            e[k].age = kNoV; // contents still missing
        }
        e[k].busy = true;
        return k;
    }
    void load(uint32_t k) {
        transfer(false, k, true);
        e[k].whole = true;
    }

    void rewrite(VInst v) {
        uint32_t dst = kNoV;
        const bool spill_dst = v.vd != kNoV && sp.slot[v.vd] != kNoV;
        for (Entry& x : e) x.busy = false;
        for (uint32_t s = 0; s < 3; ++s) {
            uint32_t first, n;
            if (v.vs[s] == kNoV || sp.slot[v.vs[s]] == kNoV || !src_grfs(v.i, s, first, n)) continue;
            const uint32_t k = take(v.vs[s]);
            if (e[k].age == kNoV || (!e[k].whole && !per_channel(v.i, v.i.src[s], false, regs[v.vs[s]].size))) load(k);
            e[k].age = ++clock;
            v.i.src[s].nr = static_cast<uint8_t>(v.i.src[s].nr + reg(k)), v.vs[s] = kNoV;
        }
        bool nomask = true;
        if (spill_dst) {
            uint32_t first = 0, n = 0;
            dst_grfs(v.i, first, n);
            const uint32_t sz = regs[v.vd].size;
            const bool full = !def_reads(v) && !first && n == sz;
            const bool lanes = full && per_channel(v.i, v.i.dst, true, sz);
            dst = take(v.vd);
            if (!(full && v.i.nomask) && !lanes && (e[dst].age == kNoV || !e[dst].whole)) load(dst);
            if (full && v.i.nomask) e[dst].whole = true;
            else if (e[dst].age == kNoV && lanes) e[dst].whole = false;
            nomask = !lanes || e[dst].whole;
            e[dst].age = ++clock;
            v.i.dst.nr = static_cast<uint8_t>(v.i.dst.nr + reg(dst)), v.vd = kNoV;
        }
        out.push(v);
        if (dst != kNoV) transfer(true, dst, nomask);
    }
};

} // namespace

const char* insert_spills(Vec<VInst>& code, const Vec<VReg>& regs, const Spill& sp, const Gen& g) {
    Vec<CfgBlock> bl;
    Vec<CfgEdge> edges;
    Vec<uint32_t> block_of;
    if (const char* e = blocks_of(code, bl, edges, block_of)) return e;
    Spiller S{regs, sp, g, {}, {}};
    S.start();
    for (uint32_t ip = 0; ip < code.size(); ++ip) {
        if (ip && block_of[ip] != block_of[ip - 1]) {
            for (Entry& x : S.e) x = Entry{};
            S.header_at = kNoV;
        }
        S.rewrite(code[ip]);
    }
    if (S.err) return S.err;
    if (S.out.failed()) return "out of memory";
    code = static_cast<Vec<VInst>&&>(S.out);
    return nullptr;
}

} // namespace fb::xe::eu::cg
