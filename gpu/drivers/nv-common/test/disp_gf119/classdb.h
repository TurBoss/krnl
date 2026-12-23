// Host test: NVIDIA display class headers parsed at run time, indexed methods, fields and enum values
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

struct ClassField {
    int hi = 0, lo = 0;
    std::set<uint32_t> enums;
};

struct ClassMethodDef {
    std::string name;
    std::map<std::string, ClassField> fields;
    uint32_t base = 0, stride_a = 0, stride_b = 0;
    int count_a = 1, count_b = 1;
};

// A method instance at one address: definition plus its indices.
struct ClassSlot {
    const ClassMethodDef* def = nullptr;
    int a = 0, b = 0;
};

struct ClassDb {
    std::string prefix; // NV917D_
    std::map<std::string, ClassMethodDef> defs;
    std::map<uint32_t, ClassSlot> slots;
    std::map<std::string, uint32_t> consts;
    std::map<std::string, std::pair<int, int>> fields_all;

    static uint32_t hex_after(const std::string& s, const std::string& key) {
        const size_t p = s.find(key);
        if (p == std::string::npos) return 0;
        return static_cast<uint32_t>(std::strtoul(s.c_str() + p + key.size(), nullptr, 16));
    }

    // Instances per index kind: heads 4, SORs 8, DACs 4, PIORs 4, second index 2 (cursor pairs) or 4 (spare noops).
    int count_for(const std::string& name, bool second) const {
        const std::string n = name.substr(prefix.size());
        if (second) return n.find("SPARE_NOOP") != std::string::npos ? 4 : 2;
        if (n.rfind("HEAD_", 0) == 0) return 4;
        if (n.rfind("SOR_", 0) == 0) return 8;
        if (n.rfind("DAC_", 0) == 0 || n.rfind("PIOR_", 0) == 0) return 4;
        return n.find("SPARE_NOOP") != std::string::npos ? 4 : 2;
    }

    bool load(const std::string& path, const std::string& pfx) {
        prefix = pfx;
        std::ifstream in(path);
        if (!in) return false;
        std::map<std::string, std::string> indexed; // NAME -> value expression
        std::string line;
        while (std::getline(in, line)) {
            std::istringstream ls(line);
            std::string def, name;
            if (!(ls >> def >> name) || def != "#define" || name.rfind(pfx, 0) != 0) continue;
            std::string val;
            std::getline(ls, val);
            const size_t b = val.find_first_not_of(" \t");
            if (b == std::string::npos) continue;
            val = val.substr(b, val.find_last_not_of(" \t\r") - b + 1);
            if (name.find("__SIZE_") != std::string::npos) continue;
            const size_t par = name.find('(');
            if (par != std::string::npos) {
                const std::string args = name.substr(par);
                if (args == "(i)") continue; // parametric enum, its expansions follow
                indexed[name.substr(0, par)] = val + " " + args;
                continue;
            }
            if (val.find("(i)") != std::string::npos) continue; // parametric field range
            int hi = 0, lo = 0;
            char colon = 0;
            std::istringstream vs(val);
            if (val.find(':') != std::string::npos && vs >> hi >> colon >> lo && colon == ':') {
                fields_all[name] = {hi, lo};
                continue;
            }
            const size_t at = val[0] == '(' ? 1 : 0;
            if (val.compare(at, 2, "0x") == 0 || val.compare(at, 2, "0X") == 0)
                consts[name] = static_cast<uint32_t>(std::strtoul(val.c_str() + at, nullptr, 16));
        }
        auto longest = [](const auto& m, const std::string& n) -> std::string {
            std::string best;
            for (size_t p = n.find('_'); p != std::string::npos; p = n.find('_', p + 1)) {
                const std::string pre = n.substr(0, p);
                if (m.count(pre)) best = pre;
            }
            return best;
        };
        // Non-indexed methods: constants with fields of their own that are no enum value of a field.
        for (const auto& [n, v] : consts) {
            const std::string rest = n.substr(prefix.size());
            if (rest == "DMA" || rest.rfind("DMA_", 0) == 0 || rest.rfind("CORE_NOTIFIER", 0) == 0 ||
                rest.find("CHANNEL_") != std::string::npos || !longest(fields_all, n).empty())
                continue;
            auto it = fields_all.lower_bound(n + "_");
            if (it == fields_all.end() || it->first.compare(0, n.size() + 1, n + "_") != 0) continue;
            ClassMethodDef d;
            d.name = n, d.base = v;
            defs[n] = d;
        }
        for (const auto& [n, e] : indexed) {
            ClassMethodDef d;
            d.name = n;
            d.base = static_cast<uint32_t>(std::strtoul(e.c_str() + (e[0] == '(' ? 1 : 0), nullptr, 16));
            const bool two = e.find("(a,b)") != std::string::npos, only_b = e.find("(b)") != std::string::npos &&
                                                                         e.find("(a)") == std::string::npos;
            if (only_b) {
                d.stride_b = hex_after(e, "(b)*");
                d.count_b = count_for(n, true);
            } else {
                d.stride_a = hex_after(e, "(a)*");
                d.count_a = count_for(n, false);
                if (two) {
                    d.stride_b = hex_after(e, "(b)*");
                    d.count_b = count_for(n, true);
                }
            }
            defs[n] = d;
        }
        for (const auto& [f, r] : fields_all) {
            const std::string m = longest(defs, f);
            if (m.empty()) continue;
            ClassField cf;
            cf.hi = r.first, cf.lo = r.second;
            defs[m].fields[f] = cf;
        }
        for (const auto& [n, v] : consts) {
            const std::string f = longest(fields_all, n);
            if (f.empty()) continue;
            const std::string m = longest(defs, f);
            if (m.empty() || !defs[m].fields.count(f)) continue;
            defs[m].fields[f].enums.insert(v);
        }
        for (const auto& [n, d] : defs) {
            if (d.fields.empty()) continue;
            for (int a = 0; a < d.count_a; ++a)
                for (int b = 0; b < d.count_b; ++b) {
                    const uint32_t addr = d.base + static_cast<uint32_t>(a) * d.stride_a + static_cast<uint32_t>(b) * d.stride_b;
                    if (!slots.count(addr)) slots[addr] = {&d, a, b};
                }
        }
        return !slots.empty();
    }

    [[nodiscard]] uint32_t value(const std::string& n) const {
        auto it = consts.find(prefix + n);
        if (it == consts.end()) {
            std::fprintf(stderr, "class header: %s%s missing\n", prefix.c_str(), n.c_str());
            std::exit(2);
        }
        return it->second;
    }
    [[nodiscard]] std::pair<int, int> field(const std::string& n) const {
        auto it = fields_all.find(prefix + n);
        if (it == fields_all.end()) {
            std::fprintf(stderr, "class header: field %s%s missing\n", prefix.c_str(), n.c_str());
            std::exit(2);
        }
        return it->second;
    }
    // Address of NAME, NAME(a) or NAME(a,b).
    [[nodiscard]] uint32_t mthd(const std::string& n, int a = 0, int b = 0) const {
        auto it = defs.find(prefix + n);
        if (it == defs.end()) {
            std::fprintf(stderr, "class header: method %s%s missing\n", prefix.c_str(), n.c_str());
            std::exit(2);
        }
        return it->second.base + static_cast<uint32_t>(a) * it->second.stride_a +
               static_cast<uint32_t>(b) * (it->second.stride_b ? it->second.stride_b : 0);
    }
    // Empty when `data` fits the method's fields and every field with enum values holds one of them.
    [[nodiscard]] std::string check(uint32_t addr, uint32_t data) const {
        auto it = slots.find(addr);
        char buf[160];
        if (it == slots.end()) {
            std::snprintf(buf, sizeof(buf), "method 0x%03x not in %sclass", addr, prefix.c_str());
            return buf;
        }
        const ClassMethodDef& d = *it->second.def;
        uint32_t bits = 0;
        for (const auto& [fn, f] : d.fields) {
            const uint32_t w = static_cast<uint32_t>(f.hi - f.lo + 1);
            const uint32_t mask = w >= 32 ? ~0u : ((1u << w) - 1);
            bits |= mask << f.lo;
            const uint32_t v = (data >> f.lo) & mask;
            if (!f.enums.empty() && !f.enums.count(v)) {
                std::snprintf(buf, sizeof(buf), "%s = 0x%x: no enum value of the class", fn.c_str(), v);
                return buf;
            }
        }
        if (data & ~bits) {
            std::snprintf(buf, sizeof(buf), "%s(%d,%d) data 0x%08x sets bits 0x%08x outside its fields", d.name.c_str(),
                          it->second.a, it->second.b, data, data & ~bits);
            return buf;
        }
        return {};
    }
};

inline std::string display_class_path(const char* file) {
    std::vector<std::string> dirs;
    if (const char* e = std::getenv("KEP_CLASS_DIR")) dirs.push_back(std::string(e) + "/display");
    dirs.push_back("/home/ai/src/krnl/tmp/open-gpu-doc/src/classes/display");
    for (const auto& d : dirs) {
        std::ifstream f(d + "/" + file);
        if (f) return d + "/" + file;
    }
    return {};
}
