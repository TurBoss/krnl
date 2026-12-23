// Host test: SPIR-V frontend over a SPIR-V corpus, TGSI emission and malformed input fuzzing
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "core/shader/spirv.h"
#include "core/shader/tgsi.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <string>

using namespace gpu::shader;

static bool read_file(const char* path, std::vector<uint32_t>& w) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    std::vector<uint8_t> b;
    uint8_t buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) b.insert(b.end(), buf, buf + n);
    fclose(f);
    w.resize(b.size() / 4);
    memcpy(w.data(), b.data(), w.size() * 4);
    return true;
}

static Stage stage_of(const char* path) {
    return strstr(path, ".frag") ? Stage::kFragment : strstr(path, ".geom") ? Stage::kGeometry : strstr(path, ".tesc") ? Stage::kTessCtrl : strstr(path, ".tese") ? Stage::kTessEval : strstr(path, ".comp") ? Stage::kCompute : Stage::kVertex;
}

struct Rng {
    uint64_t s;
    uint32_t next() {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        return static_cast<uint32_t>(s >> 11);
    }
};

static const char* out_dir;
static bool g_doubles; // of files with f64_ in their name

static int translate(const std::vector<uint32_t>& w, Stage st, bool verbose, bool tgsi_out, std::string* why, const char* name = nullptr) {
    SpirvOptions o;
    o.stage = st, o.float64 = g_doubles;
    Module m;
    SpirvReflection r;
    SpirvError e;
    if (!spirv_to_ir(w.data(), w.size(), o, m, &r, &e)) {
        if (why) {
            char t[256];
            snprintf(t, sizeof t, "%s (word %u, opcode %u)", e.msg ? e.msg : "?", e.word, e.opcode);
            *why = t;
        }
        return 0;
    }
    if (verbose) {
        std::vector<char> d(1 << 20);
        dump(m, d.data(), d.size());
        printf("%s\n", d.data());
        for (size_t i = 0; i < r.textures.size(); ++i)
            printf("tex unit %u target %u set %u binding %u idx %u sampler %d/%d\n", r.textures[i].unit,
                   unsigned(r.textures[i].target), r.textures[i].image_set, r.textures[i].image_binding,
                   r.textures[i].image_index, int(r.textures[i].sampler_set), int(r.textures[i].sampler_binding));
        for (size_t i = 0; i < r.ubos.size(); ++i)
            printf("ubo cbuf %u set %u binding %u idx %u size %u\n", r.ubos[i].cbuf, r.ubos[i].set, r.ubos[i].binding,
                   r.ubos[i].index, r.ubos[i].size);
        printf("push %u\n", r.push_constant_size);
    }
    if (name) {
        // Opposite byte order must translate to the identical module.
        std::vector<uint32_t> sw(w);
        for (uint32_t& x : sw) x = __builtin_bswap32(x);
        Module m2;
        std::vector<char> d1(1 << 22), d2(1 << 22);
        if (!spirv_to_ir(sw.data(), sw.size(), o, m2, nullptr, nullptr) || (dump(m, d1.data(), d1.size()), dump(m2, d2.data(), d2.size()),
                                                                           strcmp(d1.data(), d2.data()))) {
            if (why) *why = "byte-swapped module differs";
            return -1;
        }
    }
    gpu::Vec<char> t;
    bool no_tgsi = st >= Stage::kGeometry || g_doubles; // the TGSI backend has no geometry stage and no layer input
    for (const Io& io : m.inputs) no_tgsi |= io.sem == Sem::kLayer;
    if (no_tgsi) return 1;
    if (!emit_tgsi(m, t)) {
        if (why) *why = "tgsi emission failed";
        return -1;
    }
    if (tgsi_out) fwrite(t.data(), 1, t.size() - 1, stdout);
    if (out_dir && name) {
        const char* b = strrchr(name, '/');
        std::string p = std::string(out_dir) + "/" + (b ? b + 1 : name) + ".tgsi";
        FILE* f = fopen(p.c_str(), "wb");
        if (f) fwrite(t.data(), 1, t.size() - 1, f), fclose(f);
    }
    return 1;
}

int main(int argc, char** argv) {
    bool verbose = false, tgsi = false, fuzz = false;
    uint32_t iters = 200;
    int fails = 0, ok = 0, rej = 0, fuzzed = 0, fuzz_ok = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "-v")) { verbose = true; continue; }
        if (!strcmp(argv[i], "-t")) { tgsi = true; continue; }
        if (!strcmp(argv[i], "-f")) { fuzz = true; continue; }
        if (!strcmp(argv[i], "-n") && i + 1 < argc) { iters = atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "-o") && i + 1 < argc) { out_dir = argv[++i]; continue; }
        g_doubles = strstr(argv[i], "/f64_") != nullptr;
        std::vector<uint32_t> w;
        if (!read_file(argv[i], w)) {
            printf("FAIL %s: cannot read\n", argv[i]);
            ++fails;
            continue;
        }
        const bool expect_fail = strstr(argv[i], "bad_") != nullptr;
        std::string why;
        const int r = translate(w, stage_of(argv[i]), verbose, tgsi, &why, argv[i]);
        if ((r == 1) == expect_fail) {
            printf("FAIL %s: %s\n", argv[i], r == 1 ? "accepted invalid module" : why.c_str());
            ++fails;
        } else if (expect_fail) {
            ++rej;
            if (verbose) printf("rejected %s: %s\n", argv[i], why.c_str());
        } else {
            ++ok;
        }
        if (!fuzz) continue;
        // Truncations, then random word / bit corruption; only crashes, hangs and sanitizer reports count.
        for (size_t n = 0; n < w.size(); ++n) {
            std::vector<uint32_t> c(w.begin(), w.begin() + n);
            translate(c, stage_of(argv[i]), false, false, nullptr);
            ++fuzzed;
        }
        Rng rng{0x9e3779b97f4a7c15ull ^ w.size()};
        std::vector<size_t> starts; // instruction offsets
        for (size_t o = 5; o < w.size() && (w[o] >> 16);) starts.push_back(o), o += w[o] >> 16;
        if (starts.empty()) continue;
        const uint32_t bound = w[3];
        for (uint32_t k = 0; k < iters; ++k) {
            std::vector<uint32_t> c = w;
            const uint32_t edits = 1 + rng.next() % 3;
            for (uint32_t e = 0; e < edits; ++e) {
                const size_t at = 5 + rng.next() % (c.size() - 5);
                const size_t ii = starts[rng.next() % starts.size()];
                const uint32_t iwc = w[ii] >> 16;
                switch (rng.next() % 8) {
                case 0: c[at] ^= 1u << (rng.next() % 32); break;
                case 1:
                    if (iwc > 1) c[ii + 1 + rng.next() % (iwc - 1)] = 1 + rng.next() % bound;
                    break;
                case 2:
                    if (iwc > 1) c[ii + 1 + rng.next() % (iwc - 1)] = rng.next() % 64;
                    break;
                case 3: // delete instruction
                    if (ii + iwc <= c.size()) c.erase(c.begin() + ii, c.begin() + ii + iwc);
                    break;
                case 4: // duplicate instruction
                    if (ii + iwc <= c.size()) {
                        std::vector<uint32_t> d(c.begin() + ii, c.begin() + ii + iwc);
                        c.insert(c.begin() + ii, d.begin(), d.end());
                    }
                    break;
                case 5: { // move instruction elsewhere
                    if (ii + iwc > c.size()) break;
                    std::vector<uint32_t> d(c.begin() + ii, c.begin() + ii + iwc);
                    c.erase(c.begin() + ii, c.begin() + ii + iwc);
                    const size_t to = starts[rng.next() % starts.size()];
                    if (to <= c.size()) c.insert(c.begin() + to, d.begin(), d.end());
                    break;
                }
                case 6: // opcode of another instruction, same word count
                    c[ii] = (c[ii] & 0xffff0000u) | (w[starts[rng.next() % starts.size()]] & 0xffff);
                    break;
                default: c[at] = (c[at] & 0xffff) | ((rng.next() % 8) << 16); break;
                }
                if (c.size() <= 5) break;
            }
            if (translate(c, stage_of(argv[i]), false, false, nullptr) == 1) ++fuzz_ok;
            ++fuzzed;
        }
    }
    printf("%d translated, %d rejected as expected, %d failures, %d fuzz cases (%d mutants accepted)\n", ok, rej, fails, fuzzed, fuzz_ok);
    return fails ? 1 : 0;
}
