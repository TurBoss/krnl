// Tegra fragment processor compiler: internal IR, pass options and the shared helpers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nvidia-tegra/fp/fp.h"

// Pipeline model (grate docs, grate assembler and NVIDIA cgc output):
// - A program runs in batches of B "EXEC" slots, B = alu_buffer_size. Each slot s owns register row s
//   (r4s..r4s+3). Within a batch the stages run stage-major: all PSEQ, MFU, TEX slots, then the ALU packets
//   of all slots back to back, then DW.
// - MFU interpolation (var k -> row register k), SFU (in place), TEX and DW address the slot's own row,
//   the ALU addresses r0..r(4B-1) absolutely.
// - aluN reads slot N of the previous ALU packet of the same batch. An ALU register write is readable two
//   packets later or in the next batch.
namespace fb::tegra::fp::gfp {

using gpu::Vec;

constexpr uint32_t kRowRegs = 4, kMaxRegs = kMaxRows * kRowRegs;
// condition registers 64..71, two fx10 booleans each, after the row registers
constexpr uint32_t kNumCr = 8, kRegCr = 64, kFirstCr = 4;
constexpr uint32_t kPacketsPerSlot = 3;

// ALU register file indices
constexpr uint32_t reg_alu_result(uint32_t n) { return 24 + n; }
// ALU3 traded for three immediates of its packet (grate docs, NVIDIA cgc)
constexpr uint32_t reg_imm(uint32_t n) { return 28 + n; }
constexpr uint32_t kPacketImms = 3, kRegLowp = 31;
constexpr uint32_t reg_uniform(uint32_t n) { return 32 + n; }
// an ALU write to u0 is shared in the 2x2 quad, pixel n reads back as u(8n) (NVIDIA cgc for dFdx / dFdy)
constexpr uint32_t kRegQuadWrite = 32;
constexpr uint32_t reg_quad(uint32_t n) { return 32 + 8 * n; }
constexpr uint32_t kRegPosX = 72, kRegPosY = 73, kRegFace = 75, kRegKill = 76;

enum SfuOp : uint8_t {
    kSfuRcp = 1, kSfuRsq = 2, kSfuLg2 = 3, kSfuEx2 = 4, kSfuSqrt = 5, kSfuSin = 6, kSfuCos = 7, kSfuFrc = 8,
    kSfuPreEx2 = 9, kSfuPreSin = 10, kSfuPreCos = 11,
};

enum AluOp : uint8_t {
    kMad = 0, kMin = 1, kMax = 2,
    kCsel = 3, // (a < 0) ? b : c * d
};

enum Cc : uint8_t {
    kCcNone = 0,
    kCcEq = 1, // result == 0 ? 1.0 : 0.0
    kCcGt = 2,
    kCcGe = 3,
};

enum Prec : uint8_t { kFp20, kFx10 };

struct Instr;

constexpr uint32_t kMaxTerms = 4;

struct Value {
    uint32_t index;
    Prec prec;
    Instr* def;
    uint32_t uses;

    // scheduling state
    int reg;  // absolute register, -1 when not resident
    int half; // -1 fp20, 0 low or 1 high fx10 half
    uint32_t written_batch;
    uint32_t written_packet; // batch-relative packet of an ALU write
    uint32_t written_slot;
    bool written_by_alu;
    int fwd_batch, fwd_packet, fwd_slot;
    bool store_lane;    // placed by a colour store
    bool tex_coord;     // consumed in place by a TEX
    bool cond;          // 0.0 / 1.0 boolean held in a condition register
    bool spilled;       // in spill row spill_row of render target 4
    bool spill_pending; // stored this batch, the register frees next batch
    bool reloaded;      // PSEQ load: readable from the next batch on
    uint32_t spill_row;
    uint32_t store;     // colour buffer of the store lane
    Instr** users;      // ALU, TEX and SFU consumers in program order
    uint32_t num_users;
};

enum class SrcKind : uint8_t {
    kNone,
    kValue,
    kConst, // constant register, see Program::consts
    kZero,
    kOne,
    kPosX,
    kPosY,
    kFace,
    kQuad, // value of quad pixel const_reg (0 TL, 1 TR, 2 BL, 3 BR)
    kImm,  // immediate, embedded in ALU3 or in a constant register
};

struct Src {
    SrcKind kind = SrcKind::kNone;
    Value* value = nullptr;
    uint32_t const_reg = 0;
    uint32_t const_half = 0; // 0 fp20 / low, 1 high
    bool const_fx10 = false;
    float imm = 0.0f;
    bool neg = false, abs = false, x2 = false;
};

enum class InstrType : uint8_t {
    kIpl,
    kSfu,
    kTex,
    kFbLoad, // PSEQ destination pixel read
    kZFetch, // MFU fragment depth fetch into row register 3
    kAlu,
    kStore,
};

struct Term {
    Src a, b;
};

struct Instr {
    Instr *prev, *next;
    bool linked;
    InstrType type;
    uint32_t index;
    bool scheduled;
    uint32_t depth; // longest path to the colour store
    uint32_t order; // position in the program

    struct Ipl {
        uint32_t semantic; // Sem << 8 | index
        uint32_t component[2];
        bool flat;
        Value* dst[2]; // fp20: dst[0], fx10 pair: low, high
    };
    struct Sfu {
        SfuOp op;
        Value* src;
        Value* dst;
    };
    struct Tex {
        uint32_t sampler;
        // projective (2) and cube (10, face setup) lookups: s, t, q or r in row registers 0..2, the bias in
        // 3, the MFU of the TEX slot runs rcp with this register field and scales s and t
        uint32_t rcp_reg;
        Value* coord[3];
        Value* bias;
        Value* dst[4];
    };
    struct Alu {
        AluOp op;
        // MAD: sum of a*b terms, MIN/MAX: op(t0.a * t0.b, t1.a * t1.b), CSEL: (t0.a < 0) ? t0.b : t1.a * t1.b
        Term term[kMaxTerms];
        uint32_t num_terms;
        Cc cc;
        bool sat;
        bool kill;
        bool quad_write; // dst is the quad exchange value
        uint32_t scale;  // 0 none, 1 x2, 2 x4, 3 /2
        Value* dst;
    };
    struct FbLoad {
        Value* dst[4]; // fx10, in DW lane order
        uint32_t cbuf;
    };
    struct ZFetch {
        Value* dst[2]; // fx10 low and high 10 bits of the depth
    };
    struct Store {
        Value* lane[4]; // in DW lane order
        uint32_t cbuf;
    };
    union {
        Ipl ipl;
        Sfu sfu;
        Tex tex;
        Alu alu;
        FbLoad fbload;
        ZFetch zfetch;
        Store store;
    };
};

// Instructions in program order
struct List {
    Instr *first = nullptr, *last = nullptr;
    void push(Instr* i) {
        i->prev = last, i->next = nullptr, i->linked = true;
        (last ? last->next : first) = i;
        last = i;
    }
    void remove(Instr* i) {
        if (!i->linked) return;
        (i->prev ? i->prev->next : first) = i->next;
        (i->next ? i->next->prev : last) = i->prev;
        i->prev = i->next = nullptr, i->linked = false;
    }
    void insert_before(Instr* i, Instr* at) {
        i->next = at, i->prev = at->prev, i->linked = true;
        (at->prev ? at->prev->next : first) = i;
        at->prev = i;
    }
    void splice(List& o) {
        if (!o.first) return;
        if (last) last->next = o.first, o.first->prev = last;
        else first = o.first;
        last = o.last;
        o.first = o.last = nullptr;
    }
};

// Zeroed bump allocation, all freed at once
class Arena {
public:
    Arena() = default;
    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;
    ~Arena();
    void* alloc(size_t n);
    template <class T> T* make() { return static_cast<T*>(alloc(sizeof(T))); }
    template <class T> T* array(size_t n) { return static_cast<T*>(alloc(sizeof(T) * (n ? n : 1))); }
    bool failed() const { return failed_; }

private:
    struct Chunk {
        Chunk* next;
        size_t used, cap;
    };
    Chunk* head_ = nullptr;
    bool failed_ = false;
};

// [0] fp20 or fx10 low half, [1] fx10 high half
struct VConst {
    Const h[2];
};

struct Ctx {
    const Key* key = nullptr;
    Program* prog = nullptr;
    Arena* mem = nullptr;
    bool conservative = false; // one texel result alive at a time, for register pressure
    bool ipl_per_use = false;  // interpolate a varying again for every use, for register pressure
    bool lowp_demote = false;  // store bounded ALU results as fx10, for register pressure
    bool remat = false;        // recompute varying based ALU results per use, for register pressure
    bool in_order = false;     // prefer program order over the critical path, for register pressure
    uint32_t window = 0;       // in order: lookahead past the oldest unscheduled instruction
    bool plan = false;         // in order: spill values used past the window, reload them as it nears
    bool fuse = false;         // fold single use products into their sums: shorter, more registers
    bool early_kill = false;   // kill once the condition is known, not with the colour
    uint32_t seed = 0;         // nonzero: perturbed ordering and priorities
    bool share_coords = false; // lookups at the same coordinates read them in place
    bool reinterpolate = false; // lookups interpolate shared varying coordinates again
    bool late_lanes = false;   // colour lanes wait for the other lanes' trees
    uint32_t alu_reserve = 0;  // free registers only freeing ALU instructions take
    bool spread_tex = false;   // lookup coordinates in the least loaded row
    bool fold_copies = false;  // single use results written to their copies
    uint32_t pack = 2;         // in order: chain packets while budget >= ALU left / pack
    bool force_spill = false;  // testing: spill a register every batch it can
    uint32_t max_chunks = 1;   // program sequencer chunks the program may take
    uint32_t spill_free = 0;   // registers kept free by spilling the farthest used

    List instrs;
    uint32_t num_instrs = 0;
    uint32_t num_values = 0;

    // constants by virtual register, each chunk maps its own onto the 32 hardware registers
    Vec<VConst> vconsts;

    // colour stores, then the gl_FragDepth store (index nr_cbufs)
    Instr* store[kMaxRts + 1] = {};
    Instr* fbload[kMaxRts] = {};
    uint32_t nr_cbufs = 0;
    uint32_t nr_stores = 0;
    Instr* zfetch = nullptr;
    bool uses_quad = false; // constant registers 0, 8, 16, 24 hold the quad values
    Vec<Instr*> kills;

    // TRAM components in use, bit (row * 4 + comp)
    uint64_t tram_used = 0;

    const char* error = nullptr;
    bool debug = false;
};

inline bool error(Ctx& ctx, const char* msg) {
    if (!ctx.error) ctx.error = msg;
    return false;
}

extern const char* const kPressureMsg;
extern const char* const kLengthMsg;
extern const char* const kMemoryMsg;

Value* value_create(Ctx& ctx, Prec prec);
Instr* instr_create(Ctx& ctx, InstrType type);
uint32_t jitter(uint32_t seed, uint32_t index, uint32_t range);

inline uint32_t tex_num_coords(const Instr* tex) { return tex->tex.rcp_reg ? 3 : 2; }

// coordinate or bias that reads row register k of a projective or cube lookup
inline Value* cube_operand(const Instr* tex, uint32_t k) { return k < 3 ? tex->tex.coord[k] : tex->tex.bias; }

inline bool tex_reads(const Instr* tex, const Value* v) {
    for (uint32_t i = 0; i < tex_num_coords(tex); ++i)
        if (tex->tex.coord[i] == v) return true;
    return tex->tex.bias == v;
}

inline Src src_value(Value* v) {
    Src s;
    s.kind = SrcKind::kValue, s.value = v;
    return s;
}

inline Src src_special(SrcKind kind) {
    Src s;
    s.kind = kind;
    return s;
}

Term term(Src a, Src b);
Src neg(Src s);
Instr* alu(Ctx& ctx, AluOp op, Cc cc, bool sat, uint32_t num_terms, const Term* terms, Prec prec);
Src alu2(Ctx& ctx, AluOp op, Cc cc, bool sat, Term t0, Term t1);
Src mov(Ctx& ctx, Src s, bool sat, Prec prec);
// destination pixel of a colour buffer, loaded once as fx10 lanes in DW order
Instr* fbload(Ctx& ctx, uint32_t cbuf);

// Translation of the krnl shader IR into ctx.instrs, ending with finish()
bool from_ir(Ctx& ctx, const gpu::shader::Module& m);
// default store, store order and the passes over the translated program the options ask for
bool finish(Ctx& ctx);
bool schedule(Ctx& ctx);
uint32_t program_pressure(Ctx& ctx);

} // namespace fb::tegra::fp::gfp
