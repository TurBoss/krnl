// Tegra fragment processor compiler: scheduler, register allocation and encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/fmath.h"
#include "drivers/nvidia-tegra/fp/gfp.h"

// Batch scheduler, register allocator and encoder, see gfp.h for the pipeline model
namespace fb::tegra::fp::gfp {
namespace {

template <class T> constexpr T max2(T a, T b) { return a > b ? a : b; }
template <class T> constexpr T min2(T a, T b) { return a < b ? a : b; }
template <class T, size_t N> constexpr size_t array_size(const T (&)[N]) { return N; }

struct HwOperand {
    uint32_t reg;
    bool x10, high, neg, abs, x2;
};

struct HwAlu {
    bool used;
    uint32_t op;
    uint32_t dst, mask;
    uint32_t cc;
    bool sat, acc_this, acc_other;
    uint32_t scale;
    HwOperand a, b, c;
    bool d_enable, d_from_c, d_x10, d_high, d_abs;
};

struct HwPacket {
    HwAlu slot[4];
    uint32_t num_imm; // slot 3 holds immediates when used
    float imm[kPacketImms];
};

struct HwMfu {
    bool setup;
    uint32_t tex_rcp; // rcp register field of a projective or cube TEX
    uint32_t sfu_op, sfu_reg;
    struct {
        uint32_t op, row;
        bool zfetch;
    } var[4];
};

struct HwExec {
    uint32_t pseq;
    HwMfu mfu[3];
    uint32_t num_mfu;
    uint32_t tex;
    HwPacket packet[kPacketsPerSlot];
    uint32_t num_packets;
    uint32_t dw;
};

struct Sched {
    Ctx* ctx;
    uint32_t rows, num_regs;
    Value* owner[kMaxRegs + kNumCr][2]; // condition registers last
    int store_reg[kMaxRts + 1];         // register pair of each store
    uint32_t batch;
    HwExec* exec; // the attempt's chunks of EXECs, sized when scheduling starts
    uint32_t num_exec;
    uint32_t num_mfu, num_alu;
    bool done;
    Value* quad_live;     // last quad exchange value
    uint32_t slot;        // slot the ALU schedules
    uint32_t touched;     // registers in use during this batch
    int zfetch_reg;       // kept free for the late depth fetch, or -1
    bool relax;           // retry of a stalled batch without pressure heuristics
    uint32_t front, window_end; // in order: oldest unscheduled and last position to schedule
    bool keep_r3;         // last batches: row registers 3 for the depth fetch
    uint32_t alu_left;    // ALU instructions not scheduled at the batch start
    // coordinate reservations of pending lookups, rebuilt after changes
    Value* resv[kMaxRegs + kNumCr];
    bool resv_valid;
    Vec<Instr*> texs, sfus; // TEX and SFU instructions
    Vec<Value*> spilled;    // values in the spill buffer
    uint32_t spill_rows;
    uint32_t alu_written, alu_written_prev; // registers ALU writes landed in
    uint32_t alu_read, alu_read_prev;       // registers the ALU read
    List retired;                           // scheduled, out of the scans
    // EXEC, MFU and ALU start of the current chunk; destination reads and stores only in the last one
    // (pixels in flight overlap across chunks)
    uint32_t chunk_exec, chunk_mfu, chunk_alu;
    bool last_chunk;
    uint32_t chunk;
    uint32_t chunk_start[kMaxChunks];
    // virtual constant register in each hardware register of each chunk, -1
    int cmap[kMaxChunks][kNumConsts];
    int last_store_batch;
};

constexpr uint32_t kMfuVarFp20 = 1, kMfuVarFx10 = 2;
constexpr uint32_t kMfuMulDstBarycentric = 1;
constexpr uint32_t kMfuMulSrcSfu = 10, kMfuMulSrcBar0 = 11, kMfuMulSrcBar1 = 12;

// load a render target into r0, r1 or r2, r3 of the slot's row (grate docs, cgc for gl_LastFragData: 0x0081000a)
constexpr uint32_t pseq_load(uint32_t rt) { return 1u << 23 | rt << 16 | 1u << 3; }
constexpr uint32_t kPseqLoadR2R3 = 1u << 1;

// DW words (NVIDIA cgc output for a discarding shader)
constexpr uint32_t dw_store_color(uint32_t rt, bool r2r3) { return 1u | rt << 2 | (r2r3 ? 1u << 15 : 0) | 2u << 16; }
constexpr uint32_t kDwStoreStencil = 1u | 2u << 2 | 1u << 10 | 2u << 16;
constexpr uint32_t kDwStoreDepth = 1u | 1u << 16;

// the colour store pairs are kept for the store lanes once chosen
bool store_reserved(Sched* s, uint32_t reg) {
    for (uint32_t c = 0; c < s->ctx->nr_stores; c++)
        if (s->store_reg[c] >= 0 && (reg & ~1u) == uint32_t(s->store_reg[c])) return true;
    return false;
}

// every store needs a slot of its own for its DW
bool store_row_used(Sched* s, uint32_t row) {
    for (uint32_t c = 0; c < s->ctx->nr_stores; c++)
        if (s->store_reg[c] >= 0 && s->store_reg[c] / int(kRowRegs) == int(row)) return true;
    return false;
}

// bias register of coordinates from c0 on, coordinate pair of a bias
uint32_t tex_bias_reg(uint32_t c0) { return (c0 & ~3u) + ((c0 & 2) ? 1 : 3); }

uint32_t tex_coord_reg(uint32_t bias) { return (bias & ~3u) + ((bias & 2) ? 0 : 2); }

// Once one coordinate of a pending TEX has a register, the other half of the pair waits for the other
// coordinate: any other value there can depend on the TEX result. Row of a pending cube lookup:
int cube_row_base(const Instr* tex) {
    for (uint32_t k = 0; k < 4; k++) {
        Value* m = cube_operand(tex, k);
        if (m && m->reg >= 0) return m->reg - int(k);
    }
    return -1;
}

// the coordinates outlive this lookup
bool tex_coords_shared(const Sched* s, const Instr* tex) {
    return (s->ctx->share_coords || s->ctx->plan) && !tex->tex.rcp_reg &&
           (tex->tex.coord[0]->uses > 1 || tex->tex.coord[1]->uses > 1);
}

void reserve(Sched* s, int reg, Value* v) {
    if (reg >= 0 && reg < int(array_size(s->resv)) && !s->resv[reg]) s->resv[reg] = v;
}

// first pending lookup in program order claiming each register
void compute_reservations(Sched* s) {
    for (auto& r : s->resv) r = nullptr;
    for (Instr* instr : s->texs) {
        if (instr->scheduled) continue;

        if (instr->tex.rcp_reg) {
            int base = cube_row_base(instr);
            for (uint32_t k = 0; base >= 0 && k < 4; k++) {
                Value* m = cube_operand(instr, k);
                if (m && m->reg < 0) reserve(s, base + int(k), m);
            }
            continue;
        }

        Value *c0 = instr->tex.coord[0], *c1 = instr->tex.coord[1];
        Value* b = instr->tex.bias;
        // coordinates another lookup reads too: the result takes the other pair, from the first placed
        if ((c0->reg >= 0 || c1->reg >= 0) && !b && tex_coords_shared(s, instr)) {
            int pair = (c0->reg >= 0 ? c0->reg : c1->reg) & ~1;
            reserve(s, pair ^ 2, instr->tex.dst[0]);
            reserve(s, (pair ^ 2) + 1, instr->tex.dst[2]);
        }
        if (c0->reg >= 0 && c1->reg < 0) reserve(s, c0->reg + 1, c1);
        if (c1->reg >= 0 && c0->reg < 0) reserve(s, c1->reg - 1, c0);
        if (!b) continue;
        // the bias in the odd register of the other pair of the row
        if (c0->reg >= 0 && b->reg < 0) reserve(s, int(tex_bias_reg(c0->reg)), b);
        if (b->reg >= 0 && c0->reg < 0) reserve(s, int(tex_coord_reg(b->reg)), c0);
        if (b->reg >= 0 && c1->reg < 0) reserve(s, int(tex_coord_reg(b->reg)) + 1, c1);
    }
    s->resv_valid = true;
}

Value* reg_reserved_for(Sched* s, uint32_t reg) {
    if (!s->resv_valid) compute_reservations(s);
    return reg < array_size(s->resv) ? s->resv[reg] : nullptr;
}

// free for v, nullptr for a value without a coordinate role
bool reg_free_for(Sched* s, uint32_t reg, int half, Value* v) {
    if (store_reserved(s, reg) || int(reg) == s->zfetch_reg) return false;
    if (half < 0 ? s->owner[reg][0] || s->owner[reg][1] : s->owner[reg][half] != nullptr) return false;
    Value* reserved = reg_reserved_for(s, reg);
    return !reserved || reserved == v;
}

bool reg_free(Sched* s, uint32_t reg, int half) { return reg_free_for(s, reg, half, nullptr); }

void place(Sched* s, Value* v, uint32_t reg, int half) {
    s->touched |= 1u << reg;
    s->resv_valid = false;
    v->reg = int(reg);
    v->half = half;
    if (half < 0) {
        s->owner[reg][0] = v;
        s->owner[reg][1] = v;
    } else {
        s->owner[reg][half] = v;
    }
}

void release(Sched* s, Value* v) {
    if (v->reg < 0) return;
    s->resv_valid = false;
    if (v->half < 0) {
        s->owner[v->reg][0] = nullptr;
        s->owner[v->reg][1] = nullptr;
    } else {
        s->owner[v->reg][v->half] = nullptr;
    }
    v->reg = -1;
}

void use_value(Sched* s, Value* v) {
    if (--v->uses == 0 && !v->store_lane) release(s, v);
}

// first user, used to steer register choice
Instr* value_user(Value* v, int* role) {
    for (uint32_t u = 0; u < v->num_users; u++) {
        Instr* instr = v->users[u];
        if (instr->scheduled) continue;
        switch (instr->type) {
        case InstrType::kTex:
            for (uint32_t i = 0; i < tex_num_coords(instr); i++) {
                if (instr->tex.coord[i] == v) {
                    *role = i == 2 ? 4 : int(i);
                    return instr;
                }
            }
            if (instr->tex.bias == v) {
                *role = 2;
                return instr;
            }
            break;
        case InstrType::kSfu:
            *role = 3;
            return instr;
        default:
            break;
        }
    }
    *role = -1;
    return nullptr;
}

// resident operands of pending SFU ops in a row
uint32_t sfu_row_load(Sched* s, uint32_t row) {
    uint32_t n = 0;
    for (Instr* it : s->sfus) {
        const Value* src = !it->scheduled ? it->sfu.src : nullptr;
        n += src && src->reg >= 0 && src->reg / int(kRowRegs) == int(row);
    }
    return n;
}

// pending lookups with a resident coordinate in a row: one TEX per slot and batch, NVIDIA spreads the
// coordinate pairs over the rows
uint32_t tex_row_load(Sched* s, uint32_t row, const Instr* except) {
    uint32_t n = 0;
    for (const Instr* tex : s->texs) {
        const Value *c0 = tex->tex.coord[0], *c1 = tex->tex.coord[1];
        if (tex->scheduled || tex == except || tex->tex.rcp_reg) continue;
        n += (c0->reg >= 0 && c0->reg / int(kRowRegs) == int(row)) ||
             (c0->reg < 0 && c1->reg >= 0 && c1->reg / int(kRowRegs) == int(row));
    }
    return n;
}

// the least lookup load of a row with a free coordinate pair
uint32_t tex_min_row_load(Sched* s, const Instr* tex) {
    uint32_t best = ~0u;
    for (uint32_t row = 0; row < s->rows; row++) {
        bool room = false;
        for (uint32_t k = 0; k < kRowRegs && !room; k += 2)
            room = reg_free_for(s, row * kRowRegs + k, -1, tex->tex.coord[0]) &&
                   reg_free_for(s, row * kRowRegs + k + 1, -1, tex->tex.coord[1]);
        if (room) best = min2(best, tex_row_load(s, row, tex));
    }
    return best;
}

// the least SFU load of a row with room for v
uint32_t sfu_min_row_load(Sched* s, Value* v) {
    uint32_t best = ~0u;
    for (uint32_t row = 0; row < s->rows; row++) {
        bool room = false;
        for (uint32_t k = 0; k < kRowRegs && !room; k++)
            room = reg_free_for(s, row * kRowRegs + k, v->prec == kFp20 ? -1 : 0, v);
        if (room) best = min2(best, sfu_row_load(s, row));
    }
    return best;
}

bool reg_suits(Sched* s, Value* v, uint32_t reg) {
    int role;
    Instr* user = value_user(v, &role);
    uint32_t r = reg % kRowRegs;

    if (!user) return true;

    // projective and cube: s, t, q/r, bias in registers 0..3 of one row
    if (user->type == InstrType::kTex && user->tex.rcp_reg) {
        uint32_t k = role == 4 ? 2 : role == 2 ? 3 : uint32_t(role);
        uint32_t base = reg - r;
        if (r != k) return false;
        for (uint32_t j = 0; j < 4; j++) {
            Value* m = cube_operand(user, j);
            if (!m || m == v) continue;
            if (m->reg >= 0 ? uint32_t(m->reg) != base + j : !reg_free_for(s, base + j, -1, m)) return false;
        }
        return true;
    }

    switch (role) {
    case 0:
    case 1: {
        // s, t in r0, r1 or r2, r3 of one row, bias in the remaining odd reg
        Value* other = user->tex.coord[!role];
        Value* bias = user->tex.bias;
        if ((r & 1) != uint32_t(role)) return false;
        if (bias && bias->reg >= 0) return reg == tex_coord_reg(bias->reg) + uint32_t(role);
        if (other->reg >= 0) return uint32_t(other->reg) == (reg ^ 1);
        // the first coordinate picks the row: the one with the fewest lookups
        if (s->ctx->spread_tex && tex_row_load(s, reg / kRowRegs, user) > tex_min_row_load(s, user)) return false;
        // the other coordinate and the bias need the rest of their registers
        if (bias && !reg_free_for(s, tex_bias_reg(reg & ~1u), -1, bias)) return false;
        // shared coordinates: the result needs the other pair of the row
        if (!bias && tex_coords_shared(s, user) &&
            (!reg_free_for(s, (reg & ~1u) ^ 2, -1, nullptr) || !reg_free_for(s, ((reg & ~1u) ^ 2) + 1, -1, nullptr)))
            return false;
        return reg_free_for(s, reg ^ 1, -1, other);
    }
    case 2: {
        Value *c0 = user->tex.coord[0], *c1 = user->tex.coord[1];
        if (c0->reg >= 0) return reg == tex_bias_reg(c0->reg);
        if (r != 1 && r != 3) return false;
        uint32_t pair = tex_coord_reg(reg);
        return (c1->reg >= 0 ? uint32_t(c1->reg) == pair + 1 : reg_free_for(s, pair + 1, -1, c1)) &&
               reg_free_for(s, pair, -1, c0);
    }
    case 3:
        // every slot runs one SFU op on its own row: spread the operands
        return sfu_row_load(s, reg / kRowRegs) <= sfu_min_row_load(s, v);
    default:
        return true;
    }
}

int alloc_reg(Sched* s, Value* v, uint32_t first, uint32_t last) {
    // fx10 values first fill the free half of a register holding one
    if (v->prec == kFx10) {
        for (uint32_t reg = first; reg < last; reg++) {
            for (int h = 0; h < 2; h++) {
                const Value* other = s->owner[reg][!h];
                if (other && other->half >= 0 && reg_suits(s, v, reg) && reg_free_for(s, reg, h, v))
                    return int(reg * 2) + h;
            }
        }
    }

    // values without a placement role first take a register next to an occupied one: whole pairs stay
    // free for lookups and the colour read
    int role = -1;
    if (s->ctx->spread_tex && !value_user(v, &role) && !s->keep_r3) {
        for (uint32_t reg = first; reg < last; reg++) {
            const uint32_t partner = reg ^ 1;
            if (partner >= s->num_regs || (!s->owner[partner][0] && !s->owner[partner][1]) || !reg_suits(s, v, reg))
                continue;
            if (v->prec == kFp20 ? reg_free_for(s, reg, -1, v) : reg_free_for(s, reg, 0, v)) return int(reg * 2);
            if (v->prec == kFx10 && reg_free_for(s, reg, 1, v)) return int(reg * 2 + 1);
        }
    }

    // near the end the late depth fetch needs a row's r3: others first
    for (int keep = s->keep_r3; keep >= 0; keep--) {
        for (int pass = 0; pass < 2; pass++) {
            for (uint32_t reg = first; reg < last; reg++) {
                if (keep && reg % kRowRegs == 3) continue;
                if (pass == 0 && !reg_suits(s, v, reg)) continue;
                if (v->prec == kFp20) {
                    if (reg_free_for(s, reg, -1, v)) return int(reg * 2);
                } else {
                    for (int h = 0; h < 2; h++)
                        if (reg_free_for(s, reg, h, v)) return int(reg * 2) + h;
                }
            }
            // the second pass ignores hints only for values without constraints
            if (value_user(v, &role) && role >= 0) break;
        }
    }
    return -1;
}

bool visible_to_mfu(Sched* s, Value* v) { return v->reg >= 0 && v->written_batch < s->batch; }

// ALU readability at batch-relative packet p
bool alu_readable(Sched* s, Value* v, uint32_t p) {
    if (v->reg < 0) return false;
    if (v->reloaded && v->written_batch == s->batch) return false;
    if (v->written_batch < s->batch || !v->written_by_alu) return true;
    return v->written_packet + 2 <= p;
}

bool alu_forwardable(Sched* s, Value* v, uint32_t p) {
    return p > 0 && v->fwd_batch == int(s->batch) && v->fwd_packet == int(p) - 1;
}

void written(Sched* s, Value* v, bool alu, uint32_t packet, uint32_t slot) {
    v->written_batch = s->batch;
    v->written_by_alu = alu;
    if (alu && v->reg >= 0 && v->reg < int(kMaxRegs)) s->alu_written |= 1u << v->reg;
    v->written_packet = packet;
    v->written_slot = slot;
}

bool value_ready_or_ipl(const Src* src, const Value* self) {
    if (src->kind != SrcKind::kValue || src->value->def == self->def) return true;
    const Instr* def = src->value->def;
    // a TEX with resident coordinates runs in this batch, after the MFU
    if (def->type == InstrType::kTex) {
        bool resident = true;
        for (uint32_t i = 0; i < tex_num_coords(def); i++) resident &= def->tex.coord[i]->reg >= 0;
        return def->scheduled || resident;
    }
    return def->scheduled || def->type == InstrType::kIpl || def->type == InstrType::kFbLoad;
}

uint32_t free_regs(Sched* s);

// under register pressure interpolation leaves room for the ALU results, the ALU for one interpolated
// pair and one texel
constexpr uint32_t kPressureFreeRegs = 2, kPressureAluReserve = 4;

// only load values whose consumers can make progress soon
bool values_wanted(Value* const* values, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        Value* v = values[i];
        for (uint32_t u = 0; v && u < v->num_users; u++) {
            Instr* instr = v->users[u];
            bool ready = true;
            if (instr->scheduled) continue;
            switch (instr->type) {
            case InstrType::kAlu:
                for (uint32_t j = 0; j < n; j++) {
                    if (!values[j]) continue;
                    for (uint32_t t = 0; t < instr->alu.num_terms; t++) {
                        const Term* term = &instr->alu.term[t];
                        ready &= value_ready_or_ipl(&term->a, values[j]) && value_ready_or_ipl(&term->b, values[j]);
                    }
                }
                if (ready) return true;
                break;
            case InstrType::kTex:
                for (uint32_t c = 0; c < tex_num_coords(instr); c++)
                    if (instr->tex.coord[c] == v) return true;
                break;
            default:
                break;
            }
        }
    }
    return false;
}

bool kill_ready(Sched* s);

// in order: a window past the oldest unscheduled instruction
bool in_window(const Sched* s, const Instr* instr) {
    return !s->ctx->in_order || (s->relax && !s->ctx->plan) || instr->order <= s->window_end;
}

// the list is in program order: nothing later is in the window either
bool past_window(const Sched* s, const Instr* instr) {
    return s->ctx->in_order && (!s->relax || s->ctx->plan) && instr->order > s->window_end;
}

// the critical path first, or program order under register pressure
bool prio_over(const Ctx* ctx, const Instr* a, const Instr* b) {
    if (ctx->in_order)
        return a->order * 4 + jitter(ctx->seed, a->index, 8) < b->order * 4 + jitter(ctx->seed, b->index, 8);
    return a->depth * 4 + jitter(ctx->seed, a->index, 8) > b->depth * 4 + jitter(ctx->seed, b->index, 8);
}

bool src_live_texel(const Src* src, bool* texel) {
    if (src->kind != SrcKind::kValue) return true;
    const Instr* def = src->value->def;
    *texel |= def && def->type == InstrType::kTex;
    return !def || def->scheduled;
}

// a live texel with a consumer that only waits for the scheduler: further lookups would wait for it,
// others (sums of two texels) need the next one
bool texel_live(Ctx* ctx) {
    for (Instr* instr = ctx->instrs.first; instr; instr = instr->next) {
        bool texel = false, ready = true;
        if (instr->scheduled) continue;
        if (instr->type == InstrType::kAlu) {
            for (uint32_t t = 0; t < instr->alu.num_terms; t++) {
                ready &= src_live_texel(&instr->alu.term[t].a, &texel);
                ready &= src_live_texel(&instr->alu.term[t].b, &texel);
            }
        } else if (instr->type == InstrType::kSfu) {
            Src src = src_value(instr->sfu.src);
            ready = src_live_texel(&src, &texel);
        }
        if (texel && ready) return true;
    }
    return false;
}

// MFU stage: interpolation in each slot's row, one SFU op in slot 0.
// TRAM type of interpolation result i
Tram ipl_tram_type(const Instr* ipl, uint32_t i) {
    if (ipl->ipl.dst[i]->prec == kFp20) return Tram::kFp20;
    return i ? Tram::kFx10High : Tram::kFx10Low;
}

bool tram_has(const Ctx* ctx, const Instr* ipl, uint32_t i, uint32_t k, uint32_t row) {
    for (const Varying& var : ctx->prog->varyings) {
        if (var.tram_row == row && var.tram_comp == k && var.semantic == ipl->ipl.semantic && var.flat == ipl->ipl.flat &&
            var.component == ipl->ipl.component[i] && var.type == ipl_tram_type(ipl, i))
            return true;
    }
    return false;
}

// the TRAM row already holding this interpolation for column k, or -1: interpolating a varying again
// (ipl_per_use) reads the same entry
int tram_find(const Ctx* ctx, const Instr* ipl, uint32_t k) {
    for (uint32_t row = 0; row < kNumTramRows; row++) {
        bool all = true;
        for (uint32_t i = 0; i < 2; i++) all &= !ipl->ipl.dst[i] || tram_has(ctx, ipl, i, k, row);
        if (all) return int(row);
    }
    return -1;
}

// the position z route of the depth fetch: the program's own, or the one the discard epilogue adds for
// late depth (33 instructions in ioq3 GL2)
bool link_zroute(const Ctx* ctx) { return ctx->zfetch || (ctx->key->late_depth && ctx->kills.size()); }

// linker instructions for the varyings plus add, merged as the linker emission does: one per semantic and
// TRAM row while its components are free
uint32_t link_count(const Ctx* ctx, const Varying* add, uint32_t num_add) {
    struct {
        uint32_t semantic, row, used;
    } link[kNumTramRows * 4 + 2];
    uint32_t have = uint32_t(ctx->prog->varyings.size());
    const Varying* vars = ctx->prog->varyings.data();
    uint32_t n = 0;

    for (uint32_t j = 0; j < have + num_add; j++) {
        const Varying* v = j < have ? &vars[j] : &add[j - have];
        uint32_t i;
        for (i = 0; i < n; i++)
            if (link[i].semantic == v->semantic && link[i].row == v->tram_row && !(link[i].used & (1u << v->component)))
                break;
        if (i == n) {
            if (n == array_size(link)) break;
            link[n].semantic = v->semantic;
            link[n].row = v->tram_row;
            link[n++].used = 0;
        }
        link[i].used |= 1u << v->component;
    }
    return n + (link_zroute(ctx) ? 1 : 0);
}

bool semantic_routed(const Ctx* ctx, uint32_t semantic) {
    for (const Varying& v : ctx->prog->varyings)
        if (v.semantic == semantic) return true;
    return false;
}

// linker instructions not needed for the first route of the semantics still to interpolate
int link_spare(const Ctx* ctx) {
    uint32_t pending[kNumTramRows * 4], n = 0;
    for (const Instr* instr = ctx->instrs.first; instr; instr = instr->next) {
        uint32_t i;
        if (instr->type != InstrType::kIpl || instr->scheduled || semantic_routed(ctx, instr->ipl.semantic)) continue;
        for (i = 0; i < n && pending[i] != instr->ipl.semantic; i++) {}
        if (i == n && n < array_size(pending)) pending[n++] = instr->ipl.semantic;
    }
    return int(kMaxLinks) - int(link_count(ctx, nullptr, 0)) - int(n);
}

// a free TRAM row in column k for a new interpolation, -1 when none fits the linker: rows already routing
// the export need no new instruction, a further row of a routed export only from the spare instructions
int tram_alloc(const Ctx* ctx, const Instr* ipl, uint32_t k, uint32_t* cost) {
    uint32_t base = link_count(ctx, nullptr, 0);
    int best = -1;
    uint32_t best_links = ~0u;

    for (uint32_t row = 0; row < kNumTramRows; row++) {
        Varying add[2];
        uint32_t n = 0;
        if (ctx->tram_used & (1ull << (row * 4 + k))) continue;
        for (uint32_t i = 0; i < 2; i++) {
            if (!ipl->ipl.dst[i]) continue;
            add[n].semantic = ipl->ipl.semantic;
            add[n].component = ipl->ipl.component[i];
            add[n++].tram_row = row;
        }
        uint32_t links = link_count(ctx, add, n);
        if (links <= kMaxLinks && links < best_links) {
            best = int(row);
            best_links = links;
            if (links == base) break;
        }
    }
    if (best >= 0 && best_links > base && semantic_routed(ctx, ipl->ipl.semantic) && link_spare(ctx) <= 0) return -1;
    if (cost) *cost = best >= 0 ? best_links - base : 0;
    return best;
}

// the linker program can run out only with more than 8 varyings, each at most 4 instructions (one
// component per TRAM column and row)
bool links_tight(const Ctx* ctx) {
    uint32_t seen[kNumTramRows * 4], n = 0;
    for (const Instr* instr = ctx->instrs.first; instr; instr = instr->next) {
        uint32_t i;
        if (instr->type != InstrType::kIpl) continue;
        for (i = 0; i < n && seen[i] != instr->ipl.semantic; i++) {}
        if (i == n && n < array_size(seen)) seen[n++] = instr->ipl.semantic;
    }
    return 4 * n + (link_zroute(ctx) ? 1 : 0) > kMaxLinks;
}

void schedule_mfu(Sched* s, HwExec* exec) {
    Ctx* ctx = s->ctx;
    bool any_ipl = false;
    bool tight = links_tight(ctx);

    for (uint32_t slot = 0; slot < s->rows; slot++) {
        HwMfu* mfu = &exec[slot].mfu[0];
        bool slot_ipl = false;

        for (uint32_t k = 0; k < kRowRegs; k++) {
            uint32_t reg = slot * kRowRegs + k;
            Instr* best = nullptr;
            uint32_t best_cost = 0;

            // a register reserved for a coordinate takes only that one
            Value* reserved = reg_reserved_for(s, reg);
            if (!reg_free_for(s, reg, -1, reserved)) continue;

            // the depth fetch writes row register 3
            Instr* z = ctx->zfetch;
            if (k == 3 && z && !z->scheduled && !reserved && values_wanted(z->zfetch.dst, 2)) {
                z->scheduled = true;
                for (uint32_t i = 0; i < 2; i++) {
                    place(s, z->zfetch.dst[i], reg, int(i));
                    written(s, z->zfetch.dst[i], false, 0, slot);
                }
                mfu->var[3].zfetch = true;
                slot_ipl = true;
                continue;
            }

            int free = -1;
            for (Instr* instr = ctx->instrs.first; instr; instr = instr->next) {
                if (past_window(s, instr)) break;
                if (instr->type != InstrType::kIpl || instr->scheduled || !in_window(s, instr)) continue;
                if (reserved && instr->ipl.dst[0] != reserved && instr->ipl.dst[1] != reserved) continue;
                if (!reg_suits(s, instr->ipl.dst[0], reg) || !values_wanted(instr->ipl.dst, 2)) continue;
                // with few linker instructions left, interpolations that need none in this column go first
                uint32_t cost = 0;
                if (tight && tram_find(ctx, instr, k) < 0 && tram_alloc(ctx, instr, k, &cost) < 0) continue;
                // completing a lookup's coordinate pair always helps
                if (ctx->ipl_per_use && !reserved && !s->relax) {
                    if (free < 0) free = int(free_regs(s));
                    if (free <= int(kPressureFreeRegs)) continue;
                }
                if (!best || cost < best_cost || (cost == best_cost && prio_over(ctx, instr, best))) {
                    best = instr;
                    best_cost = cost;
                }
            }
            if (!best) continue;

            int reuse = tram_find(ctx, best, k);
            uint32_t row = uint32_t(reuse);
            if (reuse < 0) {
                int free_row = tram_alloc(ctx, best, k, nullptr);
                if (free_row < 0) continue;
                row = uint32_t(free_row);
                ctx->tram_used |= 1ull << (row * 4 + k);
            }

            best->scheduled = true;
            for (uint32_t i = 0; i < 2; i++) {
                Value* v = best->ipl.dst[i];
                Varying var;
                var.semantic = best->ipl.semantic;
                var.component = best->ipl.component[i];
                var.tram_row = row;
                var.tram_comp = k;
                var.flat = best->ipl.flat;

                if (!v) continue;
                if (v->prec == kFp20) {
                    var.type = Tram::kFp20;
                    place(s, v, reg, -1);
                } else {
                    var.type = i ? Tram::kFx10High : Tram::kFx10Low;
                    place(s, v, reg, int(i));
                }
                written(s, v, false, 0, slot);
                if (reuse >= 0) continue;
                ctx->prog->varyings.push(var);
                ctx->prog->num_tram_rows = max2(ctx->prog->num_tram_rows, row + 1);
            }

            mfu->var[k].op = best->ipl.dst[0]->prec == kFp20 ? kMfuVarFp20 : kMfuVarFx10;
            mfu->var[k].row = row;
            slot_ipl = true;
        }

        if (slot_ipl) {
            exec[slot].num_mfu = 1;
            any_ipl = true;
        }
    }

    // barycentric setup, the weights carry over to the later slots
    if (any_ipl) {
        exec[0].num_mfu = 1;
        exec[0].mfu[0].setup = true;
    }

    // Projective and cube lookups (NVIDIA cgc texture2DProj, textureCube): s, t, q/r written before the
    // batch in row registers 0..2, the MFU of the TEX slot runs rcp r2 (r10 for the cube face setup) and
    // scales s and t, the TEX samples r0, r1.
    for (uint32_t slot = 0; slot < s->rows; slot++) {
        uint32_t base = slot * kRowRegs;

        if (exec[slot].num_mfu || exec[slot].tex) continue;
        if (ctx->conservative && texel_live(ctx)) break;
        for (Instr* instr = ctx->instrs.first; instr; instr = instr->next) {
            bool ready = true;
            if (instr->type != InstrType::kTex || !instr->tex.rcp_reg || instr->scheduled) continue;
            for (uint32_t k = 0; k < 4; k++) {
                Value* m = cube_operand(instr, k);
                if (m && (m->reg != int(base + k) || m->half >= 0 || !visible_to_mfu(s, m) || (k < 3 && m->uses != 1)))
                    ready = false;
            }
            if (!ready) continue;

            instr->scheduled = true;
            s->resv_valid = false;
            for (uint32_t k = 0; k < 4; k++)
                if (cube_operand(instr, k)) use_value(s, cube_operand(instr, k));
            for (uint32_t i = 0; i < 4; i++) {
                place(s, instr->tex.dst[i], base + i / 2, int(i & 1));
                written(s, instr->tex.dst[i], false, 0, slot);
            }
            exec[slot].mfu[0].tex_rcp = instr->tex.rcp_reg;
            exec[slot].num_mfu = 1;
            exec[slot].tex = instr->tex.sampler | 1u << 10 | (instr->tex.bias ? 1u << 12 : 0);
            break;
        }
    }

    // one SFU op per slot on its own row (NVIDIA cgc output), not in slots interpolating and not next to
    // the barycentric setup
    for (uint32_t slot = 0; slot < s->rows; slot++) {
        uint32_t base = slot * kRowRegs;
        Instr* best = nullptr;

        if (exec[slot].num_mfu) continue;

        for (Instr* instr = ctx->instrs.first; instr; instr = instr->next) {
            if (past_window(s, instr)) break;
            if (instr->type != InstrType::kSfu || instr->scheduled || !in_window(s, instr)) continue;
            Value* src = instr->sfu.src;
            if (!visible_to_mfu(s, src) || src->half >= 0 || src->uses != 1 || uint32_t(src->reg) < base ||
                uint32_t(src->reg) >= base + kRowRegs)
                continue;
            if (!best || prio_over(ctx, instr, best)) best = instr;
        }

        if (best) {
            uint32_t reg = uint32_t(best->sfu.src->reg);
            best->scheduled = true;
            use_value(s, best->sfu.src);
            place(s, best->sfu.dst, reg, -1);
            written(s, best->sfu.dst, false, 0, slot);
            exec[slot].mfu[0].sfu_op = best->sfu.op;
            exec[slot].mfu[0].sfu_reg = reg - base;
            exec[slot].num_mfu = 1;
        }
    }
}

// Register spilling (grate docs: render target 4 is the spill buffer, NVIDIA cgc programs spill this way):
// a DW stores one register of its slot's row per pixel into a spill row, a PSEQ loads a spill row into a
// register of its slot's row, which the ALU reads in the same batch like the colour read.
constexpr uint32_t dw_spill(uint32_t reg, uint32_t row) { return 0x3152u | reg << 10 | row << 14; }
constexpr uint32_t pseq_reload(uint32_t row, uint32_t reg) { return 0x0124000cu | row << 6 | reg; }
constexpr uint32_t kSpillRows = 64;

// the pending users of v are ALU instructions, the next one at *next
bool spillable_users(const Value* v, uint32_t* next) {
    *next = ~0u;
    for (uint32_t u = 0; u < v->num_users; u++) {
        const Instr* user = v->users[u];
        if (user->scheduled) continue;
        if (user->type != InstrType::kAlu) return false;
        *next = min2(*next, user->order);
    }
    return *next != ~0u;
}

// all sources resident, v counts as one
bool ready_with(const Instr* instr, const Value* v) {
    for (uint32_t t = 0; t < instr->alu.num_terms; t++) {
        const Src* x[2] = {&instr->alu.term[t].a, &instr->alu.term[t].b};
        for (uint32_t i = 0; i < 2; i++)
            if ((x[i]->kind == SrcKind::kValue || x[i]->kind == SrcKind::kQuad) && x[i]->value != v && x[i]->value->reg < 0)
                return false;
    }
    return true;
}

// all sources resident or in the spill buffer, to come back
bool ready_reloaded(const Instr* instr) {
    for (uint32_t t = 0; t < instr->alu.num_terms; t++) {
        const Src* x[2] = {&instr->alu.term[t].a, &instr->alu.term[t].b};
        for (uint32_t i = 0; i < 2; i++) {
            const Value* v = x[i]->value;
            if ((x[i]->kind == SrcKind::kValue || x[i]->kind == SrcKind::kQuad) && v->reg < 0 &&
                !(v->spilled && !v->spill_pending))
                return false;
        }
    }
    return true;
}

// a ready user near the front of the program runs soon: its operands stay
constexpr uint32_t kSpillNear = 32, kLateLanes = 8;

bool user_imminent(Sched* s, const Instr* user) {
    uint32_t front = ~0u;
    if (!ready_with(user, nullptr) || !in_window(s, user)) return false;
    for (const Instr* instr = s->ctx->instrs.first; instr; instr = instr->next) {
        if (!instr->scheduled) {
            front = instr->order;
            break;
        }
    }
    return user->order <= front + kSpillNear;
}

// stores the register whose values are needed last, in a slot with a free DW
bool spill_register(Sched* s, HwExec* exec) {
    int best = -1;
    uint32_t best_next = 0, best_row_free = 0;

    if (s->spill_rows >= kSpillRows) return false;
    // a store needs a batch after it in its chunk (stored data is lost at the switch otherwise, fs-long)
    if (!s->last_chunk && s->num_exec + 2 * s->rows > s->chunk_exec + kChunkExec) return false;
    for (uint32_t reg = 0; reg < s->num_regs; reg++) {
        Value* vals[2] = {s->owner[reg][0], s->owner[reg][1]};
        uint32_t next = ~0u;
        bool ok = vals[0] || vals[1];

        // nor in a slot running an SFU op: the stored data is wrong (fs-long)
        if (exec[reg / kRowRegs].dw || exec[reg / kRowRegs].mfu[0].sfu_op || store_reserved(s, reg) ||
            int(reg) == s->zfetch_reg)
            continue;
        for (uint32_t h = 0; h < 2 && ok; h++) {
            Value* v = vals[h];
            uint32_t n = ~0u;
            if (!v || (h && v == vals[0])) continue;
            ok = v->uses && !v->store_lane && !v->tex_coord && !v->cond && !v->spill_pending &&
                 v->written_batch < s->batch && spillable_users(v, &n);
            // planned: only values whose next use is past the window, on a stall any value of the emptiest
            // row (lookups need whole rows)
            if (s->ctx->plan && !s->relax) ok &= n > s->window_end;
            for (uint32_t u = 0; ok && !s->ctx->plan && u < v->num_users; u++)
                ok = v->users[u]->scheduled || !user_imminent(s, v->users[u]);
            next = min2(next, n);
        }
        uint32_t row_free = 0;
        if (s->ctx->plan && s->relax)
            for (uint32_t r = reg & ~3u; r < (reg & ~3u) + kRowRegs; r++) row_free += reg_free(s, r, -1);
        if (ok && next != ~0u &&
            (best < 0 || row_free > best_row_free || (row_free == best_row_free && next > best_next))) {
            best = int(reg);
            best_next = next;
            best_row_free = row_free;
        }
    }
    if (best < 0) return false;

    uint32_t row = s->spill_rows++;
    s->last_store_batch = int(s->batch);
    exec[best / kRowRegs].dw = dw_spill(uint32_t(best) % kRowRegs, row);
    for (uint32_t h = 0; h < 2; h++) {
        Value* v = s->owner[best][h];
        if (!v || v->spill_pending) continue;
        v->spilled = true;
        v->spill_pending = true;
        v->spill_row = row;
        s->spilled.push(v);
    }
    return true;
}

// registers stored last batch are free now
void free_spilled(Sched* s) {
    for (Value* v : s->spilled) {
        if (v->spill_pending) {
            v->spill_pending = false;
            release(s, v);
        }
    }
}

// next program position a spilled value is read at, ~0u: not wanted yet
uint32_t reload_order(Sched* s, const Value* v) {
    uint32_t next = ~0u;
    if (!v->spilled || v->spill_pending || !v->uses) return next;
    for (uint32_t u = 0; u < v->num_users; u++) {
        const Instr* user = v->users[u];
        if (user->scheduled || user->type != InstrType::kAlu) continue;
        // planned: back once the use is in the near half of the window
        if (s->ctx->plan ? user->order <= s->front + s->ctx->window / 2 : in_window(s, user) && ready_reloaded(user))
            next = min2(next, user->order);
    }
    return next;
}

// spilled values ALU instructions wait for come back, the nearest use first, while more than the spill
// headroom of registers stays free (all on a stall)
void reload_spilled(Sched* s, HwExec* exec) {
    // one more register for the consumer's result: a reload filling the last one only gets stored again
    uint32_t headroom = (s->relax || s->ctx->plan ? 0 : s->ctx->spill_free) + 1;

    // not in the first batch of a later chunk: it reads another pixel's spill (piglit fs-nan-builtin-max;
    // cgc reloads from its second batch)
    if (s->chunk_exec && s->num_exec < s->chunk_exec + s->rows) return;

    while (free_regs(s) > headroom) {
        Value* v = nullptr;
        uint32_t best = ~0u;
        for (Value* it : s->spilled) {
            uint32_t next = reload_order(s, it);
            if (next < best) {
                best = next;
                v = it;
            }
        }
        if (!v) return;

        int reg = -1;
        for (uint32_t r = 0; r < s->num_regs && reg < 0; r++) {
            // late ALU writes and reads of the last batch could still touch it (uniform-initializer fs-mat3-array)
            if (!exec[r / kRowRegs].pseq && reg_free(s, r, -1) && !(s->alu_written_prev & (1u << r)) &&
                !(s->alu_read_prev & (1u << r)))
                reg = int(r);
        }
        if (reg < 0) return;

        uint32_t slot = uint32_t(reg) / kRowRegs;
        exec[slot].pseq = pseq_reload(v->spill_row, uint32_t(reg) % kRowRegs);
        uint32_t row = v->spill_row;
        for (Value* w : s->spilled) {
            if (w->spilled && !w->spill_pending && w->spill_row == row && w->uses) {
                w->spilled = false;
                w->reloaded = true;
                place(s, w, uint32_t(reg), w->half);
                written(s, w, false, 0, slot);
            }
        }
    }
}

// PSEQ stage: the destination pixel read into a free register pair. It runs first in the batch, the ALU
// of any slot reads it in the same batch.
void schedule_pseq(Sched* s, HwExec* exec) {
    for (uint32_t c = 0; c < s->ctx->nr_stores; c++) {
        Instr* load = c < kMaxRts ? s->ctx->fbload[c] : nullptr;

        if (!load || load->scheduled || !s->last_chunk || !values_wanted(load->fbload.dst, 4)) continue;

        for (uint32_t slot = 0; slot < s->rows && !load->scheduled; slot++) {
            if (exec[slot].pseq) continue;
            for (uint32_t pair = slot * kRowRegs; pair < (slot + 1) * kRowRegs; pair += 2) {
                if (!reg_free(s, pair, -1) || !reg_free(s, pair + 1, -1)) continue;

                load->scheduled = true;
                for (uint32_t l = 0; l < 4; l++) {
                    Value* v = load->fbload.dst[l];
                    if (!v->uses) continue;
                    place(s, v, pair + l / 2, int(l & 1));
                    written(s, v, false, 0, slot);
                }
                exec[slot].pseq = pseq_load(color_rt(c)) | ((pair & 2) ? kPseqLoadR2R3 : 0);
                break;
            }
        }
    }
    reload_spilled(s, exec);
}

bool tex_coords_ok(Sched* s, Instr* tex, uint32_t slot, uint32_t* pair) {
    Value *c0 = tex->tex.coord[0], *c1 = tex->tex.coord[1];
    uint32_t base = slot * kRowRegs;

    if (c0->reg < 0 || c1->reg < 0 || c0->half >= 0 || c1->half >= 0) return false;
    if (uint32_t(c0->reg) < base || uint32_t(c0->reg) >= base + kRowRegs) return false;
    if ((c0->reg & 1) || c1->reg != c0->reg + 1) return false;
    // written before this batch or interpolated in this slot
    if (c0->written_by_alu && c0->written_batch == s->batch) return false;
    if (c1->written_by_alu && c1->written_batch == s->batch) return false;

    if (tex->tex.bias) {
        Value* b = tex->tex.bias;
        uint32_t want = base + ((c0->reg & 2) ? 1 : 3);
        if (b->reg != int(want) || b->half >= 0 || (b->written_by_alu && b->written_batch == s->batch)) return false;
    }

    *pair = uint32_t(c0->reg);
    return true;
}

void schedule_tex(Sched* s, HwExec* exec) {
    Ctx* ctx = s->ctx;

    for (uint32_t slot = 0; slot < s->rows; slot++) {
        if (ctx->conservative && texel_live(ctx)) return;
        // taken by a cube lookup
        if (exec[slot].tex) continue;
        for (Instr* instr = ctx->instrs.first; instr; instr = instr->next) {
            uint32_t pair, dst;
            bool dies;

            if (past_window(s, instr)) break;
            if (instr->type != InstrType::kTex || instr->scheduled || instr->tex.rcp_reg || !in_window(s, instr)) continue;
            if (!tex_coords_ok(s, instr, slot, &pair)) continue;

            // the result replaces dying coordinates, else it needs the other pair, which may only hold a dying bias
            dies = instr->tex.coord[0]->uses == 1 && instr->tex.coord[1]->uses == 1;
            if (dies) {
                dst = pair;
            } else {
                Value* b = instr->tex.bias;
                dst = pair ^ 2;
                for (uint32_t r = dst; r < dst + 2; r++) {
                    for (uint32_t h = 0; h < 2; h++) {
                        Value* o = s->owner[r][h];
                        if (o && !(o == b && b->uses == 1)) dies = true;
                    }
                }
                if (dies) continue;
            }

            instr->scheduled = true;
            s->resv_valid = false;
            use_value(s, instr->tex.coord[0]);
            use_value(s, instr->tex.coord[1]);
            if (instr->tex.bias) use_value(s, instr->tex.bias);

            for (uint32_t i = 0; i < 4; i++) {
                place(s, instr->tex.dst[i], dst + i / 2, int(i & 1));
                written(s, instr->tex.dst[i], false, 0, slot);
            }

            exec[slot].tex = instr->tex.sampler | ((pair & 2) ? 1u << 4 : 0) | ((dst & 2) ? 1u << 5 : 0) | 1u << 10 |
                             (instr->tex.bias ? 1u << 12 : 0);
            break;
        }
    }
}

// The quad exchange holds only within the EXEC of the write, other pixel quads pass the ALU in between:
// read two packets later in the same slot.
bool quad_readable(Sched* s, const Value* v, uint32_t p) {
    return v->def->scheduled && v->written_batch == s->batch && v->written_slot == s->slot && v->written_packet + 2 <= p;
}

// a quad value of this slot waits for its reader
bool quad_pending(Sched* s) {
    Value* v = s->quad_live;
    return v && v->uses && v->written_batch == s->batch && v->written_slot == s->slot;
}

bool reads_quad(const Instr* instr) {
    for (uint32_t t = 0; t < instr->alu.num_terms; t++)
        if (instr->alu.term[t].a.kind == SrcKind::kQuad || instr->alu.term[t].b.kind == SrcKind::kQuad) return true;
    return false;
}

// value exactly representable as fx10 (1/256 steps in [-2, 2))
bool exact_fx10(float f) {
    float k = f * 256.0f;
    return k == gpu::fmath::floor(k) && k >= -512.0f && k < 512.0f;
}

bool const_reg_usable(const Sched* s, uint32_t i) { return !s->ctx->uses_quad || i % 8; }

VConst* vconst(Sched* s, uint32_t i) { return &s->ctx->vconsts[i]; }

uint32_t num_vconsts(const Sched* s) { return uint32_t(s->ctx->vconsts.size()); }

// virtual constant register (half) of an immediate, allocated on first use; exact fx10 values share
// registers two by two like NVIDIA's programs
void imm_const(Sched* s, float f, uint32_t* reg, int* half) {
    bool fx10 = exact_fx10(f);

    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t i = 0; i < num_vconsts(s); i++) {
            VConst* v = vconst(s, i);
            if (!fx10) {
                if (pass == 0 && v->h[0].type == ConstType::kImmediate && !v->h[0].fx10 && v->h[0].value == f) {
                    *reg = i;
                    *half = -1;
                    return;
                }
                continue;
            }
            if (!v->h[0].fx10) continue;
            for (uint32_t h = 0; h < 2; h++) {
                bool same = v->h[h].type == ConstType::kImmediate && v->h[h].value == f;
                if ((pass == 0 && same) || (pass == 1 && v->h[h].type == ConstType::kUnused)) {
                    v->h[h].type = ConstType::kImmediate;
                    v->h[h].fx10 = true;
                    v->h[h].value = f;
                    *reg = i;
                    *half = int(h);
                    return;
                }
            }
        }
    }

    VConst c{};
    c.h[0].type = ConstType::kImmediate;
    c.h[0].value = f;
    c.h[0].fx10 = fx10;
    s->ctx->vconsts.push(c);
    *reg = num_vconsts(s) - 1;
    *half = fx10 ? 0 : -1;
}

// hardware register of a virtual constant in this chunk, mapped on first use
int phys_const(Sched* s, uint32_t v, bool alloc) {
    int* map = s->cmap[s->chunk];
    for (uint32_t i = 0; i < kNumConsts; i++)
        if (map[i] == int(v)) return int(i);
    for (uint32_t i = 0; alloc && i < kNumConsts; i++) {
        if (map[i] < 0 && const_reg_usable(s, i)) {
            map[i] = int(v);
            return int(i);
        }
    }
    return -1;
}

// the instruction's constants find registers in this chunk (immediates counted as constants, ALU3 may take them)
bool consts_fit(Sched* s, const Instr* instr) {
    uint32_t need = 0, free = 0, seen[2 * kMaxTerms], n = 0;

    for (uint32_t i = 0; i < kNumConsts; i++) free += s->cmap[s->chunk][i] < 0 && const_reg_usable(s, i);
    for (uint32_t t = 0; t < instr->alu.num_terms; t++) {
        const Src* x[2] = {&instr->alu.term[t].a, &instr->alu.term[t].b};
        for (uint32_t i = 0; i < 2; i++) {
            bool dup = false;
            if (x[i]->kind == SrcKind::kImm) {
                need++;
                continue;
            }
            if (x[i]->kind != SrcKind::kConst || phys_const(s, x[i]->const_reg, false) >= 0) continue;
            for (uint32_t j = 0; j < n; j++) dup |= seen[j] == x[i]->const_reg;
            if (!dup) {
                seen[n++] = x[i]->const_reg;
                need++;
            }
        }
    }
    return need <= free;
}

int packet_imm(const HwPacket* pk, float f) {
    for (uint32_t i = 0; i < pk->num_imm; i++)
        if (pk->imm[i] == f) return int(i);
    return -1;
}

// ALU3 takes up to three immediates when the packet leaves it free, others go to constant registers
bool place_imms(Sched* s, HwPacket* pk, const Instr* instr, uint32_t used, uint32_t need) {
    for (uint32_t t = 0; t < instr->alu.num_terms; t++) {
        const Src* srcs[2] = {&instr->alu.term[t].a, &instr->alu.term[t].b};
        for (uint32_t i = 0; i < 2; i++) {
            uint32_t reg;
            int half;
            if (srcs[i]->kind != SrcKind::kImm || packet_imm(pk, srcs[i]->imm) >= 0) continue;
            if (used + need <= 3 && pk->num_imm < kPacketImms) {
                pk->imm[pk->num_imm++] = srcs[i]->imm;
                continue;
            }
            imm_const(s, srcs[i]->imm, &reg, &half);
        }
    }
    return true;
}

bool src_ready(Sched* s, const Src* src, uint32_t p) {
    if (src->kind == SrcKind::kQuad) return quad_readable(s, src->value, p);
    if (src->kind != SrcKind::kValue) return true;
    return alu_readable(s, src->value, p) || alu_forwardable(s, src->value, p);
}

HwOperand encode_src(Sched* s, const HwPacket* pk, const Src* src, uint32_t p) {
    HwOperand op{};
    op.neg = src->neg, op.abs = src->abs, op.x2 = src->x2;

    switch (src->kind) {
    case SrcKind::kValue: {
        Value* v = src->value;
        if (alu_readable(s, v, p)) {
            op.reg = v->reg >= int(kMaxRegs) ? kRegCr + uint32_t(v->reg) - kMaxRegs : uint32_t(v->reg);
            if (v->reg < int(kMaxRegs)) s->alu_read |= 1u << v->reg;
            // booleans are never negative, NVIDIA reads -crN without abs
            if (v->cond) op.abs = false;
            op.x10 = v->half >= 0;
            op.high = v->half == 1;
        } else {
            op.reg = reg_alu_result(uint32_t(v->fwd_slot));
            // an fx10 half result forwards as that half (cgc: alu0.h after a .*h write); booleans of the
            // condition registers as fp20
            op.x10 = v->half >= 0 && !v->cond;
            op.high = v->half == 1 && !v->cond;
        }
        break;
    }
    case SrcKind::kConst:
        op.reg = reg_uniform(uint32_t(phys_const(s, src->const_reg, true)));
        op.x10 = src->const_fx10;
        op.high = src->const_half;
        break;
    case SrcKind::kZero:
    case SrcKind::kNone:
        op.reg = kRegLowp;
        op.x10 = true;
        break;
    case SrcKind::kOne:
        op.reg = kRegLowp;
        op.x10 = true;
        op.high = true;
        break;
    case SrcKind::kPosX:
        op.reg = kRegPosX;
        break;
    case SrcKind::kPosY:
        op.reg = kRegPosY;
        break;
    case SrcKind::kFace:
        op.reg = kRegFace;
        break;
    case SrcKind::kQuad:
        op.reg = reg_quad(src->const_reg);
        break;
    case SrcKind::kImm: {
        int i = packet_imm(pk, src->imm);
        uint32_t reg;
        int half;
        if (i >= 0) {
            op.reg = reg_imm(uint32_t(i));
        } else {
            imm_const(s, src->imm, &reg, &half);
            op.reg = reg_uniform(uint32_t(phys_const(s, reg, true)));
            op.x10 = half >= 0;
            op.high = half == 1;
        }
        break;
    }
    }
    return op;
}

bool is_plain_one(const Src* src) { return src->kind == SrcKind::kOne && !src->neg && !src->abs && !src->x2; }

// the same register operand, modifiers aside
bool same_operand(const Src* x, const Src* y) {
    if (x->kind != y->kind) return false;
    switch (x->kind) {
    case SrcKind::kValue:
        return x->value == y->value && !x->value->cond;
    case SrcKind::kConst:
        return x->const_reg == y->const_reg && x->const_half == y->const_half && x->const_fx10 == y->const_fx10;
    default:
        return false;
    }
}

// The second product of a slot, rC * rD: rD reads the register of rB or rC (grate docs, cgc
// "MAD r0, r10.l, u3, r4.l, rB"), it has no negate or x2 of its own. 1 plain rC, 2 rD = rB, 3 rD = rC,
// 0 another slot. Sums of 3 or 4 terms: slot 0 also takes a last term with a plain 1.0 factor as its rC
// operand, slots 1 and 2 accumulate into it (NVIDIA).
uint32_t second_product(const Term* t0, const Term* t) {
    if (is_plain_one(&t->b)) return 1;
    if (t->b.x2 || t->a.x2) return 0;
    if (same_operand(&t->b, &t0->b)) return 2;
    if (same_operand(&t->b, &t->a)) return 3;
    return 0;
}

bool alu_folds_last_term(const Instr* instr) {
    return instr->alu.num_terms >= 2 && second_product(&instr->alu.term[0], &instr->alu.term[instr->alu.num_terms - 1]);
}

// number of ALU slots an instruction needs
uint32_t alu_slots(const Instr* instr) {
    if (instr->alu.num_terms <= 1) return 1;
    return instr->alu.num_terms - alu_folds_last_term(instr);
}

void encode_slot_terms(Sched* s, const HwPacket* pk, HwAlu* hw, const Term* t0, const Term* t1, uint32_t p) {
    hw->a = encode_src(s, pk, &t0->a, p);
    hw->b = encode_src(s, pk, &t0->b, p);
    if (t1) {
        uint32_t d = second_product(t0, t1);
        hw->c = encode_src(s, pk, &t1->a, p);
        hw->d_enable = d >= 2;
        if (hw->d_enable) {
            const HwOperand* r = d == 2 ? &hw->b : &hw->c;
            hw->d_from_c = d == 3;
            hw->d_x10 = r->x10;
            hw->d_high = r->high;
            hw->d_abs = t1->b.abs;
            // rD has no negate: the product's sign goes to rC
            if (t1->b.neg) hw->c.neg = !hw->c.neg;
        }
    } else {
        Src zero = src_special(SrcKind::kZero);
        hw->c = encode_src(s, pk, &zero, p);
    }
}

// every remaining user of v is a lane MOV of the store
bool only_feeds_store(Sched* s, const Value* v, uint32_t store) {
    for (const Instr* instr = s->ctx->instrs.first; instr; instr = instr->next) {
        if (instr->scheduled || instr->type == InstrType::kStore) continue;
        for (uint32_t t = 0; instr->type == InstrType::kAlu && t < instr->alu.num_terms; t++) {
            const Src *a = &instr->alu.term[t].a, *b = &instr->alu.term[t].b;
            bool uses = (a->kind == SrcKind::kValue && a->value == v) || (b->kind == SrcKind::kValue && b->value == v);
            if (uses && (!instr->alu.dst || !instr->alu.dst->store_lane || instr->alu.dst->store != store)) return false;
        }
        if (instr->type == InstrType::kTex && tex_reads(instr, v)) return false;
        if (instr->type == InstrType::kSfu && instr->sfu.src == v) return false;
    }
    return true;
}

// lanes may be written over inputs of the store that die before (reads happen at issue, writes land two
// packets later), like NVIDIA's programs
bool pair_feeds_store(Sched* s, uint32_t pair, uint32_t store) {
    if (store_reserved(s, pair)) return false;
    for (uint32_t r = pair; r < pair + 2; r++) {
        for (uint32_t h = 0; h < 2; h++) {
            Value* o = s->owner[r][h];
            if (o && (o->store_lane || !only_feeds_store(s, o, store))) return false;
        }
    }
    return true;
}

// the lane's register must be dead, its old value may still be read in this packet
bool lane_target_free(Sched* s, const Value* v) {
    const Instr* store = s->ctx->store[v->store];
    for (uint32_t l = 0; l < 4; l++) {
        uint32_t reg = uint32_t(s->store_reg[v->store]) + l / 2;
        Value* o = s->owner[reg][l & 1];
        if (store->store.lane[l] == v && o && o != v) return false;
    }
    return true;
}

bool alloc_dst(Sched* s, Value* v) {
    if (v->store_lane) {
        int* pair = &s->store_reg[v->store];

        // one row per store, the DW of the batch sees all its ALU writes; free pairs first, else pairs
        // holding only inputs of this store
        for (int pass = 0; pass < 2 && *pair < 0; pass++) {
            for (int row = int(s->rows) - 1; *pair < 0 && row >= 0; row--) {
                uint32_t base = uint32_t(row) * kRowRegs;
                if (store_row_used(s, uint32_t(row)) || (s->zfetch_reg >= 0 && row == s->zfetch_reg / int(kRowRegs)))
                    continue;
                for (uint32_t p = base; p < base + kRowRegs; p += 2) {
                    // the depth store writes r3 of the row (r0/r1 stores nothing)
                    if (v->store == s->ctx->nr_cbufs && !(p & 2)) continue;
                    if (pass ? pair_feeds_store(s, p, v->store) : reg_free(s, p, -1) && reg_free(s, p + 1, -1)) {
                        *pair = int(p);
                        break;
                    }
                }
            }
        }
        return *pair >= 0 && lane_target_free(s, v);
    }

    if (v->cond) {
        // NVIDIA cgc allocates from cr4: cr0..cr3 (64, 65) are left alone
        for (uint32_t k = kFirstCr; k < 2 * kNumCr; k++) {
            if (!s->owner[kMaxRegs + k / 2][k & 1]) {
                place(s, v, kMaxRegs + k / 2, int(k & 1));
                return true;
            }
        }
    }

    int r = alloc_reg(s, v, 0, s->num_regs);
    if (r < 0) return false;
    place(s, v, uint32_t(r) / 2, v->prec == kFp20 ? -1 : r % 2);
    return true;
}

void place_store_lane(Sched* s, Value* v) {
    Instr* store = s->ctx->store[v->store];
    for (uint32_t l = 0; l < 4; l++)
        if (store->store.lane[l] == v) place(s, v, uint32_t(s->store_reg[v->store]) + l / 2, int(l & 1));
}

bool store_lanes_scheduled(const Instr* store) {
    for (uint32_t l = 0; l < 4; l++)
        if (!store->store.lane[l]->def->scheduled) return false;
    return true;
}

// kills wait for the colour lanes, the stores run in their batch or later
bool kill_ready(Sched* s) {
    // NVIDIA cgc kills as soon as the condition is known (world lightall: kills at EXEC 4 and 9, stores at
    // 40): under pressure do the same
    if (s->ctx->early_kill) return true;
    for (uint32_t c = 0; c < s->ctx->nr_stores; c++)
        if (s->ctx->store[c] && !store_lanes_scheduled(s->ctx->store[c])) return false;
    return true;
}

struct SavedSrc {
    Value* value;
    int reg, half;
};

uint32_t consume_srcs(Sched* s, Instr* instr, SavedSrc* saved) {
    uint32_t n = 0;
    for (uint32_t t = 0; t < instr->alu.num_terms; t++) {
        const Src* srcs[2] = {&instr->alu.term[t].a, &instr->alu.term[t].b};
        for (uint32_t i = 0; i < 2; i++) {
            Value* v = srcs[i]->kind == SrcKind::kValue || srcs[i]->kind == SrcKind::kQuad ? srcs[i]->value : nullptr;
            if (!v) continue;
            saved[n].value = v;
            saved[n].reg = v->reg;
            saved[n].half = v->half;
            n++;
            use_value(s, v);
        }
    }
    return n;
}

void restore_srcs(Sched* s, SavedSrc* saved, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        Value* v = saved[i].value;
        v->uses++;
        if (v->reg < 0 && saved[i].reg >= 0) place(s, v, uint32_t(saved[i].reg), saved[i].half);
    }
}

// registers with both halves free
uint32_t free_regs(Sched* s) {
    uint32_t n = 0;
    for (uint32_t r = 0; r < s->num_regs; r++) n += reg_free(s, r, -1);
    return n;
}

// register values whose last use the instruction is
uint32_t alu_frees(const Instr* instr) {
    uint32_t n = 0;
    for (uint32_t t = 0; t < instr->alu.num_terms; t++) {
        const Src* src[2] = {&instr->alu.term[t].a, &instr->alu.term[t].b};
        for (uint32_t i = 0; i < 2; i++)
            if (src[i]->kind == SrcKind::kValue && src[i]->value->uses == 1 && src[i]->value->reg >= 0) n++;
    }
    return n;
}

bool alu_instr_ready(Sched* s, Instr* instr, uint32_t p) {
    for (uint32_t t = 0; t < instr->alu.num_terms; t++)
        if (!src_ready(s, &instr->alu.term[t].a, p) || !src_ready(s, &instr->alu.term[t].b, p)) return false;
    return true;
}

uint32_t instr_value_srcs(const Instr* instr, Value** srcs);

// unscheduled instructions in the source trees of the other lanes of v's store, counted up to limit
uint32_t lanes_pending(Sched* s, const Value* v, uint32_t limit) {
    const Instr* store = s->ctx->store[v->store];
    Vec<Instr*> stack, seen;
    uint32_t n = 0;

    for (uint32_t l = 0; l < 4; l++) {
        Value* lane = store->store.lane[l];
        if (lane && lane != v && lane->def && !lane->def->scheduled) stack.push(lane->def);
    }
    while (n < limit && stack.size()) {
        Instr* instr = stack.back();
        stack.pop();
        bool dup = false;
        for (Instr* it : seen) dup |= it == instr;
        if (dup || instr->scheduled) continue;
        seen.push(instr);
        n++;
        Value* srcs[2 * kMaxTerms + 4];
        uint32_t ns = instr_value_srcs(instr, srcs);
        for (uint32_t i = 0; i < ns; i++)
            if (srcs[i]->def && !srcs[i]->def->scheduled) stack.push(srcs[i]->def);
    }
    return n;
}

// fills one packet, returns the number of ALU slots used
uint32_t schedule_alu_packet(Sched* s, HwPacket* pk, uint32_t p, uint32_t packet_slot, uint32_t local) {
    Ctx* ctx = s->ctx;
    Vec<Instr*> tried;
    uint32_t used = 0;

    // short of registers: free them before making new values
    bool tight = free_regs(s) <= 2;

    // lookup coordinates waiting for their TEX: a batch issues one lookup per slot, computing more ahead
    // only fills registers
    uint32_t pending_coords = 0;
    for (uint32_t r = 0; r < s->num_regs; r++) {
        const Value* v = s->owner[r][0];
        pending_coords += v && v->tex_coord && v->uses;
    }

    while (used < 4) {
        Instr* best = nullptr;
        int free = -1;

        for (Instr* instr = ctx->instrs.first; instr; instr = instr->next) {
            uint32_t need;
            bool skip = false;

            if (past_window(s, instr)) break;
            if (instr->type != InstrType::kAlu || instr->scheduled || !in_window(s, instr)) continue;
            if (instr->alu.kill && !kill_ready(s)) continue;
            // one quad exchange value at a time, its read in the same slot
            if (instr->alu.quad_write && ((s->quad_live && s->quad_live->uses) || local != 0)) continue;
            for (Instr* t : tried) skip |= t == instr;
            if (skip) continue;

            need = alu_slots(instr);
            if ((need > 1 && used) || used + need > (pk->num_imm ? 3u : 4u)) continue;
            if (instr->alu.dst && instr->alu.dst->tex_coord && !s->relax && pending_coords >= 2 * s->rows) continue;
            // the colour store pair is taken by its first lane: lanes wait while the others still have long
            // source trees
            if (ctx->late_lanes && instr->alu.dst && instr->alu.dst->store_lane && !s->relax &&
                s->store_reg[instr->alu.dst->store] < 0 && lanes_pending(s, instr->alu.dst, kLateLanes + 1) > kLateLanes)
                continue;
            // under pressure only freeing instructions take the last registers: the MFU and TEX feeding the
            // consumers need room too
            uint32_t reserve = ctx->alu_reserve ? ctx->alu_reserve : ctx->ipl_per_use && !ctx->plan ? kPressureAluReserve : 0;
            if (reserve && instr->alu.dst && !alu_frees(instr) && !s->relax) {
                if (free < 0) free = int(free_regs(s));
                if (uint32_t(free) <= reserve) continue;
            }
            if (!alu_instr_ready(s, instr, p) || !consts_fit(s, instr)) continue;
            // the quad value is lost after this slot
            if (reads_quad(instr)) {
                best = instr;
                break;
            }
            if (!best || (tight && alu_frees(instr) != alu_frees(best) ? alu_frees(instr) > alu_frees(best)
                                                                       : prio_over(ctx, instr, best)))
                best = instr;
        }

        if (!best) break;

        Value* dst = best->alu.dst;
        uint32_t need = alu_slots(best);
        HwAlu* hw = &pk->slot[used];
        SavedSrc saved[2 * kMaxTerms];
        uint32_t num_saved;

        uint32_t saved_imm = pk->num_imm;
        if (!place_imms(s, pk, best, used, need)) return used;

        // sources are encoded against the state before this instruction
        hw->used = true;
        hw->op = best->alu.op;
        hw->cc = best->alu.cc;
        hw->sat = best->alu.sat;
        hw->scale = best->alu.scale;
        if (need == 1) {
            encode_slot_terms(s, pk, hw, &best->alu.term[0], best->alu.num_terms > 1 ? &best->alu.term[1] : nullptr, p);
        } else {
            bool fold = alu_folds_last_term(best);
            for (uint32_t i = 0; i < need; i++) {
                HwAlu* h = &pk->slot[i];
                h->used = true;
                h->op = kMad;
                encode_slot_terms(s, pk, h, &best->alu.term[i], i == 0 && fold ? &best->alu.term[best->alu.num_terms - 1] : nullptr, p);
                // slot 1 and 2 add into slot 0, slot 0 receives slot 3
                h->acc_other = i == 1 || i == 2;
                h->acc_this = i == 0 && need == 4;
                if (i) {
                    h->dst = kRegLowp;
                    h->mask = 0;
                }
            }
        }

        num_saved = consume_srcs(s, best, saved);

        if (best->alu.kill) {
            hw->dst = kRegKill;
            hw->mask = 3;
        } else if (best->alu.quad_write) {
            hw->dst = kRegQuadWrite;
            hw->mask = 3;
            written(s, dst, true, p, packet_slot);
            s->quad_live = dst;
        } else if (!alloc_dst(s, dst)) {
            restore_srcs(s, saved, num_saved);
            for (uint32_t i = 0; i < need; i++) hw[i] = HwAlu{};
            pk->num_imm = saved_imm;
            tried.push(best);
            continue;
        } else {
            if (dst->store_lane) place_store_lane(s, dst);
            hw->dst = dst->reg >= int(kMaxRegs) ? kRegCr + uint32_t(dst->reg) - kMaxRegs : uint32_t(dst->reg);
            hw->mask = dst->half < 0 ? 3 : 1u << dst->half;
            // condition registers as NVIDIA cgc: mask 0 low half, 3 high half; a boolean placed in a row
            // register when they ran out keeps the row register masks (uniform-initializer fs-float-array)
            if (dst->cond && dst->reg >= int(kMaxRegs)) hw->mask = dst->half ? 3 : 0;
            written(s, dst, true, p, packet_slot);
            dst->fwd_batch = int(s->batch);
            dst->fwd_packet = int(p);
            dst->fwd_slot = int(used);
        }

        best->scheduled = true;
        used += need;
        if (dst && dst->tex_coord) pending_coords++;
    }
    return used;
}

// ALU instructions ready at packet p
uint32_t alu_ready_count(Sched* s, uint32_t p) {
    uint32_t n = 0;
    for (Instr* instr = s->ctx->instrs.first; instr; instr = instr->next) {
        if (past_window(s, instr)) break;
        if (instr->type == InstrType::kAlu && !instr->scheduled && in_window(s, instr) &&
            (!instr->alu.kill || kill_ready(s)) && alu_instr_ready(s, instr, p))
            n++;
    }
    return n;
}

void schedule_alu(Sched* s, HwExec* exec) {
    uint32_t p = 0;
    // the ALU instruction memory (64 packets) runs out before the EXECs: under pressure a slot opens
    // further packets only for two ops, unless the packets left cover the ALU instructions left
    uint32_t pack = s->ctx->pack;
    uint32_t budget = s->chunk_alu + kChunkAlu * (s->ctx->max_chunks - s->chunk);
    bool tight = s->ctx->in_order && (!pack || budget - min2(s->num_alu, budget) < s->alu_left / pack);
    // planned: an ALU idle on the window's latency looks one window further
    uint32_t window_end = s->window_end;
    if (s->ctx->plan && !alu_ready_count(s, 0)) s->window_end += s->ctx->window;

    for (uint32_t slot = 0; slot < s->rows; slot++) {
        s->slot = slot;
        for (uint32_t i = 0; i < kPacketsPerSlot; i++) {
            HwPacket* pk = &exec[slot].packet[exec[slot].num_packets];

            if (tight && i > 0 && !quad_pending(s) && alu_ready_count(s, p) < 2) break;
            if (!s->last_chunk && s->num_alu >= s->chunk_alu + kChunkAlu) break;

            // a NOP packet keeps the slot going until the quad read
            if (!schedule_alu_packet(s, pk, p, slot, i) && !quad_pending(s)) break;
            exec[slot].num_packets++;
            s->num_alu++;
            p++;
        }
        // an idle slot is a pipeline bubble, no forwarding across it
        if (!exec[slot].num_packets) p++;
    }
    s->window_end = window_end;
}

// Discarding shaders store depth and stencil from the program, in the batch of the kill. The stencil
// store is the one grate tests run on hardware, the depth store follows NVIDIA: a depth fetch into row
// register 3 and a DW to render target 0 in the same slot.
bool schedule_epilogue(Sched* s, HwExec* exec) {
    const Key* key = s->ctx->key;
    bool kills = s->ctx->kills.size();
    int stencil = -1, depth = -1;

    if (!kills || (!key->late_stencil && !key->late_depth)) return true;

    for (uint32_t slot = 0; slot < s->rows; slot++) {
        // the fetch takes the slot's next MFU instruction, after its setup
        bool r3_free = !(s->touched & (1u << (slot * kRowRegs + 3))) && exec[slot].num_mfu < array_size(exec[slot].mfu);
        for (uint32_t m = 0; m < exec[slot].num_mfu; m++) {
            const HwMfu* mfu = &exec[slot].mfu[m];
            r3_free &= !mfu->var[3].op && !mfu->var[3].zfetch && !(mfu->sfu_op && mfu->sfu_reg == 3);
        }
        if (exec[slot].dw || store_row_used(s, slot)) continue;
        if (key->late_depth && depth < 0 && r3_free)
            depth = int(slot);
        else if (key->late_stencil && stencil < 0)
            stencil = int(slot);
    }

    // no free slot: the stores follow in a later batch, after the kill as NVIDIA's separate kill batches
    if ((key->late_depth && depth < 0) || (key->late_stencil && stencil < 0)) return false;

    if (stencil >= 0) exec[stencil].dw = kDwStoreStencil;
    if (depth >= 0) {
        exec[depth].mfu[exec[depth].num_mfu++].var[3].zfetch = true;
        exec[depth].dw = kDwStoreDepth;
        s->ctx->prog->zfetch = true;
        s->ctx->prog->late_depth = true;
    }
    return true;
}

bool store_ready(Sched* s, const Instr* store) {
    if (store->scheduled || s->store_reg[store->store.cbuf] < 0) return false;
    for (uint32_t l = 0; l < 4; l++)
        if (!store->store.lane[l]->def->scheduled || store->store.lane[l]->reg < 0) return false;
    return true;
}

void schedule_dw(Sched* s, HwExec* exec) {
    Ctx* ctx = s->ctx;
    bool kills = ctx->kills.size();
    bool all = true;

    if (!s->last_chunk) return;
    for (Instr* instr = ctx->instrs.first; instr; instr = instr->next)
        if (instr->type == InstrType::kAlu && instr->alu.kill && !instr->scheduled) return;

    // with kills every store goes into the batch of the kill
    for (uint32_t c = 0; c < ctx->nr_stores; c++)
        if (ctx->store[c] && !ctx->store[c]->scheduled) all &= store_ready(s, ctx->store[c]);
    if (kills && !all) return;
    if (kills && !schedule_epilogue(s, exec)) return;

    for (uint32_t c = 0; c < ctx->nr_stores; c++) {
        Instr* store = ctx->store[c];
        if (!store || !store_ready(s, store)) continue;

        uint32_t slot = uint32_t(s->store_reg[c]) / kRowRegs;
        store->scheduled = true;
        if (c == ctx->nr_cbufs)
            exec[slot].dw = kDwStoreDepth;
        else
            exec[slot].dw = dw_store_color(color_rt(c), s->store_reg[c] & 2);

        // the DW consumes the lanes, the pair is free again for later stores
        for (uint32_t l = 0; l < 4; l++) {
            store->store.lane[l]->store_lane = false;
            use_value(s, store->store.lane[l]);
        }
        s->store_reg[c] = -1;
    }

    s->done = true;
    for (uint32_t c = 0; c < ctx->nr_stores; c++) s->done &= !ctx->store[c] || ctx->store[c]->scheduled;
}

// the rest of the program goes into the next chunk, from this batch; a store in the batch before gets an
// empty batch after it first
bool start_chunk(Sched* s) {
    if (s->last_chunk) return false;

    // below 4 rows pixels recirculate into other slots for the next chunk and reload other pixels' spills
    // (fs-op-mult-mat4-float with 1 or 2 rows, fs-sign-times-sign with 3; cgc's multi-chunk programs all
    // have 4 rows): nothing stays spilled across the switch
    if (s->rows < 4) {
        for (Value* v : s->spilled)
            if (v->spilled && v->uses) return error(*s->ctx, kPressureMsg);
    }
    if (s->last_store_batch >= 0 && s->batch == uint32_t(s->last_store_batch) + 1) {
        for (uint32_t i = 0; i < s->rows; i++) s->exec[s->num_exec + i] = HwExec{};
        s->num_exec += s->rows;
        s->batch++;
    }
    s->chunk++;
    s->chunk_start[s->chunk] = s->num_exec;
    s->last_chunk = s->chunk + 1 >= s->ctx->max_chunks;
    s->chunk_exec = s->num_exec;
    s->chunk_mfu = s->num_mfu;
    s->chunk_alu = s->num_alu;
    return true;
}

// a batch scheduled again keeps the hazards of the batch before it
void retry_hazards(Sched* s) {
    s->alu_written = s->alu_written_prev;
    s->alu_read = s->alu_read_prev;
}

bool schedule_batch(Sched* s) {
    HwExec* exec = &s->exec[s->num_exec];
    bool progress;

    // a chunk short of EXECs, MFU instructions or ALU packets for a batch
    if (s->num_exec + s->rows > s->chunk_exec + kChunkExec ||
        s->num_mfu + s->rows * array_size(exec->mfu) > s->chunk_mfu + kChunkMfu ||
        s->num_alu + s->rows > s->chunk_alu + kChunkAlu) {
        start_chunk(s);
        exec = &s->exec[s->num_exec];
    }

    if (s->num_exec + s->rows > s->chunk_exec + kChunkExec) return error(*s->ctx, kLengthMsg);

    for (uint32_t i = 0; i < s->rows; i++) exec[i] = HwExec{};

    for (Instr *instr = s->ctx->instrs.first, *next; instr; instr = next) {
        next = instr->next;
        if (instr->scheduled) {
            s->ctx->instrs.remove(instr);
            s->retired.push(instr);
        }
    }

    free_spilled(s);
    s->alu_written_prev = s->alu_written;
    s->alu_written = 0;
    s->alu_read_prev = s->alu_read;
    s->alu_read = 0;

    // lanes nothing reads (e.g. unused texel channels) free their halves
    for (uint32_t r = 0; r < s->num_regs; r++) {
        for (uint32_t h = 0; h < 2; h++) {
            Value* v = s->owner[r][h];
            if (v && !v->uses && !v->store_lane) release(s, v);
        }
    }

    // little work left: the batch of the stores may come next
    uint32_t left = 0;
    for (Instr* instr = s->ctx->instrs.first; instr; instr = instr->next)
        left += !instr->scheduled && instr->type == InstrType::kAlu;
    s->alu_left = left;

    // every ALU instruction takes a slot of a packet: when the packets left in the chunks allowed can't hold
    // them, the attempt is too long
    uint32_t packets = s->chunk_alu + kChunkAlu * (s->ctx->max_chunks - s->chunk);
    if (left > 4 * (packets - min2(s->num_alu, packets))) return error(*s->ctx, kLengthMsg);
    s->keep_r3 = s->zfetch_reg < 0 && s->ctx->key->late_depth && s->ctx->kills.size() && left <= 4 * s->rows;

    s->front = s->window_end = ~0u;
    for (Instr* instr = s->ctx->instrs.first; instr; instr = instr->next) {
        // kills waiting for the colour lanes don't hold the window back
        bool deferred = instr->type == InstrType::kAlu && instr->alu.kill && !kill_ready(s);
        if (!instr->scheduled && !(s->ctx->plan && deferred)) {
            s->front = instr->order;
            s->window_end = instr->order + s->ctx->window;
            break;
        }
    }

    s->touched = 0;
    for (uint32_t r = 0; r < s->num_regs; r++)
        if (s->owner[r][0] || s->owner[r][1] || store_reserved(s, r)) s->touched |= 1u << r;

    schedule_pseq(s, exec);
    schedule_mfu(s, exec);
    schedule_tex(s, exec);
    schedule_alu(s, exec);
    if (s->ctx->error) return false;
    schedule_dw(s, exec);

    progress = s->done;
    for (uint32_t slot = 0; slot < s->rows; slot++) {
        s->num_mfu += exec[slot].num_mfu;
        progress |= exec[slot].pseq || exec[slot].num_mfu || exec[slot].tex || exec[slot].num_packets || exec[slot].dw;
    }
    // a stalled batch stores a register instead of giving up
    if ((!progress && s->relax) || s->ctx->force_spill) progress |= spill_register(s, exec);
    for (uint32_t n = 0; n < s->rows && free_regs(s) + n < s->ctx->spill_free; n++) {
        if (!spill_register(s, exec)) break;
        progress = true;
    }

    s->num_exec += s->rows;
    s->batch++;

    if (s->num_mfu > s->chunk_mfu + kChunkMfu || s->num_alu > s->chunk_alu + kChunkAlu) return error(*s->ctx, kLengthMsg);

    // stalled before the last chunk (destination reads, stores): it starts here
    if (!progress && s->relax && !s->last_chunk) {
        s->num_exec -= s->rows;
        s->batch--;
        retry_hazards(s);
        start_chunk(s);
        s->relax = false;
        progress = schedule_batch(s);
        s->relax = true;
        return progress;
    }

    // nothing was scheduled: retry the batch without the heuristics
    if (!progress && !s->relax) {
        s->num_exec -= s->rows;
        s->batch--;
        retry_hazards(s);
        s->relax = true;
        progress = schedule_batch(s);
        s->relax = false;
        return progress;
    }

    if (progress) return true;
    // stalled on the chunk's constants: more chunks bring fresh ones
    for (Instr* instr = s->ctx->instrs.first; instr; instr = instr->next)
        if (instr->type == InstrType::kAlu && !instr->scheduled && in_window(s, instr) && !consts_fit(s, instr))
            return error(*s->ctx, kLengthMsg);
    return error(*s->ctx, kPressureMsg);
}

// Encoding
constexpr uint32_t kAluNopLo = 0x3e41f200, kAluNopHi = 0x000fe7e8;

uint64_t encode_operand(const HwOperand* op) {
    return uint64_t(op->x2) << 0 | uint64_t(op->neg) << 1 | uint64_t(op->abs) << 2 | uint64_t(op->x10) << 3 |
           uint64_t(op->high) << 5 | uint64_t(op->reg) << 6;
}

uint64_t encode_alu(const HwAlu* a) {
    if (!a->used) return uint64_t(kAluNopHi) << 32 | kAluNopLo;

    return uint64_t(a->d_x10) << 0 | uint64_t(a->d_abs) << 1 | uint64_t(a->d_enable) << 2 | uint64_t(a->d_high) << 4 |
           uint64_t(a->d_from_c) << 5 | encode_operand(&a->c) << 6 | encode_operand(&a->b) << 19 |
           encode_operand(&a->a) << 32 | uint64_t(a->mask & 3) << 45 | uint64_t(a->dst) << 47 | uint64_t(a->cc) << 54 |
           uint64_t(a->sat) << 56 | uint64_t(a->scale) << 57 | uint64_t(a->acc_this) << 60 |
           uint64_t(a->acc_other) << 61 | uint64_t(a->op) << 62;
}

uint64_t encode_mfu(const HwMfu* m) {
    uint64_t w = 0;

    for (uint32_t k = 0; k < 4; k++)
        w |= uint64_t(m->var[k].op << 1 | m->var[k].row << 3 | uint32_t(m->var[k].zfetch)) << (k * 7);

    if (m->setup) {
        w |= uint64_t(kMfuMulSrcSfu | kMfuMulSrcBar0 << 4 | kMfuMulDstBarycentric << 8) << 32;
        w |= uint64_t(kMfuMulSrcSfu | kMfuMulSrcBar1 << 4 | kMfuMulDstBarycentric << 8) << 43;
        w |= uint64_t(kSfuRcp) << 54 | uint64_t(4) << 58;
    } else if (m->tex_rcp) {
        // rcp r2 (r10 cube), mul0 r0 = r2 * r0, mul1 r1 = r2 * r1
        w |= uint64_t(2 | 0 << 4 | 4 << 8) << 32;
        w |= uint64_t(2 | 1 << 4 | 5 << 8) << 43;
        w |= uint64_t(kSfuRcp) << 54 | uint64_t(m->tex_rcp) << 58;
    } else {
        w |= uint64_t(m->sfu_op) << 54 | uint64_t(m->sfu_reg) << 58;
    }
    return w;
}

bool encode_program(Sched* s) {
    Program* prog = s->ctx->prog;
    uint32_t mfu = 0, alu = 0, num_mfu = 0, num_alu = 0, num_chunks = 0;

    for (uint32_t e = 0; e < s->num_exec; e++) num_mfu += s->exec[e].num_mfu, num_alu += s->exec[e].num_packets;
    for (uint32_t c = 0; c <= s->chunk; c++) num_chunks += s->chunk_start[c] < s->num_exec;
    prog->pseq.resize(s->num_exec);
    prog->mfu_sched.resize(s->num_exec);
    prog->tex.resize(s->num_exec);
    prog->alu_sched.resize(s->num_exec);
    prog->alu_complement.resize(s->num_exec);
    prog->dw.resize(s->num_exec);
    prog->mfu.resize(2 * num_mfu);
    prog->alu.resize(8 * num_alu);
    prog->consts.resize(num_chunks * kNumConsts * 2);
    if (prog->pseq.failed() || prog->mfu_sched.failed() || prog->tex.failed() || prog->alu_sched.failed() ||
        prog->alu_complement.failed() || prog->dw.failed() || prog->mfu.failed() || prog->alu.failed() ||
        prog->consts.failed())
        return error(*s->ctx, kMemoryMsg);

    for (uint32_t e = 0; e < s->num_exec; e++) {
        HwExec* exec = &s->exec[e];

        prog->pseq[e] = exec->pseq;
        prog->mfu_sched[e] = exec->num_mfu ? (mfu << 2 | exec->num_mfu) : 0;
        for (uint32_t i = 0; i < exec->num_mfu; i++, mfu++) {
            uint64_t w = encode_mfu(&exec->mfu[i]);
            prog->mfu[mfu * 2] = uint32_t(w >> 32);
            prog->mfu[mfu * 2 + 1] = uint32_t(w);
        }

        prog->tex[e] = exec->tex;

        prog->alu_sched[e] = exec->num_packets ? (alu << 2 | exec->num_packets) : 0;
        for (uint32_t i = 0; i < exec->num_packets; i++, alu++) {
            const HwPacket* pk = &exec->packet[i];
            for (uint32_t k = 0; k < 4; k++) {
                uint64_t w = encode_alu(&pk->slot[k]);
                // immediates 0..2 at bits 4, 24 and 44 of ALU3 (grate docs)
                if (k == 3 && pk->num_imm) {
                    w = 0;
                    for (uint32_t n = 0; n < pk->num_imm; n++) w |= uint64_t(fp20_from_float(pk->imm[n])) << (4 + 20 * n);
                    prog->alu[alu * 8 + 6] = uint32_t(w);
                    prog->alu[alu * 8 + 7] = uint32_t(w >> 32);
                    continue;
                }
                prog->alu[alu * 8 + k * 2] = uint32_t(w >> 32);
                prog->alu[alu * 8 + k * 2 + 1] = uint32_t(w);
            }
        }

        prog->alu_complement[e] = 0;
        prog->dw[e] = exec->dw;
    }

    prog->num_exec = s->num_exec;
    // a chunk switch with nothing after it leaves no chunk
    prog->num_chunks = 0;
    for (uint32_t c = 0; c <= s->chunk; c++) {
        if (s->chunk_start[c] >= s->num_exec) continue;
        prog->chunk_start[prog->num_chunks] = s->chunk_start[c];
        for (uint32_t i = 0; i < kNumConsts; i++) {
            int v = s->cmap[c][i];
            for (uint32_t h = 0; h < 2; h++)
                prog->consts[(prog->num_chunks * kNumConsts + i) * 2 + h] = v < 0 ? Const{} : vconst(s, uint32_t(v))->h[h];
        }
        prog->num_chunks++;
    }
    prog->num_mfu = mfu;
    prog->num_alu = alu;
    prog->alu_buffer_size = s->rows;
    // the EXEC of the last DW (NVIDIA cgc output with several stores)
    for (uint32_t e = 0; e < s->num_exec; e++)
        if (s->exec[e].dw) prog->pseq_to_dw_exec_nb = e + 1;
    return true;
}

uint32_t value_halves(const Value* v) { return v->cond ? 0 : v->prec == kFp20 ? 2 : 1; }

uint32_t instr_value_srcs(const Instr* instr, Value** srcs) {
    uint32_t n = 0;
    switch (instr->type) {
    case InstrType::kAlu:
        for (uint32_t t = 0; t < instr->alu.num_terms; t++) {
            const Src* x[2] = {&instr->alu.term[t].a, &instr->alu.term[t].b};
            for (uint32_t i = 0; i < 2; i++)
                if (x[i]->kind == SrcKind::kValue) srcs[n++] = x[i]->value;
        }
        break;
    case InstrType::kTex:
        for (uint32_t i = 0; i < tex_num_coords(instr); i++) srcs[n++] = instr->tex.coord[i];
        if (instr->tex.bias) srcs[n++] = instr->tex.bias;
        break;
    case InstrType::kSfu:
        srcs[n++] = instr->sfu.src;
        break;
    default:
        break;
    }
    return n;
}

// consumers of each value, pending TEX and SFU instructions
bool build_users(Sched* s) {
    Ctx* ctx = s->ctx;
    uint32_t* count = ctx->mem->array<uint32_t>(ctx->num_values);
    if (!count) return error(*ctx, kMemoryMsg);

    for (int fill = 0; fill < 2; fill++) {
        for (Instr* instr = ctx->instrs.first; instr; instr = instr->next) {
            Value* srcs[2 * kMaxTerms + 4];
            uint32_t n = instr_value_srcs(instr, srcs);
            for (uint32_t i = 0; i < n; i++) {
                Value* v = srcs[i];
                bool dup = false;
                for (uint32_t j = 0; j < i; j++) dup |= srcs[j] == v;
                if (dup) continue;
                if (fill)
                    v->users[v->num_users++] = instr;
                else
                    count[v->index]++;
            }
            if (!fill && instr->type == InstrType::kTex) s->texs.push(instr);
            if (!fill && instr->type == InstrType::kSfu) s->sfus.push(instr);
        }
        if (fill) break;
        // the values are reached through their consumers
        for (Instr* instr = ctx->instrs.first; instr; instr = instr->next) {
            Value* srcs[2 * kMaxTerms + 4];
            uint32_t n = instr_value_srcs(instr, srcs);
            for (uint32_t i = 0; i < n; i++) {
                Value* v = srcs[i];
                if (!v->users && count[v->index]) {
                    v->users = ctx->mem->array<Instr*>(count[v->index]);
                    if (!v->users) return error(*ctx, kMemoryMsg);
                    v->num_users = 0;
                }
            }
        }
    }
    if (s->texs.failed() || s->sfus.failed()) return error(*ctx, kMemoryMsg);
    return true;
}

} // namespace

// peak live register halves running the program in list order
uint32_t program_pressure(Ctx& ctx) {
    uint32_t* left = ctx.mem->array<uint32_t>(ctx.num_values);
    uint32_t live = 0, peak = 0;
    if (!left) return 0;

    for (Instr* instr = ctx.instrs.first; instr; instr = instr->next) {
        Value *srcs[2 * kMaxTerms + 4], *dsts[4];
        uint32_t ns = 0, nd = 0;

        switch (instr->type) {
        case InstrType::kIpl:
            for (uint32_t i = 0; i < 2; i++)
                if (instr->ipl.dst[i]) dsts[nd++] = instr->ipl.dst[i];
            break;
        case InstrType::kSfu:
            srcs[ns++] = instr->sfu.src;
            dsts[nd++] = instr->sfu.dst;
            break;
        case InstrType::kTex:
            for (uint32_t i = 0; i < tex_num_coords(instr); i++) srcs[ns++] = instr->tex.coord[i];
            if (instr->tex.bias) srcs[ns++] = instr->tex.bias;
            for (uint32_t i = 0; i < 4; i++) dsts[nd++] = instr->tex.dst[i];
            break;
        case InstrType::kFbLoad:
            for (uint32_t i = 0; i < 4; i++) dsts[nd++] = instr->fbload.dst[i];
            break;
        case InstrType::kZFetch:
            for (uint32_t i = 0; i < 2; i++) dsts[nd++] = instr->zfetch.dst[i];
            break;
        case InstrType::kAlu:
            for (uint32_t t = 0; t < instr->alu.num_terms; t++) {
                const Src* x[2] = {&instr->alu.term[t].a, &instr->alu.term[t].b};
                for (uint32_t i = 0; i < 2; i++)
                    if (x[i]->kind == SrcKind::kValue || x[i]->kind == SrcKind::kQuad) srcs[ns++] = x[i]->value;
            }
            if (instr->alu.dst) dsts[nd++] = instr->alu.dst;
            break;
        case InstrType::kStore:
            for (uint32_t l = 0; l < 4; l++) srcs[ns++] = instr->store.lane[l];
            break;
        }
        for (uint32_t i = 0; i < nd; i++) {
            left[dsts[i]->index] = dsts[i]->uses;
            if (dsts[i]->uses) live += value_halves(dsts[i]);
        }
        peak = max2(peak, live);
        for (uint32_t i = 0; i < ns; i++)
            if (left[srcs[i]->index] && !--left[srcs[i]->index]) live -= value_halves(srcs[i]);
    }
    return peak;
}

bool schedule(Ctx& ctx) {
    Sched sched{};
    Sched* s = &sched;

    s->ctx = &ctx;
    // a row's worth past the last chunk for the slot checks
    s->exec = ctx.mem->array<HwExec>(ctx.max_chunks * kChunkExec + 2 * kMaxRows);
    if (!s->exec) return error(ctx, kMemoryMsg);
    s->rows = ctx.prog->alu_buffer_size;
    s->num_regs = s->rows * kRowRegs;
    s->last_chunk = ctx.max_chunks <= 1;
    for (auto& chunk : s->cmap)
        for (int& c : chunk) c = -1;
    s->last_store_batch = -1;
    for (int& r : s->store_reg) r = -1;

    // the depth store of a discarding program needs a slot of the kill batch with r3 untouched and no colour
    // store: slot 0, colour stores go last; the pressure passes leave it to any slot free at the end
    s->zfetch_reg = -1;
    if (ctx.key->late_depth && s->rows > 1 && !ctx.lowp_demote && ctx.kills.size()) s->zfetch_reg = 3;

    // the linker routes position z through TRAM row 0 w (grate docs)
    if (ctx.zfetch || ctx.key->late_depth) ctx.tram_used |= 1ull << 3;

    if (!build_users(s)) return false;

    for (Instr* instr = ctx.instrs.first; instr; instr = instr->next) {
        if (instr->type == InstrType::kStore) {
            for (uint32_t l = 0; l < 4; l++) {
                instr->store.lane[l]->store_lane = true;
                instr->store.lane[l]->store = instr->store.cbuf;
            }
        }
    }

    bool ok = true;
    while (ok && !s->done) {
        ok = schedule_batch(s);
        if (ok && s->spilled.failed()) ok = error(ctx, kMemoryMsg);
    }
    ctx.instrs.splice(s->retired);
    if (ok && ctx.prog->varyings.failed()) ok = error(ctx, kMemoryMsg);
    if (ok) {
        ok = encode_program(s);
        ctx.prog->spill_rows = s->spill_rows;
    }
    return ok;
}

} // namespace fb::tegra::fp::gfp
