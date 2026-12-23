// Scratch memory behind a surface entry of Gfx7.5: the messages to it by hand, and whether a program uses the entry itself
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static uint32_t g_scratch_bti = 0; // 0: programs use the stateless surface
// XE_CG_SCRATCH=entry[,pointer of the 3DSTATE commands]
static void scratch_setup(eusim::Scratch* s, uint32_t n) {
#ifdef SCRATCH_SURFACE // set by build.sh when the compiler has the entry
    if (gfx7() && !gfx6()) g_scratch_bti = eu::kBtScratch;
    for (uint32_t k = 0; g_scratch_bti && k < n; ++k) s[k].bti = g_scratch_bti, s[k].pointer = 0;
#endif
    const char* e = std::getenv("XE_CG_SCRATCH");
    if (!e) return;
    char* end = nullptr;
    g_scratch_bti = uint32_t(std::strtoul(e, &end, 0));
    for (uint32_t k = 0; k < n; ++k) s[k].bti = g_scratch_bti, s[k].pointer = *end ? uint32_t(std::strtoul(end + 1, nullptr, 0)) : 0;
}

// Entries of the binding table that the program or the driver has for something else
static bool entry_taken(const Module& m, const eu::Program& p, uint32_t bti) {
    const auto in = [&](uint32_t first, uint64_t mask) { return bti >= first && bti - first < 64 && mask >> (bti - first) & 1; };
    const uint64_t pulls = (uint64_t{1} << p.pull.size()) - 1;
    uint64_t images = 0;
    for (const ir::Image& i : m.images) images |= uint64_t{1} << i.unit;
    return in(0, m.stage == ir::Stage::kFragment ? 0xff : 0) || in(eu::kBtTex, p.tex_mask) || in(eu::kBtCbuf, pulls) || in(eu::kBtBuf, p.sbuf_mask) ||
           in(eu::kBtImage, images) || in(eu::kBtGather, p.gather_mask) || bti == eu::kBtiSlm || bti >= 255;
}
static void scratch_entry(const char* name, const Module& m, const eu::Program& p) {
    eusim::Scratch::program() = name;
    if (g_scratch_bti && p.scratch) CHECK(!entry_taken(m, p, g_scratch_bti), "%s: entry %u of the scratch memory is taken", name, g_scratch_bti);
}

// After all programs: nothing undefined was read alone or used from a whole register, nor anything left to the stateless surface
static void scratch_end() {
    eusim::Scratch::report();
    const auto& c = eusim::Scratch::counts();
    CHECK(!c.unset && !c.used, "%llu reads of scratch memory that the thread had not written, %llu used", (unsigned long long)c.unset, (unsigned long long)c.used);
}

enum class ScratchFault { kNone, kNoBase, kSmall, kStateless };
static std::string scratch_round(uint32_t form, uint32_t simd, uint32_t id, ScratchFault f, uint32_t& wrong) {
    constexpr uint32_t kBti = 238, kThreads = 280;
    const eu::Gen& g = *eu::gen_for(75);
    eusim::Scratch mem;
    mem.bti = kBti, mem.pointer = 0x00400000;
    if (f == ScratchFault::kSmall) mem.surface = uint64_t{kThreads - 1} << 10;
    eusim::Machine t;
    t.gfx7 = true, t.simd = simd, t.dispatch = (1u << simd) - 1;
    t.scratch_space(mem, 1024, kThreads, id);
    const uint32_t wr = simd / 8, base = f == ScratchFault::kNoBase ? 0 : (t.reg(0, 5) & ~0x3ffu) - mem.pointer;
    const uint8_t bti = f == ScratchFault::kStateless ? 255 : kBti;
    for (const bool write : {true, false}) {
        eu::Inst i;
        const bool hdr = form == 2; // of blocks, with the offset in OWORDs
        const eu::Msg msg = form == 0 ? eu::hdc_untyped(write, bti, 1, simd, g) : form == 1 ? eu::hdc_byte_scattered(write, bti, 32, simd, g) : eu::hdc_oword_block(write, bti, 2 * wr, true, g);
        i.op = eu::Op::kSend, i.exec = uint8_t(simd), i.src[0] = eu::grf(20, eu::Type::kUD), i.dst = write ? eu::null_reg() : eu::grf(40, eu::Type::kUD);
        CHECK(eu::set_msg(i, msg, (hdr ? 1 : wr) + (write ? wr : 0), 0, write ? 0 : wr, hdr, g), "scratch message %u", form);
        for (uint32_t l = 0; l < 8; ++l) t.set(20, l, 0);
        if (hdr) t.set(20, 2, (base + 64) / 16);
        for (uint32_t l = 0; l < simd; ++l) {
            if (!hdr) t.set(20, l, base + 64 + 4 * l);
            if (write) t.set(20 + (hdr ? 1 : wr), l, 0x1000 * (form + 1) + l);
        }
        t.send(i, t.dispatch);
    }
    wrong = 0;
    for (uint32_t l = 0; l < simd; ++l) wrong += t.reg(40, l) != 0x1000 * (form + 1) + l;
    return t.error;
}
static void scratch_model() {
    if (!gfx7() || gfx6()) return;
    const auto expect = [](uint32_t id, ScratchFault f, const char* error) {
        for (uint32_t form = 0; form < 3; ++form)
            for (const uint32_t simd : {8u, 16u}) {
                uint32_t wrong = 0;
                const std::string e = scratch_round(form, simd, id, f, wrong);
                CHECK(e == error && !wrong == !*error, "scratch form %u simd%u thread %u: \"%s\", %u wrong", form, simd, id, e.c_str(), wrong);
            }
    };
    for (const uint32_t id : {0u, 1u, 279u}) expect(id, ScratchFault::kNone, "");
    expect(5, ScratchFault::kNoBase, "scratch memory of another thread");
    expect(278, ScratchFault::kSmall, ""), expect(279, ScratchFault::kSmall, "access outside of the scratch memory");
    expect(0, ScratchFault::kStateless, "stateless message");
    eusim::Scratch::counts() = {}; // of programs from here on
    // an entry of each kind that a program has itself
    Module m;
    m.stage = ir::Stage::kFragment;
    eu::Program p;
    p.tex_mask = 1u << 3, p.sbuf_mask = 1u << 2, p.gather_mask = 1u << 1, p.pull.push(0);
    m.image(4, TexTarget::k2D, ir::TexRet::kUint, true);
    for (const uint32_t bti : {0u, eu::kBtTex + 3, eu::kBtCbuf, eu::kBtBuf + 2, eu::kBtImage + 4, eu::kBtGather + 1, 254u, 255u}) CHECK(entry_taken(m, p, bti), "entry %u is free", bti);
    for (const uint32_t bti : {eu::kBtTex + 2, eu::kBtCbuf + 1, eu::kBtBuf + 1, eu::kBtImage + 3, eu::kBtGather, 238u}) CHECK(!entry_taken(m, p, bti), "entry %u is taken", bti);
}
