// Structured flow control with HALT on Gfx9 to Gfx12.5 against Mesa 21.3.9 brw_eu_emit
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

extern "C" {
#include "brwcheck.h"
}
#include "brw_eu.h"
#include "util/ralloc.h"
#include "drivers/intel-xe/eu/gen.h"
namespace eu = fb::xe::eu;
using eu::Op;

static std::mt19937 rng(99);
static bool no_else; // Mesa 21.3.9 lacks the NOP of Wa_220160235; elk_test covers it on Gfx8
static uint32_t rnd(uint32_t n) { return rng() % n; }

static void gen_block(std::vector<eu::Inst>& p, int depth, bool loop, bool halts, int& left) {
    for (int n = 1 + rnd(3); n > 0 && left > 0; --n) {
        --left;
        eu::Inst i;
        const uint32_t k = rnd(7);
        if (k < 2 && depth < 5) {
            i.op = k ? Op::kDo : Op::kIf, i.pred = !k;
            p.push_back(i);
            const size_t body = p.size();
            gen_block(p, depth + 1, loop || k, halts, left);
            if (p.size() == body) p.push_back(eu::Inst{});
            if (!k && rnd(2) && !no_else) {
                i.op = Op::kElse, i.pred = 0;
                p.push_back(i);
                gen_block(p, depth + 1, loop, halts, left);
            }
            i.op = k ? Op::kWhile : Op::kEndif, i.pred = k;
        } else if (k == 2 && loop) {
            i.op = rnd(2) ? Op::kBreak : Op::kCont, i.pred = 1;
        } else if (k == 3 && halts) {
            i.op = Op::kHalt, i.pred = 1;
        } else {
            i.op = Op::kNop;
        }
        p.push_back(i);
    }
}

int main() {
    struct { unsigned dev, ver; } const devs[] = {{0x1912, 90}, {0x8a52, 110}, {0x4905, 120}};
    int fails = 0;
    for (const auto& dv : devs) {
        if (brwcheck_init(dv.dev)) {
            printf("device %x unknown\n", dv.dev);
            continue;
        }
        const intel_device_info* d = (const intel_device_info*)brwcheck_devinfo();
        if (d->verx10 != int(dv.ver)) return printf("device %x is verx10 %d\n", dv.dev, d->verx10), 1;
        const eu::Gen& g = *eu::gen_for(dv.ver);
        no_else = dv.ver == 90;
        int insts = 0, bad = 0;
        for (int n = 0; n < 2000; ++n) {
            std::vector<eu::Inst> v;
            int left = 40;
            const bool halts = n & 1;
            gen_block(v, 0, false, halts, left);
            if (halts) { // the final HALT every channel reaches
                eu::Inst h;
                h.op = Op::kHalt;
                v.push_back(h);
            }
            v.push_back(eu::Inst{});
            void* mem = ralloc_context(nullptr);
            brw_codegen* p = rzalloc(mem, brw_codegen);
            brw_init_codegen(d, p, mem);
            p->automatic_exec_sizes = false;
            brw_set_default_exec_size(p, BRW_EXECUTE_8);
            gpu::Vec<eu::Inst> prog;
            std::vector<int> halt;
            for (const eu::Inst& i : v) {
                prog.push(i);
                brw_set_default_predicate_control(p, i.pred ? BRW_PREDICATE_NORMAL : BRW_PREDICATE_NONE);
                switch (i.op) {
                case Op::kIf: brw_IF(p, BRW_EXECUTE_8); break;
                case Op::kElse: brw_ELSE(p); break;
                case Op::kEndif: brw_ENDIF(p); break;
                case Op::kDo: brw_DO(p, BRW_EXECUTE_8); break;
                case Op::kWhile: brw_WHILE(p); break;
                case Op::kBreak: brw_BREAK(p); break;
                case Op::kCont: brw_CONT(p); break;
                case Op::kHalt: halt.push_back(p->nr_insn), brw_HALT(p); break;
                default: brw_NOP(p); break;
                }
            }
            for (int h : halt) brw_inst_set_uip(d, &p->store[h], (halt.back() + 1 - h) * 16);
            brw_set_uip_jip(p, 0);
            gpu::Vec<uint32_t> out;
            const char* e = eu::assemble(prog, out, g);
            const size_t size = p->next_insn_offset;
            if (!e && out.size() * 4 != size) e = "program size";
            for (size_t k = 0; !e && k < out.size(); k += 4, ++insts) {
                uint64_t a[2], b[2];
                memcpy(a, out.data() + k, 16), memcpy(b, reinterpret_cast<uint8_t*>(p->store) + k * 4, 16);
                if ((a[0] & 0x7f) != (g.verx10 >= 120 ? 96u : 126u) && memcmp(a, b, 16)) {
                    e = "instruction differs";
                    if (bad < 3)
                        printf("  %s +%zu ours %016llx %016llx ref %016llx %016llx\n", g.name, k / 4, (long long)a[1],
                               (long long)a[0], (long long)b[1], (long long)b[0]);
                }
            }
            if (e && ++bad <= 3) printf("FAIL %s program %d: %s\n", g.name, n, e);
            ralloc_free(mem);
        }
        printf("%s: 2000 programs, %d instructions, %d different\n", g.name, insts, bad);
        fails += bad;
    }
    return fails != 0;
}
