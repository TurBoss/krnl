// Intel HSW/BDW WRPLL table generator: converts Linux i915 sources to wrpll_tables.h
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// usage: wrpll_gen <linux-tree> <output.h>

#include <cstdio>
#include <format>
#include <fstream>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

[[noreturn]] void fail(const std::string& msg) { throw std::runtime_error(msg); }

struct Src {
    std::string rel;
    std::vector<std::string> lines;
};

Src load(const std::string& tree, const std::string& rel) {
    std::ifstream f(tree + "/" + rel);
    if (!f) fail("cannot open " + rel);
    Src s{rel, {}};
    for (std::string l; std::getline(f, l);) s.lines.push_back(l);
    return s;
}

std::string version(const std::string& tree) {
    const Src m = load(tree, "Makefile");
    std::string v[3];
    const char* keys[3] = {"VERSION", "PATCHLEVEL", "SUBLEVEL"};
    for (const std::string& l : m.lines)
        for (int i = 0; i < 3; ++i)
            if (std::smatch r; v[i].empty() && std::regex_match(l, r, std::regex(std::string(keys[i]) + " = (\\d+)"))) v[i] = r[1];
    return v[0] + "." + v[1] + "." + v[2];
}

// #define NAME <integer>, with its line
int define(const Src& s, const std::string& name, int& line) {
    const std::regex re("#define " + name + "\\s+(\\d+)\\s*");
    for (size_t i = 0; i < s.lines.size(); ++i)
        if (std::smatch r; std::regex_match(s.lines[i], r, re)) return line = static_cast<int>(i + 1), std::stoi(r[1]);
    fail("no #define " + name + " in " + s.rel);
}

// The leading copyright comment of a source file, as // lines
std::string license(const Src& s) {
    std::string out;
    for (size_t i = 1; i < s.lines.size() && s.lines[i].find("*/") == std::string::npos; ++i) {
        std::string l = std::regex_replace(s.lines[i], std::regex("^ \\*\\s?"), "");
        out += l.empty() ? "//\n" : "// " + l + "\n";
    }
    return out;
}

struct Budget {
    std::string hz;
    int ppm;
};

} // namespace

int main(int argc, char** argv) try {
    if (argc != 3) return fprintf(stderr, "usage: wrpll_gen <linux-tree> <output.h>\n"), 2;
    const std::string tree = argv[1];
    const Src dpll = load(tree, "drivers/gpu/drm/i915/display/intel_dpll_mgr.c");

    // hsw_wrpll_get_budget_for_freq(): case <Hz>: ... return <ppm>; default: return <ppm>;
    size_t at = 0;
    while (at < dpll.lines.size() && dpll.lines[at].find("hsw_wrpll_get_budget_for_freq(int clock)") == std::string::npos) ++at;
    if (at == dpll.lines.size()) fail("no hsw_wrpll_get_budget_for_freq");
    const int fn_line = static_cast<int>(at + 1);
    std::vector<Budget> budgets;
    std::vector<std::string> pending;
    int fallback = -1;
    bool in_default = false;
    for (++at; at < dpll.lines.size() && dpll.lines[at] != "}"; ++at) {
        const std::string& l = dpll.lines[at];
        std::smatch r;
        if (std::regex_search(l, r, std::regex("case (\\d+):"))) pending.push_back(r[1]);
        else if (l.find("default:") != std::string::npos) in_default = true;
        else if (std::regex_search(l, r, std::regex("return (\\d+);"))) {
            if (in_default) fallback = std::stoi(r[1]);
            for (const std::string& hz : pending) budgets.push_back({hz, std::stoi(r[1])});
            pending.clear();
        }
    }
    if (fallback < 0 || budgets.empty() || !pending.empty()) fail("unexpected hsw_wrpll_get_budget_for_freq body");

    const char* names[] = {"LC_FREQ", "P_MIN", "P_MAX", "P_INC", "REF_MIN", "REF_MAX", "VCO_MIN", "VCO_MAX"};
    const char* consts[] = {"kWrpllLcMhz", "kWrpllPMin", "kWrpllPMax", "kWrpllPInc", "kWrpllRefMinMhz", "kWrpllRefMaxMhz",
                            "kWrpllVcoMinMhz", "kWrpllVcoMaxMhz"};
    int first_line = 0;
    std::string defs;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i) {
        int line = 0;
        const int v = define(dpll, names[i], line);
        if (!first_line) first_line = line;
        defs += std::format("inline constexpr uint32_t {} = {};\n", consts[i], v);
    }

    std::ostringstream o;
    o << "// Intel HSW/BDW WRPLL divider limits and frequency budgets (generated from Linux i915)\n"
         "// Copyright (C) 2026 René Rebe <rene@exactco.de>\n"
         "// SPDX-License-Identifier: GPL-2.0-only\n//\n"
      << std::format("// Source: Linux {}:\n", version(tree))
      << std::format("//   {}:{} LC_FREQ .. VCO_MAX\n", dpll.rel, first_line)
      << std::format("//   {}:{} hsw_wrpll_get_budget_for_freq\n", dpll.rel, fn_line)
      << "// Regenerate with gpu/drivers/intel-common/gen/wrpll_gen.cc; do not edit.\n//\n"
      << license(dpll)
      << "\n#pragma once\n\n#include <stdint.h>\n\nnamespace fb::intel::wrpll_tables {\n\n"
         "// MHz, the post divider in steps of 2\n"
      << defs
      << std::format("\n// Allowed deviation in ppm of the pixel clocks listed, else kWrpllBudgetPpm\n"
                     "inline constexpr uint32_t kWrpllBudgetPpm = {};\n", fallback)
      << "struct WrpllBudget { uint32_t hz, ppm; };\ninline constexpr WrpllBudget kWrpllBudgets[] = {\n";
    for (size_t i = 0; i < budgets.size(); ++i)
        o << (i % 4 == 0 ? "    " : " ") << std::format("{{{}, {}}},", budgets[i].hz, budgets[i].ppm) << (i % 4 == 3 || i + 1 == budgets.size() ? "\n" : "");
    o << "};\n\n} // namespace fb::intel::wrpll_tables\n";

    std::ofstream out(argv[2]);
    out << o.str();
    if (!out) fail(std::string("cannot write ") + argv[2]);
    printf("wrpll_gen: %zu budgets, default %d ppm\n", budgets.size(), fallback);
    return 0;
} catch (const std::exception& e) {
    fprintf(stderr, "wrpll_gen: %s\n", e.what());
    return 1;
}
