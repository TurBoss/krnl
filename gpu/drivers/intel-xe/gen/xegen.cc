// Intel Xe (DG1) table generator: converts Linux i915 sources to xe_tables.h
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// usage: xegen <linux-tree> <output.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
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

// Blank comments with spaces (keeping newlines) so offsets and line numbers stay valid.
std::string stripComments(std::string_view s) {
    std::string out(s);
    for (size_t i = 0; i < s.size(); ++i) {
        if (s.substr(i, 2) == "//") {
            for (; i < s.size() && s[i] != '\n'; ++i) out[i] = ' ';
        } else if (s.substr(i, 2) == "/*") {
            const size_t end = s.find("*/", i + 2);
            const size_t stop = end == std::string_view::npos ? s.size() : end + 2;
            for (; i < stop; ++i)
                if (s[i] != '\n') out[i] = ' ';
            --i;
        } else if (s[i] == '"' || s[i] == '\'') {
            const char q = s[i];
            for (++i; i < s.size() && s[i] != q; ++i)
                if (s[i] == '\\') ++i;
        }
    }
    return out;
}

std::string trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return std::string(s);
}

bool isIdent(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

// ---- tokens and macros ----

std::vector<std::string> tokenize(std::string_view s) {
    std::vector<std::string> t;
    for (size_t i = 0; i < s.size();) {
        const char c = s[i];
        if (std::isspace(static_cast<unsigned char>(c))) {
            ++i;
        } else if (isIdent(c)) {
            size_t j = i;
            while (j < s.size() && isIdent(s[j])) ++j;
            t.emplace_back(s.substr(i, j - i));
            i = j;
        } else if (c == '"') {
            size_t j = i + 1;
            while (j < s.size() && s[j] != '"') j += s[j] == '\\' ? 2 : 1;
            t.emplace_back(s.substr(i, j + 1 - i));
            i = j + 1;
        } else {
            static const char* two[] = {"<<", ">>", "<=", ">=", "==", "!=", "&&", "||", "##"};
            bool done = false;
            for (const char* op : two)
                if (s.substr(i, 2) == op) {
                    t.emplace_back(op);
                    i += 2;
                    done = true;
                    break;
                }
            if (!done) t.emplace_back(1, c), ++i;
        }
    }
    return t;
}

struct Macro {
    bool func = false;
    std::vector<std::string> params;
    std::vector<std::string> body;
};

class Macros {
public:
    void addFile(std::string_view src) {
        std::istringstream in{std::string(src)};
        std::string line, acc;
        while (std::getline(in, line)) {
            if (!acc.empty() || trim(line).starts_with("#define")) {
                if (!line.empty() && line.back() == '\\') {
                    acc += line.substr(0, line.size() - 1) + " ";
                    continue;
                }
                acc += line;
                define(trim(acc));
                acc.clear();
            }
        }
    }
    [[nodiscard]] const Macro* find(const std::string& n) const {
        auto it = m_.find(n);
        return it == m_.end() ? nullptr : &it->second;
    }

private:
    void define(const std::string& d) {
        std::string_view s = d;
        s.remove_prefix(7); // "#define"
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
        size_t n = 0;
        while (n < s.size() && isIdent(s[n])) ++n;
        const std::string name(s.substr(0, n));
        if (name.empty() || m_.count(name)) return;
        Macro m;
        s.remove_prefix(n);
        if (!s.empty() && s.front() == '(') {
            m.func = true;
            const size_t close = s.find(')');
            for (auto& p : tokenize(s.substr(1, close - 1)))
                if (p != ",") m.params.push_back(p);
            s.remove_prefix(close + 1);
        }
        m.body = tokenize(s);
        m_[name] = std::move(m);
    }
    std::map<std::string, Macro> m_;
};

// Function-like macro arguments starting at toks[i] == "(", returns index past ")".
size_t collectArgs(const std::vector<std::string>& toks, size_t i, std::vector<std::vector<std::string>>& args) {
    int depth = 0;
    args.assign(1, {});
    for (++i; i < toks.size(); ++i) {
        const std::string& t = toks[i];
        if (t == "(" || t == "{" || t == "[") ++depth;
        if (t == ")" || t == "}" || t == "]") {
            if (depth == 0) return i + 1;
            --depth;
        }
        if (t == "," && depth == 0) {
            args.emplace_back();
            continue;
        }
        args.back().push_back(t);
    }
    fail("unterminated macro call");
}

std::vector<std::string> expand(const Macros& mac, const std::vector<std::string>& toks,
                                std::set<std::string> active = {}) {
    std::vector<std::string> out;
    for (size_t i = 0; i < toks.size();) {
        const std::string& t = toks[i];
        if (t == "BUILD_BUG_ON_ZERO" && i + 1 < toks.size() && toks[i + 1] == "(") {
            std::vector<std::vector<std::string>> a;
            i = collectArgs(toks, i + 1, a);
            out.push_back("0");
            continue;
        }
        const Macro* m = active.count(t) ? nullptr : mac.find(t);
        if (!m || (m->func && (i + 1 >= toks.size() || toks[i + 1] != "("))) {
            out.push_back(t);
            ++i;
            continue;
        }
        std::vector<std::string> body;
        if (m->func) {
            std::vector<std::vector<std::string>> a;
            i = collectArgs(toks, i + 1, a);
            if (a.size() == 1 && a[0].empty() && m->params.empty()) a.clear();
            if (a.size() != m->params.size()) fail("macro " + t + " argument count");
            for (const auto& bt : m->body) {
                auto p = std::find(m->params.begin(), m->params.end(), bt);
                if (p == m->params.end()) {
                    body.push_back(bt);
                } else {
                    const auto ex = expand(mac, a[static_cast<size_t>(p - m->params.begin())], active);
                    body.push_back("(");
                    body.insert(body.end(), ex.begin(), ex.end());
                    body.push_back(")");
                }
            }
        } else {
            body = m->body;
            ++i;
        }
        auto act = active;
        act.insert(t);
        const auto ex = expand(mac, body, act);
        out.insert(out.end(), ex.begin(), ex.end());
    }
    return out;
}

// ---- integer constant expressions ----

class Eval {
public:
    Eval(const std::vector<std::string>& t, const std::map<std::string, uint64_t>& enums) : t_(t), enums_(enums) {}
    uint64_t run() {
        const uint64_t v = ternary();
        if (p_ != t_.size()) fail("trailing tokens in expression: " + join());
        return v;
    }

private:
    std::string join() const {
        std::string s;
        for (const auto& x : t_) s += x + " ";
        return s;
    }
    const std::string& peek() const {
        static const std::string none;
        return p_ < t_.size() ? t_[p_] : none;
    }
    bool eat(const char* s) {
        if (peek() == s) return ++p_, true;
        return false;
    }
    uint64_t ternary() {
        const uint64_t c = binary(0);
        if (!eat("?")) return c;
        const uint64_t a = ternary();
        if (!eat(":")) fail("expected ':'");
        const uint64_t b = ternary();
        return c ? a : b;
    }
    uint64_t binary(int level) {
        static const std::vector<std::vector<std::string>> ops = {
            {"||"}, {"&&"}, {"|"}, {"^"}, {"&"}, {"==", "!="}, {"<", ">", "<=", ">="}, {"<<", ">>"}, {"+", "-"},
            {"*", "/", "%"}};
        if (level == static_cast<int>(ops.size())) return unary();
        uint64_t v = binary(level + 1);
        for (;;) {
            const auto& L = ops[static_cast<size_t>(level)];
            auto it = std::find(L.begin(), L.end(), peek());
            if (it == L.end()) return v;
            const std::string op = *it;
            ++p_;
            const uint64_t r = binary(level + 1);
            if (op == "||") v = v || r;
            else if (op == "&&") v = v && r;
            else if (op == "|") v |= r;
            else if (op == "^") v ^= r;
            else if (op == "&") v &= r;
            else if (op == "==") v = v == r;
            else if (op == "!=") v = v != r;
            else if (op == "<") v = v < r;
            else if (op == ">") v = v > r;
            else if (op == "<=") v = v <= r;
            else if (op == ">=") v = v >= r;
            else if (op == "<<") v <<= r;
            else if (op == ">>") v >>= r;
            else if (op == "+") v += r;
            else if (op == "-") v -= r;
            else if (op == "*") v *= r;
            else if (op == "/") v = r ? v / r : fail0("division by zero");
            else v = r ? v % r : fail0("division by zero");
        }
    }
    static uint64_t fail0(const char* m) { fail(m); }
    static bool isType(const std::string& s) {
        static const std::set<std::string> ty = {"u8", "u16", "u32", "u64", "int", "unsigned", "long", "s32", "s64"};
        return ty.count(s) != 0;
    }
    uint64_t unary() {
        if (eat("-")) return 0 - unary();
        if (eat("+")) return unary();
        if (eat("~")) return ~unary();
        if (eat("!")) return !unary();
        if (peek() == "(" && p_ + 2 < t_.size() && isType(t_[p_ + 1])) {
            size_t q = p_ + 1;
            while (q < t_.size() && isType(t_[q])) ++q;
            if (q < t_.size() && t_[q] == ")") {
                p_ = q + 1;
                return unary();
            }
        }
        return primary();
    }
    uint64_t call(const std::string& f) {
        std::vector<uint64_t> a;
        if (!eat("(")) fail("expected ( after " + f);
        if (!eat(")")) {
            do a.push_back(ternary());
            while (eat(","));
            if (!eat(")")) fail("expected )");
        }
        auto need = [&](size_t n) {
            if (a.size() != n) fail("builtin " + f + " argument count");
        };
        if (f == "BIT" || f == "REG_BIT" || f == "BIT_ULL") return need(1), uint64_t{1} << a[0];
        if (f == "GENMASK" || f == "REG_GENMASK" || f == "GENMASK_ULL") {
            need(2);
            return (~uint64_t{0} >> (63 - a[0])) & ~((uint64_t{1} << a[1]) - 1);
        }
        if (f == "REG_FIELD_PREP") {
            need(2);
            return a[0] ? (a[1] << __builtin_ctzll(a[0])) & a[0] : 0;
        }
        fail("unknown function " + f);
    }
    uint64_t primary() {
        if (eat("(")) {
            const uint64_t v = ternary();
            if (!eat(")")) fail("expected ) in " + join());
            return v;
        }
        if (p_ >= t_.size()) fail("unexpected end of expression");
        const std::string tok = t_[p_++];
        if (std::isdigit(static_cast<unsigned char>(tok[0]))) {
            std::string n = tok;
            while (!n.empty() && (n.back() == 'u' || n.back() == 'U' || n.back() == 'l' || n.back() == 'L')) n.pop_back();
            return std::stoull(n, nullptr, 0);
        }
        if (peek() == "(") return call(tok);
        auto it = enums_.find(tok);
        if (it != enums_.end()) return it->second;
        fail("unresolved identifier " + tok);
    }

    const std::vector<std::string>& t_;
    const std::map<std::string, uint64_t>& enums_;
    size_t p_ = 0;
};

// ---- C initializer trees ----

struct Init {
    std::string designator;           // ".field" or "[INDEX]" or empty
    std::vector<std::string> expr;    // leaf tokens
    std::vector<Init> list;           // brace list
    bool isList = false;
};

size_t parseInit(const std::vector<std::string>& t, size_t i, Init& out);

size_t parseList(const std::vector<std::string>& t, size_t i, Init& out) {
    out.isList = true;
    ++i; // {
    while (i < t.size() && t[i] != "}") {
        Init e;
        if (t[i] == ".") { // . name [index]... =
            e.designator = "." + t[i + 1];
            for (i += 2; t[i] == "["; ++i) {
                e.designator += "[";
                for (++i; t[i] != "]"; ++i) e.designator += t[i];
                e.designator += "]";
            }
            ++i;
        } else if (t[i] == "[") {
            size_t j = i + 1;
            std::string d;
            while (t[j] != "]") d += t[j++];
            e.designator = "[" + d + "]";
            i = j + 2; // ] =
        }
        i = parseInit(t, i, e);
        out.list.push_back(std::move(e));
        if (i < t.size() && t[i] == ",") ++i;
    }
    return i + 1;
}

size_t parseInit(const std::vector<std::string>& t, size_t i, Init& out) {
    if (t[i] == "{") return parseList(t, i, out);
    int depth = 0;
    for (; i < t.size(); ++i) {
        if (t[i] == "(") ++depth;
        if (t[i] == ")") --depth;
        if (depth == 0 && (t[i] == "," || t[i] == "}")) break;
        out.expr.push_back(t[i]);
    }
    return i;
}

struct Source {
    std::string rel;
    std::string raw, text; // text: comments blanked
};

struct Table {
    Init root;
    int line = 0;
    std::string file;
};

class Linux {
public:
    explicit Linux(std::string tree) : tree_(std::move(tree)) {}

    const Source& src(const std::string& rel) {
        for (auto& s : srcs_)
            if (s->rel == rel) return *s;
        auto s = std::make_unique<Source>();
        s->rel = rel;
        s->raw = readFile(tree_ + "/" + rel);
        s->text = stripComments(s->raw);
        srcs_.push_back(std::move(s));
        return *srcs_.back();
    }
    const std::vector<std::unique_ptr<Source>>& sources() const { return srcs_; }

    // `name[] = { ... }` initializer of a file, macro-expanded with the given macro files (own file first).
    Table table(const std::string& rel, const std::string& name, const std::vector<std::string>& macroFiles) {
        const Source& s = src(rel);
        Macros mac;
        mac.addFile(s.text);
        for (const auto& f : macroFiles) mac.addFile(src(f).text);
        const size_t at = findDecl(s.text, name);
        const size_t open = s.text.find('{', at);
        size_t close = open, depth = 0;
        for (; close < s.text.size(); ++close) {
            if (s.text[close] == '{') ++depth;
            if (s.text[close] == '}' && --depth == 0) break;
        }
        Table tb;
        try {
            const auto toks = expand(mac, tokenize(std::string_view(s.text).substr(open, close - open + 1)));
            parseList(toks, 0, tb.root);
        } catch (const std::exception& e) {
            fail(name + ": " + e.what());
        }
        tb.line = lineOf(s.text, at);
        tb.file = rel;
        used_.push_back(std::format("{}:{} {}", rel, tb.line, name));
        return tb;
    }

    // Enumerators of `enum { ... }` blocks in a file (implicit values counted).
    std::map<std::string, uint64_t> enums(const std::string& rel) {
        const Source& s = src(rel);
        std::map<std::string, uint64_t> out;
        for (size_t at = 0; (at = s.text.find("enum", at)) != std::string::npos; at += 4) {
            if ((at && isIdent(s.text[at - 1])) || isIdent(s.text[at + 4])) continue;
            size_t open = at + 4;
            while (open < s.text.size() && std::isspace(static_cast<unsigned char>(s.text[open]))) ++open;
            while (open < s.text.size() && isIdent(s.text[open])) ++open;
            while (open < s.text.size() && std::isspace(static_cast<unsigned char>(s.text[open]))) ++open;
            if (open >= s.text.size() || s.text[open] != '{') continue;
            const size_t close = s.text.find('}', open);
            const auto toks = tokenize(std::string_view(s.text).substr(open + 1, close - open - 1));
            uint64_t next = 0;
            for (size_t i = 0; i < toks.size();) {
                const std::string name = toks[i++];
                if (i < toks.size() && toks[i] == "=") {
                    std::vector<std::string> e;
                    for (++i; i < toks.size() && toks[i] != ","; ++i) e.push_back(toks[i]);
                    next = Eval(e, out).run();
                }
                out[name] = next++;
                if (i < toks.size() && toks[i] == ",") ++i;
            }
        }
        return out;
    }

    // Integer value of a macro expression evaluated with the macros of the given files.
    uint64_t value(const std::vector<std::string>& files, const std::string& expr) {
        Macros mac;
        mac.addFile("#define _MMIO(r) (r)\n#define MCR_REG(r) (r)\n");
        for (const auto& f : files) mac.addFile(src(f).text);
        try {
            return Eval(expand(mac, tokenize(expr)), {}).run();
        } catch (const std::exception& e) {
            fail(expr + ": " + e.what());
        }
    }

    const std::vector<std::string>& used() const { return used_; }
    void note(std::string s) { used_.push_back(std::move(s)); }
    std::string version() const {
        std::map<std::string, std::string> v;
        std::istringstream in(readFile(tree_ + "/Makefile"));
        for (std::string l; std::getline(in, l) && v.size() < 3;)
            for (const char* k : {"VERSION", "PATCHLEVEL", "SUBLEVEL"})
                if (l.starts_with(std::string(k) + " = ")) v[k] = l.substr(std::string(k).size() + 3);
        return std::format("Linux {}.{}.{}", v["VERSION"], v["PATCHLEVEL"], v["SUBLEVEL"]);
    }

private:
    static size_t findDecl(const std::string& text, const std::string& name) {
        for (size_t at = 0; (at = text.find(name, at)) != std::string::npos; at += name.size()) {
            if (at && isIdent(text[at - 1])) continue;
            size_t j = at + name.size();
            while (j < text.size() && text[j] == ' ') ++j;
            if (text.compare(j, 2, "[]") == 0 || text.compare(j, 1, "=") == 0) return at;
            // sized arrays only as const declarations: `const u64 name[2][8] = {`
            const size_t bol = text.rfind('\n', at);
            if (text.compare(j, 1, "[") || text.substr(bol + 1, at - bol - 1).find("const ") == std::string::npos) continue;
            while (j < text.size() && text[j] == '[') {
                j = text.find(']', j) + 1;
                while (j < text.size() && text[j] == ' ') ++j;
            }
            if (text.compare(j, 1, "=") == 0) return at;
        }
        fail("table not found: " + name);
    }
    static int lineOf(const std::string& s, size_t at) {
        return 1 + static_cast<int>(std::count(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(at), '\n'));
    }

    std::string tree_;
    std::vector<std::unique_ptr<Source>> srcs_;
    std::vector<std::string> used_;
};

uint64_t ev(const Init& n, const std::map<std::string, uint64_t>& enums = {}) {
    if (n.isList) fail("expected scalar initializer");
    return Eval(n.expr, enums).run();
}

const Init& field(const Init& list, const std::string& name) {
    for (const auto& e : list.list)
        if (e.designator == "." + name) return e;
    fail("missing field ." + name);
}

uint64_t fieldOr0(const Init& list, const std::string& name, const std::map<std::string, uint64_t>& enums = {}) {
    for (const auto& e : list.list)
        if (e.designator == "." + name) return ev(e, enums);
    return 0;
}

std::string hex(uint64_t v, int w = 0) { return w ? std::format("0x{:0{}x}", v, w) : std::format("0x{:x}", v); }
int lineAt(const std::string& s, size_t at) { return 1 + static_cast<int>(std::count(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(at), '\n')); }

// ---- tables ----

const std::string kI915 = "drivers/gpu/drm/i915/";

std::string fwDomains(const Init& e) {
    std::string out;
    std::function<void(const std::vector<std::string>&)> walk = [&](const std::vector<std::string>& t) {
        for (const auto& x : t) {
            static const std::map<std::string, std::string> dom = {
                {"FORCEWAKE_RENDER", "kFwRender"},           {"FORCEWAKE_GT", "kFwGt"},
                {"FORCEWAKE_MEDIA_VDBOX0", "kFwVdbox0"},     {"FORCEWAKE_MEDIA_VDBOX2", "kFwVdbox2"},
                {"FORCEWAKE_MEDIA_VEBOX0", "kFwVebox0"},
            };
            if (x.starts_with("FORCEWAKE_")) {
                auto it = dom.find(x);
                if (it == dom.end()) fail("unknown forcewake domain " + x);
                out += (out.empty() ? "" : " | ") + it->second;
            }
        }
    };
    walk(e.expr);
    return out.empty() ? "0" : out;
}

std::string genForcewake(Linux& lx) {
    // GEN_FW_RANGE is left unexpanded: the domain names are kept symbolic.
    const Source& s = lx.src(kI915 + "intel_uncore.c");
    const std::string name = "__gen12_fw_ranges";
    const size_t at = s.text.find(name + "[] = {");
    if (at == std::string::npos) fail("missing " + name);
    const size_t close = s.text.find("\n};", at);
    const auto toks = tokenize(std::string_view(s.text).substr(s.text.find('{', at), close - s.text.find('{', at) + 2));
    std::string o = "// Gen12 forcewake domains per MMIO range (" + name + ").\n"
                    "inline constexpr FwRange kFwRanges[] = {\n";
    int n = 0;
    for (size_t i = 0; i < toks.size(); ++i) {
        if (toks[i] != "GEN_FW_RANGE") continue;
        std::vector<std::vector<std::string>> a;
        collectArgs(toks, i + 1, a);
        if (a.size() != 3) fail("GEN_FW_RANGE arguments");
        Init d;
        d.expr = a[2];
        o += std::format("    {{{}, {}, {}}},\n", hex(Eval(a[0], {}).run()), hex(Eval(a[1], {}).run()), fwDomains(d));
        ++n;
    }
    if (n < 30) fail("unexpected gen12 forcewake table size");
    const int line = 1 + static_cast<int>(std::count(s.text.begin(), s.text.begin() + static_cast<std::ptrdiff_t>(at), '\n'));
    lx.note(std::format("{}intel_uncore.c:{} {}", kI915, line, name));
    o += "};\n\n";

    const Table sh = lx.table(kI915 + "intel_uncore.c", "gen12_shadowed_regs", {});
    o += "// Gen12 shadowed registers: written without forcewake (gen12_shadowed_regs).\n"
         "inline constexpr MmioRange kShadowedRegs[] = {\n";
    for (const auto& e : sh.root.list) o += std::format("    {{{}, {}}},\n", hex(ev(field(e, "start"))), hex(ev(field(e, "end"))));
    return o + "};\n\n";
}

std::string genMocs(Linux& lx) {
    const Table t = lx.table(kI915 + "gt/intel_mocs.c", "dg1_mocs_table", {});
    std::string o = "// DG1 MOCS entries {index, control (LE), l3cc} (dg1_mocs_table).\n"
                    "inline constexpr MocsEntry kDg1Mocs[] = {\n";
    for (const auto& e : t.root.list) {
        // MOCS_ENTRY(__idx, __control_value, __l3cc_value) expands to [__idx] = { .control_value, .l3cc_value, .used }.
        if (e.designator.empty()) fail("MOCS entry without index");
        Init idx;
        idx.expr = tokenize(e.designator.substr(1, e.designator.size() - 2));
        o += std::format("    {{{}, {}, {}}},\n", ev(idx), hex(ev(field(e, "control_value")), 8), hex(ev(field(e, "l3cc_value")), 4));
    }
    return o + "};\n\n";
}

// MTL: mtl_mocs_table with the settings get_mocs_settings() picks for 12.70-12.74, and xelpg_setup_private_ppat().
std::string genMtl(Linux& lx) {
    const std::string mf = kI915 + "gt/intel_mocs.c";
    const Table t = lx.table(mf, "mtl_mocs_table", {});
    std::string o = "// MTL MOCS entries {index, GLOBAL_MOCS, LNCFCMOCS half} (mtl_mocs_table).\n"
                    "inline constexpr MocsEntry kMtlMocs[] = {\n";
    for (const auto& e : t.root.list) {
        if (e.designator.empty()) fail("MTL MOCS entry without index");
        Init idx;
        idx.expr = tokenize(e.designator.substr(1, e.designator.size() - 2));
        o += std::format("    {{{}, {}, {}}},\n", ev(idx), hex(ev(field(e, "control_value")), 8), hex(ev(field(e, "l3cc_value")), 4));
    }
    o += "};\n";
    const Source& s = lx.src(mf);
    const size_t at = s.text.find("IP_VER(12, 70), IP_VER(12, 74)");
    const size_t end = s.text.find("} else", at);
    if (at == std::string::npos || end == std::string::npos) fail("get_mocs_settings MTL branch not found");
    const std::string_view br = std::string_view(s.text).substr(at, end - at);
    auto num = [&](const char* key) {
        const size_t k = br.find(key);
        if (k == std::string_view::npos) fail(std::string("get_mocs_settings MTL ") + key);
        const size_t v = k + std::strlen(key), semi = br.find(';', v);
        return lx.value({mf}, std::string(trim(br.substr(v, semi - v))));
    };
    if (br.find("table->table = mtl_mocs_table;") == std::string_view::npos) fail("get_mocs_settings MTL table changed");
    lx.note(std::format("{}:{} get_mocs_settings", mf, lineAt(s.text, at)));
    o += std::format("inline constexpr uint32_t kMtlMocsEntries = {}, kMtlMocsUc = {}, kMtlMocsUnused = {};\n\n",
                     num("table->n_entries ="), num("table->uc_index ="), num("table->unused_entries_index ="));

    // intel_gt_mcr_multicast_write(gt, XEHP_PAT_INDEX(n), value) calls
    const std::string gf = kI915 + "gt/intel_gtt.c";
    const Source& g = lx.src(gf);
    const size_t fn = g.text.find("void xelpg_setup_private_ppat(");
    const size_t open = g.text.find('{', fn), close = g.text.find("\n}", open);
    if (fn == std::string::npos || open == std::string::npos || close == std::string::npos) fail("xelpg_setup_private_ppat not found");
    const std::string_view body = std::string_view(g.text).substr(open, close - open);
    std::map<uint64_t, uint64_t> pat;
    constexpr std::string_view kCall = "intel_gt_mcr_multicast_write(gt, XEHP_PAT_INDEX(";
    for (size_t c = 0; (c = body.find(kCall, c)) != std::string_view::npos; c += kCall.size()) {
        const size_t i0 = c + kCall.size(), i1 = body.find(')', i0), comma = body.find(',', i1), semi = body.find(");", comma);
        if (i1 == std::string_view::npos || comma == std::string_view::npos || semi == std::string_view::npos) fail("PAT call syntax");
        const uint64_t idx = lx.value({gf}, std::string(trim(body.substr(i0, i1 - i0))));
        pat[idx] = lx.value({kI915 + "gt/intel_gtt.h"}, std::string(trim(body.substr(comma + 1, semi - comma - 1))));
    }
    if (pat.empty() || pat.rbegin()->first + 1 != pat.size()) fail("xelpg PAT indices not contiguous");
    lx.note(std::format("{}:{} xelpg_setup_private_ppat", gf, lineAt(g.text, fn)));
    o += "// MTL PAT entries 0.. (xelpg_setup_private_ppat); the rest stay at the hardware default.\n"
         "inline constexpr uint32_t kMtlPat[] = {";
    for (const auto& [i, v] : pat) o += std::format("{}{}", i ? ", " : "", hex(v, 2));
    return o + "};\n\n";
}

// Display 14 (MTL) C10 and C20 PHY PLL tables: rate, then the register values (intel_cx0_phy.c).
std::string genCx0(Linux& lx) {
    const std::string f = kI915 + "display/intel_cx0_phy.c";
    auto words = [](const Init& l, size_t n, const std::string& what) {
        if (!l.isList || l.list.size() != n) fail(what + " size");
        std::string o;
        for (size_t i = 0; i < n; ++i) o += std::format("{}{}", i ? ", " : "", hex(ev(l.list[i]), 4));
        return o;
    };
    auto state = [](const Init& e, const char* member) { // & (( name )) after macro expansion
        const Init& p = field(e, member);
        std::string id;
        for (const auto& x : p.expr)
            if (x != "&" && x != "(" && x != ")") id = id.empty() && isIdent(x[0]) ? x : "?";
        if (p.expr.empty() || p.expr[0] != "&" || id.empty() || id == "?") fail(std::string("PLL state reference .") + member);
        return id;
    };
    std::string o;
    for (const auto& [arr, out] : {std::pair{"mtl_c10_dp_tables", "kMtlC10Dp"}, {"mtl_c10_edp_tables", "kMtlC10Edp"},
                                   {"mtl_c10_hdmi_tables", "kMtlC10Hdmi"}}) {
        const Table t = lx.table(f, arr, {});
        o += std::format("// C10 PLL states {{port clock kHz, tx, cmn, pll[20]}} ({}).\ninline constexpr C10Pll {}[] = {{\n", arr, out);
        for (const auto& e : t.root.list) {
            if (e.list.empty()) continue; // {} terminator
            const Table st = lx.table(f, state(e, "c10"), {});
            uint64_t pll[20] = {};
            bool seen[20] = {};
            for (const auto& v : st.root.list) {
                if (!v.designator.starts_with(".pll[")) continue;
                const uint64_t i = std::stoull(v.designator.substr(5));
                if (i >= 20 || seen[i]) fail("C10 pll index");
                pll[i] = ev(v), seen[i] = true;
            }
            for (bool b : seen)
                if (!b) fail("C10 state without all pll[] entries");
            o += std::format("    {{{}, {}, {}, {{", ev(field(e, "clock_rate")), hex(ev(field(st.root, "tx")), 2),
                             hex(ev(field(st.root, "cmn")), 2));
            for (size_t i = 0; i < 20; ++i) o += std::format("{}{}", i ? ", " : "", hex(pll[i], 2));
            o += "}},\n";
        }
        o += "};\n\n";
    }
    for (const auto& [arr, out] : {std::pair{"mtl_c20_dp_tables", "kMtlC20Dp"}, {"mtl_c20_hdmi_tables", "kMtlC20Hdmi"}}) {
        const Table t = lx.table(f, arr, {});
        o += std::format("// C20 PLL states {{port clock kHz, tx[3], cmn[4], MPLLB, mpll[11] (MPLLA: 10)}} ({}).\n"
                         "inline constexpr C20Pll {}[] = {{\n", arr, out);
        for (const auto& e : t.root.list) {
            if (e.list.empty()) continue;
            const Table st = lx.table(f, state(e, "c20"), {});
            bool b = false;
            const Init* mp = nullptr;
            for (const auto& v : st.root.list) {
                if (v.designator == ".mpllb") mp = &v, b = true;
                if (v.designator == ".mplla") mp = &v;
                if (v.designator == ".vdr") fail("C20 vdr state in an MTL table");
            }
            if (!mp) fail("C20 state without MPLL");
            o += std::format("    {{{}, {{{}}}, {{{}}}, {}, {{{}}}}},\n", ev(field(e, "clock_rate")),
                             words(field(st.root, "tx"), 3, "C20 tx"), words(field(st.root, "cmn"), 4, "C20 cmn"),
                             b ? "true" : "false", words(*mp, b ? 11 : 10, "C20 mpll"));
        }
        o += "};\n\n";
    }
    return o;
}

std::string genBufTrans(Linux& lx) {
    const std::string f = kI915 + "display/intel_ddi_buf_trans.c";
    std::string o;
    auto emit = [&](const char* arr, const char* out, const char* what) {
        const Table t = lx.table(f, arr, {});
        o += std::format("// {} ({}).\ninline constexpr ComboBufTrans {}[] = {{\n", what, arr, out);
        for (const auto& e : t.root.list) {
            const Init& icl = field(e, "icl");
            if (icl.list.size() != 5) fail("icl buf trans entry size");
            o += "    {";
            for (size_t i = 0; i < 5; ++i) o += std::format("{}{}", i ? ", " : "", hex(ev(icl.list[i]), 2));
            o += "},\n";
        }
        o += "};\n\n";
        return t.root.list.size();
    };
    const size_t hdmi = emit("_icl_combo_phy_trans_hdmi", "kHdmiTrans", "Combo PHY HDMI levels, used by DG1");
    // icl_combo_phy_trans_hdmi.hdmi_default_entry = ARRAY_SIZE(...) - 1
    const Source& s = lx.src(f);
    const size_t at = s.text.find("icl_combo_phy_trans_hdmi = {");
    const size_t de = s.text.find(".hdmi_default_entry", at);
    const size_t eol = s.text.find(',', de);
    if (at == std::string::npos || de == std::string::npos ||
        trim(std::string_view(s.text).substr(de, eol - de)) != ".hdmi_default_entry = ARRAY_SIZE(_icl_combo_phy_trans_hdmi) - 1")
        fail("icl_combo_phy_trans_hdmi default entry changed");
    o += std::format("inline constexpr uint32_t kHdmiTransDefault = {}; // hdmi_default_entry\n\n", hdmi - 1);
    emit("_dg1_combo_phy_trans_dp_rbr_hbr", "kDpTransRbrHbr", "DG1 DP levels up to HBR");
    emit("_dg1_combo_phy_trans_dp_hbr2_hbr3", "kDpTransHbr2Hbr3", "DG1 DP levels for HBR2/HBR3");
    return o;
}

// Display 14 (MTL): CDCLK squash table, C10/C20 PHY levels and the ABOX buddy page masks.
std::string genDisp14(Linux& lx) {
    std::string o;
    const Table c = lx.table(kI915 + "display/intel_cdclk.c", "mtl_cdclk_table", {});
    o += "// CDCLK PLL ratio and squash waveform per frequency (mtl_cdclk_table, display version 14).\n"
         "inline constexpr CdclkSquash kMtlCdclkTable[] = {\n";
    for (const auto& e : c.root.list) {
        if (e.list.empty()) continue;
        o += std::format("    {{{}, {}, {}, {}}},\n", fieldOr0(e, "refclk"), fieldOr0(e, "cdclk"), fieldOr0(e, "ratio"),
                         hex(fieldOr0(e, "waveform"), 4));
    }
    o += "};\n\n";

    const std::string f = kI915 + "display/intel_ddi_buf_trans.c";
    const Source& s = lx.src(f);
    auto emit = [&](const char* arr, const char* out, const char* what, const char* deflt) {
        const Table t = lx.table(f, arr, {});
        o += std::format("// {} {{vswing, pre_cursor, post_cursor}} ({}).\ninline constexpr SnpsBufTrans {}[] = {{\n", what, arr, out);
        for (const auto& e : t.root.list) {
            const Init& v = field(e, "snps");
            if (v.list.size() != 3) fail("snps buf trans entry size");
            o += std::format("    {{{}, {}, {}}},\n", ev(v.list[0]), ev(v.list[1]), ev(v.list[2]));
        }
        o += "};\n";
        // hdmi_default_entry of the wrapping struct
        const std::string name = std::string(arr).substr(1);
        const size_t at = s.text.find(name + " = {");
        const size_t de = s.text.find(".hdmi_default_entry", at);
        const size_t eol = s.text.find(',', de);
        if (at == std::string::npos || de == std::string::npos ||
            trim(std::string_view(s.text).substr(de, eol - de)) != std::string(".hdmi_default_entry = ") + deflt)
            fail(name + " default entry changed");
        const size_t d = std::string_view(deflt) == "0" ? 0 : t.root.list.size() - 1;
        o += std::format("inline constexpr uint32_t {}HdmiDefault = {}; // hdmi_default_entry\n\n", out, d);
    };
    emit("_mtl_c10_trans_dp14", "kMtlC10Trans", "C10 PHY DP 1.4 and HDMI levels", "ARRAY_SIZE(_mtl_c10_trans_dp14) - 1");
    emit("_mtl_c20_trans_dp14", "kMtlC20TransDp", "C20 PHY DP 1.4 levels", "ARRAY_SIZE(_mtl_c20_trans_dp14) - 1");
    emit("_mtl_c20_trans_hdmi", "kMtlC20TransHdmi", "C20 PHY HDMI 2.0 levels", "0");

    const std::string dh = kI915 + "display/intel_dram.h";
    const auto en = lx.enums(dh);
    o += "// DRAM types (enum intel_dram_type, intel_dram.h).\n";
    for (const char* n : {"INTEL_DRAM_DDR3", "INTEL_DRAM_DDR4", "INTEL_DRAM_LPDDR3", "INTEL_DRAM_LPDDR4", "INTEL_DRAM_DDR5",
                          "INTEL_DRAM_LPDDR5"}) {
        const auto it = en.find(n);
        if (it == en.end()) fail(std::string("missing ") + n);
        std::string k = "kDram";
        for (const char* p = n + 11; *p; ++p) k += p == n + 11 ? *p : static_cast<char>(std::tolower(static_cast<unsigned char>(*p)));
        o += std::format("inline constexpr uint8_t {} = {};\n", k, it->second);
    }
    lx.note(dh + " enum intel_dram_type");
    const Table b = lx.table(kI915 + "display/intel_display_power.c", "tgl_buddy_page_masks", {});
    o += "\n// BW_BUDDY page masks by DRAM type and populated channels (tgl_buddy_page_masks).\n"
         "inline constexpr BuddyPageMask kBuddyPageMasks[] = {\n";
    for (const auto& e : b.root.list) {
        if (e.list.empty()) continue;
        o += std::format("    {{{}, {}, {}}},\n", hex(fieldOr0(e, "page_mask", en)), fieldOr0(e, "type", en),
                         fieldOr0(e, "num_channels", en));
    }
    o += "};\n\n";

    // C10 HDMI TMDS PLL charge pump curves of intel_snps_hdmi_pll_compute_c10pll(), one row per V2I point
    const std::string sf = kI915 + "display/intel_snps_hdmi_pll.c";
    for (const auto& [arr, out] : {std::pair{"c10_curve_freq_hz", "kC10CurveFreqHz"}, {"c10_curve_0", "kC10Curve0"},
                                   {"c10_curve_1", "kC10Curve1"}, {"c10_curve_2", "kC10Curve2"}}) {
        const Table t = lx.table(sf, arr, {});
        if (t.root.list.size() != 2) fail(std::string(arr) + " rows");
        o += std::format("inline constexpr uint64_t {}[2][8] = {{\n", out);
        for (const auto& row : t.root.list) {
            if (row.list.size() != 8) fail(std::string(arr) + " columns");
            o += "    {";
            for (size_t i = 0; i < 8; ++i) o += std::format("{}{}ull", i ? ", " : "", ev(row.list[i]));
            o += "},\n";
        }
        o += "};\n";
    }
    return o + "\n";
}

std::string genCdclk(Linux& lx) {
    const Table t = lx.table(kI915 + "display/intel_cdclk.c", "icl_cdclk_table", {});
    std::string o = "// CDCLK PLL ratios per reference clock (icl_cdclk_table, used for display version 12).\n"
                    "inline constexpr CdclkVals kCdclkTable[] = {\n";
    for (const auto& e : t.root.list) {
        if (e.list.empty()) continue; // terminator
        o += std::format("    {{{}, {}, {}, {}}},\n", fieldOr0(e, "refclk"), fieldOr0(e, "cdclk"), fieldOr0(e, "divider"),
                         fieldOr0(e, "ratio"));
    }
    return o + "};\n\n";
}

std::string genComboPll(Linux& lx) {
    std::string o;
    auto emit = [&](const char* arr, const char* out) {
        const Table t = lx.table(kI915 + "display/intel_dpll_mgr.c", arr, {});
        o += std::format("// DP link rates for the combo PLL ({}), register field values.\ninline constexpr ComboPll {}[] = {{\n", arr, out);
        for (const auto& e : t.root.list) {
            if (e.list.size() != 2) fail("combo pll entry");
            const Init& w = e.list[1];
            o += std::format("    {{{}, {}, {}, {}, {}, {}, {}}},\n", ev(e.list[0]), hex(fieldOr0(w, "dco_integer")),
                             hex(fieldOr0(w, "dco_fraction")), fieldOr0(w, "pdiv"), fieldOr0(w, "kdiv"),
                             fieldOr0(w, "qdiv_mode"), fieldOr0(w, "qdiv_ratio"));
        }
        o += "};\n\n";
    };
    emit("icl_dp_combo_pll_24MHz_values", "kDpComboPll24");
    emit("icl_dp_combo_pll_19_2MHz_values", "kDpComboPll192");
    return o;
}

std::string genProcmon(Linux& lx) {
    const std::string f = kI915 + "display/intel_combo_phy.c";
    const auto en = lx.enums(f);
    const Table t = lx.table(f, "icl_procmon_values", {});
    std::vector<std::string> rows(t.root.list.size());
    for (const auto& e : t.root.list) {
        Init idx;
        idx.expr = tokenize(e.designator.substr(1, e.designator.size() - 2));
        const uint64_t i = ev(idx, en);
        if (i >= rows.size()) fail("procmon index");
        rows[i] = std::format("    {{{}, {}, {}}}, // {}\n", hex(fieldOr0(e, "dw1"), 8), hex(fieldOr0(e, "dw9"), 8),
                              hex(fieldOr0(e, "dw10"), 8), e.designator.substr(1, e.designator.size() - 2));
    }
    std::string o = "// Combo PHY procmon reference values {dw1, dw9, dw10} by PROCMON_* index (icl_procmon_values).\n"
                    "inline constexpr Procmon kProcmon[] = {\n";
    for (const auto& r : rows) o += r;
    return o + "};\n\n";
}

std::string genLrcOffsets(Linux& lx) {
    struct Lrc {
        std::string file;
        const char *arr, *out, *what;
    };
    const std::string kXe = "drivers/gpu/drm/xe/";
    const Lrc kLrcs[] = {
        {kI915 + "gt/intel_lrc.c", "gen12_xcs_offsets", "kGen12XcsOffsets", "Gen12 xCS"},
        {kI915 + "gt/intel_lrc.c", "gen12_rcs_offsets", "kGen12RcsOffsets", "Gen12 RCS"},
        {kI915 + "gt/intel_lrc.c", "dg2_xcs_offsets", "kDg2XcsOffsets", "Gfx12.55 and later xCS"},
        {kI915 + "gt/intel_lrc.c", "mtl_rcs_offsets", "kMtlRcsOffsets", "12.70 and later RCS"},
        {kXe + "xe_lrc.c", "xe2_rcs_offsets", "kXe2RcsOffsets", "Xe2 RCS"},
        {kXe + "xe_lrc.c", "xe2_bcs_offsets", "kXe2BcsOffsets", "Xe2 BCS"},
        {kXe + "xe_lrc.c", "xe2_xcs_offsets", "kXe2XcsOffsets", "Xe2 xCS"},
    };
    std::string o;
    for (const Lrc& l : kLrcs) {
        const Table t = lx.table(l.file, l.arr, {});
        o += std::format("// {} context image layout bytes for set_offsets() ({}).\n"
                         "inline constexpr uint8_t {}[] = {{",
                         l.what, l.arr, l.out);
        size_t n = 0;
        for (const auto& e : t.root.list) o += std::format("{}{}", n++ % 12 ? " " : "\n    ", hex(ev(e), 2) + ",");
        if (t.root.list.empty() || ev(t.root.list.back()) != 0) fail(std::string(l.arr) + " must end with END");
        o += "\n};\n\n";
    }
    return o;
}

// i915 register offsets, bits and command flags used by the RCS bring-up and workarounds, by macro name.
std::string genI915Consts(Linux& lx) {
    const std::vector<std::string> files = {kI915 + "gt/intel_gt_regs.h", kI915 + "gt/intel_engine_regs.h",
                                            kI915 + "gt/intel_gpu_commands.h", kI915 + "i915_reg_defs.h",
                                            kI915 + "i915_reg.h"};
    static const char* const kNames[] = {
        // MCR steering and fuses (intel_gt_regs.h, intel_sseu.c gen12_sseu_info_init)
        "GEN8_MCR_SELECTOR", "GEN11_MCR_SLICE_MASK", "GEN11_MCR_SUBSLICE_MASK", "GEN11_GT_SLICE_ENABLE",
        "GEN11_GT_S_ENA_MASK", "GEN12_GT_GEOMETRY_DSS_ENABLE", "GEN11_EU_DISABLE", "GEN11_EU_DIS_MASK",
        // context workarounds (gen12_ctx_workarounds_init, dg1_ctx_workarounds_init)
        "GEN11_COMMON_SLICE_CHICKEN3", "GEN12_DISABLE_CPS_AWARE_COLOR_PIPE", "DG1_FLOAT_POINT_BLEND_OPT_STRICT_MODE_EN",
        "GEN8_CS_CHICKEN1", "GEN9_PREEMPT_GPGPU_LEVEL_MASK", "GEN9_PREEMPT_GPGPU_THREAD_GROUP_LEVEL", "GEN12_FF_MODE2",
        "FF_MODE2_TDS_TIMER_128", "FF_MODE2_GS_TIMER_224", "GEN8_WM_CHICKEN2", "WAIT_ON_DEPTH_STALL_DONE_DISABLE",
        "HIZ_CHICKEN", "DG1_HZ_READ_SUPPRESSION_OPTIMIZATION_DISABLE",
        // GT workarounds (gen12_gt_workarounds_init, dg1_gt_workarounds_init)
        "GEN10_DFR_RATIO_EN_AND_CHICKEN", "DFR_DISABLE", "GEN7_MISCCPCTL", "GEN12_DOP_CLOCK_GATE_RENDER_ENABLE",
        "SUBSLICE_UNIT_LEVEL_CLKGATE2", "CPSSUNIT_CLKGATE_DIS", "UNSLICE_UNIT_LEVEL_CLKGATE2", "VSUNIT_CLKGATE_DIS_TGL",
        "VDBOX_CGCTL3F10(0)", "IECPUNIT_CLKGATE_DIS",
        // RCS engine workarounds (rcs_engine_wa_init, general_render_compute_wa_init)
        "GEN9_CS_DEBUG_MODE1", "FF_DOP_CLOCK_GATE_DISABLE", "GEN8_ROW_CHICKEN2", "GEN12_DISABLE_EARLY_READ",
        "GEN7_FF_THREAD_MODE", "GEN12_FF_TESSELATION_DOP_GATE_DISABLE", "GEN10_SAMPLER_MODE", "ENABLE_SMALLPL",
        "GEN11_INDIRECT_STATE_BASE_ADDR_OVERRIDE",
        // Wa_18022495364 (gen12_invalidate_state_cache), TLB invalidation, RPCS
        "GEN12_CS_DEBUG_MODE2", "INSTRUCTION_STATE_CACHE_INVALIDATE", "GEN12_GFX_TLB_INV_CR", "GEN8_R_PWR_CLK_STATE(0)",
        "GEN8_RPCS_ENABLE", "GEN8_RPCS_S_CNT_ENABLE", "GEN11_RPCS_S_CNT_SHIFT", "RENDER_RING_BASE",
        // PIPE_CONTROL (intel_gpu_commands.h)
        "GFX_OP_PIPE_CONTROL(6)", "PIPE_CONTROL_COMMAND_CACHE_INVALIDATE", "PIPE_CONTROL_TILE_CACHE_FLUSH",
        "PIPE_CONTROL_FLUSH_L3", "PIPE_CONTROL_GLOBAL_GTT_IVB", "PIPE_CONTROL_STORE_DATA_INDEX", "PIPE_CONTROL_CS_STALL",
        "PIPE_CONTROL_TLB_INVALIDATE", "PIPE_CONTROL_QW_WRITE", "PIPE_CONTROL_DEPTH_STALL",
        "PIPE_CONTROL_RENDER_TARGET_CACHE_FLUSH", "PIPE_CONTROL_INSTRUCTION_CACHE_INVALIDATE",
        "PIPE_CONTROL_TEXTURE_CACHE_INVALIDATE", "PIPE_CONTROL0_HDC_PIPELINE_FLUSH", "PIPE_CONTROL_FLUSH_ENABLE",
        "PIPE_CONTROL_DC_FLUSH_ENABLE", "PIPE_CONTROL_VF_CACHE_INVALIDATE", "PIPE_CONTROL_CONST_CACHE_INVALIDATE",
        "PIPE_CONTROL_STATE_CACHE_INVALIDATE", "PIPE_CONTROL_STALL_AT_SCOREBOARD", "PIPE_CONTROL_DEPTH_CACHE_FLUSH",
        "MI_LOAD_REGISTER_IMM(1)", "MI_LRI_LRM_CS_MMIO", "MI_BATCH_BUFFER_END", "MI_BATCH_BUFFER_START_GEN8",
        // 12.70-12.74 GT workarounds and tuning (xelpg_gt_workarounds_init, gt_tuning_settings)
        "RENDER_MOD_CTRL", "COMP_MOD_CTRL", "FORCE_MISS_FTLB", "GEN12_SQCNT1", "GEN12_STRICT_RAR_ENABLE", "SARB_CHICKEN1",
        "COMP_CKN_IN", "XEHP_L3SCQREG7", "BLEND_FILL_CACHING_OPT_DIS", "XEHP_SQCM", "EN_32B_ACCESS",
        // 12.70-12.74 RCS engine workarounds (rcs_engine_wa_init, general_render_compute_wa_init)
        "GEN10_CACHE_MODE_SS", "ENABLE_EU_COUNT_FOR_TDL_FLUSH", "SC_DISABLE_POWER_OPTIMIZATION_EBB",
        "GEN12_DISABLE_READ_SUPPRESSION", "XEHP_HDC_CHICKEN0", "DIS_ATOMIC_CHAINING_TYPED_WRITES", "RT_CTRL",
        "STACKID_CTRL", "STACKID_CTRL_512", "GEN9_ROW_CHICKEN3", "MTL_DISABLE_FIX_FOR_EOT_FLUSH",
        "XELPG_DISABLE_TDL_SVHS_GATING", "MTL_DISABLE_SAMPLER_SC_OOO", "DISABLE_PREFETCH_INTO_IC", "LSC_CHICKEN_BIT_0_UDW",
        "DISABLE_128B_EVICTION_COMMAND_UDW", "VFG_PREEMPTION_CHICKEN", "POLYGON_TRIFAN_LINELOOP_DISABLE",
        "LSC_CHICKEN_BIT_0", "DISABLE_D8_D16_COASLESCE",
        // 12.70-12.74 context workarounds (xelpg_ctx_workarounds_init, dg2_ctx_gt_tuning_init, fakewa_disable_nestedbb_mode)
        "CHICKEN_RASTER_2", "TBIMR_FAST_CLIP", "XEHP_L3SQCREG5", "L3_PWM_TIMER_INIT_VAL_MASK", "XEHP_FF_MODE2",
        "FF_MODE2_TDS_TIMER_MASK", "DRAW_WATERMARK", "VERT_WM_VAL", "VF_PREEMPTION", "PREEMPTION_VERTEX_COUNT",
        "XEHP_SLICE_COMMON_ECO_CHICKEN1", "MSC_MSAA_REODER_BUF_BYPASS_DISABLE", "VFLSKPD", "VF_PREFETCH_TLB_DIS",
        "XEHP_PSS_MODE2", "SCOREBOARD_STALL_FLUSH_CONTROL", "CACHE_MODE_1", "MSAA_OPTIMIZATION_REDUC_DISABLE",
        "XEHP_PSS_CHICKEN", "FD_END_COLLECT", "RING_MI_MODE(0)", "TGL_NESTED_BB_EN", "CMD_3DSTATE_MESH_CONTROL",
        "PIPE_CONTROL_CCS_FLUSH",
    };
    std::string o = "// i915 register offsets, fields and command bits (intel_gt_regs.h, intel_engine_regs.h,\n"
                    "// intel_gpu_commands.h, i915_reg.h), named after their macros; engine registers at base 0.\n"
                    "namespace i915 {\n";
    for (const char* n : kNames) {
        std::string id = n;
        if (const size_t p = id.find('('); p != std::string::npos) id.resize(p);
        o += std::format("inline constexpr uint32_t {} = {};\n", id, hex(lx.value(files, n), 8));
    }
    // Registers defined with MCR_REG(): multicast with steering from 12.55 on
    o += "// Multicast/replicated registers among the above (defined with MCR_REG).\ninline constexpr uint32_t kMcrRegs[] = {";
    size_t m = 0;
    for (const char* n : kNames) {
        const std::string id = n;
        if (id.find('(') != std::string::npos) continue;
        bool mcr = false;
        for (const auto& f : files) {
            const std::string& t = lx.src(f).text;
            for (size_t at = 0; (at = t.find("#define " + id, at)) != std::string::npos; at += id.size()) {
                const size_t e = at + 8 + id.size();
                if (e < t.size() && (t[e] == ' ' || t[e] == '\t')) {
                    const size_t eol = t.find('\n', e);
                    mcr = trim(std::string_view(t).substr(e, eol - e)).starts_with("MCR_REG(");
                    break;
                }
            }
        }
        if (mcr) o += std::format("{}{}", m++ % 8 ? " " : "\n    ", hex(lx.value(files, n), 5) + ",");
    }
    o += "\n};\n";
    lx.note(kI915 + "gt/intel_gt_regs.h, intel_engine_regs.h, intel_gpu_commands.h: register and command macros");
    return o + "} // namespace i915\n\n";
}

// Leading copyright lines of every source file used, plus the MIT notice they are licensed under.
std::string notices(const Linux& lx) {
    std::set<std::string> lines;
    for (const auto& s : lx.sources()) {
        std::istringstream in(s->raw.substr(0, s->raw.find("*/")));
        for (std::string l; std::getline(in, l);) {
            std::string t = trim(l);
            if (t.starts_with("*")) t = trim(t.substr(1));
            if (t.starts_with("Copyright")) lines.insert(t);
        }
    }
    std::string o;
    for (const auto& l : lines) o += "// " + l + "\n";
    o += "//\n"
         "// Permission is hereby granted, free of charge, to any person obtaining a\n"
         "// copy of this software and associated documentation files (the \"Software\"),\n"
         "// to deal in the Software without restriction, including without limitation\n"
         "// the rights to use, copy, modify, merge, publish, distribute, sublicense,\n"
         "// and/or sell copies of the Software, and to permit persons to whom the\n"
         "// Software is furnished to do so, subject to the following conditions:\n"
         "//\n"
         "// The above copyright notice and this permission notice (including the next\n"
         "// paragraph) shall be included in all copies or substantial portions of the\n"
         "// Software.\n"
         "//\n"
         "// THE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR\n"
         "// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,\n"
         "// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL\n"
         "// THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER\n"
         "// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING\n"
         "// FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS\n"
         "// IN THE SOFTWARE.\n";
    return o;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s <linux-tree> <output.h>\n", argv[0]);
        return 2;
    }
    try {
        Linux lx(argv[1]);
        std::string body;
        body += genForcewake(lx);
        body += genMocs(lx);
        body += genMtl(lx);
        body += genBufTrans(lx);
        body += genCx0(lx);
        body += genCdclk(lx);
        body += genDisp14(lx);
        body += genComboPll(lx);
        body += genProcmon(lx);
        body += genLrcOffsets(lx);
        body += genI915Consts(lx);

        std::string o = "// Intel DG1 forcewake, MOCS, DDI, CDCLK, DPLL, PHY, LRC tables and GT register constants (generated from Linux i915)\n"
                        "// Copyright (C) 2026 René Rebe <rene@exactco.de>\n// SPDX-License-Identifier: GPL-2.0-only\n//\n";
        o += "// Source: " + lx.version() + ":\n";
        for (const auto& u : lx.used()) o += "//   " + u + "\n";
        o += "// Regenerate with gpu/drivers/intel-xe/gen/xegen.cc; do not edit.\n//\n";
        o += notices(lx);
        o += "\n#pragma once\n\n#include <stdint.h>\n\nnamespace fb::xe::tables {\n\n"
             "inline constexpr uint32_t kFwRender = 1u << 0, kFwGt = 1u << 1, kFwVdbox0 = 1u << 2, kFwVdbox2 = 1u << 3,\n"
             "                          kFwVebox0 = 1u << 4;\n\n"
             "struct FwRange { uint32_t start, end, domains; };\n"
             "struct MmioRange { uint32_t start, end; };\n"
             "struct MocsEntry { uint32_t index, control, l3cc; };\n"
             "struct ComboBufTrans { uint8_t dw2_swing_sel, dw7_n_scalar, dw4_cursor_coeff, dw4_post_cursor_2, dw4_post_cursor_1; };\n"
             "struct CdclkVals { uint32_t refclk, cdclk; uint32_t divider, ratio; };\n"
             "struct ComboPll { uint32_t clock, dco_integer, dco_fraction, pdiv, kdiv, qdiv_mode, qdiv_ratio; };\n"
             "struct Procmon { uint32_t dw1, dw9, dw10; };\n"
             "struct C10Pll { uint32_t clock; uint8_t tx, cmn, pll[20]; };\n"
             "struct C20Pll { uint32_t clock; uint16_t tx[3], cmn[4]; bool mpllb; uint16_t mpll[11]; };\n"
             "struct CdclkSquash { uint32_t refclk, cdclk, ratio; uint16_t waveform; };\n"
             "struct SnpsBufTrans { uint8_t vswing, pre_cursor, post_cursor; };\n"
             "struct BuddyPageMask { uint32_t page_mask; uint8_t type, channels; };\n\n";
        o += body;
        o += "} // namespace fb::xe::tables\n";
        std::ofstream out(argv[2], std::ios::binary);
        out << o;
        std::printf("xegen: %zu tables\n", lx.used().size());
        return out ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "xegen: %s\n", e.what());
        return 1;
    }
}
