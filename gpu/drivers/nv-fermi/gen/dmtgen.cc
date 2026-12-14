// VESA DMT / EDID established timing table generator: converts Linux drm_edid.c to dmt_data.h
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// usage: dmtgen <linux-tree> <output.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <format>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

[[noreturn]] void fail(const std::string& msg) { throw std::runtime_error(msg); }

std::string readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) fail("cannot open " + path);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::string trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return std::string(s);
}

std::vector<std::string> splitArgs(std::string_view s) {
    std::vector<std::string> out;
    int depth = 0;
    bool str = false;
    std::string cur;
    for (char c : s) {
        if (c == '"') str = !str;
        if (!str && c == '(') ++depth;
        if (!str && c == ')') --depth;
        if (!str && depth == 0 && c == ',') {
            out.push_back(trim(cur));
            cur.clear();
            continue;
        }
        cur += c;
    }
    if (!trim(cur).empty()) out.push_back(trim(cur));
    return out;
}

struct Mode {
    std::vector<std::string> args; // DRM_MODE() arguments
    std::string comment;
};

// Body of `static const struct <type> <name>[] = { ... };`
std::string_view arrayBody(std::string_view src, const std::string& name) {
    const size_t at = src.find(name + "[] = {");
    if (at == std::string_view::npos) fail("array not found: " + name);
    const size_t open = src.find('{', at);
    const size_t close = src.find("\n};", open);
    if (close == std::string_view::npos) fail("array end not found: " + name);
    return src.substr(open + 1, close - open - 1);
}

int lineOf(std::string_view src, std::string_view sub) {
    const size_t at = src.find(sub);
    int n = 1;
    for (size_t i = 0; i < at; ++i) n += src[i] == '\n';
    return n;
}

// DRM_MODE() entries; the descriptive comment either ends the entry line (EST) or precedes it (DMT).
std::vector<Mode> parseModes(std::string_view body) {
    std::vector<Mode> out;
    std::string lastComment;
    size_t i = 0;
    while (i < body.size()) {
        if (body.substr(i, 2) == "/*") {
            const size_t end = body.find("*/", i);
            lastComment = trim(body.substr(i + 2, end - i - 2));
            i = end + 2;
        } else if (body.substr(i, 9) == "DRM_MODE(") {
            int depth = 0;
            size_t j = i + 8;
            for (; j < body.size(); ++j) {
                if (body[j] == '(') ++depth;
                if (body[j] == ')' && --depth == 0) break;
            }
            Mode m{splitArgs(body.substr(i + 9, j - i - 9)), lastComment};
            const size_t eol = std::min(body.find('\n', j), body.size());
            const std::string_view rest = body.substr(j, eol - j);
            if (const size_t c = rest.find("/*"); c != std::string_view::npos)
                m.comment = trim(rest.substr(c + 2, rest.find("*/") - c - 2));
            out.push_back(std::move(m));
            lastComment.clear();
            i = eol;
        } else {
            ++i;
        }
    }
    return out;
}

std::string flags(const std::string& f) {
    static const std::map<std::string, std::string> names = {
        {"DRM_MODE_FLAG_PHSYNC", "kModePHSync"},       {"DRM_MODE_FLAG_NHSYNC", "kModeNHSync"},
        {"DRM_MODE_FLAG_PVSYNC", "kModePVSync"},       {"DRM_MODE_FLAG_NVSYNC", "kModeNVSync"},
        {"DRM_MODE_FLAG_INTERLACE", "kModeInterlace"},
    };
    std::string out;
    std::stringstream ss(f);
    for (std::string tok; std::getline(ss, tok, '|');) {
        auto it = names.find(trim(tok));
        if (it == names.end()) fail("unknown mode flag " + tok);
        out += (out.empty() ? "" : " | ") + it->second;
    }
    return out.empty() ? "0" : out;
}

std::string modeRow(const Mode& m, bool rb) {
    const auto& a = m.args; // nm, t, c, hd, hss, hse, ht, hsk, vd, vss, vse, vt, vs, f
    if (a.size() != 14) fail("unexpected DRM_MODE argument count");
    if (a[7] != "0" || a[12] != "0") fail("hskew/vscan not supported: " + a[0]);
    return std::format("    {{{}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}}}, // {}\n", a[2], a[3], a[4], a[5], a[6], a[8],
                       a[9], a[10], a[11], flags(a[13]), rb ? "true" : "false", m.comment);
}

std::string kernelVersion(const std::string& tree) {
    std::map<std::string, std::string> v;
    std::istringstream in(readFile(tree + "/Makefile"));
    for (std::string l; std::getline(in, l) && v.size() < 3;)
        for (const char* k : {"VERSION", "PATCHLEVEL", "SUBLEVEL"})
            if (l.starts_with(std::string(k) + " = ")) v[k] = l.substr(std::string(k).size() + 3);
    return std::format("Linux {}.{}.{}", v["VERSION"], v["PATCHLEVEL"], v["SUBLEVEL"]);
}

// Leading MIT notice of drm_edid.c, re-emitted as // comments.
std::string notice(std::string_view src) {
    const size_t end = src.find("*/");
    std::string out;
    std::istringstream in(std::string(src.substr(2, end - 2)));
    for (std::string l; std::getline(in, l);) {
        std::string t = trim(l);
        if (t.starts_with("*")) t = trim(t.substr(1));
        if (t.empty() && out.empty()) continue;
        out += t.empty() ? "//\n" : "// " + t + "\n";
    }
    return out;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s <linux-tree> <output.h>\n", argv[0]);
        return 2;
    }
    try {
        const std::string tree = argv[1];
        const std::string rel = "drivers/gpu/drm/drm_edid.c";
        const std::string src = readFile(tree + "/" + rel);

        const auto dmt = parseModes(arrayBody(src, "drm_dmt_modes"));
        const auto est = parseModes(arrayBody(src, "edid_est_modes"));
        if (dmt.size() < 80 || est.size() != 17) fail("unexpected table sizes");

        std::vector<std::vector<std::string>> est3;
        const std::string_view body3 = arrayBody(src, "est3_modes");
        for (size_t i = 0; (i = body3.find('{', i)) != std::string_view::npos; ++i)
            est3.push_back(splitArgs(body3.substr(i + 1, body3.find('}', i) - i - 1)));
        if (est3.size() != 44) fail("unexpected est3 table size");

        std::string o;
        o += "// VESA DMT and EDID established timing tables (generated from Linux drm_edid.c)\n";
        o += "// Copyright (C) 2026 René Rebe <rene@exactco.de>\n// SPDX-License-Identifier: GPL-2.0-only\n//\n";
        std::string_view t = tree;
        while (t.ends_with('/')) t.remove_suffix(1);
        o += std::format("// Source: {} ({}) {}: drm_dmt_modes (line {}), edid_est_modes (line {}), est3_modes "
                         "(line {})\n",
                         t.substr(t.find_last_of('/') + 1), kernelVersion(tree), rel,
                         lineOf(src, "drm_dmt_modes[] = {"), lineOf(src, "edid_est_modes[] = {"),
                         lineOf(src, "est3_modes[] = {"));
        o += "// Regenerate with gpu/drivers/nv-fermi/gen/dmtgen.cc; do not edit.\n//\n";
        o += notice(src);
        o += "\n#pragma once\n\n// Rows: clock kHz, hdisplay, hsync_start, hsync_end, htotal, vdisplay, vsync_start, vsync_end,\n"
             "// vtotal, flags, reduced blanking. Requires DmtRow, Est3Row and the kMode* flags in scope.\n\n";
        o += "inline constexpr DmtRow kDmtModes[] = {\n";
        for (const auto& m : dmt) o += modeRow(m, m.comment.ends_with(" RB"));
        o += "};\n\n// Established timings I/II, indexed by bit (byte 0x23 bits 0-7, 0x24 bits 0-7, 0x25 bit 7).\n";
        o += "inline constexpr DmtRow kEstModes[] = {\n";
        for (const auto& m : est) o += modeRow(m, false);
        o += "};\n\n// Established timings III descriptor (tag 0xf7): width, height, refresh, reduced blanking.\n";
        o += "inline constexpr Est3Row kEst3Modes[] = {\n";
        for (const auto& e : est3) o += std::format("    {{{}, {}, {}, {}}},\n", e[0], e[1], e[2], e[3] == "1" ? "true" : "false");
        o += "};\n";

        std::ofstream out(argv[2], std::ios::binary);
        out << o;
        std::printf("%zu DMT, %zu established, %zu est3 modes\n", dmt.size(), est.size(), est3.size());
        return out ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "dmtgen: %s\n", e.what());
        return 1;
    }
}
