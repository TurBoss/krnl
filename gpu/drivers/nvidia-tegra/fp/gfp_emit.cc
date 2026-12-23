// Tegra fragment processor compiler: compile search, number formats and disassembly
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nvidia-tegra/fp/gfp.h"

#include "common/mem.h"
#include "core/shader/fmath.h"

namespace fb::tegra::fp {

namespace gfp {

const char* const kPressureMsg = "fragment shader register pressure";
const char* const kLengthMsg = "fragment shader too long";
const char* const kMemoryMsg = "out of memory";

namespace {
constexpr size_t kArenaChunk = 64 * 1024;
}

Arena::~Arena() {
    while (head_) {
        Chunk* n = head_->next;
        usr::free(head_);
        head_ = n;
    }
}

void* Arena::alloc(size_t n) {
    n = (n + 15) & ~size_t(15);
    constexpr size_t hdr = (sizeof(Chunk) + 15) & ~size_t(15);
    if (!head_ || head_->used + n > head_->cap) {
        size_t cap = n > kArenaChunk - hdr ? n : kArenaChunk - hdr;
        auto* c = static_cast<Chunk*>(usr::malloc(hdr + cap));
        if (!c) {
            failed_ = true;
            return nullptr;
        }
        c->next = head_, c->used = 0, c->cap = cap;
        head_ = c;
    }
    char* p = reinterpret_cast<char*>(head_) + hdr + head_->used;
    head_->used += n;
    __builtin_memset(p, 0, n);
    return p;
}

namespace {
// target of the writes after an allocation failed, the attempt fails with kMemoryMsg
alignas(16) unsigned char lost[sizeof(Instr) > sizeof(Value) ? sizeof(Instr) : sizeof(Value)];
void* lost_object() {
    __builtin_memset(lost, 0, sizeof(lost));
    return lost;
}
} // namespace

Value* value_create(Ctx& ctx, Prec prec) {
    Value* v = ctx.mem->make<Value>();
    if (!v) {
        error(ctx, kMemoryMsg);
        v = static_cast<Value*>(lost_object());
        v->reg = v->half = -1;
        return v;
    }
    v->index = ctx.num_values++;
    v->prec = prec;
    v->reg = -1;
    v->half = -1;
    v->fwd_batch = -1;
    return v;
}

Instr* instr_create(Ctx& ctx, InstrType type) {
    Instr* i = ctx.mem->make<Instr>();
    if (!i) {
        error(ctx, kMemoryMsg);
        i = static_cast<Instr*>(lost_object());
        i->type = type;
        return i;
    }
    i->type = type;
    i->index = ctx.num_instrs++;
    ctx.instrs.push(i);
    return i;
}

// deterministic perturbation of a priority by seed and instruction
uint32_t jitter(uint32_t seed, uint32_t index, uint32_t range) {
    uint32_t h = (seed * 0x9e3779b1u) ^ (index * 0x85ebca77u);
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    return seed ? h % range : 0;
}

} // namespace gfp

uint32_t fp20_from_float(float f) {
    uint32_t u = __builtin_bit_cast(uint32_t, f);
    uint32_t sign = u >> 31, mant = u & 0x7fffff;
    int exp = (u >> 23) & 0xff;
    // NaN constants (normalize(vec2(0.0)) folded) become 0 as GL converts NaN colours; the hardware stores 1.0
    if (exp == 0xff && mant) return 0;
    if (exp == 0xff) return sign << 19 | 0x3f << 13;
    if (exp == 0) return sign << 19;
    mant += 0x1ff + ((mant >> 10) & 1);
    if (mant & 0x800000) mant = 0, exp++;
    exp = exp - 127 + 31;
    if (exp <= 0) return sign << 19;
    if (exp >= 0x3f) return sign << 19 | 0x3e << 13 | 0x1fff;
    return sign << 19 | uint32_t(exp) << 13 | mant >> 10;
}

float fp20_to_float(uint32_t v) {
    uint32_t sign = (v >> 19) & 1, exp = (v >> 13) & 0x3f, mant = v & 0x1fff;
    if (!exp && !mant) return sign ? -0.0f : 0.0f;
    exp = exp == 0x3f ? 0xff : exp + 127 - 31;
    return __builtin_bit_cast(float, sign << 31 | exp << 23 | mant << 10);
}

uint32_t fx10_from_float(float f) {
    if (gpu::fmath::isnan(f)) return 0;
    float c = f < -2.0f ? -2.0f : f > 2.0f ? 2.0f : f;
    float s = c * 256.0f;
    // round half away from zero (lroundf)
    int v = int(s < 0.0f ? s - 0.5f : s + 0.5f);
    v = v < -512 ? -512 : v > 511 ? 511 : v;
    return uint32_t(v) & 0x3ff;
}

float fx10_to_float(uint32_t v) {
    int i = int(v & 0x3ff);
    return float(i & 0x200 ? i - 0x400 : i) / 256.0f;
}

namespace {

using namespace gfp;

template <class T> constexpr T max2(T a, T b) { return a > b ? a : b; }
template <class T> constexpr T min2(T a, T b) { return a < b ? a : b; }
template <class T, size_t N> constexpr uint32_t count(const T (&)[N]) { return N; }

bool same(const char* a, const char* b) {
    if (a == b) return true;
    if (!a || !b) return false;
    while (*a && *a == *b) ++a, ++b;
    return *a == *b;
}

// in order lookahead windows tried one after the other, then a few with fused MADs for programs too long
constexpr uint32_t in_order_windows[] = {48, 40, 32, 64, 24};
constexpr uint32_t fuse_windows[] = {48, 40, 32, 44, 36, 52};
// then fused and in order with early kills (NVIDIA): helps model shaders, not the world
constexpr uint32_t kill_windows[] = {32, 40, 48, 24};
// last, in order with planned spills: window and registers kept free
constexpr struct {
    uint8_t window, free;
} plan_passes[] = {{40, 10}, {40, 6}, {32, 6}, {48, 8}, {36, 3}, {56, 4}};

// search variants: bit 0 shared lookup coordinates, bit 1 pair preserving placement, bit 2 folded copies,
// then the ALU register reserve, then the seed
constexpr uint32_t reserves[] = {0, 6, 8};
constexpr uint32_t kNumPlacements = 8 * count(reserves);
constexpr uint32_t kVariantReinterpolate = 0x8000; // lookups interpolate shared varying coordinates again
constexpr uint32_t kVariantLateLanes = 0x4000;     // colour lanes wait for the other lanes' trees

// The default search: the variant/pass pairs giving the fewest EXECs for every Q3 GL2 variant the grate
// replay tools found (a greedy cover of all exhaustive results with 4 seeds), each with all row counts
constexpr struct {
    uint16_t variant;
    uint8_t pass;
} portfolio[] = {
    {2, 0}, {24, 16}, {78, 1}, {26, 13}, {78, 11}, {10, 0}, {2, 5}, {72, 15}, {0, 11}, {31, 0}, {32, 14},
    {kVariantReinterpolate | 72, 15}, {kVariantReinterpolate | 2, 0}, {kVariantReinterpolate | 24, 16},
    {2, 20}, {10, 20}, {kVariantLateLanes | 2, 20},
};

constexpr uint32_t ordered_passes() { return 5 + count(in_order_windows) + count(fuse_windows) + count(kill_windows); }
// then the five base passes again with fused MADs, without program order
constexpr uint32_t fused_passes() { return ordered_passes() + 5; }
constexpr uint32_t num_passes() { return fused_passes() + count(plan_passes); }

// passes keeping bounded highp results as fx10: lossy (gles-test spill-fp20)
bool pass_demotes(uint32_t pass) {
    if (pass >= fused_passes()) return false;
    if (pass >= ordered_passes()) return pass - ordered_passes() >= 3;
    return pass >= 3;
}

struct Compiler {
    const gpu::shader::Module& m;
    const Key& key;
    const Search& opt;
    Program prog; // scratch of the attempts
    Program found;
    bool have = false;
    uint32_t budget = 0; // attempts left: a program no pass fits fails in seconds, not minutes
};

void init_ctx(Ctx& ctx, Compiler& c, Arena& mem) {
    ctx.key = &c.key;
    ctx.prog = &c.prog;
    ctx.mem = &mem;
    ctx.pack = 2;
    ctx.force_spill = c.opt.force_spill;
}

// one compile attempt, the program in c.prog on success
bool attempt(Compiler& c, uint32_t variant, uint32_t pass, uint32_t rows, uint32_t chunks, const char** msg) {
    if (!c.budget) {
        *msg = kPressureMsg;
        return false;
    }
    c.budget--;

    bool reinterpolate = variant & kVariantReinterpolate, late_lanes = variant & kVariantLateLanes;
    variant &= ~(kVariantReinterpolate | kVariantLateLanes);
    constexpr uint32_t num_windows = count(in_order_windows), num_fuse = count(fuse_windows);
    // fused base passes: the critical path order with fused MADs
    bool plan = pass >= fused_passes();
    bool fused_base = !plan && pass >= ordered_passes();
    uint32_t op = plan ? 0 : pass;
    uint32_t base = fused_base ? pass - ordered_passes() : op;

    Arena mem;
    Ctx ctx;
    init_ctx(ctx, c, mem);
    ctx.conservative = base >= 1;
    ctx.ipl_per_use = base >= 2;
    ctx.lowp_demote = pass_demotes(pass);
    ctx.remat = base >= 4;
    ctx.in_order = !fused_base && op >= 5;
    ctx.window = fused_base || op < 5               ? 0
                 : op < 5 + num_windows            ? in_order_windows[op - 5]
                 : op < 5 + num_windows + num_fuse ? fuse_windows[op - 5 - num_windows]
                                                   : kill_windows[op - 5 - num_windows - num_fuse];
    ctx.fuse = fused_base || op >= 5 + num_windows;
    ctx.early_kill = !fused_base && op >= 5 + num_windows + num_fuse;
    ctx.share_coords = variant & 1;
    ctx.spread_tex = variant & 2;
    ctx.reinterpolate = reinterpolate;
    ctx.late_lanes = late_lanes;
    ctx.fold_copies = variant & 4;
    ctx.alu_reserve = reserves[(variant / 8) % count(reserves)];
    ctx.seed = variant / kNumPlacements;
    ctx.max_chunks = chunks;

    // planned: interpolation per use, in order, spills planned
    if (plan) {
        uint32_t i = pass - fused_passes();
        ctx.conservative = ctx.remat = ctx.fuse = ctx.early_kill = ctx.lowp_demote = false;
        ctx.ipl_per_use = ctx.in_order = ctx.plan = true;
        ctx.window = plan_passes[i].window;
        ctx.spill_free = plan_passes[i].free;
    }

    c.prog = Program{};
    c.prog.alu_buffer_size = rows;
    bool ok = from_ir(ctx, c.m) && schedule(ctx);
    if (mem.failed()) ok = false, error(ctx, kMemoryMsg);
    *msg = ctx.error;
    return ok;
}

// keeps the program with the fewest EXECs, then ALU packets
void keep_better(Compiler& c) {
    if (c.have && (c.prog.num_exec > c.found.num_exec ||
                   (c.prog.num_exec == c.found.num_exec && c.prog.num_alu >= c.found.num_alu)))
        return;
    c.found = static_cast<Program&&>(c.prog);
    c.have = true;
}

// fewer spill rows first, then keep_better
void keep_fewer_spills(Compiler& c) {
    if (c.prog.spill_rows > c.found.spill_rows) return;
    if (c.prog.spill_rows < c.found.spill_rows) {
        c.found = static_cast<Program&&>(c.prog);
        return;
    }
    keep_better(c);
}

// a register shortage is reported over a longer attempt
void note_error(const char** best, const char* msg) {
    if (msg && (!*best || same(msg, kPressureMsg))) *best = msg;
}

bool retryable(const char* msg) { return msg && (same(msg, kPressureMsg) || same(msg, kLengthMsg)); }

// the configurations for programs of up to chunks chunks; false on an error other attempts can't fix
bool search(Compiler& c, uint32_t chunks, bool portfolio_only, bool lossless, uint32_t min_rows, const char** best) {
    const char* msg = nullptr;

    if (portfolio_only) {
        for (const auto& p : portfolio) {
            if (lossless && pass_demotes(p.pass)) continue;
            for (uint32_t rows = min_rows; rows <= kMaxRows; ++rows) {
                if (attempt(c, p.variant, p.pass, rows, chunks, &msg)) keep_better(c);
                else if (!retryable(msg)) return *best = msg, false;
                else note_error(best, msg);
            }
        }
        return true;
    }

    // more rows only help with register pressure, a second pass trades parallel lookups for registers, a third
    // interpolates per use, a fourth keeps bounded results as fx10, a fifth recomputes per use, a sixth
    // schedules in program order; the planned passes all run once reached, the shortest program wins
    for (uint32_t pass = 0; pass < num_passes() && (!c.have || pass > fused_passes()); ++pass) {
        bool all = pass >= fused_passes();
        for (uint32_t rows = 1; (all || !c.have) && rows <= kMaxRows; ++rows) {
            if (attempt(c, 0, pass, rows, chunks, &msg)) keep_better(c);
            else if (!retryable(msg)) return *best = msg, false;
            else note_error(best, msg);
        }
    }
    return true;
}

// register demand of the planned pass's translation, in register halves
uint32_t program_demand(Compiler& c) {
    Arena mem;
    Ctx ctx;
    init_ctx(ctx, c, mem);
    ctx.ipl_per_use = ctx.in_order = ctx.plan = true;
    ctx.window = plan_passes[0].window;
    ctx.max_chunks = 1;
    c.prog = Program{};
    c.prog.alu_buffer_size = kMaxRows;
    uint32_t peak = 0;
    if (from_ir(ctx, c.m)) peak = program_pressure(ctx);
    return peak;
}

// One pass as other Mesa compilers: the row count from the register demand, the fused pass, the planned pass
// as fallback, chunks as needed, more rows only when nothing fits (Q3 GL2: ~1.2 attempts, full search ~500)
bool compile_fast(Compiler& c, uint32_t first_chunks, uint32_t max_chunks, const char** msg, uint32_t* min_rows) {
    // neither strategy demotes highp values to fx10 (lossy: gles-test spill-fp20, frontface-cull); the planned
    // pass rendered glsl-kwin-blur-1 wrong on hardware although the simulator agrees, the fused pass is right
    constexpr struct {
        uint16_t variant;
        uint8_t pass;
    } strategies[] = {{16386, 0}, {0, 0}};
    uint32_t peak = program_demand(c);
    uint32_t first = min2(max2((peak + 5) / 6, 1u), kMaxRows);
    *min_rows = first;

    for (uint32_t rows = first; rows <= kMaxRows; ++rows) {
        for (uint32_t i = 0; i < count(strategies); ++i) {
            uint32_t pass = i ? fused_passes() : ordered_passes();
            for (uint32_t chunks = first_chunks; chunks <= max_chunks; ++chunks) {
                if (attempt(c, strategies[i].variant, pass, rows, chunks, msg)) {
                    keep_better(c);
                    // spills in three chunks read wrong on hardware (piglit fs-sign-times-abs: 148 EXEC, 14 spill
                    // rows); the in-order passes finish the work they start in a chunk
                    if (c.found.num_chunks >= 3 && c.found.spill_rows) {
                        for (uint32_t p = 5; p < 5 + count(in_order_windows); ++p)
                            if (attempt(c, 0, p, rows, chunks, msg)) keep_fewer_spills(c);
                    }
                    return true;
                }
                // more chunks only help programs that are too long
                if (!same(*msg, kLengthMsg)) break;
            }
        }
    }
    return false;
}

// the planned passes keep highp values and render right since private lookup coordinates (glsl-kwin-blur-1/2)
void improve_planned(Compiler& c, uint32_t chunks, uint32_t min_rows) {
    constexpr uint16_t variants[] = {0, 2};
    const char* msg = nullptr;
    for (uint32_t p = fused_passes(); p < num_passes(); ++p)
        for (uint16_t v : variants)
            for (uint32_t rows = min_rows; rows <= kMaxRows; ++rows) {
                if (attempt(c, v, p, rows, chunks, &msg)) keep_better(c);
                else if (!retryable(msg)) return;
            }
}

} // namespace

bool compile(const gpu::shader::Module& fs, const Key& key, Program& out, const char** why, const Search& opt) {
    Compiler c{fs, key, opt, {}, {}, false, 0};
    const char* msg = nullptr;
    uint32_t max_chunks = min2(max2(opt.max_chunks, 1u), kMaxChunks);
    uint32_t budget = opt.full ? ~0u : opt.attempts;
    uint32_t min_rows = 1;

    // up to three chunks first, more only when none fits three (spills across chunks relieve register
    // pressure too: piglit glsl-fs-raytrace-bug27060 in 4)
    const uint32_t limits[2] = {min2(max_chunks, 3u), max_chunks};
    for (uint32_t stage = 0, first = 1; stage < 2 && !c.have && first <= limits[stage]; first = limits[stage++] + 1) {
        if (stage && !retryable(msg)) break;
        // each stage has its attempt budget, past three chunks a third: those schedule long programs, fail late
        c.budget = stage ? budget / 3 : budget;
        if (!opt.full) compile_fast(c, first, limits[stage], &msg, &min_rows);
        // the portfolio and the planned passes up to the same chunk count may find a shorter program or one in
        // fewer chunks (Q3 GL2 world shader with constant alpha: 128 -> 88 EXEC)
        if (!opt.full && c.have) {
            for (uint32_t chunks = 1, n = c.found.num_chunks; chunks <= n; ++chunks) {
                search(c, chunks, true, true, min_rows, &msg);
                improve_planned(c, chunks, min_rows);
            }
        }
        // the portfolio at every chunk count first, then every pass; past three chunks the portfolio only
        for (uint32_t phase = 0; phase < (stage ? 1u : 2u) && !c.have; ++phase)
            for (uint32_t chunks = first; !c.have && chunks <= limits[stage]; ++chunks)
                if (!search(c, chunks, !phase, false, min_rows, &msg)) break;
    }

    if (c.have) {
        out = static_cast<Program&&>(c.found);
        return true;
    }
    if (why) *why = msg ? msg : "fragment shader compilation failed";
    return false;
}

namespace {

uint32_t bits(uint64_t w, uint32_t lo, uint32_t hi) { return uint32_t((w >> lo) & ((1ull << (hi - lo + 1)) - 1)); }

void print_float(gpu::Vec<char>& o, float f) {
    if (f < 0.0f) o.fmt("-"), f = -f;
    if (f >= 4294967296.0f) {
        o.fmt("big");
        return;
    }
    uint32_t i = uint32_t(f);
    uint32_t frac = uint32_t((f - float(i)) * 1000000.0f + 0.5f);
    if (frac >= 1000000) ++i, frac -= 1000000;
    o.fmt("%u", i);
    if (!frac) return;
    char d[7];
    for (int k = 5; k >= 0; --k) d[k] = char('0' + frac % 10), frac /= 10;
    int n = 6;
    while (n > 1 && d[n - 1] == '0') --n;
    d[n] = 0;
    o.fmt(".%s", d);
}

void print_reg(gpu::Vec<char>& o, uint32_t reg, bool x10, bool high) {
    const char* sub = x10 ? (high ? ".h" : ".l") : "";
    if (reg < 16) o.fmt("r%u%s", reg, sub);
    else if (reg < 24) o.fmt("g%u%s", reg - 16, sub);
    else if (reg < 28) o.fmt("alu%u%s", reg - 24, sub);
    else if (reg < 31) o.fmt("imm%u%s", reg - 28, sub);
    else if (reg == 31) o.fmt("#%u", high);
    else if (reg < 64) o.fmt("u%u%s", reg - 32, sub);
    else if (reg < 72) o.fmt("cr%u", (reg - 64) * 2 + high);
    else if (reg == 72) o.fmt("posx");
    else if (reg == 73) o.fmt("posy");
    else if (reg == 75) o.fmt("pface");
    else if (reg == 76) o.fmt("kill");
    else o.fmt("reg%u", reg);
}

void print_alu(gpu::Vec<char>& o, uint32_t hi, uint32_t lo) {
    static const char* const ops[4] = {"MAD", "MIN", "MAX", "CSEL"};
    static const char* const cc[4] = {"", " (eq)", " (gt)", " (ge)"};
    static const char* const scale[4] = {"", " (x2)", " (x4)", " (/2)"};
    uint64_t w = uint64_t(hi) << 32 | lo;
    uint32_t dst = bits(w, 47, 53), mask = bits(w, 45, 46);

    if (hi == 0x000fe7e8 && lo == 0x3e41f200) {
        o.fmt("NOP\n");
        return;
    }
    o.fmt("%s  ", bits(w, 59, 59) && !bits(w, 62, 63) ? "MUL" : ops[bits(w, 62, 63)]);
    if (dst == 76) {
        o.fmt("kill");
    } else if (dst >= 32 && dst < 64) {
        o.fmt("u%u.%c%c", dst - 32, "*l"[mask & 1], "*h"[mask >> 1]);
    } else if (dst >= 64 && dst < 72) {
        o.fmt("cr%u", (dst - 64) * 2 + (mask >> 1));
    } else {
        if (dst == 31) o.fmt("lp");
        else print_reg(o, dst, false, false);
        o.fmt(".%c%c", "*l"[mask & 1], "*h"[mask >> 1]);
    }
    for (uint32_t i = 0; i < 3; ++i) {
        uint32_t f = 32 - 13 * i;
        o.fmt(", %s%s", bits(w, f + 1, f + 1) ? "-" : "", bits(w, f + 2, f + 2) ? "abs(" : "");
        print_reg(o, bits(w, f + 6, f + 12), bits(w, f + 3, f + 3), bits(w, f + 5, f + 5));
        o.fmt("%s%s%s", bits(w, f + 2, f + 2) ? ")" : "", bits(w, f, f) ? " * 2" : "", bits(w, f + 4, f + 4) ? " - 1" : "");
    }
    if (bits(w, 2, 2))
        o.fmt(", %s%s%s%s", bits(w, 1, 1) ? "abs(" : "", bits(w, 5, 5) ? "rC" : "rB",
              bits(w, 0, 0) ? (bits(w, 4, 4) ? ".h" : ".l") : "", bits(w, 1, 1) ? ")" : "");
    o.fmt("%s%s%s%s%s\n", bits(w, 60, 60) ? " (this)" : "", bits(w, 61, 61) ? " (other)" : "", cc[bits(w, 54, 55)],
          scale[bits(w, 57, 58)], bits(w, 56, 56) ? " (sat)" : "");
}

void print_mfu(gpu::Vec<char>& o, uint32_t hi, uint32_t lo) {
    static const char* const sfu[16] = {"NOP", "rcp", "rsq", "lg2", "ex2", "sqrt", "sin", "cos",
                                        "frc", "preex2", "presin", "precos", "?", "?", "?", "?"};
    static const char* const src[16] = {"r0", "r1", "r2", "r3", "?", "?", "?", "?", "?", "?", "sfu", "bar0", "bar1", "?", "?", "?"};
    uint64_t w = uint64_t(hi) << 32 | lo;

    o.fmt("\tMFU:\tsfu: ");
    if (bits(w, 54, 57)) o.fmt("%s r%u", sfu[bits(w, 54, 57)], bits(w, 58, 63));
    else o.fmt("NOP");
    // mul fields: source a, source b, destination (1 bar, 4.. row r0..)
    for (uint32_t m = 0; m < 2; ++m) {
        uint32_t f = bits(w, 32 + m * 11, 42 + m * 11), dst = f >> 8;
        if (!f) continue;
        o.fmt("\n\t\tmul%u: ", m);
        if (dst == 1) o.fmt("bar");
        else o.fmt("r%u", dst - 4);
        o.fmt(", %s, %s", src[f & 0xf], src[(f >> 4) & 0xf]);
    }
    o.fmt("\n\t\tipl: ");
    for (uint32_t k = 0; k < 4; ++k) {
        uint32_t op = bits(w, k * 7 + 1, k * 7 + 2);
        if (op) o.fmt("t%u.%s", bits(w, k * 7 + 3, k * 7 + 6), op == 1 ? "fp20" : "fx10");
        else if (bits(w, k * 7, k * 7)) o.fmt("sat(NOP)");
        else o.fmt("NOP");
        o.fmt(k < 3 ? ", " : "\n");
    }
}

} // namespace

void disassemble(const Program& p, gpu::Vec<char>& o) {
    o.fmt("pseq_to_dw_exec_nb = %u\nalu_buffer_size = %u\n\n.asm\n", p.pseq_to_dw_exec_nb, p.alu_buffer_size);
    for (uint32_t e = 0; e < p.num_exec; ++e) {
        uint32_t mfu = p.mfu_sched[e] >> 2, nmfu = p.mfu_sched[e] & 3;
        uint32_t alu = p.alu_sched[e] >> 2, nalu = p.alu_sched[e] & 3;
        uint32_t tex = p.tex[e], dw = p.dw[e];

        o.fmt("EXEC\n");
        if (p.pseq[e]) o.fmt("\tPSEQ:\t0x%08x\n", p.pseq[e]);
        for (uint32_t i = 0; i < nmfu; ++i) print_mfu(o, p.mfu[(mfu + i) * 2], p.mfu[(mfu + i) * 2 + 1]);
        if (tex & (1u << 10)) {
            uint32_t src = (tex >> 4) & 1, dst = (tex >> 5) & 1;
            o.fmt("\tTEX:\t%s r%u, r%u, tex%u, %s%s\n", tex & (1u << 12) ? "txb" : "tex", dst * 2, dst * 2 + 1, tex & 15,
                  src ? "r2, r3, r0" : "r0, r1, r2", tex & (1u << 12) ? (src ? ", r1" : ", r3") : "");
        }
        for (uint32_t i = 0; i < nalu; ++i) {
            const uint32_t* pk = &p.alu[(alu + i) * 8];
            bool imms = false;
            // ALU0..2 reading imm0..2 turn ALU3 into the immediates
            for (uint32_t k = 0; k < 3; ++k) {
                uint64_t w = uint64_t(pk[k * 2]) << 32 | pk[k * 2 + 1];
                for (uint32_t f = 6; f <= 32; f += 13) imms |= bits(w, f + 6, f + 12) >= 28 && bits(w, f + 6, f + 12) < 31;
            }
            o.fmt("\tALU:\n");
            for (uint32_t k = 0; k < 4; ++k) {
                uint64_t w = uint64_t(pk[k * 2]) << 32 | pk[k * 2 + 1];
                o.fmt("\t\tALU%u:\t", k);
                if (k == 3 && imms) {
                    w = uint64_t(pk[7]) << 32 | pk[6];
                    for (uint32_t n = 0; n < 3; ++n) {
                        o.fmt("%simm%u = ", n ? ", " : "", n);
                        print_float(o, fp20_to_float(bits(w, 4 + 20 * n, 23 + 20 * n)));
                    }
                    o.fmt("\n");
                    continue;
                }
                print_alu(o, pk[k * 2], pk[k * 2 + 1]);
            }
        }
        if ((dw & 1) && (dw & (1u << 10))) o.fmt("\tDW:\tstore stencil\n");
        else if (dw & 1) o.fmt("\tDW:\tstore rt%u, r%u, r%u\n", (dw >> 2) & 15, (dw >> 15) & 1 ? 2 : 0, (dw >> 15) & 1 ? 3 : 1);
        else if (dw) o.fmt("\tDW:\tspill r%u, row %u\n", (dw >> 10) & 3, dw >> 14);
        o.fmt(";\n");
    }
    for (uint32_t k = 0; k < max2(p.num_chunks, 1u) && p.consts.size() >= (k + 1) * kNumConsts * 2; ++k) {
        for (uint32_t i = 0; i < kNumConsts; ++i) {
            const Const& c = p.constant(k, i, 0);
            if (c.type == ConstType::kUniform) o.fmt("// chunk %u u%u = uniform dword %u\n", k, i, c.offset);
            else if (c.type == ConstType::kImmediate) {
                o.fmt("// chunk %u u%u = ", k, i);
                print_float(o, c.value);
                o.fmt("\n");
            } else if (c.type != ConstType::kUnused) o.fmt("// chunk %u u%u = driver value %u:%u\n", k, i, uint32_t(c.type), c.offset);
        }
    }
    for (uint32_t i = 0; i < p.varyings.size(); ++i) {
        const Varying& v = p.varyings[i];
        o.fmt("// t%u.%c <- sem %u[%u].%c %s%s\n", v.tram_row, "xyzw"[v.tram_comp & 3], uint32_t(semantic_sem(v.semantic)),
              semantic_index(v.semantic), "xyzw"[v.component & 3],
              v.type == Tram::kFp20 ? "fp20" : v.type == Tram::kFx10Low ? "fx10.l" : "fx10.h", v.flat ? " flat" : "");
    }
}

} // namespace fb::tegra::fp
