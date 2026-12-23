// Sandy Bridge dispatches: each batch is parsed, all threads of all workgroups have to be there once and alone with their resources
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

template <class T> constexpr bool kHasSets = requires(T p) { p.sets; };
template <class T> uint32_t sets_of(const T& p) { // 1 in trees without lower_cs_sets()
    if constexpr (requires { p.sets; }) return p.sets;
    else return 1;
}
struct Seen {
    uint32_t batches = 0, threads = 0, groups = 0, rounds = 0, side = 0, in_sets = 0, gateways = 0, curbe = 0, bt = 0;
    uint64_t state = 0;
    std::vector<uint32_t> per_group;
    uint32_t sizes[32] = {}, types[32] = {};
};
std::vector<uint64_t> g_batch_at;

const uint32_t* mem_at(uint64_t a) {
    uint32_t n = 0;
    return static_cast<const uint32_t*>(dec_lookup(a, &n));
}

// want: workgroup counts, threads of one, dwords of the last mask
bool parse_dispatch(Device& d, uint64_t at, const uint32_t (&want)[3], const uint32_t (&local)[3], const eu::Program& p, uint32_t shared, uint32_t limit, Seen& s) {
    const uint32_t items = local[0] * local[1] * local[2], n = (items + p.simd * sets_of(p) - 1) / (p.simd * sets_of(p));
    const uint32_t* c = mem_at(at);
    const uint32_t* idd = nullptr;
    uint64_t state = 0;
    uint32_t pipeline = 0, round_groups = 0, vfe = 0, armed = 0, left = 0, cur = 0, ids = 0;
    std::vector<uint32_t> used; // shared parts of the round
    bool flushed = false, gs_off = false;
    ++s.batches;
    for (uint32_t k = 0; k < 3; ++k) ids += (p.local_ids >> k & 1) * sets_of(p);
    for (uint32_t len; c[0] != 0x05000000u; c += len) {
        const uint32_t h = c[0];
        len = h >> 29 == 0 ? (h >> 23 < 0x10 ? 1 : (h & 0xff) + 2) : h >> 16 == 0x6904 ? 1 : h >> 24 == 0x70 || h >> 24 == 0x71 ? (h & 0xffff) + 2 : (h & 0xff) + 2;
        if (h >> 16 == 0x6904) {
            CHECK(flushed && !left && (h & 3) < 2), pipeline = h & 3;
        } else if (h >> 16 == 0x6101) {
            CHECK(pipeline == 0 && gs_off), state = c[3] & ~0xfffu;
            CHECK((c[2] & ~0xfffu) == (c[3] & ~0xfffu));
        } else if (h >> 16 == 0x7a00) {
            flushed = (c[1] >> 12 & c[1] >> 20 & 1) || (flushed && !(c[1] >> 12 & 1));
        } else if (h >> 16 == 0x7811) {
            CHECK(!c[4] && !c[5] && !c[6]), gs_off = true;
        } else if (h >> 16 == 0x7000) {
            CHECK(pipeline == 1 && len == 8 && !c[1] && (c[2] >> 16) + 1 == limit && (c[2] >> 8 & 0xff) * (c[4] >> 16) + (c[4] & 0xffff) <= 1024);
            CHECK(c[4] >> 16 == 1 + ids), vfe = c[4] & 0xffff;
        } else if (h >> 16 == 0x7001) {
            CHECK(vfe && len == 4 && c[2] == p.push_regs * 32 && p.push_regs <= vfe && !(c[3] & 31));
            s.curbe = static_cast<uint32_t>(state) + c[3];
        } else if (h >> 16 == 0x7002) {
            CHECK(vfe && len == 4 && c[2] && c[2] <= 16 * 32 && !(c[3] & 31));
            idd = mem_at(state + c[3]);
        } else if (h >> 16 == 0x7004) {
            CHECK(c[1] == limit << 16 && !left), round_groups = 0, armed = 0, used.clear(), ++s.rounds;
        } else if (h >> 16 == 0x7003) {
            CHECK(!round_groups && (c[1] & 0xff) == n && (c[1] >> 16) < 16 && !(armed >> (c[1] >> 16) & 1) && p.barrier);
            armed |= 1u << (c[1] >> 16), ++s.gateways;
        } else if (h >> 16 == 0x7100) {
            CHECK(idd && pipeline == 1 && len == 6 + 8 * (1 + ids) && !c[2] && !c[3] && !c[4] && !c[5]);
            const uint32_t* q = c + 6;
            const uint32_t* i = idd + 8 * c[1];
            CHECK(std::memcmp(mem_at(i[0]), p.code.data(), p.code.size() * 4) == 0);
            CHECK(i[4] == p.push_regs << 16 && i[5] == c[1] && !(i[3] & 0xffe0 & ~i[3]));
            const uint32_t g = q[eu::kCsGroup] + want[0] * (q[eu::kCsGroup + 1] + want[1] * q[eu::kCsGroup + 2]);
            CHECK(q[eu::kCsGroup] < want[0] && q[eu::kCsGroup + 1] < want[1] && q[eu::kCsGroup + 2] < want[2]);
            if (g >= s.per_group.size()) return CHECK(false), false;
            if (!left) {
                CHECK(!s.per_group[g]), cur = g, left = n, ++round_groups;
                if (round_groups > s.side) s.side = round_groups;
                if (p.barrier) CHECK(armed >> c[1] & 1), armed &= ~(1u << c[1]);
                if (p.barrier || shared) {
                    CHECK(round_groups * n <= limit);
                    for (uint32_t u : used) CHECK(u + shared / 4 <= q[eu::kCsShared] || q[eu::kCsShared] + shared / 4 <= u || !shared);
                    used.push_back(q[eu::kCsShared]);
                    CHECK((q[eu::kCsShared] * 4ull + shared) <= d.r3d->scratch[kScratchShared].size);
                }
            }
            const uint32_t t = n - left;
            CHECK(g == cur && q[eu::kCsLanes] == (sets_of(p) > 1 || t + 1 < n || !(items % p.simd) ? (1u << p.simd) - 1 : (1u << items % p.simd) - 1));
            CHECK(p.scratch ? q[eu::kCsScratch] == d.r3d->scratch[kScratchCs].gtt && 1u << q[eu::kCsScratchLog] >= p.scratch && eu::kCsScratchSlots * (1ull << q[eu::kCsScratchLog]) <= d.r3d->scratch[kScratchCs].size
                            : !q[eu::kCsScratch]);
            for (uint32_t e = 0, at = 8; e < 3 * sets_of(p); ++e) {
                const uint32_t k = e % 3;
                if (!(p.local_ids >> k & 1)) continue;
                for (uint32_t l = 0; l < p.simd; ++l) {
                    const uint32_t v = (e / 3 * n + t) * p.simd + l, id = k == 0 ? v % local[0] : k == 1 ? v / local[0] % local[1] : v / (local[0] * local[1]);
                    const uint32_t got = q[at + l / 2] >> 16 * (l & 1) & 0xffff;
                    CHECK(v < items ? got == id : sets_of(p) == 1 || got == 0xffff);
                    if (sets_of(p) > 1 && v < items) ++s.in_sets;
                }
                at += 8;
            }
            ++s.per_group[g], ++s.threads, s.groups += left == n, --left;
            s.state = state, s.bt = static_cast<uint32_t>(state) + (i[3] & ~31u);
            for (uint32_t b = 0; b < 32 && s.threads == 1; ++b)
                if (p.sbuf_mask >> b & 1) {
                    const uint32_t* x = mem_at(state + mem_at(s.bt)[eu::kBtBuf + b]);
                    s.types[b] = x[0] >> 29, s.sizes[b] = ((x[2] >> 6 & 0x1fff) << 7 | (x[3] >> 21) << 20) * 16;
                    CHECK(x[0] >> 29 == 4 && x[0] >> 8 & 1 && x[1] && mem_at(x[1]));
                }
        } else if (h) {
            CHECK(h >> 23 == 0x21 || h >> 23 == 0x22 || (std::printf("command %08x\n", h), false));
        }
    }
    CHECK(!pipeline && !left);
    return true;
}

void test_compute(Device& d) {
    abi::PipeCaps caps{};
    d.pipe_caps(&d, caps);
    const uint32_t limit = d.chip->gt == 1 ? 24 : 60;
    CHECK((caps.features & abi::kPipeFeatCompute) && caps.max_cs_threads == (kHasSets<fb::xe::eu::Program> ? 1024 : limit * 16) && caps.max_cs_size_z == caps.max_cs_threads);
    const S::Dst none = {S::File::kNone, S::kMaskAll, false, 0, 0, S::kNoRel};
    struct Case { uint32_t local[3], groups[3], shared; bool barrier, spill, big; } const cases[] = {
        {{5, 4, 2}, {3, 2, 2}, 0, false, false, false},  {{1, 1, 1}, {1, 1, 1}, 0, false, false, false},
        {{16, 2, 1}, {17, 3, 5}, 0, true, false, false}, {{16, 15, 4}, {3, 1, 2}, 4000, true, false, false},
        {{8, 8, 1}, {5, 5, 1}, 100, false, true, false}, {{31, 1, 1}, {70, 1, 1}, 32768, true, true, false},
        {{16, 1, 1}, {300, 200, 1}, 0, false, false, true}, {{24, 16, 1}, {7, 1, 1}, 65536, true, false, false},
        {{1024, 1, 1}, {3, 2, 1}, 32768, true, false, false}, {{11, 13, 7}, {2, 2, 1}, 400, true, true, false},
        {{1, 31, 33}, {40, 5, 1}, 0, false, false, true}, {{32, 32, 1}, {1, 1, 1}, 0, true, true, false},
    };
    for (const Case& k : cases) {
        const uint32_t items = k.local[0] * k.local[1] * k.local[2];
        if (items > caps.max_cs_threads) continue;
        S::Module m;
        m.stage = S::Stage::kCompute, m.shared_bytes = k.shared;
        for (uint32_t i = 0; i < 3; ++i) m.local_size[i] = k.local[i];
        m.sbuf(0, true), m.sbuf(7, false), m.cbuf(0, 2);
        const uint32_t li = m.input(S::Sem::kLocalId), n = k.spill ? 60 : 1, a = m.temp(2), t = m.temp(n);
        (void)m.imm_u(limit, 0, 0, 1); // the driver would find the program of the other chip
        m.emit(S::Op::kIMul, S::rdst(a), S::isrc(li), S::msrc(m.imm_u(4, 64, 16, 4)));
        for (uint32_t i = 0; i < n; ++i) {
            m.emit(S::Op::kIAdd, S::rdst(t + i, 1), S::swizzled(S::rsrc(a), S::swz_rep(i % 3)), S::msrc(m.imm_u(i * 16, 0, 0, 0)));
            m.emit(S::Op::kLdG, S::rdst(t + i), S::swizzled(S::rsrc(t + i), S::swz_rep(0))).unit = i & 1 ? 0 : 7;
        }
        if (k.shared) m.emit(S::Op::kStS, none, S::swizzled(S::rsrc(a), S::swz_rep(0)), S::rsrc(t));
        if (k.barrier) m.emit(S::Op::kBarrier);
        for (uint32_t i = n; --i > 0;) m.emit(S::Op::kIMul, S::rdst(t), S::rsrc(t), S::rsrc(t + i));
        m.emit(S::Op::kIAdd, S::rdst(t), S::rsrc(t), S::csrc(0, 1));
        m.emit(S::Op::kStG, none, S::swizzled(S::rsrc(a), S::swz_rep(0)), S::rsrc(t)).unit = 0;
        static P::State st;
        st = {};
        st.cs = d.pipe_shader_create(&d, m), st.cs_ir = &m;
        CHECK(st.cs);
        if (!st.cs) continue;
        eu::CgOptions o;
        o.gen = eu::gen_for(60), o.cs_threads = limit;
        eu::Program p;
        const char* err = nullptr;
        CHECK(eu::compile(m, o, p, &err) && p.barrier == k.barrier && !p.scratch == !k.spill);
        const uint32_t cb[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        st.cb[2][0].cpu = reinterpret_cast<const uint8_t*>(cb), st.cb[2][0].bytes = sizeof(cb);
        st.sbuf[0] = {20u << 20, 4096 - 6};
        Seen s;
        s.per_group.resize(k.groups[0] * k.groups[1] * k.groups[2]);
        const size_t from = g_batch_at.size();
        CHECK(d.pipe_dispatch(&d, st, {{k.groups[0], k.groups[1], k.groups[2]}, {}}));
        for (size_t b = from; b < g_batch_at.size(); ++b)
            if (!parse_dispatch(d, g_batch_at[b], k.groups, k.local, p, k.shared, limit, s)) return;
        CHECK(sets_of(p) == (items > 16 * limit ? (items + 16 * limit - 1) / (16 * limit) : 1) && s.in_sets == (sets_of(p) > 1 ? items * s.groups * __builtin_popcount(p.local_ids) : 0));
        const uint32_t threads = (items + p.simd * sets_of(p) - 1) / (p.simd * sets_of(p));
        for (uint32_t g : s.per_group) CHECK(g == threads);
        CHECK(s.batches >= 1 && (s.batches > 1) == k.big && s.gateways == (k.barrier ? s.groups : 0));
        // the constants the program reads: sizes in dwords (rounded down), then those of the application
        const uint32_t* push = mem_at(s.curbe);
        bool size = false, user = false;
        for (uint32_t i = 0; i < p.push.size(); ++i) {
            if (p.push[i].binding == eu::kDriverCb && p.push[i].vec4 == eu::kCsSizes) CHECK(push[4 * i] == (4096 - 6) / 4), size = true;
            if (p.push[i].binding == eu::kDriverCb && p.push[i].vec4 == eu::kCsSizes + 1) CHECK(!push[4 * i + 3]);
            if (p.push[i].binding == 0 && p.push[i].vec4 == 1) CHECK(!std::memcmp(push + 4 * i, cb + 4, 16)), user = true;
        }
        CHECK(size && user);
        std::printf("compute %ux%ux%u: simd %u, %u sets, %u threads, %u batches, %u rounds, %u at a time, scratch %u\n", k.local[0], k.local[1], k.local[2],
                    p.simd, sets_of(p), s.threads, s.batches, s.rounds, s.side, p.scratch);
        // indirect: the same workgroups with counts from memory, none with a count of 0 or above the limit
        uint32_t* counts = reinterpret_cast<uint32_t*>(const_cast<uint8_t*>(d.aperture) + (22u << 20) + 16);
        const P::Mem where{(22u << 20) + 16, 12};
        std::memcpy(counts, k.groups, 12);
        Seen si;
        si.per_group.resize(s.per_group.size());
        const size_t again = g_batch_at.size();
        CHECK(d.pipe_dispatch(&d, st, {{1, 1, 1}, where}));
        for (size_t b = again; b < g_batch_at.size(); ++b)
            if (!parse_dispatch(d, g_batch_at[b], k.groups, k.local, p, k.shared, limit, si)) return;
        CHECK(si.per_group == s.per_group && si.batches == s.batches && si.rounds == s.rounds);
        const size_t done = g_batch_at.size();
        for (uint32_t bad : {0u, 0x10000u, ~0u})
            for (uint32_t i = 0; i < 3; ++i) {
                uint32_t direct[3] = {k.groups[0], k.groups[1], k.groups[2]};
                std::memcpy(counts, k.groups, 12), counts[i] = direct[i] = bad;
                CHECK(d.pipe_dispatch(&d, st, {{1, 1, 1}, where}) && d.pipe_dispatch(&d, st, {{direct[0], direct[1], direct[2]}, {}}));
            }
        CHECK(g_batch_at.size() == done && !d.pipe_dispatch(&d, st, {{1, 1, 1}, {22u << 20, 8}}));
        d.pipe_reason = nullptr;
        // constants in GPU memory are pulled
        st.cb[2][0].cpu = nullptr, st.cb[2][0].mem = {21u << 20, 64};
        CHECK(k.big || d.pipe_dispatch(&d, st, {{1, 1, 1}, {}}));
        d.pipe_shader_destroy(&d, st.cs);
    }

    // images are raw buffers: one bound 5 bytes behind a multiple of 16, one not bound
    S::Module m;
    m.stage = S::Stage::kCompute, m.local_size[0] = 16, m.local_size[1] = m.local_size[2] = 1;
    m.image(3, S::TexTarget::k2D, S::TexRet::kFloat, true), m.image(6, S::TexTarget::k2D, S::TexRet::kFloat, false);
    const uint32_t g = m.input(S::Sem::kGlobalId), t = m.temp();
    S::Inst& l = m.emit(S::Op::kLdImg, S::rdst(t), S::isrc(g));
    l.unit = 6, l.target = S::TexTarget::k2D;
    S::Inst& w = m.emit(S::Op::kStImg, none, S::isrc(g), S::rsrc(t));
    w.unit = 3, w.target = S::TexTarget::k2D;
    static P::State st;
    st = {};
    st.cs = d.pipe_shader_create(&d, m), st.cs_ir = &m;
    CHECK(st.cs);
    P::Texture& x = st.img[3].tex;
    x.fmt = P::PipeFmt::kR8Unorm, x.target = abi::PipeTexTarget::k2D, x.width = 13, x.height = 7, x.depth = x.levels = 1;
    x.mem = {(23u << 20) + 21, 13 * 7};
    eu::ImageAccess access[eu::kMaxImageUnits] = {};
    uint32_t unused = 0;
    CHECK(fmt_image(x.fmt, true, access[3], unused));
    access[3].bti = eu::kBtImage, access[3].skew = 5;
    access[6].bti = eu::kBtImage + 1, access[6].pack = eu::ImageAccess::Pack::kUint, access[6].bytes = 4, access[6].atomic = false;
    for (uint8_t& n : access[6].bits) n = 32;
    eu::CgOptions o;
    o.gen = eu::gen_for(60), o.cs_threads = limit, o.images = access;
    eu::Program p;
    const char* err = nullptr;
    CHECK(eu::compile(m, o, p, &err));
    Seen s;
    s.per_group.resize(6);
    const uint32_t groups[3] = {2, 3, 1};
    CHECK(d.pipe_dispatch(&d, st, {{2, 3, 1}, {}}) && parse_dispatch(d, g_batch_at.back(), groups, m.local_size, p, 0, limit, s));
    const uint64_t state = s.state;
    const uint32_t *bound = mem_at(state + mem_at(s.bt)[eu::kBtImage]), *none_bound = mem_at(state + mem_at(s.bt)[eu::kBtImage + 1]);
    CHECK(bound[0] >> 29 == 4 && bound[1] == static_cast<uint32_t>(pool_gtt(d)) + (23u << 20) + 16 && (bound[2] >> 6 & 0x7f) == 5);
    CHECK(none_bound[0] >> 29 == 4 && mem_at(none_bound[1]) && !(none_bound[2] >> 6));
    d.pipe_shader_destroy(&d, st.cs);
}
