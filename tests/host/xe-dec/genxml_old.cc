// genxml_old in out: a flattened genxml of today's Mesa in the form Mesa 21.3's decoder parses (start/end bit positions,
// no "mbz" type, no compute engine class)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <fstream>
#include <iostream>
#include <regex>
#include <sstream>
#include <string>

static void erase(std::string& s, const std::smatch& m) { s.erase(static_cast<size_t>(m.position(0)), static_cast<size_t>(m.length(0))); }

// dword="d" with bits="hi[:lo]" or offset_bits="o" as Mesa 21.3's start="..." end="..."
static std::string pos(const std::string& tag, std::string attrs, const std::string& whole) {
    static const std::regex re_dword(R"re( dword="(\d+)")re"), re_bits(R"re( bits="(\d+)(?::(\d+))?")re"),
        re_offset(R"re( offset_bits="(\d+)")re");
    std::smatch d;
    if (!std::regex_search(attrs, d, re_dword)) return whole;
    unsigned long base = 32 * std::stoul(d[1].str());
    erase(attrs, d);
    std::smatch b;
    if (std::regex_search(attrs, b, re_bits)) {
        const unsigned long hi = std::stoul(b[1].str()), lo = b[2].matched ? std::stoul(b[2].str()) : hi;
        const std::string se = " start=\"" + std::to_string(base + lo) + "\" end=\"" + std::to_string(base + hi) + "\"";
        attrs.replace(static_cast<size_t>(b.position(0)), static_cast<size_t>(b.length(0)), se);
    } else {
        std::smatch o;
        if (std::regex_search(attrs, o, re_offset)) base += std::stoul(o[1].str()), erase(attrs, o);
        attrs = " start=\"" + std::to_string(base) + "\"" + attrs;
    }
    return "<" + tag + attrs;
}

static void replace_all(std::string& s, const std::string& from, const std::string& to) {
    for (size_t i = s.find(from); i != std::string::npos; i = s.find(from, i + to.size())) s.replace(i, from.size(), to);
}

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "usage: genxml_old in.xml out.xml\n";
        return 2;
    }
    std::ifstream in(argv[1]);
    if (!in) {
        std::cerr << "genxml_old: cannot read " << argv[1] << "\n";
        return 1;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string x = ss.str();
    static const std::regex elem(R"re(<(field|group)((?: [a-z_]+="[^"]*")*))re");
    std::string y;
    y.reserve(x.size());
    auto last = x.cbegin();
    for (std::sregex_iterator it(x.begin(), x.end(), elem), end; it != end; ++it) {
        const std::smatch& m = *it;
        y.append(last, m[0].first);
        y += pos(m[1].str(), m[2].str(), m[0].str());
        last = m[0].second;
    }
    y.append(last, x.cend());
    replace_all(y, "type=\"mbz\"", "type=\"uint\"");
    replace_all(y, "|compute", "");
    replace_all(y, "compute|", "");
    std::ofstream out(argv[2]);
    out << y;
    return out ? 0 : 1;
}
