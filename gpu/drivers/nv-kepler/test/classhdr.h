// Host test: reads NVIDIA's class headers at run time to check methods and fields the driver writes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

// A method of the header: NAME (0x...) or NAME 0x... with at least one NAME_FIELD hi:lo line; indexed ones
// NAME(j) (0xBASE+(j)*S) and NAME(i,j) (0xBASE+(i)*S+(j)*T) cover base + n * (smallest stride).
struct ClassMethod {
    std::string name;
    uint32_t fields = 0; // bits covered by the fields
    uint32_t stride = 0; // indexed: smallest stride
};

struct ClassHdr {
    std::map<uint32_t, ClassMethod> methods;
    std::map<std::string, uint32_t> values; // every NAME (0x...) of the file
    std::string prefix;                     // NVA097_
    bool ok = false;

    bool load(const std::string& path) {
        std::ifstream in(path);
        if (!in) return false;
        std::map<std::string, uint32_t> addr, stride;
        std::map<std::string, std::pair<int, int>> ranges;
        std::string line;
        while (std::getline(in, line)) {
            std::istringstream ls(line);
            std::string def, name, val;
            if (!(ls >> def >> name >> val) || def != "#define") continue;
            if (const size_t paren = name.find('('); paren != std::string::npos) {
                // NAME(j) (0x2000+(j)*64): base and the smallest stride
                if (val.size() < 4 || val[0] != '(' || val[1] != '0' || val[2] != 'x') continue;
                const std::string n = name.substr(0, paren);
                addr[n] = static_cast<uint32_t>(std::strtoul(val.c_str() + 1, nullptr, 16));
                uint32_t s = ~0u;
                for (size_t at = val.find(")*"); at != std::string::npos; at = val.find(")*", at + 2))
                    s = std::min(s, static_cast<uint32_t>(std::strtoul(val.c_str() + at + 2, nullptr, 0)));
                if (s && s != ~0u) stride[n] = s;
                continue;
            }
            int hi, lo;
            char colon;
            std::istringstream vs(val);
            const size_t at = val[0] == '(' ? 1 : 0;
            if (val.size() > at + 2 && val[at] == '0' && (val[at + 1] == 'x' || val[at + 1] == 'X')) {
                addr[name] = static_cast<uint32_t>(std::strtoul(val.c_str() + at, nullptr, 16));
            } else if (vs >> hi >> colon >> lo && colon == ':') {
                ranges[name] = {hi, lo};
            }
        }
        for (const auto& [n, v] : addr) {
            values[n] = v;
            uint32_t bits = 0;
            bool any = false;
            for (auto it = ranges.lower_bound(n + "_"); it != ranges.end() && it->first.compare(0, n.size() + 1, n + "_") == 0;
                 ++it) {
                // only direct fields NAME_FIELD, not NAME_FIELD_SUB of a deeper method name
                if (addr.count(it->first)) continue;
                const auto [hi, lo] = it->second;
                for (int b = lo; b <= hi && b < 32; ++b) bits |= 1u << b;
                any = true;
            }
            const auto st = stride.find(n);
            if (any && !methods.count(v)) methods[v] = {n, bits, st == stride.end() ? 0u : st->second};
        }
        if (!methods.empty()) prefix = methods.begin()->second.name.substr(0, methods.begin()->second.name.find('_') + 1);
        ok = !methods.empty();
        return ok;
    }
    // An indexed method covers mthd when no direct method lies between its base and mthd (interleaved arrays: the
    // nearest base whose stride fits)
    [[nodiscard]] const ClassMethod* find(uint32_t mthd) const {
        for (auto it = methods.upper_bound(mthd); it != methods.begin();) {
            --it;
            if (it->first == mthd) return &it->second;
            if (!it->second.stride) return nullptr;
            if ((mthd - it->first) % it->second.stride == 0) return &it->second;
        }
        return nullptr;
    }
    [[nodiscard]] uint32_t value(const std::string& n) const {
        auto it = values.find(n);
        if (it == values.end()) {
            std::fprintf(stderr, "class header: %s missing\n", n.c_str());
            std::exit(2);
        }
        return it->second;
    }
    // Method name without the class prefix
    [[nodiscard]] std::string bare(const ClassMethod& m) const { return m.name.substr(prefix.size()); }
};

// QMD layout of a *qmd.h header: fields PREFIX_NAME MW(hi:lo), indexed PREFIX_NAME(i) MW((a+(i)*s):(b+(i)*s)) for
// i < 8 (the constant buffers).
struct QmdHdr {
    struct Field {
        uint32_t hi, lo;
    };
    std::map<std::string, Field> fields;
    uint32_t bits = 0; // highest bit + 1
    bool ok = false;

    bool load(const std::string& path, const std::string& prefix) {
        std::ifstream in(path);
        if (!in) return false;
        std::string line;
        while (std::getline(in, line)) {
            std::istringstream ls(line);
            std::string def, name, val;
            if (!(ls >> def >> name >> val) || def != "#define" || name.compare(0, prefix.size(), prefix) != 0 ||
                val.compare(0, 3, "MW(") != 0)
                continue;
            name = name.substr(prefix.size());
            if (const size_t paren = name.find("(i)"); paren != std::string::npos) {
                // MW((959+(i)*64):(928+(i)*64))
                unsigned a, s1, b, s2;
                if (std::sscanf(val.c_str(), "MW((%u+(i)*%u):(%u+(i)*%u))", &a, &s1, &b, &s2) != 4) continue;
                for (unsigned i = 0; i < 8; ++i) add(name.substr(0, paren) + "(" + std::to_string(i) + ")", a + i * s1, b + i * s2);
                continue;
            }
            unsigned hi, lo;
            if (std::sscanf(val.c_str(), "MW(%u:%u)", &hi, &lo) == 2) add(name, hi, lo);
        }
        ok = !fields.empty();
        return ok;
    }
    // Word-relative fields PREFIXw_NAME hi:lo of a *tex.h header (TEXHEAD, TEXSAMP), as bits w * 32 + lo
    bool load_words(const std::string& path, const std::string& prefix) {
        std::ifstream in(path);
        if (!in) return false;
        std::string line;
        while (std::getline(in, line)) {
            std::istringstream ls(line);
            std::string def, name, val;
            unsigned w, hi, lo;
            int used = 0;
            if (!(ls >> def >> name >> val) || def != "#define" || name.compare(0, prefix.size(), prefix) != 0 ||
                std::sscanf(name.c_str() + prefix.size(), "%u_%n", &w, &used) != 1 || !used ||
                std::sscanf(val.c_str(), "%u:%u", &hi, &lo) != 2 || val.find(':') == std::string::npos)
                continue;
            add(name.substr(prefix.size() + used), w * 32 + hi, w * 32 + lo);
        }
        ok = !fields.empty();
        return ok;
    }
    void add(const std::string& n, uint32_t hi, uint32_t lo) {
        fields[n] = {hi, lo};
        bits = std::max(bits, hi + 1);
    }
    [[nodiscard]] const Field& field(const std::string& n) const {
        auto it = fields.find(n);
        if (it == fields.end()) {
            std::fprintf(stderr, "qmd header: %s missing\n", n.c_str());
            std::exit(2);
        }
        return it->second;
    }
    [[nodiscard]] uint64_t get(const std::vector<uint32_t>& q, const std::string& n) const {
        const Field& f = field(n);
        uint64_t v = 0;
        for (uint32_t b = f.lo; b <= f.hi; ++b)
            if (q[b / 32] >> (b % 32) & 1) v |= 1ull << (b - f.lo);
        return v;
    }
    // Bits of q outside every field, and bits set in fields named RESERVED
    [[nodiscard]] std::vector<uint32_t> stray(const std::vector<uint32_t>& q) const {
        std::vector<bool> named(bits);
        for (const auto& [n, f] : fields)
            if (n.find("RESERVED") == std::string::npos)
                for (uint32_t b = f.lo; b <= f.hi; ++b) named[b] = true;
        std::vector<uint32_t> out;
        for (uint32_t b = 0; b < q.size() * 32; ++b)
            if ((q[b / 32] >> (b % 32) & 1) && (b >= bits || !named[b])) out.push_back(b);
        return out;
    }
};

// Headers from open-gpu-doc (tmp/open-gpu-doc of the main checkout) or Mesa's copy; KEP_CLASS_DIR overrides.
inline std::string class_path(const char* sub, const char* file) {
    std::vector<std::string> dirs;
    if (const char* e = std::getenv("KEP_CLASS_DIR")) dirs.push_back(std::string(e) + "/" + sub);
    dirs.push_back(std::string("/home/ai/src/krnl/tmp/open-gpu-doc/src/classes/") + sub);
    if (const char* h = std::getenv("HOME")) dirs.push_back(std::string(h) + "/src/mesa/src/nouveau/headers/nvidia/classes");
    for (const auto& d : dirs) {
        std::ifstream f(d + "/" + file);
        if (f) return d + "/" + file;
    }
    return {};
}
