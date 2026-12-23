// Program binaries: every program the other cases link is linked again and goes through save() and load()
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <malloc.h>

static size_t bin_programs, bin_altered, bin_accepted;

static void bin_seal(std::vector<uint8_t>& b) {
    uint32_t sum = 0x811c9dc5u, h[4];
    for (size_t i = 16; i < b.size(); ++i) sum = (sum ^ b[i]) * 0x01000193u;
    memcpy(h, b.data(), 16), h[2] = static_cast<uint32_t>(b.size()), h[3] = sum, memcpy(b.data(), h, 16);
}

static bool bin_load(const std::vector<uint8_t>& b, const Options& o, Program& p) {
    const std::vector<uint8_t> tight(b); // without room behind it for the address sanitizer
    return load(tight.data(), tight.size(), 7, o, p);
}

// What libGL does with a program without checking it
static void bin_use(const Program& p) {
    uint32_t sum = 0, a, b;
    for (const gpu::Vec<Uniform>* list : {&p.uniforms, &p.buffer_vars})
        for (const Uniform& u : *list) {
            sum += static_cast<uint32_t>(strlen(p.str(u.name)));
            for (uint32_t s = 0; s < kLinkStages; ++s)
                for (uint32_t e = 0; u.offset[s] != kNoSlot && e < u.array; ++e)
                    for (uint32_t c = 0; c < u.cols; ++c)
                        for (uint32_t r = 0; r < u.words(); ++r) sum += p.defaults[s].data()[u.offset[s] + (e * u.cols + c) * u.col_slots() * 4 + r];
        }
    for (const UniformLoc& l : p.locations)
        if (l.uniform < kInactiveUniform) sum += p.uniforms.data()[l.uniform].array - l.element;
    for (const ImageUnit& i : p.images) sum += p.uniforms.data()[i.uniform].array;
    for (uint32_t s = 0; s < kLinkStages; ++s) {
        sum += sub_locations(p, s) + sub_indices(p, s) + find_sub_uniform(p, s, "x[1]", 4, a, b);
        for (const SamplerUnit& u : p.samplers)
            if (p.sampler_lod[s] != kNoSlot && (u.stages >> s & 1)) sum += p.defaults[s].data()[(p.sampler_lod[s] + u.unit[s]) * 4 + 2];
    }
    for (const SubUniform& u : p.sub_uniforms)
        for (uint32_t k = 0; k < u.ncompat; ++k) sum += p.sub_compat.data()[u.compat + k] + p.uniforms.data()[u.uniform].array;
    sum += find_uniform(p, "x[1]", 4, a, b) + find_resource(p, p.inputs, "x[1]", 4, a, b) + find_resource(p, p.outputs, "x[1]", 4, a, b);
    sum += static_cast<uint32_t>(find_attrib(p, "x[1]", 4) + find_frag_output(p, "x[1]", 4));
    gpu::Vec<uint8_t> again;
    CHECK(save(p, 7, again), "an altered program does not save");
    if (p.separable && !p.compute) {
        const Program* src[kLinkStages] = {&p, &p, p.has_gs ? &p : nullptr, p.has_tc ? &p : nullptr, p.has_te ? &p : nullptr};
        Program joined;
        join(src, joined);
    }
    static volatile uint32_t sink;
    sink = sink + sum;
}

// p and q: the same program, linked with other bytes in fresh heap memory
static void bin_check(const Program& p, const Program& q, const Options& o) {
    gpu::Vec<uint8_t> a, b, c;
    ++bin_programs;
    CHECK(save(p, 7, a) && save(q, 7, b) && a.size() == b.size() && !memcmp(a.data(), b.data(), a.size()), "equal programs have different binaries");
    Program l;
    const std::vector<uint8_t> good(a.data(), a.data() + a.size());
    CHECK(bin_load(good, o, l), "a binary does not load");
    CHECK(l.ok && save(l, 7, c) && a.size() == c.size() && !memcmp(a.data(), c.data(), a.size()), "a loaded program has another binary");
    if (!l.ok) return;
    bin_use(l);
    CHECK(!load(a.data(), a.size(), 8, o, l) && !load(a.data(), a.size() - 1, 7, o, l) && !load(a.data(), 15, 7, o, l) && !load(a.data(), 0, 7, o, l), "a binary under another key or cut off loads");
    static uint32_t seed = 12345;
    auto rnd = [](uint32_t n) { return seed = seed * 1664525u + 1013904223u, static_cast<uint32_t>(uint64_t{seed >> 1} * n >> 31); };
    static const uint32_t words[] = {0, 1, 2, 4, 5, 16, 32, 255, 256, 65535, 0x7fffffff, 0x80000000, 0xfffffffe, 0xffffffff};
    for (uint32_t k = 0; k < 64; ++k, ++bin_altered) {
        std::vector<uint8_t> bad(good);
        if (k < 8) bad.resize(16 + rnd(static_cast<uint32_t>(good.size() - 16)));
        // The tables follow the modules: most alterations go to the second half
        const uint32_t half = static_cast<uint32_t>(bad.size() - 16) / 2, at = 16 + (k & 3 ? half + rnd(half + 1) : rnd(half + 1));
        if (k >= 8 && k & 1 && at + 4 <= bad.size()) memcpy(bad.data() + at, &words[rnd(14)], 4);
        else if (k >= 8 && at < bad.size()) bad[at] = static_cast<uint8_t>(k & 2 ? bad[at] ^ 1u << rnd(8) : rnd(256));
        bin_seal(bad);
        Program x;
        if (bin_load(bad, o, x)) ++bin_accepted, bin_use(x);
    }
}

static bool bin_link(const Shader& vs, const Shader& fs, const AttribBinding* binds, size_t nbinds, Program& out, const AttribBinding* frag = nullptr, size_t nfrag = 0,
                     const Capture& capture = {}, const Shader* gs = nullptr, bool separable = false, const Shader* tc = nullptr, const Shader* te = nullptr) {
    mallopt(M_PERTURB, 0x5a);
    const bool ok = link(vs, fs, binds, nbinds, out, frag, nfrag, capture, gs, separable, tc, te);
    if (!ok) return false;
    mallopt(M_PERTURB, 0xc3);
    Program q;
    CHECK(link(vs, fs, binds, nbinds, q, frag, nfrag, capture, gs, separable, tc, te), "the second link fails");
    bin_check(out, q, fs.opt);
    return true;
}

static bool bin_link_compute(const Shader& cs, Program& out, bool separable = false) {
    mallopt(M_PERTURB, 0x5a);
    if (!link_compute(cs, out, separable)) return false;
    mallopt(M_PERTURB, 0xc3);
    Program q;
    CHECK(link_compute(cs, q, separable), "the second link fails");
    bin_check(out, q, cs.opt);
    return true;
}
#define link(...) bin_link(__VA_ARGS__)
#define link_compute(...) bin_link_compute(__VA_ARGS__)

static void run_binaries() {
    CHECK(bin_programs > 500 && bin_accepted > 1000, "few programs went through binaries");
    printf("binaries: %zu programs, %zu altered ones, %zu of them load\n", bin_programs, bin_altered, bin_accepted);
}
