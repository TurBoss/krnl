// Compute dispatches of the intel-xe host test: the commands are interpreted and their workgroups run on the EU simulator with
// nothing but the state the packets point to; memory has to match the software pipeline
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

using abi::PipeFmt;

struct ComputeRun {
    uint32_t walkers = 0, skipped = 0, simd = 0, threads = 0, scratch = 0, slm = 0, samplers = 0, push = 0, ids = 0, curbe = 0;
    uint32_t right = 0, entries = 0, groups[3] = {};
    bool barrier = false, indirect = false;
    std::string null_raw; // decoded surface of the first unbound buffer
};

// Interprets the batch at va; code: the program it is expected to run
bool run_compute(sim::Sim& s, uint64_t va, const eu::Program& prog, const gpu::Vec<eu::Inst>& list, const S::Module& m, ComputeRun& r) {
    auto mem = [&](uint64_t a) {
        uint32_t size = 0;
        return const_cast<uint32_t*>(static_cast<const uint32_t*>(dec_lookup(&s, true, a, &size)));
    };
    std::map<uint32_t, uint32_t> regs;
    uint64_t state = 0, idd = 0, scratch = 0;
    uint32_t pipeline = 0, vfe = 0, curbe = 0, prev[2] = {}, walked = 0;
    uint32_t curbe_at = 0;
    bool predicate = false, flushed = false, invalidated = false;
    const uint32_t* c = mem(va);
    CHECK(c != nullptr);
    while (c && c[0] != 0x05000000u) {
        const uint32_t h = c[0], mi = h >> 23 & 63;
        uint32_t len = 0;
        if (h >> 29 == 0) len = mi < 0x10 ? 1 : (h & 0xff) + 2;
        else if (h >> 16 == 0x6904) len = 1;
        else len = (h & 0xff) + 2;
        if (h >> 29 == 0 && mi >= 0x10)
            switch (mi) {
            case 0x22: // MI_LOAD_REGISTER_IMM
                for (uint32_t k = 1; k < len; k += 2) regs[c[k]] = c[k + 1];
                break;
            case 0x29: CHECK_EQ(len, 4u); regs[c[1]] = *mem(uint64_t{c[3]} << 32 | c[2]); break;
            case 0x2a: CHECK_EQ(len, 3u); regs[c[2]] = regs[c[1]]; break;
            case 0x2e: // MI_COPY_MEM_MEM
                CHECK_EQ(len, 5u);
                *mem(uint64_t{c[2]} << 32 | c[1]) = *mem(uint64_t{c[4]} << 32 | c[3]);
                CHECK_EQ(vfe, 0u); // ahead of the constant load
                break;
            case 0x1a: { // MI_MATH
                uint64_t a = 0, b = 0, acc = 0;
                for (uint32_t k = 1; k < len; ++k) {
                    const uint32_t op = c[k] >> 20, o1 = c[k] >> 10 & 1023, o2 = c[k] & 1023;
                    auto gpr = [&](uint32_t n) { return uint64_t{regs[0x2604 + 8 * n]} << 32 | regs[0x2600 + 8 * n]; };
                    CHECK(op == 0x080 ? o2 < 16 : op == 0x180 ? o2 == 0x31 && o1 < 16 : op == 0x102 || op == 0x103);
                    if (op == 0x080) (o1 == 0x20 ? a : b) = gpr(o2);
                    else if (op == 0x102) acc = a & b;
                    else if (op == 0x103) acc = a | b;
                    else regs[0x2600 + 8 * o1] = uint32_t(acc), regs[0x2604 + 8 * o1] = uint32_t(acc >> 32);
                }
                break;
            }
            default: CHECK_EQ(mi, 0xffffu);
            }
        else if (h >> 29 == 0 && mi == 0x0c) { // MI_PREDICATE: load, set, sources equal
            CHECK_EQ(h & 0xff, 2u << 6 | 2u);
            predicate = regs[0x2400] == regs[0x2408] && regs[0x2404] == regs[0x240c];
        } else if (h >> 16 == 0x7a00) {
            const bool cs = c[1] >> 20 & 1;
            if (walked && cs && (h >> 9 & 1) && (c[1] >> 5 & 1) && (c[1] >> 28 & 1)) flushed = true;       // HDC, DC, tile cache
            if (walked && cs && flushed && (c[1] & (1u << 10 | 1u << 3 | 1u << 2)) == (1u << 10 | 1u << 3 | 1u << 2)) invalidated = true;
            CHECK(!(c[1] >> 16 & 1)); // Generic Media State Clear
        } else if (h >> 16 == 0x6101) {
            CHECK_EQ(pipeline, 0u); // Wa_1607854226
            state = uint64_t{c[5]} << 32 | (c[4] & ~0xfffu);
            CHECK_EQ(c[6], c[4]);
        } else if (h >> 16 == 0x6904) {
            CHECK_EQ(h >> 8 & 0xff, 0x13u);
            CHECK(prev[0] >> 16 == 0x7a00 && prev[1] >> 20 & 1 && (walked || prev[0] >> 9 & 1)); // after a stall and HDC flush
            pipeline = h & 3;
            if (walked) CHECK(flushed && invalidated);
        } else if (h >> 16 == 0x7000) {
            CHECK(pipeline == 2 && prev[0] >> 16 == 0x7a00 && prev[1] >> 20 & 1);
            CHECK_EQ(c[3], 671u << 16 | 2u << 8);
            CHECK_EQ(c[5] >> 16, 2u);
            curbe = c[5] & 0xffff, vfe = 1;
            scratch = uint64_t{c[2]} << 32 | (c[1] & ~0x3ffu);
            r.scratch = scratch ? 1024u << (c[1] & 15) : 0;
        } else if (h >> 16 == 0x7001) {
            CHECK(vfe && !(c[2] & 63) && !(c[3] & 63) && c[2] <= ((curbe + 1) & ~1u) * 32 && c[2] + 32 > curbe * 32);
            curbe_at = c[3], r.curbe = c[2];
        } else if (h >> 16 == 0x7002) {
            CHECK(vfe && c[2] == 32 && !(c[3] & 63));
            idd = state + c[3];
        } else if (h >> 16 == 0x7004) {
            CHECK(walked);
        } else if (h >> 16 == 0x7105) {
            CHECK(pipeline == 2 && idd);
            ++walked, ++r.walkers;
            r.indirect = h >> 10 & 1;
            const uint32_t dims[3] = {r.indirect ? regs[0x2500] : c[7], r.indirect ? regs[0x2504] : c[10], r.indirect ? regs[0x2508] : c[12]};
            CHECK_EQ(h >> 8 & 1, uint32_t(r.indirect));
            r.simd = 8u << (c[4] >> 30), r.right = c[13];
            CHECK_EQ(c[14], ~0u);
            CHECK(!(c[4] & 0x3fffff00) && !c[5] && !c[8] && !c[11]);
            const uint32_t threads = (c[4] & 0x3f) + 1;
            const uint32_t* i = mem(idd);
            r.threads = i[6] & 0x3ff, r.slm = i[6] >> 16 & 31, r.barrier = i[6] >> 21 & 1, r.ids = i[5] >> 16, r.push = i[7] & 0xff;
            r.samplers = i[3] >> 2 & 7, r.entries = i[4] & 31;
            CHECK_EQ(r.threads, threads);
            CHECK(i[2] == 1u << 20 && !(i[5] & 0xffff));
            CHECK_EQ(curbe, (r.push + r.ids * threads + 1) & ~1u);
            const uint32_t* code = mem(uint64_t{i[1]} << 32 | i[0]);
            CHECK(code && !std::memcmp(code, prog.code.data(), prog.code.size() * 4));
            for (uint32_t k = 0; k < 3; ++k) r.groups[k] = dims[k];
            if (r.indirect && !predicate) {
                ++r.skipped;
                prev[0] = h, prev[1] = c[1], c += len;
                continue;
            }
            CHECK(r.simd == prog.simd && r.push == prog.push_regs && r.ids == uint32_t(__builtin_popcount(prog.local_ids)));
            CHECK(r.scratch >= prog.scratch && r.barrier == prog.barrier);
            // surfaces
            eusim::Compute cs;
            std::vector<uint8_t> pulled[16];
            const uint32_t* bt = mem(state + (i[4] & 0xffe0));
            const auto surf = [&](uint32_t bti) { return mem(state + bt[bti]); };
            const auto addr = [](const uint32_t* x) { return uint64_t{x[9]} << 32 | x[8]; };
            const auto elems = [](const uint32_t* x) { return ((x[2] & 0x7f) | (x[2] >> 16 & 0x3fff) << 7 | uint64_t{x[3] >> 21} << 21) + 1; };
            for (const S::StorageBuf& b : m.sbufs) {
                const uint32_t* x = surf(eu::kBtBuf + b.binding);
                if (x[0] >> 29 == 7) {
                    char* t = xe_dec_struct("RENDER_SURFACE_STATE", x);
                    r.null_raw = t ? t : "", free(t);
                    continue;
                }
                CHECK(x[0] >> 29 == 4 && (x[0] >> 18 & 0x1ff) == 511 && !(x[3] & 0x3ffff) && !(addr(x) & 3));
                cs.raw[b.binding] = {reinterpret_cast<uint8_t*>(mem(addr(x))), elems(x)};
            }
            for (uint32_t k = 0; k < prog.pull.size(); ++k) {
                const uint32_t* x = surf(eu::kBtCbuf + k);
                if (x[0] >> 29 == 7) continue;
                const auto* p = reinterpret_cast<const uint8_t*>(mem(addr(x)));
                pulled[k].assign(p, p + elems(x));
            }
            uint32_t image_end = eu::kBtImage;
            if (!m.images.empty()) { // all entries behind the images' start up to the sampler state
                while (image_end < eu::kBtEnd && bt[image_end] && !(bt[image_end] & 63) && bt[image_end] < (64u << 10)) {
                    const uint32_t* x = surf(image_end);
                    if (x[0] >> 29 == 4) {
                        eusim::Compute::Typed& t = cs.typed[image_end];
                        for (uint32_t f = 1; f < uint32_t(PipeFmt::kCount) && !t.bytes; ++f)
                            if (const Conv cv = conv(PipeFmt(f)); cv.bytes && fmt_tex(PipeFmt(f)) == (x[0] >> 18 & 0x1ff) && cv.bytes == (x[3] & 0x3ffff) + 1)
                                t.bytes = cv.bytes, t.load = cv.load, t.store = cv.store, t.channels = gpu::pipe::fmt_info(PipeFmt(f)).comps;
                        CHECK(t.bytes);
                        t.p = reinterpret_cast<uint8_t*>(mem(addr(x))), t.texels = elems(x);
                        CHECK(t.texels <= 1u << eu::kImageTexelBits);
                    } else if (x[0] >> 29 != 7) {
                        break;
                    }
                    ++image_end;
                }
            }
            cs.slm.resize(m.shared_bytes);
            CHECK(m.shared_bytes ? r.slm && 512u << r.slm >= m.shared_bytes : !r.slm);
            const uint32_t* push = mem(state + curbe_at);
            std::vector<std::unique_ptr<eusim::Machine>> th(threads);
            const std::vector<eu::Inst> insts(list.begin(), list.end());
            for (uint32_t n = 0; n < dims[0] * dims[1] * dims[2]; ++n) {
                const uint32_t gid[3] = {n % dims[0], n / dims[0] % dims[1], n / dims[0] / dims[1]};
                for (uint32_t t = 0; t < threads; ++t) {
                    th[t] = std::make_unique<eusim::Machine>();
                    eusim::Machine& x = *th[t];
                    x.cs = &cs, x.simd = r.simd;
                    x.dispatch = t + 1 < threads ? (1u << r.simd) - 1 : r.right & ((1u << r.simd) - 1);
                    x.set(0, 0, 0), x.set(0, 1, gid[0]), x.set(0, 6, gid[1]), x.set(0, 7, gid[2]);
                    x.set(0, 3, 0x7700u | 5), x.set(0, 5, eusim::Machine::kScratchAt | 0x155u);
                    x.scratch.assign(r.scratch, 0xee);
                    std::memcpy(x.g + 32, push, r.push * 32);
                    std::memcpy(x.g + 32 * (1 + r.push), push + 8 * (r.push + t * r.ids), r.ids * 32);
                    for (uint32_t k = 0; k < 16; ++k) x.buf[k] = pulled[k];
                    x.start(insts);
                }
                for (bool running = true; running;) {
                    running = false;
                    for (auto& x : th) {
                        running |= !x->resume(insts);
                        if (!x->error.empty()) return printf("simulator: %s\n", x->error.c_str()), false;
                    }
                }
            }
        } else if (h >> 29) {
            CHECK_EQ(h, 0u); // no other command belongs here
        }
        prev[0] = h, prev[1] = len > 1 ? c[1] : 0, c += len;
    }
    CHECK_EQ(pipeline, 0u); // draws follow
    return true;
}

// Dispatches and compares the pool memory below limit with the software pipeline
bool check_compute(sim::Sim& s, FbDev* fb, const S::Module& m, gpu::pipe::State& st, const gpu::pipe::Dispatch& x, uint64_t limit,
                   ComputeRun& r, uint32_t line) {
    Device& d = dev(fb);
    fb->hw_wait_idle(fb);
    uint8_t* lm = s.lmem + d.scanout.lmem;
    const uint64_t first = 64u << 20;
    std::vector<uint8_t> want(limit);
    std::memcpy(want.data() + first, lm + first, limit - first);
    st.cs_ir = &m;
    gpu::pipe::Shader* const cs = st.cs;
    st.cs = nullptr; // the software pipeline takes the module
    const bool sw = gpu::sw::sw_pipe_dispatch(want.data(), want.size(), st, x);
    st.cs = cs;
    const size_t from = s.rcs.batches.size();
    if (!fb->pipe_dispatch(fb, st, x)) return printf("line %u: refused: %s\n", line, fb->pipe_reason ? fb->pipe_reason : "?"), false;
    uint32_t n = 0;
    const std::string t = decode_since(s, from, &n);
    CHECK(sw && !count(t, "unknown instruction") && !count(t, "3DPRIMITIVE"));
    if (!n) return !std::memcmp(want.data() + first, lm + first, limit - first);
    eu::ImageAccess access[eu::kMaxImageUnits];
    uint32_t bti = eu::kBtImage;
    for (const S::Image& i : m.images) {
        ImageLevel l;
        uint32_t surface;
        if (st.img[i.unit].bound()) CHECK(fmt_image(st.img[i.unit].tex.fmt, false, access[i.unit], surface) && image_level(dev(fb), st.img[i.unit], l));
        access[i.unit].bti = uint8_t(bti), access[i.unit].surfaces = uint8_t(l.texels ? ((l.texels - 1) >> eu::kImageTexelBits) + 1 : 1);
        bti += access[i.unit].surfaces;
    }
    eu::CgOptions o;
    o.images = access;
    eu::Program p, q;
    gpu::Vec<eu::Inst> list;
    const char* err = nullptr;
    CHECK(eu::compile(m, o, p, &err));
    S::Module low;
    if (S::double_ops(m)) CHECK(!eu::cg::integer_doubles(m, low));
    CHECK(!eu::cg::compile_width(S::double_ops(m) ? low : m, o, p.simd, q, &list));
    if (!run_compute(s, s.rcs.batches.back(), p, list, m, r)) return false;
    for (uint64_t k = first; k < limit; ++k)
        if (want[k] != lm[k]) {
            printf("line %u: pool byte %llx: want %02x got %02x\n", line, (unsigned long long)k, want[k], lm[k]);
            const uint64_t a = k & ~uint64_t{15};
            uint32_t w[4], g[4];
            std::memcpy(w, want.data() + a, 16), std::memcpy(g, lm + a, 16);
            printf("  at %llx: want %08x %08x %08x %08x got %08x %08x %08x %08x\n", (unsigned long long)a, w[0], w[1], w[2], w[3], g[0], g[1], g[2], g[3]);
            return false;
        }
    return true;
}
#define CHECK_COMPUTE(x) CHECK(check_compute(s, fb, m, st, x, kLimit, r, __LINE__))

// Decoded surface of the first image of the dispatch in the batch at va
std::string image_surface(sim::Sim& s, uint64_t va) {
    auto mem = [&](uint64_t a) {
        uint32_t size = 0;
        return static_cast<const uint32_t*>(dec_lookup(&s, true, a, &size));
    };
    uint64_t state = 0;
    const uint32_t* bt = nullptr;
    for (const uint32_t* c = mem(va); c && c[0] != 0x05000000u;) {
        const uint32_t h = c[0];
        if (h >> 16 == 0x6101) state = uint64_t{c[5]} << 32 | (c[4] & ~0xfffu);
        else if (h >> 16 == 0x7002) bt = mem(state + (mem(state + c[3])[4] & 0xffe0));
        c += h >> 29 == 0 ? (h >> 23 & 63) < 0x10 ? 1 : (h & 0xff) + 2 : h >> 16 == 0x6904 ? 1 : (h & 0xff) + 2;
    }
    if (!bt) return "";
    char* t = xe_dec_struct("RENDER_SURFACE_STATE", mem(state + bt[eu::kBtImage]));
    const std::string r = t ? t : "";
    return free(t), r;
}

void test_compute(sim::Sim& s, FbDev* fb) {
    section("compute");
    Device& d = dev(fb);
    constexpr uint64_t kA = 64u << 20, kB = kA + 65536, kC = kB + 65536, kImg = kC + 65536, kLimit = kImg + (1u << 20);
    const S::Dst none = {S::File::kNone, S::kMaskAll, false, 0, 0, S::kNoRel};
    abi::PipeCaps caps{};
    fb->pipe_caps(fb, caps);
    CHECK((caps.features & abi::kPipeFeatCompute) && caps.max_cs_threads == 1024 && caps.max_cs_shared == 65536);
    CHECK(caps.max_cs_storage_bufs == 32 && caps.max_cs_images == 32 && caps.max_cs_size_x == 1024);
    uint8_t* lm = s.lmem + d.scanout.lmem;
    for (uint64_t k = kA; k < kLimit; ++k) lm[k] = uint8_t(k * 37 ^ k >> 8);
    auto at = [](uint32_t t, uint32_t c) { return S::swizzled(S::rsrc(t), S::swz_rep(c)); };

    // ids, push constants from memory of the CPU and of the GPU, an unbound buffer
    {
        S::Module m;
        m.stage = S::Stage::kCompute, m.local_size[0] = 5, m.local_size[1] = 4, m.local_size[2] = 2;
        m.sbuf(2, true), m.sbuf(31, false), m.cbuf(0, 2), m.cbuf(3, 4);
        const uint32_t id = m.input(S::Sem::kGlobalId), li = m.input(S::Sem::kLocalIndex), g = m.input(S::Sem::kGroupId),
                       ng = m.input(S::Sem::kNumGroups), t = m.temp(4);
        m.emit(S::Op::kIMul, S::rdst(t), S::isrc(g), S::msrc(m.imm_u(40, 120, 240, 0)));
        m.emit(S::Op::kIAdd, S::rdst(t, 1), at(t, 0), at(t, 1));
        m.emit(S::Op::kIAdd, S::rdst(t, 1), at(t, 0), at(t, 2));
        m.emit(S::Op::kIAdd, S::rdst(t, 1), at(t, 0), S::swizzled(S::isrc(li), S::swz_rep(0)));
        m.emit(S::Op::kIMul, S::rdst(t, 1), at(t, 0), S::msrc(m.imm_u(16, 16, 16, 16)));
        m.emit(S::Op::kLdG, S::rdst(t + 1), at(t, 0)).unit = 31;
        m.emit(S::Op::kIAdd, S::rdst(t + 1), S::rsrc(t + 1), S::csrc(0, 1));
        m.emit(S::Op::kIAdd, S::rdst(t + 1), S::rsrc(t + 1), S::csrc(3, 2));
        m.emit(S::Op::kIAdd, S::rdst(t + 1, 7), S::rsrc(t + 1), S::isrc(id));
        m.emit(S::Op::kIAdd, S::rdst(t + 1, 7), S::rsrc(t + 1), S::isrc(ng));
        m.emit(S::Op::kStG, none, at(t, 0), S::rsrc(t + 1)).unit = 2;
        gpu::pipe::State st;
        ComputeRun r;
        st.cs = fb->pipe_shader_create(fb, m);
        CHECK(st.cs);
        const uint32_t k[8] = {1, 2, 3, 4, 50, 60, 70, 80};
        st.cb[2][0].cpu = reinterpret_cast<const uint8_t*>(k), st.cb[2][0].bytes = sizeof(k);
        st.cb[2][3].mem = {kB, 256}, st.cb[2][3].bytes = 256;
        st.sbuf[2] = {kA, 12 * 40 * 16 - 6};
        CHECK_COMPUTE((gpu::pipe::Dispatch{{3, 2, 2}, {}}));
        CHECK(r.walkers == 1 && r.simd == 16 && r.threads == 3 && r.right == 0xff && !r.slm && !r.barrier && !r.samplers && !r.scratch);
        CHECK(r.ids == 3 && r.push == 2 && !r.indirect && r.entries == 31);
        CHECK(has_str(r.null_raw, "SURFTYPE_NULL"));
        // counts the GPU reads; workgroups store to disjoint elements, as their order is undefined
        for (uint32_t c = 0; c < 4; ++c) {
            const uint32_t n[4][3] = {{3, 1, 2}, {0x10000, 1, 1}, {2, 0, 1}, {1, 1, 0xffffffff}};
            std::memcpy(lm + kC + 64, n[c], 12);
            r = {};
            if (!check_compute(s, fb, m, st, {{9, 9, 9}, {kC + 64, 12}}, kLimit, r, __LINE__))
                check(false, "indirect dispatch", __LINE__), printf("  indirect iteration %u: counts %x %x %x\n", c, n[c][0], n[c][1], n[c][2]);
            else ++g_pass;
            CHECK(r.indirect && r.walkers == 1 && r.skipped == (c & 1) && r.groups[0] == n[c][0] && r.groups[1] == n[c][1] && r.groups[2] == n[c][2]);
        }
        // invocations: known counts are added up, the counter is read around an indirect dispatch
        {
            auto* q = fb->pipe_query_create(fb, abi::PipeQueryType::kCsInvocations, 0);
            CHECK(q && fb->pipe_query_begin(fb, q));
            const uint32_t n[3] = {2, 3, 4}, size = m.local_size[0] * m.local_size[1] * m.local_size[2];
            std::memcpy(lm + kC + 64, n, 12);
            uint64_t slot = 0;
            for (uint32_t c = 0; c < 3; ++c) {
                const size_t at0 = s.rcs.batches.size();
                CHECK(fb->pipe_dispatch(fb, st, c == 1 ? gpu::pipe::Dispatch{{9, 9, 9}, {kC + 64, 12}} : gpu::pipe::Dispatch{{3, 2, 2}, {}}));
                const std::string t = decode_since(s, at0);
                CHECK_EQ(count(t, "MI_STORE_REGISTER_MEM"), c == 1 ? 4u : 0u);
                if (c != 1) continue;
                size_t at = 0;
                for (uint32_t i = 0; i < 4; ++i) {
                    at = t.find("MI_STORE_REGISTER_MEM", at + 1);
                    CHECK_EQ(hex_field(t, "Register Address", at), 0x2290u + i % 2 * 4);
                    if (!i) slot = hex_field(t, "Memory Address", at);
                    CHECK_EQ(hex_field(t, "Memory Address", at), slot + i * 4);
                    CHECK((at < t.find("GPGPU_WALKER")) == (i < 2));
                }
                uint64_t lo = 0;
                CHECK(s.ppgtt_xlate(slot, lo));
                auto* p = reinterpret_cast<uint64_t*>(s.lmem + lo);
                p[0] = 7, p[1] = 7 + 24 * size;
            }
            uint64_t v = 0;
            CHECK(fb->pipe_query_end(fb, q) && fb->pipe_query_result(fb, q, true, v) == QueryState::kReady);
            CHECK_EQ(v, (12 + 24 + 12) * size);
            fb->pipe_query_destroy(fb, q);
        }
        // nothing to do: no commands
        const size_t from = s.rcs.batches.size();
        CHECK(fb->pipe_dispatch(fb, st, {{0, 1, 1}, {}}) && fb->pipe_dispatch(fb, st, {{1, 65536, 1}, {}}));
        (void)decode_since(s, from);
        CHECK_EQ(s.rcs.batches.size(), from);
        CHECK(!fb->pipe_dispatch(fb, st, {{1, 1, 1}, {kC, 8}}) && fb->pipe_reason);
        fb->pipe_shader_destroy(fb, st.cs);
    }
    // a storage buffer of 136 MiB: the last dwords and past its end
    {
        S::Module m;
        m.stage = S::Stage::kCompute, m.local_size[0] = 16, m.sbuf(0, true);
        constexpr uint32_t kBig = 136u << 20;
        const uint32_t id = m.input(S::Sem::kGlobalId), t = m.temp(2);
        m.emit(S::Op::kIMul, S::rdst(t), S::swizzled(S::isrc(id), S::swz_rep(0)), S::msrc(m.imm_u(4, 4, 4, 4)));
        m.emit(S::Op::kIAdd, S::rdst(t), S::rsrc(t), S::msrc(m.imm_u(kBig - 32, kBig - 64, 0, 0)));
        m.emit(S::Op::kLdG, S::rdst(t + 1), at(t, 1));
        m.emit(S::Op::kIAdd, S::rdst(t + 1), S::rsrc(t + 1), S::rsrc(t));
        m.emit(S::Op::kStG, {S::File::kNone, 1, false, 0, 0, S::kNoRel}, at(t, 0), S::rsrc(t + 1));
        gpu::pipe::State st;
        ComputeRun r;
        st.cs = fb->pipe_shader_create(fb, m), st.sbuf[0] = {kA, kBig};
        CHECK(st.cs);
        for (uint64_t k = kA + kBig - 64; k < kA + kBig + 64; ++k) lm[k] = uint8_t(k * 91);
        CHECK(check_compute(s, fb, m, st, {{1, 1, 1}, {}}, kA + kBig + 4096, r, __LINE__));
        uint32_t last = 0;
        std::memcpy(&last, lm + kA + kBig, 4);
        CHECK(r.walkers == 1 && uint8_t(last) == uint8_t((kA + kBig) * 91));
        fb->pipe_shader_destroy(fb, st.cs);
    }
    // shared memory, barriers, 64 threads, scratch memory and no push constants
    for (uint32_t k = 0; k < 2; ++k) {
        S::Module m;
        m.stage = S::Stage::kCompute, m.local_size[0] = 1024, m.sbuf(0, true), m.shared_bytes = k ? 4096 : 5000;
        const uint32_t li = m.input(S::Sem::kLocalIndex), n = k ? 2 : 50, t = m.temp(n), a = m.temp(3);
        m.emit(S::Op::kIMul, S::rdst(a), S::swizzled(S::isrc(li), S::swz_rep(0)), S::msrc(m.imm_u(4, 16, 1, 1)));
        for (uint32_t i = 0; i < n; ++i) m.emit(S::Op::kLdG, S::rdst(t + i), at(a, 1)), m.emit(S::Op::kIMul, S::rdst(t + i), S::rsrc(t + i), S::msrc(m.imm_u(i + 1, i + 3, 7, 9)));
        m.emit(S::Op::kStS, {S::File::kNone, 1, false, 0, 0, S::kNoRel}, at(a, 0), at(t, 1));
        m.emit(S::Op::kBarrier);
        m.emit(S::Op::kXor, S::rdst(a, 1), at(a, 0), S::msrc(m.imm_u(0xffc, 0, 0, 0)));
        m.emit(S::Op::kLdS, S::rdst(a, 4), at(a, 0));
        for (uint32_t i = 1; i < n; ++i) m.emit(S::Op::kXor, S::rdst(t), S::rsrc(t), S::rsrc(t + i));
        m.emit(S::Op::kIAdd, S::rdst(t), S::rsrc(t), at(a, 2));
        m.emit(S::Op::kStG, none, at(a, 1), S::rsrc(t));
        gpu::pipe::State st;
        ComputeRun r;
        st.cs = fb->pipe_shader_create(fb, m), st.sbuf[0] = {kA, 16384};
        CHECK(st.cs);
        CHECK_COMPUTE((gpu::pipe::Dispatch{{2, 1, 1}, {}}));
        CHECK(r.simd == 16 && r.threads == 64 && r.barrier && r.right == 0xffff && r.slm == (k ? 3u : 4u) && !r.push);
        CHECK(k ? !r.scratch : r.scratch && r.scratch == d.r3d->scratch_thread[kScratchCs] && d.r3d->scratch[kScratchCs].size == uint64_t{r.scratch} * 768);
        fb->pipe_shader_destroy(fb, st.cs);
    }
    // images: the program follows the bound format, an unbound one reads zero
    {
        S::Module m;
        m.stage = S::Stage::kCompute, m.local_size[0] = 8, m.local_size[1] = 8;
        m.image(1, S::TexTarget::k2D, S::TexRet::kUint, false), m.image(5, S::TexTarget::k2D, S::TexRet::kUint, true), m.image(6, S::TexTarget::k2D, S::TexRet::kUint, false);
        const uint32_t id = m.input(S::Sem::kGlobalId), t = m.temp(2);
        for (uint32_t k = 0; k < 2; ++k) {
            S::Inst& l = m.emit(S::Op::kLdImg, S::rdst(t + k), S::isrc(id));
            l.unit = k ? 6 : 1, l.target = S::TexTarget::k2D;
        }
        m.emit(S::Op::kIAdd, S::rdst(t), S::rsrc(t), S::rsrc(t + 1));
        m.emit(S::Op::kIAdd, S::rdst(t), S::rsrc(t), S::isrc(id));
        S::Inst& w = m.emit(S::Op::kStImg, none, S::isrc(id), S::rsrc(t));
        w.unit = 5, w.target = S::TexTarget::k2D;
        gpu::pipe::State st;
        ComputeRun r;
        st.cs = fb->pipe_shader_create(fb, m);
        CHECK(st.cs);
        const PipeFmt fmts[] = {PipeFmt::kR8G8B8A8Uint, PipeFmt::kR10G10B10A2Uint, PipeFmt::kR16G16Uint, PipeFmt::kR32G32B32A32Uint, PipeFmt::kR8G8B8A8Uint};
        auto bind = [&](gpu::pipe::Image& im, uint64_t v, PipeFmt f, uint32_t pitch) {
            im = {}, im.tex.fmt = f, im.tex.width = 30, im.tex.height = 21, im.tex.pitch = pitch, im.tex.target = abi::PipeTexTarget::k2D;
            im.tex.mem = {v, pitch * 21u};
        };
        for (const PipeFmt f : fmts) {
            bind(st.img[1], kImg, PipeFmt::kR16G16B16A16Uint, 512), bind(st.img[5], kImg + 65536, f, 1024);
            CHECK_COMPUTE((gpu::pipe::Dispatch{{4, 3, 1}, {}}));
            CHECK(r.simd == 16 && r.threads == 4 && r.push == 2);
        }
        bind(st.img[5], kImg + 65536, PipeFmt::kR9G9B9E5Float, 1024);
        CHECK(!fb->pipe_dispatch(fb, st, {{1, 1, 1}, {}}) && has_str(fb->pipe_reason ? fb->pipe_reason : "", "image format"));
        fb->pipe_shader_destroy(fb, st.cs);
    }
    // images in the hardware's layout: typed access adds SurfaceMinLOD to the level of the message, which is 0
    for (const auto target : {abi::PipeTexTarget::k2D, abi::PipeTexTarget::k2DArray, abi::PipeTexTarget::kCube, abi::PipeTexTarget::k3D}) {
        S::Module m;
        m.stage = S::Stage::kCompute, m.local_size[0] = 8;
        const bool flat = target == abi::PipeTexTarget::k2D;
        m.image(0, flat ? S::TexTarget::k2D : S::TexTarget::k2DArray, S::TexRet::kUint, true);
        S::Inst& w = m.emit(S::Op::kStImg, none, S::isrc(m.input(S::Sem::kGlobalId)), S::msrc(m.imm_u(1, 2, 3, 4)));
        w.target = m.images[0].target;
        gpu::pipe::State st;
        st.cs = fb->pipe_shader_create(fb, m), st.cs_ir = &m;
        CHECK(st.cs);
        gpu::pipe::Texture& t = st.img[0].tex;
        t.fmt = PipeFmt::kR32Uint, t.target = target, t.width = t.height = 32, t.levels = 4, t.depth = flat ? 1 : target == abi::PipeTexTarget::kCube ? 6 : 8;
        const uint64_t size = fb->pipe_tex_size(fb, t);
        t.driver_layout = true, t.mem = {kImg, size};
        CHECK(size && kImg + size <= kLimit);
        for (uint32_t l = 0; l < 4; ++l) {
            st.img[0].level = l;
            const size_t from = s.rcs.batches.size();
            CHECK(fb->pipe_dispatch(fb, st, {{1, 1, 1}, {}}));
            uint32_t n = 0;
            (void)decode_since(s, from, &n);
            const std::string x = image_surface(s, s.rcs.batches.back());
            const uint32_t layers = target == abi::PipeTexTarget::k3D ? 8 >> l : t.depth;
            CHECK(n && has_str(field(x, "Surface Type").c_str(), "2D"));
            CHECK_EQ(hex_field(x, "Surface Min LOD"), l);
            CHECK_EQ(hex_field(x, "MIP Count / LOD"), 0u);
            CHECK_EQ(hex_field(x, "Render Target View Extent"), layers - 1);
            CHECK_EQ(hex_field(x, "Depth"), layers - 1);
        }
        fb->pipe_shader_destroy(fb, st.cs);
    }
    // results of draws become linear before a dispatch, textures are read through samplers
    {
        S::Module m;
        m.stage = S::Stage::kCompute, m.local_size[0] = 16, m.sbuf(0, true), m.sampler(3, S::TexTarget::k2D);
        const uint32_t id = m.input(S::Sem::kGlobalId), t = m.temp(2);
        m.emit(S::Op::kI2F, S::rdst(t), S::isrc(id));
        S::Inst& x = m.emit(S::Op::kTex, S::rdst(t + 1), S::rsrc(t));
        x.unit = 3, x.target = S::TexTarget::k2D;
        m.emit(S::Op::kIMul, S::rdst(t), S::isrc(id), S::msrc(m.imm_u(16, 16, 16, 16)));
        m.emit(S::Op::kStG, none, at(t, 0), S::rsrc(t + 1));
        gpu::pipe::State st;
        st.cs = fb->pipe_shader_create(fb, m), st.cs_ir = &m, st.sbuf[0] = {kA, 4096};
        CHECK(st.cs);
        gpu::pipe::Surface c;
        c.mem = {kImg, 256 * 64}, c.width = 64, c.height = 64, c.pitch = 256, c.fmt = PipeFmt::kR8G8B8A8Unorm;
        gpu::pipe::State clr;
        clr.ncolor = 1, clr.color[0] = c, clr.blend[0].color_mask = 15;
        gpu::pipe::Clear cl;
        cl.mask = abi::kPipeClearColor;
        CHECK(fb->pipe_clear(fb, clr, cl));
        auto& tb = st.tex[2][3];
        tb.tex.mem = c.mem, tb.tex.fmt = c.fmt, tb.tex.width = tb.tex.height = 64, tb.tex.levels = 1, tb.tex.target = abi::PipeTexTarget::k2D;
        const size_t from = s.rcs.batches.size();
        CHECK(fb->pipe_dispatch(fb, st, {{1, 1, 1}, {}}));
        uint32_t n = 0;
        const std::string t2 = decode_since(s, from, &n);
        CHECK(count(t2, "3DPRIMITIVE") >= 1 && count(t2, "GPGPU_WALKER") == 1 && t2.rfind("3DPRIMITIVE") < t2.find("GPGPU_WALKER"));
        CHECK_STR(field(t2, "Sampler Count", t2.find("MEDIA_INTERFACE")), "1 (Between 1 and 4 samplers used)");
        // a buffer the shader writes over the tiled copy of a target
        st.sbuf[0] = {kImg, 4096};
        CHECK(fb->pipe_clear(fb, clr, cl) && fb->pipe_dispatch(fb, st, {{1, 1, 1}, {}}));
        (void)decode_since(s, from);
        for (const Shadow* x : d.r3d->shadows) CHECK(!(x->src.vram < kImg + 4096 && kImg < x->src.vram + x->src.size) || !x->shadow_valid || !x->src_valid);
        fb->pipe_shader_destroy(fb, st.cs);
    }
}
