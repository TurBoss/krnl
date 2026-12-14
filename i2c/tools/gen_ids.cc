// I2C ID table generator: converts Linux i2c-i801.c, i2c-piix4.c and jc42.c tables to headers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// usage: gen_ids <linux-tree> <krnl-i2c-dir>
// writes <dir>/busses/i801_ids.h, <dir>/busses/piix4_ids.h and <dir>/sensors/jc42_ids.h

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
            for (size_t k = i; k < (e == std::string::npos ? t.size() : e + 2); ++k) o += t[k] == '\n' ? '\n' : ' ';
            i = (e == std::string::npos) ? t.size() : e + 1;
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
    std::string t = strip_comments(text);
    // Join backslash-continued macro lines.
    for (size_t p; (p = t.find("\\\n")) != std::string::npos;) t.replace(p, 2, " ");
    for (std::sregex_iterator it(t.begin(), t.end(), re), end; it != end; ++it) {
        std::string v = (*it)[2];
        while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r')) v.pop_back();
        d.emplace((*it)[1], v);
    }
}

// Evaluates a constant built from numbers, BIT(n), macros and '|'.
uint64_t eval(const Defines& d, const std::string& expr, int depth = 0) {
    if (depth > 16) throw std::runtime_error("macro recursion in " + expr);
    uint64_t v = 0;
    const std::string& e = expr;
    size_t i = 0;
    auto skip = [&] { while (i < e.size() && (e[i] == ' ' || e[i] == '\t' || e[i] == '\\' || e[i] == '\n')) ++i; };
    while (true) {
        skip();
        if (i >= e.size()) break;
        if (e[i] == '|' || e[i] == '(' || e[i] == ')') {
            ++i;
            continue;
        }
        size_t j = i;
        while (j < e.size() && (std::isalnum(static_cast<unsigned char>(e[j])) || e[j] == '_')) ++j;
        if (j == i) throw std::runtime_error("cannot evaluate '" + expr + "'");
        const std::string tok = e.substr(i, j - i);
        i = j;
        if (tok == "BIT") {
            skip();
            const size_t close = e.find(')', i);
            v |= 1ull << eval(d, e.substr(i + 1, close - i - 1), depth + 1);
            i = close + 1;
        } else if (std::isdigit(static_cast<unsigned char>(tok[0]))) {
            v |= std::stoull(tok, nullptr, 0);
        } else {
            const auto it = d.find(tok);
            if (it == d.end()) throw std::runtime_error("undefined macro " + tok);
            v |= eval(d, it->second, depth + 1);
        }
    }
    return v;
}

// Body of "static ... name[] = { ... };".
std::string table_body(const std::string& text, const std::string& name) {
    const std::string t = strip_comments(text);
    const size_t p = t.find(name + "[] = {");
    if (p == std::string::npos) throw std::runtime_error("table " + name + " not found");
    const size_t s = t.find('{', p);
    int depth = 0;
    for (size_t i = s; i < t.size(); ++i) {
        if (t[i] == '{') ++depth;
        if (t[i] == '}' && --depth == 0) return t.substr(s + 1, i - s - 1);
    }
    throw std::runtime_error("unterminated table " + name);
}

std::vector<std::vector<std::string>> macro_args(const std::string& body, const std::string& macro) {
    std::vector<std::vector<std::string>> out;
    for (size_t p = body.find(macro + "("); p != std::string::npos; p = body.find(macro + "(", p + 1)) {
        size_t i = p + macro.size() + 1;
        int depth = 1;
        std::vector<std::string> args(1);
        for (; i < body.size() && depth > 0; ++i) {
            const char c = body[i];
            if (c == '(') ++depth;
            if (c == ')' && --depth == 0) break;
            if (c == ',' && depth == 1) {
                args.emplace_back();
                continue;
            }
            if (c != ' ' && c != '\t' && c != '\n') args.back() += c;
        }
        out.push_back(args);
    }
    return out;
}

std::string tree_name(std::string t) {
    while (!t.empty() && t.back() == '/') t.pop_back();
    return t.substr(t.find_last_of('/') + 1);
}

std::string kernel_version(const std::string& tree) {
    std::map<std::string, std::string> v;
    std::istringstream in(read_file(tree + "/Makefile"));
    for (std::string l; std::getline(in, l) && v.size() < 3;) {
        for (const char* k : {"VERSION", "PATCHLEVEL", "SUBLEVEL"}) {
            if (l.starts_with(std::string(k) + " = ")) v[k] = l.substr(std::string(k).size() + 3);
        }
    }
    return std::format("Linux {}.{}.{}", v["VERSION"], v["PATCHLEVEL"], v["SUBLEVEL"]);
}

// Copyright lines and authorship of the leading comment block of a C source.
std::string notice(const std::string& text) {
    const size_t s = text.find("/*");
    const size_t e = text.find("*/", s);
    std::istringstream in(text.substr(s + 2, e - s - 2));
    std::string o;
    for (std::string l; std::getline(in, l);) {
        size_t a = l.find_first_not_of(" \t*");
        if (a == std::string::npos) {
            if (!o.empty() && !o.ends_with("//\n")) o += "//\n";
            continue;
        }
        l = l.substr(a);
        while (!l.empty() && (l.back() == ' ' || l.back() == '\t')) l.pop_back();
        o += "// " + l + "\n";
    }
    while (o.ends_with("//\n")) o.resize(o.size() - 3);
    return o;
}

struct Gen {
    std::string tree, out;

    std::string header(const std::string& title, const std::string& files, const std::string& notices) const {
        std::string o = "// " + title + "\n";
        o += "// Copyright (C) 2026 René Rebe <rene@exactco.de>\n// SPDX-License-Identifier: GPL-2.0-only\n//\n";
        o += std::format("// Source: {} ({}) {}\n", tree_name(tree), kernel_version(tree), files);
        o += "// Regenerate with i2c/tools/gen_ids.cc; do not edit.\n//\n";
        o += notices;
        o += "\n#pragma once\n\n#include <stdint.h>\n\n";
        return o;
    }

    void write(const std::string& rel, const std::string& text) const {
        std::ofstream(out + "/" + rel, std::ios::binary) << text;
        std::printf("gen_ids: wrote %s\n", rel.c_str());
    }

    void i801() const {
        const std::string src = read_file(tree + "/drivers/i2c/busses/i2c-i801.c");
        Defines d;
        collect_defines(read_file(tree + "/include/linux/pci_ids.h"), d);
        collect_defines(src, d);
        // Marketing names from the chip table in the leading comment ("<name>  0xNNNN ...").
        std::map<uint32_t, std::string> names;
        static const std::regex row(R"(^ \* (\S.*?)\s+0x([0-9a-fA-F]{4})\s)", std::regex::multiline);
        const std::string head = src.substr(0, src.find("*/", src.find("Supports the following")));
        for (std::sregex_iterator it(head.begin(), head.end(), row), end; it != end; ++it) {
            names[std::stoul((*it)[2], nullptr, 16)] = (*it)[1];
        }
        std::string o = header("Intel i801/ICH/PCH SMBus controller IDs and features (generated from Linux i2c-i801)",
                               "drivers/i2c/busses/i2c-i801.c include/linux/pci_ids.h", notice(src));
        o += "namespace i2c::i801 {\n\n";
        o += "// FEATURE_* bits of i2c-i801.c\n";
        for (const char* f : {"FEATURE_SMBUS_PEC", "FEATURE_BLOCK_BUFFER", "FEATURE_BLOCK_PROC", "FEATURE_I2C_BLOCK_READ",
                              "FEATURE_IRQ", "FEATURE_HOST_NOTIFY", "FEATURE_IDF", "FEATURE_TCO_SPT", "FEATURE_TCO_CNL"}) {
            std::string n = f + 8;
            std::string camel = "kFeat";
            bool up = true;
            for (char c : n) {
                if (c == '_') { up = true; continue; }
                camel += up ? c : static_cast<char>(std::tolower(c));
                up = false;
            }
            o += std::format("inline constexpr uint32_t {} = 0x{:05x}u;\n", camel, eval(d, d.at(f)));
        }
        o += "\nstruct Id {\n    uint16_t device;\n    uint32_t features;\n    const char* name;\n};\n\n";
        o += "// i801_ids[] (vendor Intel)\ninline constexpr Id kIds[] = {\n";
        size_t n = 0;
        for (const auto& a : macro_args(table_body(src, "i801_ids"), "PCI_DEVICE_DATA")) {
            if (a.size() != 3 || a[0] != "INTEL") throw std::runtime_error("unexpected i801_ids entry");
            const uint32_t dev = static_cast<uint32_t>(eval(d, "PCI_DEVICE_ID_INTEL_" + a[1]));
            const uint64_t feat = eval(d, a[2]);
            const auto nm = names.find(dev);
            o += std::format("    {{0x{:04x}, 0x{:05x}u, \"{}\"}},\n", dev, feat, nm != names.end() ? nm->second : a[1]);
            ++n;
        }
        o += "};\n\n} // namespace i2c::i801\n";
        if (n < 60) throw std::runtime_error("i801 table suspiciously short");
        write("busses/i801_ids.h", o);
    }

    void piix4() const {
        const std::string src = read_file(tree + "/drivers/i2c/busses/i2c-piix4.c");
        Defines d;
        collect_defines(read_file(tree + "/include/linux/pci_ids.h"), d);
        collect_defines(src, d);
        std::string o = header("PIIX4-compatible SMBus controller IDs (generated from Linux i2c-piix4)",
                               "drivers/i2c/busses/i2c-piix4.c include/linux/pci_ids.h", notice(src));
        o += "namespace i2c::piix4 {\n\n";
        std::string ids = "struct Id {\n    uint16_t vendor;\n    uint16_t device;\n    const char* name;\n};\n\n";
        ids += "// piix4_ids[]\ninline constexpr Id kIds[] = {\n";
        std::map<std::string, uint64_t> consts;
        for (const auto& a : macro_args(table_body(src, "piix4_ids"), "PCI_DEVICE")) {
            if (a.size() != 2) throw std::runtime_error("unexpected piix4_ids entry");
            const uint64_t v = eval(d, a[0]), dv = eval(d, a[1]);
            consts[a[0]] = v;
            consts[a[1]] = dv;
            std::string nm = a[1].substr(a[1].find("_ID_") + 4);
            ids += std::format("    {{0x{:04x}, 0x{:04x}, \"{}\"}},\n", v, dv, nm);
        }
        ids += "};\n";
        o += "// PCI IDs the driver logic distinguishes (pci_ids.h names)\n";
        for (const auto& [k, v] : consts) {
            std::string camel = "k";
            bool up = true;
            for (char c : k.substr(4)) {
                if (c == '_') { up = true; continue; }
                camel += up ? c : static_cast<char>(std::tolower(c));
                up = false;
            }
            o += std::format("inline constexpr uint16_t {} = 0x{:04x};\n", camel, v);
        }
        o += "\n" + ids + "\n} // namespace i2c::piix4\n";
        write("busses/piix4_ids.h", o);
    }

    void jc42() const {
        const std::string src = read_file(tree + "/drivers/hwmon/jc42.c");
        Defines d;
        collect_defines(src, d);
        std::string o = header("JEDEC JC-42.4 temperature sensor IDs (generated from Linux jc42)",
                               "drivers/hwmon/jc42.c", notice(src));
        o += "namespace i2c::jc42 {\n\nstruct Chip {\n    uint16_t manid;\n    uint16_t devid;\n    uint16_t mask;\n"
             "    const char* name;\n};\n\n// jc42_chips[]\ninline constexpr Chip kChips[] = {\n";
        std::string body = table_body(src, "jc42_chips");
        static const std::regex ent(R"(\{\s*(\w+)\s*,\s*(\w+)\s*,\s*(\w+)\s*\})");
        size_t n = 0;
        for (std::sregex_iterator it(body.begin(), body.end(), ent), end; it != end; ++it) {
            const std::string dev = (*it)[2];
            const std::string nm = dev.substr(0, dev.find("_DEVID"));
            o += std::format("    {{0x{:04x}, 0x{:04x}, 0x{:04x}, \"{}\"}}, // {}\n", eval(d, (*it)[1]),
                             eval(d, dev), eval(d, (*it)[3]), nm, std::string((*it)[1]));
            ++n;
        }
        o += "};\n\n} // namespace i2c::jc42\n";
        if (n < 20) throw std::runtime_error("jc42 table suspiciously short");
        write("sensors/jc42_ids.h", o);
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s <linux-tree> <krnl-i2c-dir>\n", argv[0]);
        return 2;
    }
    try {
        Gen g{argv[1], argv[2]};
        g.i801();
        g.piix4();
        g.jc42();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "gen_ids: %s\n", e.what());
        return 1;
    }
    return 0;
}
