// Bus-neutral hardware-monitoring registry, text serialization and parser
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/hwmon.h"

namespace hwmon {
namespace {

struct Buf {
    char   b[160];
    size_t n = 0;
    void s(const char* t) { while (t && *t && n + 1 < sizeof(b)) b[n++] = *t++; }
    void c(char ch) { if (n + 1 < sizeof(b)) b[n++] = ch; }
    void u(uint64_t v) {
        char tmp[24];
        int k = 0;
        do { tmp[k++] = static_cast<char>('0' + v % 10u); v /= 10u; } while (v);
        while (k) c(tmp[--k]);
    }
    void i(int64_t v) {
        if (v < 0) c('-');
        u(v < 0 ? static_cast<uint64_t>(-(v + 1)) + 1u : static_cast<uint64_t>(v));
    }
    void hex(uint32_t v) {
        static constexpr char kHex[] = "0123456789abcdef";
        s("0x");
        int d = 7;
        while (d > 1 && !((v >> (4 * d)) & 0xFu)) --d;
        for (; d >= 0; --d) c(kHex[(v >> (4 * d)) & 0xFu]);
    }
};

bool key_is(const char* s, size_t n, const char* k) {
    size_t i = 0;
    for (; k[i]; ++i) if (i >= n || s[i] != k[i]) return false;
    return i < n && s[i] == '=';
}

void copy_field(char* dst, size_t cap, const char* s, size_t n) {
    size_t k = 0;
    for (; k < n && k + 1 < cap; ++k) dst[k] = s[k];
    dst[k] = '\0';
}

int64_t parse_int(const char* s, size_t n) {
    bool neg = false;
    size_t i = 0;
    if (i < n && (s[i] == '-' || s[i] == '+')) neg = s[i++] == '-';
    int64_t v = 0;
    for (; i < n && s[i] >= '0' && s[i] <= '9'; ++i) v = v * 10 + (s[i] - '0');
    return neg ? -v : v;
}

uint32_t parse_hex(const char* s, size_t n) {
    uint32_t v = 0;
    for (size_t i = (n > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) ? 2 : 0; i < n; ++i) {
        const char c = s[i];
        const uint32_t d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                         : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : 16u;
        if (d > 15) break;
        v = (v << 4) | d;
    }
    return v;
}

} // namespace

void Registry::add(Device& d) {
    d.next = nullptr;
    if (tail) tail->next = &d;
    else head = &d;
    tail = &d;
}

void Registry::remove(Device& d) {
    Device* prev = nullptr;
    for (Device* p = head; p; prev = p, p = p->next) {
        if (p != &d) continue;
        (prev ? prev->next : head) = p->next;
        if (tail == p) tail = prev;
        p->next = nullptr;
        return;
    }
}

size_t Registry::size() const {
    size_t n = 0;
    for (const Device* p = head; p; p = p->next) ++n;
    return n;
}

void set_name(char* dst, size_t cap, const char* src) {
    size_t i = 0;
    for (; src && src[i] && i + 1 < cap; ++i) dst[i] = src[i];
    if (cap) dst[i] = '\0';
}

void format_device(Device& d, Sink sink, void* ctx) {
    if (!d.ops || !d.ops->channels || !d.ops->info || !d.ops->read) return;
    const uint32_t n = d.ops->channels(d);
    for (uint32_t ch = 0; ch < n; ++ch) {
        ChannelInfo ci;
        if (!d.ops->info(d, ch, &ci) || ci.type >= Type::kCount) continue;
        int64_t v = 0;
        const int32_t st = d.ops->read(d, ch, &v);
        const TypeDesc& t = kTypes[static_cast<size_t>(ci.type)];
        Buf b;
        b.s("chip=");
        b.s(d.chip);
        b.s(" bus=");
        b.s(d.bus[0] ? d.bus : "-");
        if (d.addr != kNoAddr) {
            b.s(" addr=");
            b.hex(d.addr);
        }
        b.s(" ch=");
        b.s(t.name);
        b.u(ci.index);
        b.s(" type=");
        b.s(t.name);
        if (st < 0) {
            b.s(" error=");
            b.i(st);
        } else if (st == kFault) {
            b.s(" value=fault");
        } else {
            b.s(" value=");
            b.i(v);
        }
        b.s(" unit=");
        b.s(t.unit);
        if (ci.label[0]) {
            b.s(" label=");
            b.s(ci.label);
        }
        b.c('\n');
        sink(ctx, b.b, b.n);
    }
}

void format(const Registry& r, Sink sink, void* ctx) {
    for (Device* d = r.head; d; d = d->next) format_device(*d, sink, ctx);
}

size_t read_slice(const char* text, size_t len, uint64_t off, char* dst, size_t cap) {
    const size_t avail = off < len ? len - static_cast<size_t>(off) : 0;
    const size_t n = avail < cap ? avail : cap;
    for (size_t i = 0; i < n; ++i) dst[i] = text[off + i];
    if (n < cap) dst[n] = '\0';
    return n;
}

bool parse_line(const char* s, size_t n, Reading* out) {
    *out = Reading{};
    bool have_value = false;
    size_t i = 0;
    while (i < n) {
        while (i < n && s[i] == ' ') ++i;
        size_t e = i;
        // label= runs to the end of the line.
        if (key_is(s + i, n - i, "label")) {
            copy_field(out->label, sizeof(out->label), s + i + 6, n - i - 6);
            break;
        }
        while (e < n && s[e] != ' ') ++e;
        const char* f = s + i;
        const size_t fl = e - i;
        if (key_is(f, fl, "chip")) {
            copy_field(out->chip, sizeof(out->chip), f + 5, fl - 5);
        } else if (key_is(f, fl, "bus")) {
            copy_field(out->bus, sizeof(out->bus), f + 4, fl - 4);
        } else if (key_is(f, fl, "addr")) {
            out->addr = parse_hex(f + 5, fl - 5);
        } else if (key_is(f, fl, "ch")) {
            copy_field(out->ch, sizeof(out->ch), f + 3, fl - 3);
        } else if (key_is(f, fl, "type")) {
            for (size_t t = 0; t < static_cast<size_t>(Type::kCount); ++t) {
                const char* nm = kTypes[t].name;
                size_t k = 0;
                while (nm[k] && k + 5 < fl && f[5 + k] == nm[k]) ++k;
                if (!nm[k] && k + 5 == fl) out->type = static_cast<Type>(t);
            }
        } else if (key_is(f, fl, "value")) {
            have_value = true;
            out->fault = fl == 11 && f[6] == 'f';
            if (!out->fault) out->value = parse_int(f + 6, fl - 6);
        } else if (key_is(f, fl, "error")) {
            have_value = true;
            out->error = static_cast<int32_t>(parse_int(f + 6, fl - 6));
        }
        i = e;
    }
    return out->chip[0] && out->ch[0] && have_value;
}

size_t format_value(Type t, int64_t value, char* out, size_t cap) {
    if (t >= Type::kCount || cap == 0) return 0;
    const uint32_t scale = kTypes[static_cast<size_t>(t)].scale;
    Buf b;
    if (scale == 1) {
        b.i(value);
    } else {
        b.c(value < 0 ? '-' : '+');
        const uint64_t a = value < 0 ? static_cast<uint64_t>(-(value + 1)) + 1u : static_cast<uint64_t>(value);
        b.u(a / scale);
        b.c('.');
        // Three fractional digits regardless of the base unit.
        const uint64_t frac = (a % scale) * 1000u / scale;
        b.c(static_cast<char>('0' + frac / 100u));
        b.c(static_cast<char>('0' + (frac / 10u) % 10u));
        b.c(static_cast<char>('0' + frac % 10u));
    }
    size_t k = 0;
    for (; k < b.n && k + 1 < cap; ++k) out[k] = b.b[k];
    out[k] = '\0';
    return k;
}

} // namespace hwmon
