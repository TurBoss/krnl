// Tegra fragment processor compiler: passes over the translated program and IR building helpers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nvidia-tegra/fp/gfp.h"

namespace fb::tegra::fp::gfp {

namespace {
template <class T> constexpr T max2(T a, T b) { return a > b ? a : b; }
template <class T> constexpr T min2(T a, T b) { return a < b ? a : b; }
constexpr float kInf = __builtin_inff();
float fabs_(float f) { return f < 0.0f ? -f : f; }
} // namespace

Term term(Src a, Src b) { return Term{a, b}; }

Src neg(Src s) {
    s.neg = !s.neg;
    return s;
}

Instr* alu(Ctx& ctx, AluOp op, Cc cc, bool sat, uint32_t num_terms, const Term* terms, Prec prec) {
    Instr* instr = instr_create(ctx, InstrType::kAlu);
    instr->alu.op = op;
    instr->alu.cc = cc;
    instr->alu.sat = sat;
    instr->alu.num_terms = num_terms;
    for (uint32_t i = 0; i < num_terms; ++i) instr->alu.term[i] = terms[i];
    instr->alu.dst = value_create(ctx, prec);
    instr->alu.dst->def = instr;
    return instr;
}

Src alu2(Ctx& ctx, AluOp op, Cc cc, bool sat, Term t0, Term t1) {
    Term terms[2] = {t0, t1};
    return src_value(alu(ctx, op, cc, sat, 2, terms, kFp20)->alu.dst);
}

Src mov(Ctx& ctx, Src s, bool sat, Prec prec) {
    Term terms[2] = {term(s, src_special(SrcKind::kOne)), term(src_special(SrcKind::kZero), src_special(SrcKind::kOne))};
    return src_value(alu(ctx, kMad, kCcNone, sat, 2, terms, prec)->alu.dst);
}

namespace {

// priorities: longest path to the colour store, consumers first
uint32_t instr_srcs(Instr* instr, Instr** defs) {
    uint32_t n = 0;
    auto add = [&](Value* v) {
        if (v && v->def) defs[n++] = v->def;
    };
    switch (instr->type) {
    case InstrType::kSfu: add(instr->sfu.src); break;
    case InstrType::kTex:
        for (uint32_t i = 0; i < tex_num_coords(instr); ++i) add(instr->tex.coord[i]);
        add(instr->tex.bias);
        break;
    case InstrType::kAlu:
        for (uint32_t t = 0; t < instr->alu.num_terms; ++t) {
            const Src* x[2] = {&instr->alu.term[t].a, &instr->alu.term[t].b};
            for (uint32_t i = 0; i < 2; ++i)
                if (x[i]->kind == SrcKind::kValue || x[i]->kind == SrcKind::kQuad) add(x[i]->value);
        }
        break;
    case InstrType::kStore:
        for (uint32_t l = 0; l < 4; ++l) add(instr->store.lane[l]);
        break;
    default: break;
    }
    return n;
}

// Sethi-Ullman register need of an expression tree, shared values once
uint32_t instr_need(Instr* instr, uint32_t* need) {
    Instr* defs[12];
    uint32_t nd[12], best = 1;
    if (need[instr->index]) return need[instr->index];
    need[instr->index] = 1;
    uint32_t n = instr_srcs(instr, defs);
    for (uint32_t i = 0; i < n; ++i) nd[i] = instr_need(defs[i], need);
    // descending: the k-th subtree runs with k results held
    for (uint32_t i = 0; i < n; ++i) {
        for (uint32_t j = i + 1; j < n; ++j)
            if (nd[j] > nd[i]) {
                uint32_t t = nd[i];
                nd[i] = nd[j], nd[j] = t;
            }
        best = max2(best, nd[i] + i);
    }
    need[instr->index] = best;
    return best;
}

// the subtree needing most registers first, perturbed by the seed
bool order_before(Instr* a, Instr* b, uint32_t* need, uint32_t seed) {
    return instr_need(a, need) * 2 + jitter(seed, a->index, 3) > instr_need(b, need) * 2 + jitter(seed, b->index, 3);
}

void order_instr(Instr* instr, uint32_t* order, uint32_t* need, uint32_t seed) {
    Instr* defs[12];
    if (!instr || instr->order != ~0u) return;
    instr->order = ~1u;
    uint32_t n = instr_srcs(instr, defs);
    for (uint32_t i = 0; i < n; ++i)
        for (uint32_t j = i + 1; j < n; ++j)
            if (order_before(defs[j], defs[i], need, seed)) {
                Instr* t = defs[i];
                defs[i] = defs[j], defs[j] = t;
            }
    for (uint32_t i = 0; i < n; ++i) order_instr(defs[i], order, need, seed);
    instr->order = (*order)++;
}

// Program order for the in-order pass: depth first from the kills and the colour lanes, one channel's
// expression tree after the other, instead of the component interleaved order that keeps whole vectors live
void compute_order(Ctx& ctx) {
    uint32_t order = 0;
    uint32_t* need = ctx.mem->array<uint32_t>(ctx.num_instrs);
    if (!need) return void(error(ctx, kMemoryMsg));
    for (Instr* i = ctx.instrs.first; i; i = i->next) i->order = ~0u;
    for (uint32_t k = 0; k < ctx.kills.size(); ++k) order_instr(ctx.kills[k], &order, need, ctx.seed);
    for (uint32_t c = 0; c < ctx.nr_stores; ++c) order_instr(ctx.store[c], &order, need, ctx.seed);
    for (Instr* i = ctx.instrs.first; i; i = i->next)
        if (i->order >= ~1u) i->order = order++;

    // the list in that order, the scheduler scans it front to back
    Instr** sorted = ctx.mem->array<Instr*>(order);
    if (!sorted) return void(error(ctx, kMemoryMsg));
    for (Instr* i = ctx.instrs.first; i; i = i->next) sorted[i->order] = i;
    ctx.instrs = List{};
    for (uint32_t i = 0; i < order; ++i) ctx.instrs.push(sorted[i]);
}

void depth_from_user(Instr* def, uint32_t depth, const bool* seen, uint32_t* max) {
    // users before their definition don't count
    if (def && !seen[def->index]) max[def->index] = max2(max[def->index], depth);
}

// longest path to the end, from the users later in the list
void compute_depth(Ctx& ctx) {
    uint32_t* max = ctx.mem->array<uint32_t>(ctx.num_instrs);
    bool* seen = ctx.mem->array<bool>(ctx.num_instrs);
    if (!max || !seen) return void(error(ctx, kMemoryMsg));

    for (Instr* instr = ctx.instrs.last; instr; instr = instr->prev) {
        uint32_t depth = max[instr->index] + 1;
        instr->depth = depth;
        seen[instr->index] = true;
        switch (instr->type) {
        case InstrType::kSfu:
            if (instr->sfu.src) depth_from_user(instr->sfu.src->def, depth, seen, max);
            break;
        case InstrType::kTex:
            for (uint32_t i = 0; i < tex_num_coords(instr); ++i) depth_from_user(instr->tex.coord[i]->def, depth, seen, max);
            if (instr->tex.bias) depth_from_user(instr->tex.bias->def, depth, seen, max);
            break;
        case InstrType::kAlu:
            for (uint32_t t = 0; t < instr->alu.num_terms; ++t) {
                const Src* x[2] = {&instr->alu.term[t].a, &instr->alu.term[t].b};
                for (uint32_t i = 0; i < 2; ++i)
                    if (x[i]->kind == SrcKind::kValue || x[i]->kind == SrcKind::kQuad)
                        depth_from_user(x[i]->value->def, depth, seen, max);
            }
            break;
        case InstrType::kStore:
            for (uint32_t l = 0; l < 4; ++l)
                if (instr->store.lane[l]) depth_from_user(instr->store.lane[l]->def, depth, seen, max);
            break;
        default: break;
        }
    }

    if (ctx.in_order) return compute_order(ctx);
    uint32_t order = 0;
    for (Instr* i = ctx.instrs.first; i; i = i->next) i->order = order++;
}

void count_src_use(Src* s) {
    if (s->kind == SrcKind::kValue || s->kind == SrcKind::kQuad) s->value->uses++;
}

void count_uses(Ctx& ctx) {
    for (Instr* instr = ctx.instrs.first; instr; instr = instr->next) {
        switch (instr->type) {
        case InstrType::kSfu: instr->sfu.src->uses++; break;
        case InstrType::kTex:
            for (uint32_t i = 0; i < tex_num_coords(instr); ++i) instr->tex.coord[i]->uses++;
            if (instr->tex.bias) instr->tex.bias->uses++;
            break;
        case InstrType::kAlu:
            for (uint32_t t = 0; t < instr->alu.num_terms; ++t) {
                count_src_use(&instr->alu.term[t].a);
                count_src_use(&instr->alu.term[t].b);
            }
            break;
        case InstrType::kStore:
            for (uint32_t l = 0; l < 4; ++l) instr->store.lane[l]->uses++;
            break;
        default: break;
        }
    }
}

// The MFU of a projective or cube lookup overwrites s, t, q/r in place: coordinates read elsewhere too get a
// copy before the lookup. Planned passes copy them for 2D lookups too: a pair for the copy, not a whole row
bool reads_value(const Instr* instr, const Value* v) {
    switch (instr->type) {
    case InstrType::kAlu:
        for (uint32_t t = 0; t < instr->alu.num_terms; ++t)
            if ((instr->alu.term[t].a.kind == SrcKind::kValue && instr->alu.term[t].a.value == v) ||
                (instr->alu.term[t].b.kind == SrcKind::kValue && instr->alu.term[t].b.value == v))
                return true;
        return false;
    case InstrType::kTex:
        return instr->tex.coord[0] == v || instr->tex.coord[1] == v || instr->tex.coord[2] == v || instr->tex.bias == v;
    case InstrType::kSfu: return instr->sfu.src == v;
    case InstrType::kStore:
        for (uint32_t l = 0; l < 4; ++l)
            if (instr->store.lane[l] == v) return true;
        return false;
    default: return false;
    }
}

// readers of a coordinate besides lookups at the same pair
uint32_t coord_other_readers(Ctx& ctx, const Instr* tex, const Value* c) {
    uint32_t n = 0;
    for (Instr* other = ctx.instrs.first; other; other = other->next) {
        if (other == tex || !reads_value(other, c)) continue;
        n += !(other->type == InstrType::kTex && !other->tex.rcp_reg && other->tex.coord[0] == tex->tex.coord[0] &&
               other->tex.coord[1] == tex->tex.coord[1]);
    }
    return n;
}

// A lookup writes its result over its coordinates: one read elsewhere too holds the lookup back until its last
// other reader (glmark2 effect2d: 192 EXEC instead of cgc's 21). Copies as cgc's once three or more other
// instructions read it, with fewer the wait costs less than the copy (Q3 GL2 lightall 36 vs 92 EXEC)
void private_tex_coords(Ctx& ctx) {
    for (Instr* instr = ctx.instrs.first; instr; instr = instr->next) {
        if (instr->type != InstrType::kTex) continue;
        bool all = instr->tex.rcp_reg || ctx.plan;
        for (uint32_t i = 0; i < tex_num_coords(instr); ++i) {
            Value* c = instr->tex.coord[i];
            if (c->uses == 1 || (!all && coord_other_readers(ctx, instr, c) < 3)) continue;
            Value* copy = mov(ctx, src_value(c), false, kFp20).value;
            ctx.instrs.remove(copy->def);
            ctx.instrs.insert_before(copy->def, instr);
            copy->uses = 1;
            copy->tex_coord = true;
            instr->tex.coord[i] = copy;
        }
    }
}

bool plain_value(const Src* s) { return s->kind == SrcKind::kValue && !s->neg && !s->abs && !s->x2; }

// x of a plain copy x * 1 + 0 * 1, else nullptr
const Value* mov_src(const Instr* instr) {
    const Term* t = instr->alu.term;
    if (instr->type != InstrType::kAlu || instr->alu.op != kMad || instr->alu.sat || instr->alu.scale ||
        instr->alu.cc != kCcNone || instr->alu.num_terms > 2 || t[0].a.kind != SrcKind::kValue || t[0].a.neg ||
        t[0].a.abs || t[0].a.x2 || t[0].b.kind != SrcKind::kOne || t[0].b.neg || t[0].b.x2)
        return nullptr;
    if (instr->alu.num_terms == 2 && t[1].a.kind != SrcKind::kZero && t[1].b.kind != SrcKind::kZero) return nullptr;
    return t[0].a.value;
}

// A colour lane is a MOV converting to fx10; the single use ALU result a move or kill copies, else nullptr
Instr* copied_def(Instr* copy) {
    const Term* t = copy->alu.term;
    if (copy->type != InstrType::kAlu || copy->alu.op != kMad || copy->alu.scale || copy->alu.cc != kCcNone ||
        copy->alu.quad_write || copy->alu.num_terms > 2 || t[0].a.kind != SrcKind::kValue || t[0].a.neg ||
        t[0].a.abs || t[0].a.x2 || t[0].b.kind != SrcKind::kOne || t[0].b.neg || t[0].b.x2 ||
        (copy->alu.num_terms == 2 && t[1].a.kind != SrcKind::kZero && t[1].b.kind != SrcKind::kZero))
        return nullptr;
    Value* src = t[0].a.value;
    Instr* def = src->def;
    if (src->uses != 1 || !def || def->type != InstrType::kAlu || def->alu.dst != src || def->alu.kill ||
        def->alu.quad_write || def->alu.sat || src->store_lane || src->tex_coord)
        return nullptr;
    return def;
}

// plain copies (SFU operands, lookup coordinates) split live ranges, which mostly helps the scheduler: folding
// them is a search option
void fold_plain_copies(Ctx& ctx) {
    if (!ctx.fold_copies) return;
    for (Instr *copy = ctx.instrs.first, *next; copy; copy = next) {
        next = copy->next;
        Instr* def = copied_def(copy);
        if (!def || copy->alu.kill || copy->alu.sat || !copy->alu.dst || def->alu.dst->prec != copy->alu.dst->prec)
            continue;
        def->alu.dst = copy->alu.dst;
        copy->alu.dst->def = def;
        ctx.instrs.remove(copy);
    }
}

// NVIDIA cgc: a kill of a single use product kills on the product ("MAD kill, cr4, cr5, #0")
void fold_kill_copies(Ctx& ctx) {
    for (Instr *copy = ctx.instrs.first, *next; copy; copy = next) {
        next = copy->next;
        Instr* def = copied_def(copy);
        if (!def) continue;
        if (!copy->alu.kill || def->alu.cc != kCcNone || def->alu.op != kMad || def->alu.scale) continue;
        copy->alu.num_terms = def->alu.num_terms;
        for (uint32_t t = 0; t < kMaxTerms; ++t) copy->alu.term[t] = def->alu.term[t];
        if (next == def) next = def->next;
        ctx.instrs.remove(def);
    }
}

void fold_store_movs(Ctx& ctx, Instr* store) {
    for (uint32_t l = 0; l < 4; ++l) {
        Value* lane = store->store.lane[l];
        Instr* mv = lane->def;
        const Src* src = &mv->alu.term[0].a;
        if (mv->type != InstrType::kAlu || mv->alu.sat || mv->alu.num_terms != 2 || !plain_value(src) || !mov_src(mv))
            continue;
        Instr* def = src->value->def;
        // an fp20 source is converted by the lane write; demoted fx10 ones are copied as is
        if (def->type != InstrType::kAlu || def->alu.kill || src->value->uses != 1 || def->alu.num_terms > 2 ||
            src->value->cond || (src->value->prec != kFp20 && !ctx.lowp_demote))
            continue;
        // the value is used by this MOV only
        src->value->prec = kFx10;
        store->store.lane[l] = src->value;
        ctx.instrs.remove(mv);
    }
}

// Register pressure fallback: ALU results with a proven magnitude below 2 (fx10 holds [-2, 2) at 1/256) go into
// fx10 halves, two per register. Values read by a TEX, an SFU or the quad exchange stay fp20
constexpr float kLowpMax = 1.99f;

float src_bound(const float* bound, const Src* s) {
    float b;
    switch (s->kind) {
    case SrcKind::kZero: return 0.0f;
    case SrcKind::kOne: b = 1.0f; break;
    case SrcKind::kImm: b = fabs_(s->imm); break;
    case SrcKind::kConst: b = s->const_fx10 ? 2.0f : kInf; break;
    case SrcKind::kValue: b = bound[s->value->index]; break;
    default: return kInf;
    }
    return s->x2 ? 2.0f * b : b;
}

bool values_equiv(const Value* a, const Value* b, uint32_t depth);

bool srcs_equiv(const Src* a, const Src* b, uint32_t depth) {
    if (a->kind != b->kind || a->neg != b->neg || a->abs != b->abs || a->x2 != b->x2) return false;
    switch (a->kind) {
    case SrcKind::kValue: return values_equiv(a->value, b->value, depth + 1);
    case SrcKind::kImm: return a->imm == b->imm;
    case SrcKind::kConst: return a->const_reg == b->const_reg && a->const_half == b->const_half;
    case SrcKind::kQuad: return false;
    default: return true;
    }
}

// the same result: per use interpolations and recomputed copies
bool values_equiv(const Value* a, const Value* b, uint32_t depth) {
    const Instr *x = a->def, *y = b->def;
    if (a == b) return true;
    if (!x || !y || x->type != y->type || depth > 4) return false;
    if (x->type == InstrType::kIpl)
        return x->ipl.semantic == y->ipl.semantic && x->ipl.flat == y->ipl.flat &&
               x->ipl.component[0] == y->ipl.component[0] && (x->ipl.dst[0] == a) == (y->ipl.dst[0] == b) &&
               a->prec == b->prec;
    if (x->type != InstrType::kAlu || x->alu.op != y->alu.op || x->alu.cc != y->alu.cc || x->alu.sat != y->alu.sat ||
        x->alu.scale != y->alu.scale || x->alu.num_terms != y->alu.num_terms || x->alu.quad_write || y->alu.quad_write)
        return false;
    for (uint32_t t = 0; t < x->alu.num_terms; ++t)
        if (!srcs_equiv(&x->alu.term[t].a, &y->alu.term[t].a, depth) ||
            !srcs_equiv(&x->alu.term[t].b, &y->alu.term[t].b, depth))
            return false;
    return true;
}

// rsq(sum of squares): the squared values, or 0
uint32_t rsq_squares(const Instr* sfu, const Value** v) {
    const Instr* dot = sfu->sfu.src->def;
    const Value* copied;
    uint32_t n = 0;
    while (dot && (copied = mov_src(dot))) dot = copied->def;
    if (sfu->sfu.op != kSfuRsq || !dot || dot->type != InstrType::kAlu || dot->alu.op != kMad || dot->alu.scale) return 0;
    for (uint32_t t = 0; t < dot->alu.num_terms; ++t) {
        const Term* tm = &dot->alu.term[t];
        if (tm->a.kind != SrcKind::kValue || tm->b.kind != SrcKind::kValue || !values_equiv(tm->a.value, tm->b.value, 0) ||
            tm->a.x2 || tm->b.x2)
            return 0;
        v[n++] = tm->a.value;
    }
    return n;
}

float term_bound(const float* bound, const Term* t) {
    // v * rsq(sum v^2) of a normalize
    for (uint32_t k = 0; k < 2; ++k) {
        const Src *r = k ? &t->a : &t->b, *v = k ? &t->b : &t->a;
        const Value* sq[4];
        if (r->kind != SrcKind::kValue || v->kind != SrcKind::kValue || v->x2 || !r->value->def ||
            r->value->def->type != InstrType::kSfu)
            continue;
        uint32_t n = rsq_squares(r->value->def, sq);
        for (uint32_t i = 0; i < n; ++i)
            if (values_equiv(sq[i], v->value, 0)) return 1.0f;
    }
    return src_bound(bound, &t->a) * src_bound(bound, &t->b);
}

void demote_lowp(Ctx& ctx) {
    float* bound = ctx.mem->array<float>(ctx.num_values);
    bool* fp20 = ctx.mem->array<bool>(ctx.num_values);
    if (!bound || !fp20) return void(error(ctx, kMemoryMsg));

    for (Instr* instr = ctx.instrs.first; instr; instr = instr->next) {
        switch (instr->type) {
        case InstrType::kIpl:
            for (uint32_t i = 0; i < 2; ++i)
                if (instr->ipl.dst[i]) bound[instr->ipl.dst[i]->index] = instr->ipl.dst[i]->prec == kFx10 ? 2.0f : kInf;
            break;
        case InstrType::kSfu: {
            SfuOp op = instr->sfu.op;
            fp20[instr->sfu.src->index] = true;
            bound[instr->sfu.dst->index] = op == kSfuFrc || op == kSfuSin || op == kSfuCos ? 1.0f : kInf;
            break;
        }
        case InstrType::kTex:
            for (uint32_t c = 0; c < 3; ++c)
                if (instr->tex.coord[c]) fp20[instr->tex.coord[c]->index] = true;
            if (instr->tex.bias) fp20[instr->tex.bias->index] = true;
            for (uint32_t i = 0; i < 4; ++i) bound[instr->tex.dst[i]->index] = 1.0f;
            break;
        case InstrType::kFbLoad:
            for (uint32_t i = 0; i < 4; ++i) bound[instr->fbload.dst[i]->index] = 1.0f;
            break;
        case InstrType::kZFetch:
            for (uint32_t i = 0; i < 2; ++i) bound[instr->zfetch.dst[i]->index] = 2.0f;
            break;
        case InstrType::kAlu: {
            float b = 0.0f;
            if (!instr->alu.dst) break;
            if (instr->alu.op == kMad) {
                for (uint32_t t = 0; t < instr->alu.num_terms; ++t) b += term_bound(bound, &instr->alu.term[t]);
            } else if (instr->alu.op == kCsel) {
                b = max2(src_bound(bound, &instr->alu.term[0].b), term_bound(bound, &instr->alu.term[1]));
            } else {
                for (uint32_t t = 0; t < instr->alu.num_terms; ++t) b = max2(b, term_bound(bound, &instr->alu.term[t]));
            }
            static constexpr float scale[] = {1.0f, 2.0f, 4.0f, 0.5f};
            b *= scale[instr->alu.scale & 3];
            if (instr->alu.sat || instr->alu.cc != kCcNone) b = min2(b, 1.0f);
            if (instr->alu.quad_write) fp20[instr->alu.dst->index] = true;
            bound[instr->alu.dst->index] = b;
            break;
        }
        default: break;
        }
    }
    for (Instr* instr = ctx.instrs.first; instr; instr = instr->next) {
        Value* v = instr->type == InstrType::kAlu ? instr->alu.dst : nullptr;
        if (v && v->prec == kFp20 && !fp20[v->index] && bound[v->index] <= kLowpMax) v->prec = kFx10;
    }
}

// Kills run in the batch of the colour stores: instead of keeping every condition live until then, they fold
// into one, max(|c0|, |c1|, ...) computed as they become available
void merge_kills(Ctx& ctx) {
    uint32_t n = uint32_t(ctx.kills.size());
    if (n < 2) return;
    Instr** kills = ctx.kills.data();
    Src acc = kills[0]->alu.term[0].a;
    for (uint32_t i = 1; i < n; ++i) {
        Src a = acc, c = kills[i]->alu.term[0].a;
        a.abs = c.abs = true;
        a.neg = c.neg = false;
        acc = alu2(ctx, kMax, kCcNone, false, term(a, src_special(SrcKind::kOne)), term(c, src_special(SrcKind::kOne)));
        Instr* mx = acc.value->def;
        ctx.instrs.remove(mx);
        ctx.instrs.insert_before(mx, kills[i]);
        ctx.instrs.remove(kills[i - 1]);
    }
    kills[n - 1]->alu.term[0].a = acc;
    kills[0] = kills[n - 1];
    ctx.kills.resize(1);
}

// reads of one varying within an instruction (c ? -x : x) share one interpolation
void share_ipl_srcs(Ctx& ctx) {
    for (Instr* instr = ctx.instrs.first; instr; instr = instr->next) {
        Src* s[8];
        uint32_t n = 0;
        if (instr->type != InstrType::kAlu) continue;
        for (uint32_t t = 0; t < instr->alu.num_terms; ++t) {
            s[n++] = &instr->alu.term[t].a;
            s[n++] = &instr->alu.term[t].b;
        }
        for (uint32_t i = 1; i < n; ++i) {
            Value* v = s[i]->kind == SrcKind::kValue ? s[i]->value : nullptr;
            if (!v || !v->def || v->def->type != InstrType::kIpl) continue;
            for (uint32_t j = 0; j < i; ++j) {
                Value* w = s[j]->kind == SrcKind::kValue ? s[j]->value : nullptr;
                if (!w || w == v || !w->def || w->def->type != InstrType::kIpl || !values_equiv(w, v, 0)) continue;
                ctx.instrs.remove(v->def);
                s[i]->value = w;
                break;
            }
        }
    }
}

bool term_is_zero(const Term* t) {
    return t->a.kind == SrcKind::kZero || t->b.kind == SrcKind::kZero || (t->a.kind == SrcKind::kImm && t->a.imm == 0.0f) ||
           (t->b.kind == SrcKind::kImm && t->b.imm == 0.0f);
}

void count_value_uses(Ctx& ctx, uint32_t* uses) {
    auto use = [&](Value* v) {
        if (v) uses[v->index]++;
    };
    for (Instr* instr = ctx.instrs.first; instr; instr = instr->next) {
        switch (instr->type) {
        case InstrType::kSfu: use(instr->sfu.src); break;
        case InstrType::kTex:
            for (uint32_t i = 0; i < 3; ++i) use(instr->tex.coord[i]);
            use(instr->tex.bias);
            break;
        case InstrType::kAlu:
            for (uint32_t t = 0; t < instr->alu.num_terms; ++t) {
                const Src* x[2] = {&instr->alu.term[t].a, &instr->alu.term[t].b};
                for (uint32_t i = 0; i < 2; ++i)
                    if (x[i]->kind == SrcKind::kValue || x[i]->kind == SrcKind::kQuad) use(x[i]->value);
            }
            break;
        case InstrType::kStore:
            for (uint32_t l = 0; l < 4; ++l) use(instr->store.lane[l]);
            break;
        default: break;
        }
    }
}

// a single use sum of products folds into the MAD adding it
bool fusable_mad(const Value* v, const uint32_t* uses) {
    const Instr* d = v->def;
    return d && d->type == InstrType::kAlu && d->alu.op == kMad && d->alu.dst == v && !d->alu.sat && !d->alu.scale &&
           d->alu.cc == kCcNone && !d->alu.kill && !d->alu.quad_write && uses[v->index] == 1 && !v->store_lane;
}

bool plain_one(const Src* s) { return s->kind == SrcKind::kOne && !s->neg && !s->abs && !s->x2; }

// x = a * b; y = x + c becomes one MAD a * b + c, as long as it stays a single ALU slot
void fuse_mads(Ctx& ctx) {
    uint32_t* uses = ctx.mem->array<uint32_t>(ctx.num_values);
    if (!uses) return void(error(ctx, kMemoryMsg));
    count_value_uses(ctx, uses);
    for (Instr* instr = ctx.instrs.first; instr; instr = instr->next) {
        if (instr->type != InstrType::kAlu || instr->alu.op != kMad || instr->alu.kill || instr->alu.quad_write ||
            instr->alu.num_terms > 2)
            continue;
        for (uint32_t t = 0; t < instr->alu.num_terms; ++t) {
            Term* tm = &instr->alu.term[t];
            Src* x = tm->b.kind == SrcKind::kOne ? &tm->a : &tm->b;
            Src* one = x == &tm->a ? &tm->b : &tm->a;
            Term merged[4];
            uint32_t n = 0;
            if (!plain_one(one) || x->kind != SrcKind::kValue || x->abs || x->x2 || !fusable_mad(x->value, uses)) continue;

            Instr* def = x->value->def;
            for (uint32_t i = 0; i < instr->alu.num_terms; ++i)
                if (i != t && !term_is_zero(&instr->alu.term[i])) merged[n++] = instr->alu.term[i];
            for (uint32_t i = 0; i < def->alu.num_terms && n <= 2; ++i) {
                if (term_is_zero(&def->alu.term[i])) continue;
                merged[n] = def->alu.term[i];
                if (x->neg) merged[n].a.neg = !merged[n].a.neg;
                n++;
            }
            if (n > 2) continue;
            // one ALU slot: a * b + c * 1, the plain 1.0 term last
            if (n == 2) {
                for (uint32_t i = 0; i < 2; ++i) {
                    Src *a = &merged[i].a, *b = &merged[i].b;
                    if (plain_one(a)) {
                        Src tmp = *a;
                        *a = *b, *b = tmp;
                    }
                }
                bool one1 = plain_one(&merged[1].b), one0 = plain_one(&merged[0].b);
                if (!one1 && !one0) continue;
                if (!one1) {
                    Term tmp = merged[0];
                    merged[0] = merged[1], merged[1] = tmp;
                }
            }
            for (uint32_t i = 0; i < n; ++i) instr->alu.term[i] = merged[i];
            for (uint32_t i = n; i < 2; ++i) instr->alu.term[i] = term(src_special(SrcKind::kZero), src_special(SrcKind::kOne));
            instr->alu.num_terms = 2;
            ctx.instrs.remove(def);
            // the merged terms may hold another candidate
            t = ~0u;
        }
    }
}

Value* remat_ipl(Ctx& ctx, Value* v, Instr* before) {
    Instr *ipl = v->def, *copy = instr_create(ctx, InstrType::kIpl);
    Value* ret = nullptr;
    copy->ipl = ipl->ipl;
    for (uint32_t i = 0; i < 2; ++i) {
        if (!ipl->ipl.dst[i]) continue;
        copy->ipl.dst[i] = value_create(ctx, ipl->ipl.dst[i]->prec);
        copy->ipl.dst[i]->def = copy;
        if (ipl->ipl.dst[i] == v) ret = copy->ipl.dst[i];
    }
    ctx.instrs.remove(copy);
    ctx.instrs.insert_before(copy, before);
    return ret;
}

// computed from constants and the face only (the gl_FrontFacing sign)
bool pixel_invariant(const Value* v, uint32_t depth) {
    const Instr* def = v->def;
    if (!def || def->type != InstrType::kAlu || depth > 4) return false;
    for (uint32_t t = 0; t < def->alu.num_terms; ++t) {
        const Src* s[2] = {&def->alu.term[t].a, &def->alu.term[t].b};
        for (uint32_t i = 0; i < 2; ++i)
            if (s[i]->kind == SrcKind::kQuad || s[i]->kind == SrcKind::kPosX || s[i]->kind == SrcKind::kPosY ||
                (s[i]->kind == SrcKind::kValue && !pixel_invariant(s[i]->value, depth + 1)))
                return false;
    }
    return true;
}

bool remat_src(const Src* s, uint32_t* shared) {
    if (s->kind != SrcKind::kValue) return s->kind != SrcKind::kQuad;
    if (s->value->def && s->value->def->type == InstrType::kIpl) return true;
    (*shared)++;
    return pixel_invariant(s->value, 0);
}

// an ALU result of interpolated varyings and at most one face derived value
bool remat_candidate(const Instr* instr) {
    uint32_t shared = 0, ipl = 0;
    if (instr->type != InstrType::kAlu || !instr->alu.dst || instr->alu.kill || instr->alu.quad_write) return false;
    for (uint32_t t = 0; t < instr->alu.num_terms; ++t) {
        const Src* s[2] = {&instr->alu.term[t].a, &instr->alu.term[t].b};
        for (uint32_t i = 0; i < 2; ++i) {
            if (!remat_src(s[i], &shared)) return false;
            ipl += s[i]->kind == SrcKind::kValue && s[i]->value->def->type == InstrType::kIpl;
        }
    }
    return ipl && shared <= 1;
}

Value* remat_alu(Ctx& ctx, Instr* a, Instr* before) {
    Instr* copy = instr_create(ctx, InstrType::kAlu);
    copy->alu = a->alu;
    for (uint32_t t = 0; t < copy->alu.num_terms; ++t) {
        Src* s[2] = {&copy->alu.term[t].a, &copy->alu.term[t].b};
        for (uint32_t i = 0; i < 2; ++i)
            if (s[i]->kind == SrcKind::kValue && s[i]->value->def->type == InstrType::kIpl)
                s[i]->value = remat_ipl(ctx, s[i]->value, before);
    }
    copy->alu.dst = value_create(ctx, a->alu.dst->prec);
    copy->alu.dst->def = copy;
    ctx.instrs.remove(copy);
    ctx.instrs.insert_before(copy, before);
    return copy->alu.dst;
}

// Register pressure fallback: results computed from interpolated varyings are recomputed for every further ALU
// or SFU use instead of staying live, the varyings interpolated again
void remat(Ctx& ctx) {
    for (Instr* user = ctx.instrs.first; user; user = user->next) {
        if (user->type == InstrType::kAlu) {
            Src* s[8];
            Value* orig[8];
            for (uint32_t t = 0; t < user->alu.num_terms; ++t) {
                s[2 * t] = &user->alu.term[t].a;
                s[2 * t + 1] = &user->alu.term[t].b;
            }
            for (uint32_t i = 0; i < 2 * user->alu.num_terms; ++i) {
                Value* v = s[i]->kind == SrcKind::kValue ? s[i]->value : nullptr;
                orig[i] = v;
                if (!v || !v->def || !remat_candidate(v->def)) continue;
                // reads within one instruction share a copy (v.v of a normalize)
                bool shared = false;
                for (uint32_t j = 0; j < i && !shared; ++j)
                    if (orig[j] == v) {
                        s[i]->value = s[j]->value;
                        shared = true;
                    }
                // the first use keeps the original
                if (!shared && v->uses++) s[i]->value = remat_alu(ctx, v->def, user);
            }
        } else if (user->type == InstrType::kSfu) {
            Value* v = user->sfu.src;
            if (v->def && remat_candidate(v->def) && v->uses++) user->sfu.src = remat_alu(ctx, v->def, user);
        }
    }
    for (Instr* instr = ctx.instrs.first; instr; instr = instr->next)
        if (instr->type == InstrType::kAlu && instr->alu.dst) instr->alu.dst->uses = 0;
}

bool src_bool(const bool* is_bool, const Src* s) {
    switch (s->kind) {
    case SrcKind::kZero:
    case SrcKind::kOne: return !s->neg && !s->x2;
    case SrcKind::kValue: return !s->neg && !s->x2 && is_bool[s->value->index];
    default: return false;
    }
}

bool src_is_zero(const Src* s) { return s->kind == SrcKind::kZero || (s->kind == SrcKind::kImm && s->imm == 0.0f); }

// a 0.0 / 1.0 result: compares, and products and min/max of booleans
bool alu_bool(const bool* is_bool, const Instr* instr) {
    uint32_t live = 0;
    if (instr->alu.cc != kCcNone) return true;
    if (instr->alu.scale || instr->alu.op == kCsel) return false;
    for (uint32_t t = 0; t < instr->alu.num_terms; ++t) {
        const Term* tm = &instr->alu.term[t];
        if (instr->alu.op == kMad && (src_is_zero(&tm->a) || src_is_zero(&tm->b))) continue;
        if (!src_bool(is_bool, &tm->a) || !src_bool(is_bool, &tm->b)) return false;
        live++;
    }
    return instr->alu.op != kMad || live <= 1;
}

// Booleans only ALU instructions read live in the condition registers (NVIDIA cgc keeps gl_FrontFacing and alpha
// test compares there), not in row register halves. One ALU instruction reads at most two of them
void mark_conds(Ctx& ctx) {
    bool* is_bool = ctx.mem->array<bool>(ctx.num_values);
    bool* other = ctx.mem->array<bool>(ctx.num_values);
    if (!is_bool || !other) return void(error(ctx, kMemoryMsg));

    for (Instr* instr = ctx.instrs.first; instr; instr = instr->next) {
        switch (instr->type) {
        case InstrType::kAlu:
            if (instr->alu.dst) is_bool[instr->alu.dst->index] = alu_bool(is_bool, instr);
            for (uint32_t t = 0; t < instr->alu.num_terms; ++t) {
                if (instr->alu.term[t].a.kind == SrcKind::kQuad) other[instr->alu.term[t].a.value->index] = true;
                if (instr->alu.term[t].b.kind == SrcKind::kQuad) other[instr->alu.term[t].b.value->index] = true;
            }
            break;
        case InstrType::kSfu: other[instr->sfu.src->index] = true; break;
        case InstrType::kTex:
            for (uint32_t i = 0; i < 3; ++i)
                if (instr->tex.coord[i]) other[instr->tex.coord[i]->index] = true;
            if (instr->tex.bias) other[instr->tex.bias->index] = true;
            break;
        case InstrType::kStore:
            for (uint32_t l = 0; l < 4; ++l) other[instr->store.lane[l]->index] = true;
            break;
        default: break;
        }
    }

    // 1 and 2 row programs lose condition register values of some pixels by the next batch (piglit
    // glsl-fs-shadow2D with 1 row; glsl-fs-vec4-indexing-temp-dst-in-loop with 2): their booleans stay in rows
    bool use_cr = ctx.prog->alu_buffer_size > 2;
    for (Instr* instr = ctx.instrs.first; instr; instr = instr->next) {
        Value* v = instr->type == InstrType::kAlu ? instr->alu.dst : nullptr;
        if (use_cr && v && is_bool[v->index] && !other[v->index] && v->uses && !v->store_lane && !v->tex_coord &&
            !instr->alu.quad_write) {
            v->cond = true;
            v->prec = kFx10;
        }
    }

    // at most two condition register reads per instruction
    for (Instr* instr = ctx.instrs.first; instr; instr = instr->next) {
        const Value* read[2] = {};
        uint32_t n = 0;
        if (instr->type != InstrType::kAlu) continue;
        for (uint32_t t = 0; t < instr->alu.num_terms; ++t) {
            Src* s[2] = {&instr->alu.term[t].a, &instr->alu.term[t].b};
            for (uint32_t i = 0; i < 2; ++i) {
                Value* v = s[i]->kind == SrcKind::kValue ? s[i]->value : nullptr;
                if (!v || !v->cond || (n && read[0] == v) || (n > 1 && read[1] == v)) continue;
                if (n < 2) read[n++] = v;
                else v->cond = false;
            }
        }
    }
}

Instr* new_fbload(Ctx& ctx, uint32_t cbuf) {
    Instr* load = instr_create(ctx, InstrType::kFbLoad);
    load->fbload.cbuf = cbuf;
    for (uint32_t l = 0; l < 4; ++l) {
        load->fbload.dst[l] = value_create(ctx, kFx10);
        load->fbload.dst[l]->def = load;
    }
    return load;
}

} // namespace

Instr* fbload(Ctx& ctx, uint32_t cbuf) {
    if (!ctx.fbload[cbuf]) ctx.fbload[cbuf] = new_fbload(ctx, cbuf);
    return ctx.fbload[cbuf];
}

bool finish(Ctx& ctx) {
    bool stores = false;

    // no colour written: the pixel keeps its value
    if (!ctx.store[0]) {
        Instr* load = fbload(ctx, 0);
        ctx.store[0] = instr_create(ctx, InstrType::kStore);
        ctx.store[0]->store.cbuf = 0;
        for (uint32_t l = 0; l < 4; ++l) ctx.store[0]->store.lane[l] = mov(ctx, src_value(load->fbload.dst[l]), false, kFx10).value;
    }
    for (uint32_t c = 0; c < ctx.nr_stores; ++c) {
        Instr* store = ctx.store[c];
        if (!store) continue;
        stores = true;
        for (uint32_t l = 0; l < 4; ++l)
            if (!store->store.lane[l]) store->store.lane[l] = mov(ctx, src_special(SrcKind::kZero), false, kFx10).value;
        // stores are the last instructions, after all kills
        ctx.instrs.remove(store);
        ctx.instrs.push(store);
    }
    if (!stores) return error(ctx, "fragment shader writes no colour");

    if (ctx.fuse) fuse_mads(ctx);
    if (ctx.ipl_per_use) share_ipl_srcs(ctx);
    if (ctx.conservative) merge_kills(ctx);
    if (ctx.remat) remat(ctx);
    count_uses(ctx);
    private_tex_coords(ctx);
    if (ctx.lowp_demote) demote_lowp(ctx);
    fold_kill_copies(ctx);
    fold_plain_copies(ctx);
    for (uint32_t c = 0; c < ctx.nr_stores; ++c)
        if (ctx.store[c]) fold_store_movs(ctx, ctx.store[c]);
    mark_conds(ctx);
    compute_depth(ctx);
    return !ctx.error;
}

} // namespace fb::tegra::fp::gfp
