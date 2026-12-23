// Strict JSON reader (RFC 8259) over a text that stays in place
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"

namespace usr {

class Json {
public:
    enum class Type : uint8_t { kNull, kBool, kNumber, kString, kArray, kObject };
    struct Node {
        Type type;
        const char *key, *key_end;   // between the quotes, null outside of objects
        const char *text, *text_end; // of a string between the quotes, else the whole value
        uint32_t parent, child, next; // kNone at the end
    };
    static constexpr uint32_t kNone = ~0u;

    // False unless all of the text is one value.
    bool parse(const char* s, size_t n) {
        nodes_.clear();
        const char* const end = s + n;
        uint32_t open = kNone, last = kNone; // the array or object around here, and what came before in it
        auto blank = [&] { while (s < end && (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')) ++s; };
        for (;;) {
            Node v{Type::kNull, nullptr, nullptr, nullptr, nullptr, open, kNone, kNone};
            blank();
            if (open != kNone && nodes_[open].type == Type::kObject) {
                v.key = s + 1;
                if (!skip_string(s, end)) return false;
                v.key_end = s - 1;
                blank();
                if (s == end || *s++ != ':') return false;
                blank();
            }
            if (s == end || nodes_.size() >= kNone) return false;
            v.text = s;
            const bool nested = *s == '{' || *s == '[';
            if (nested) {
                v.type = *s++ == '{' ? Type::kObject : Type::kArray;
            } else if (*s == '"') {
                v.type = Type::kString;
                if (!skip_string(s, end)) return false;
                ++v.text, v.text_end = s - 1;
            } else if (*s == '-' || digit(*s)) {
                v.type = Type::kNumber;
                if (!skip_number(s, end)) return false;
            } else if (word(s, end, "true") || word(s, end, "false")) {
                v.type = Type::kBool;
            } else if (!word(s, end, "null")) {
                return false;
            }
            if (!v.text_end) v.text_end = s;
            const auto at = static_cast<uint32_t>(nodes_.size());
            if (!nodes_.push(v)) return false;
            if (last != kNone) nodes_[last].next = at;
            else if (open != kNone) nodes_[open].child = at;
            last = at;
            if (nested) {
                blank();
                if (s == end) return false;
                open = at, last = kNone;
                if (*s != closing(v.type)) continue;
            }
            for (;;) { // ends whatever closes here
                blank();
                if (open == kNone) return s == end;
                if (s == end) return false;
                if (*s == ',') break;
                if (*s++ != closing(nodes_[open].type)) return false;
                nodes_[open].text_end = s;
                last = open, open = nodes_[open].parent;
            }
            ++s;
        }
    }

    const Node* root() const { return nodes_.empty() ? nullptr : &nodes_[0]; }
    const Node* first(const Node* in) const { return in && in->child != kNone ? &nodes_[in->child] : nullptr; }
    const Node* next(const Node* v) const { return v->next != kNone ? &nodes_[v->next] : nullptr; }

    // The member of an object, null also when the name is there twice
    const Node* get(const Node* object, const char* key) const {
        const Node* found = nullptr;
        if (!object || object->type != Type::kObject) return nullptr;
        for (const Node* v = first(object); v; v = next(v)) {
            if (!same(v->key, v->key_end, key, key + __builtin_strlen(key))) continue;
            if (found) return nullptr;
            found = v;
        }
        return found;
    }

    static bool is(const Node* v, const char* text) { return v && v->type == Type::kString && same(v->text, v->text_end, text, text + __builtin_strlen(text)); }

    // Whether an array has that string
    bool lists(const Node* array, const char* text, const char* text_end) const {
        if (!array || array->type != Type::kArray) return false;
        for (const Node* v = first(array); v; v = next(v))
            if (v->type == Type::kString && same(v->text, v->text_end, text, text_end)) return true;
        return false;
    }

    // A whole number that is not negative, or a string of digits
    static bool number(const Node* v, uint64_t& out) { return v && v->type == Type::kNumber && digits(v->text, v->text_end, out); }
    static bool number_text(const Node* v, uint64_t& out) { return v && v->type == Type::kString && digits(v->text, v->text_end, out); }
    static bool digits(const char* s, const char* end, uint64_t& out) {
        out = 0;
        if (s == end) return false;
        for (; s < end; ++s)
            if (!digit(*s) || __builtin_mul_overflow(out, uint64_t{10}, &out) || __builtin_add_overflow(out, static_cast<uint64_t>(*s - '0'), &out)) return false;
        return true;
    }

    // The next character of a string, with escapes resolved; -1 for those beyond ASCII
    static int take(const char*& s) {
        if (*s != '\\') return static_cast<uint8_t>(*s) < 0x80 ? *s++ : (++s, -1);
        const char c = s[1];
        s += 2;
        switch (c) {
        case 'b': return '\b';
        case 'f': return '\f';
        case 'n': return '\n';
        case 'r': return '\r';
        case 't': return '\t';
        case 'u': break;
        default: return c;
        }
        int v = 0;
        for (int i = 0; i < 4; ++i) v = v << 4 | hex(*s++);
        return v < 0x80 ? v : -1;
    }

    // Calls f for each byte of a string in UTF-8, with escapes resolved.
    template <class F> static void each_byte(const Node& v, F&& f) {
        auto unit = [](const char* s) { return static_cast<uint32_t>(hex(s[2]) << 12 | hex(s[3]) << 8 | hex(s[4]) << 4 | hex(s[5])); };
        for (const char* s = v.text; s < v.text_end;) {
            if (static_cast<uint8_t>(*s) >= 0x80) {
                f(*s++);
                continue;
            }
            const char* const start = s;
            if (const int c = take(s); c >= 0) {
                f(static_cast<char>(c));
                continue;
            }
            uint32_t c = unit(start);
            if (c >> 10 == 0xD800u >> 10 && v.text_end - s >= 6 && s[0] == '\\' && s[1] == 'u' && unit(s) >> 10 == 0xDC00u >> 10) c = 0x10000u + ((c & 0x3FFu) << 10 | (unit(s) & 0x3FFu)), s += 6;
            const int more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
            f(static_cast<char>((0xFF00u >> (more + 1) & 0xFFu) | c >> 6 * more));
            for (int i = more; i-- > 0;) f(static_cast<char>(0x80u | (c >> 6 * i & 0x3Fu)));
        }
    }

private:
    static char closing(Type t) { return t == Type::kObject ? '}' : ']'; }
    static bool digit(char c) { return c >= '0' && c <= '9'; }
    static int hex(char c) {
        const char low = static_cast<char>(c | 32);
        return digit(c) ? c - '0' : low >= 'a' && low <= 'f' ? low - 'a' + 10 : -1;
    }

    static bool same(const char* a, const char* a_end, const char* b, const char* b_end) {
        while (a < a_end && b < b_end) {
            const int x = take(a);
            if (x < 0 || x != take(b)) return false;
        }
        return a == a_end && b == b_end;
    }

    static bool word(const char*& s, const char* end, const char* w) {
        const size_t n = __builtin_strlen(w);
        if (static_cast<size_t>(end - s) < n || __builtin_memcmp(s, w, n)) return false;
        s += n;
        return true;
    }

    // Past the closing quote
    static bool skip_string(const char*& s, const char* end) {
        if (s == end || *s++ != '"') return false;
        while (s < end && *s != '"') {
            if (static_cast<uint8_t>(*s) < 0x20) return false;
            if (*s++ != '\\') continue;
            if (s == end) return false;
            const char c = *s++;
            if (c == 'u') {
                for (int i = 0; i < 4; ++i)
                    if (s == end || hex(*s++) < 0) return false;
            } else if (c != '"' && c != '\\' && c != '/' && c != 'b' && c != 'f' && c != 'n' && c != 'r' && c != 't') {
                return false;
            }
        }
        return s++ < end;
    }

    static bool skip_digits(const char*& s, const char* end) {
        const char* const from = s;
        while (s < end && digit(*s)) ++s;
        return s > from;
    }
    static bool skip_number(const char*& s, const char* end) {
        if (*s == '-') ++s;
        const char* const from = s;
        if (!skip_digits(s, end) || (*from == '0' && s - from > 1)) return false;
        if (s < end && *s == '.' && !skip_digits(++s, end)) return false;
        if (s < end && (*s == 'e' || *s == 'E')) {
            ++s;
            if (s < end && (*s == '+' || *s == '-')) ++s;
            return skip_digits(s, end);
        }
        return true;
    }

    Vec<Node> nodes_;
};

} // namespace usr
