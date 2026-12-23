// Host test: reads NVIDIA's class headers at run time to check methods and fields the driver writes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

// A method of the header: NAME (0x...) or NAME 0x... with at least one NAME_FIELD hi:lo line.
struct ClassMethod {
    std::string name;
    uint32_t fields = 0; // bits covered by the fields
};

struct ClassHdr {
    std::map<uint32_t, ClassMethod> methods;
    std::map<std::string, uint32_t> values; // every NAME (0x...) of the file
    bool ok = false;

    bool load(const std::string& path) {
        std::ifstream in(path);
        if (!in) return false;
        std::map<std::string, uint32_t> addr;
        std::map<std::string, std::pair<int, int>> ranges;
        std::string line;
        while (std::getline(in, line)) {
            std::istringstream ls(line);
            std::string def, name, val;
            if (!(ls >> def >> name >> val) || def != "#define" || name.find('(') != std::string::npos) continue;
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
            if (any && !methods.count(v)) methods[v] = {n, bits};
        }
        ok = !methods.empty();
        return ok;
    }
    [[nodiscard]] const ClassMethod* find(uint32_t mthd) const {
        auto it = methods.find(mthd);
        return it == methods.end() ? nullptr : &it->second;
    }
    [[nodiscard]] uint32_t value(const std::string& n) const {
        auto it = values.find(n);
        if (it == values.end()) {
            std::fprintf(stderr, "class header: %s missing\n", n.c_str());
            std::exit(2);
        }
        return it->second;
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
