// CPU temperature table generator: converts Linux coretemp.c and k10temp.c tables to headers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// usage: gen_tables <linux-tree> <krnl-hwmon-cpu-dir>
// writes <dir>/intel_temp_tables.h and <dir>/amd_temp_tables.h
// build: g++ -std=c++20 -O2 -o tmp/gen_tables hwmon/cpu/tools/gen_tables.cc

#include <cstdint>
#include <cstdio>
#include <format>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + path);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

std::string strip_comments(const std::string& t) {
    std::string o;
    for (size_t i = 0; i < t.size(); ++i) {
        if (t.compare(i, 2, "/*") == 0) {
            const size_t e = t.find("*/", i + 2);
            const size_t stop = e == std::string::npos ? t.size() : e + 2;
            for (size_t k = i; k < stop; ++k) o += t[k] == '\n' ? '\n' : ' ';
            i = stop - 1;
        } else if (t.compare(i, 2, "//") == 0) {
            while (i < t.size() && t[i] != '\n') ++i;
            o += '\n';
        } else {
            o += t[i];
        }
    }
    return o;
}

using Defines = std::map<std::string, std::string>;

void collect_defines(const std::string& text, Defines& d) {
    static const std::regex re(R"(^[ \t]*#define[ \t]+(\w+)[ \t]+([^\n]+))", std::regex::multiline);
    const std::string t = strip_comments(text);
    for (std::sregex_iterator it(t.begin(), t.end(), re), end; it != end; ++it) {
        std::string v = (*it)[2];
        while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r')) v.pop_back();
        d.emplace((*it)[1], v);
    }
}

uint32_t number(const Defines& d, const std::string& name, int depth = 0) {
    if (depth > 8) throw std::runtime_error("macro recursion at " + name);
    if (!name.empty() && (std::isdigit(static_cast<unsigned char>(name[0])))) return static_cast<uint32_t>(std::stoul(name, nullptr, 0));
    const auto it = d.find(name);
    if (it == d.end()) throw std::runtime_error("undefined " + name);
    return number(d, it->second, depth + 1);
}

// IFM(fam, model) from intel-family.h, as Linux x86_vfm without the Intel vendor bits.
uint32_t intel_vfm(const Defines& d, const std::string& name) {
    static const std::regex re(R"(IFM\(\s*(\w+)\s*,\s*(\w+)\s*\))");
    const auto it = d.find(name);
    std::smatch m;
    if (it == d.end() || !std::regex_search(it->second, m, re)) throw std::runtime_error("not an IFM(): " + name);
    return (number(d, m[1]) << 8) | number(d, m[2]);
}

// Body of "<name>[] = { ... };".
std::string table_body(const std::string& text, const std::string& name) {
    const size_t at = text.find(name + "[] = {");
    if (at == std::string::npos) throw std::runtime_error("table not found: " + name);
    const size_t open = text.find('{', at);
    int depth = 0;
    for (size_t i = open; i < text.size(); ++i) {
        if (text[i] == '{') ++depth;
        if (text[i] == '}' && --depth == 0) return text.substr(open + 1, i - open - 1);
    }
    throw std::runtime_error("unterminated table: " + name);
}

std::string linux_version(const std::string& tree) {
    Defines d;
    const std::string mk = read_file(tree + "/Makefile");
    static const std::regex re(R"(^(VERSION|PATCHLEVEL|SUBLEVEL) = (\d+))", std::regex::multiline);
    std::map<std::string, std::string> v;
    for (std::sregex_iterator it(mk.begin(), mk.end(), re), end; it != end; ++it) v[(*it)[1]] = (*it)[2];
    return std::format("Linux {}.{}.{}", v["VERSION"], v["PATCHLEVEL"], v["SUBLEVEL"]);
}

void write_file(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    if (!out || !(out << text)) throw std::runtime_error("cannot write " + path);
}

std::string intel_temp_header(const std::string& tree, const std::string& ver) {
    const std::string src = strip_comments(read_file(tree + "/drivers/hwmon/coretemp.c"));
    Defines d;
    collect_defines(read_file(tree + "/arch/x86/include/asm/intel-family.h"), d);
    std::string o = std::format(R"(// intel-temp TjMax tables (generated from Linux coretemp)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Source: linux ({}) drivers/hwmon/coretemp.c arch/x86/include/asm/intel-family.h
// Regenerate with hwmon/cpu/tools/gen_tables.cc; do not edit.
//
// Copyright (C) 2007 Rudolf Marek <r.marek@assembler.cz>

#pragma once

#include <stdint.h>

namespace hwmon::intel_temp {{

// x86_vfm = family << 8 | model for Intel (intel-family.h).
)", ver);
    for (const char* n : {"INTEL_CORE_YONAH", "INTEL_CORE2_MEROM", "INTEL_CORE2_PENRYN", "INTEL_ATOM_BONNELL"}) {
        std::string cname = "kVfm";
        bool up = true;
        for (const char* p = n + 6; *p; ++p) {
            if (*p == '_') { up = true; continue; }
            cname += up ? *p : static_cast<char>(std::tolower(static_cast<unsigned char>(*p)));
            up = false;
        }
        o += std::format("inline constexpr uint32_t {} = 0x{:03x};\n", cname, intel_vfm(d, n));
    }

    o += "\n// Intel PCI host bridge device ID at 00:00.0 -> TjMax (mC)\nstruct TjmaxPci {\n    uint16_t device;\n    int32_t  tjmax;\n};\n\ninline constexpr TjmaxPci kTjmaxPci[] = {\n";
    static const std::regex pci_re(R"(\{\s*(0x[0-9a-fA-F]+)\s*,\s*(\d+)\s*\})");
    const std::string pci = table_body(src, "tjmax_pci_table");
    for (std::sregex_iterator it(pci.begin(), pci.end(), pci_re), end; it != end; ++it) {
        o += std::format("    {{0x{:04x}, {}}},\n", std::stoul((*it)[1], nullptr, 16), (*it)[2].str());
    }

    o += "};\n\n// Model string fragment -> TjMax (mC)\nstruct TjmaxId {\n    const char* id;\n    int32_t     tjmax;\n};\n\ninline constexpr TjmaxId kTjmaxId[] = {\n";
    static const std::regex id_re(R"re(\{\s*"([^"]*)"\s*,\s*(\d+)\s*\})re");
    const std::string ids = table_body(src, "tjmax_table");
    for (std::sregex_iterator it(ids.begin(), ids.end(), id_re), end; it != end; ++it) {
        o += std::format("    {{\"{}\", {}}},\n", (*it)[1].str(), (*it)[2].str());
    }

    o += "};\n\n// x86_vfm and stepping (kAnyStepping matches all) -> TjMax (mC), first match wins\ninline constexpr uint8_t kAnyStepping = 0xFF;\n\nstruct TjmaxModel {\n    uint32_t vfm;\n    uint8_t  stepping;\n    int32_t  tjmax;\n};\n\ninline constexpr TjmaxModel kTjmaxModel[] = {\n";
    static const std::regex model_re(R"(\{\s*(INTEL_\w+)\s*,\s*(\w+)\s*,\s*(\d+)\s*\})");
    const std::string models = table_body(src, "tjmax_model_table");
    for (std::sregex_iterator it(models.begin(), models.end(), model_re), end; it != end; ++it) {
        const std::string step = (*it)[2] == "ANY" ? "kAnyStepping" : std::to_string(std::stoul((*it)[2], nullptr, 0));
        o += std::format("    {{0x{:03x}, {}, {}}}, // {}\n", intel_vfm(d, (*it)[1]), step, (*it)[3].str(), (*it)[1].str());
    }
    o += "};\n\n} // namespace hwmon::intel_temp\n";
    return o;
}

std::string amd_temp_header(const std::string& tree, const std::string& ver) {
    const std::string raw = read_file(tree + "/drivers/hwmon/k10temp.c");
    const std::string src = strip_comments(raw);
    Defines d;
    collect_defines(raw, d);
    collect_defines(read_file(tree + "/include/linux/pci_ids.h"), d);
    std::string o = std::format(R"(// amd-temp PCI IDs and Tctl offsets (generated from Linux k10temp)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Source: linux ({}) drivers/hwmon/k10temp.c include/linux/pci_ids.h
// Regenerate with hwmon/cpu/tools/gen_tables.cc; do not edit.
//
// Copyright (c) 2009 Clemens Ladisch <clemens@ladisch.de>
// Copyright (c) 2020 Guenter Roeck <linux@roeck-us.net>

#pragma once

#include <stdint.h>

namespace hwmon::amd_temp {{

// Northbridge / data fabric function 3 devices amd-temp binds to
struct PciId {{
    uint16_t vendor;
    uint16_t device;
}};

inline constexpr PciId kPciIds[] = {{
)", ver);
    static const std::regex id_re(R"(PCI_VDEVICE\(\s*(\w+)\s*,\s*(\w+)\s*\))");
    const std::string ids = table_body(src, "k10temp_id_table");
    for (std::sregex_iterator it(ids.begin(), ids.end(), id_re), end; it != end; ++it) {
        const uint32_t vendor = number(d, "PCI_VENDOR_ID_" + (*it)[1].str());
        o += std::format("    {{0x{:04x}, 0x{:04x}}}, // {}\n", vendor, number(d, (*it)[2]), (*it)[2].str());
    }
    o += "};\n\n// Family and model string fragment -> Tctl offset (mC) reported as Tdie = Tctl - offset\nstruct TctlOffset {\n    uint8_t     family;\n    const char* id;\n    int32_t     offset;\n};\n\ninline constexpr TctlOffset kTctlOffsets[] = {\n";
    static const std::regex off_re(R"re(\{\s*(0x[0-9a-fA-F]+)\s*,\s*"([^"]*)"\s*,\s*(\d+)\s*\})re");
    const std::string offs = table_body(src, "tctl_offset_table");
    for (std::sregex_iterator it(offs.begin(), offs.end(), off_re), end; it != end; ++it) {
        o += std::format("    {{0x{:02x}, \"{}\", {}}},\n", std::stoul((*it)[1], nullptr, 16), (*it)[2].str(), (*it)[3].str());
    }
    o += "};\n\n} // namespace hwmon::amd_temp\n";
    return o;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s <linux-tree> <krnl-hwmon-cpu-dir>\n", argv[0]);
        return 2;
    }
    try {
        const std::string ver = linux_version(argv[1]);
        write_file(std::string(argv[2]) + "/intel_temp_tables.h", intel_temp_header(argv[1], ver));
        write_file(std::string(argv[2]) + "/amd_temp_tables.h", amd_temp_header(argv[1], ver));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "gen_tables: %s\n", e.what());
        return 1;
    }
    return 0;
}
