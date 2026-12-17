// AML interpreter: conversions, fields and access to the hardware behind operation regions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "acpi/core/aml.h"
#include "acpi/core/aml_util.h"

namespace acpi {

namespace {

constexpr uint32_t kPnp0A03 = 0x030AD041, kPnp0A08 = 0x080AD041; // PCI and PCIe host bridge, as EISA ids
constexpr uint32_t kMaxFieldBits = 1u << 23;

uint64_t ones(uint32_t bits) { return bits < 64 ? (1ull << bits) - 1 : ~0ull; }

// Up to 64 bits at any bit offset of little endian bytes.
uint64_t get_bits(const uint8_t* p, uint64_t at, uint32_t n) {
    uint64_t v = 0;
    for (uint32_t done = 0; done < n;) {
        const uint32_t off = static_cast<uint32_t>(at + done) & 7, take = 8 - off < n - done ? 8 - off : n - done;
        v |= static_cast<uint64_t>(p[(at + done) >> 3] >> off & ones(take)) << done;
        done += take;
    }
    return v;
}

void put_bits(uint8_t* p, uint64_t at, uint32_t n, uint64_t v) {
    for (uint32_t done = 0; done < n;) {
        const uint32_t off = static_cast<uint32_t>(at + done) & 7, take = 8 - off < n - done ? 8 - off : n - done;
        const uint8_t m = static_cast<uint8_t>(ones(take) << off);
        uint8_t& b = p[(at + done) >> 3];
        b = static_cast<uint8_t>((b & ~m) | ((v >> done << off) & m));
        done += take;
    }
}

void put_hex(usr::Vec<uint8_t>& out, uint64_t v, uint32_t digits) {
    while (digits--) out.push(static_cast<uint8_t>("0123456789ABCDEF"[v >> (4 * digits) & 15]));
}

void put_dec(usr::Vec<uint8_t>& out, uint64_t v) {
    uint8_t t[20];
    uint32_t n = 0;
    do t[n++] = static_cast<uint8_t>('0' + v % 10); while (v /= 10);
    while (n) out.push(t[--n]);
}

uint32_t hex_digits(uint64_t v) { return v ? (67u - static_cast<uint32_t>(__builtin_clzll(v))) / 4 : 1; }

} // namespace

// --- Conversions ---

Ptr Aml::to_buf(const Ptr& v) {
    if (err_ || !v) return fail("no value"), Ptr();
    if (v->type == Type::kBuf) return v;
    if (v->type == Type::kRef) return to_buf(follow(v));
    if (v->type == Type::kStr) {
        Ptr o = make_buf(v->bytes.data(), v->bytes.size());
        if (o && o->bytes.size() && !o->bytes.push(0)) fail("out of memory");
        return o;
    }
    const uint64_t n = to_int(v);
    uint8_t b[8];
    put_bits(b, 0, 64, n);
    return err_ ? Ptr() : make_buf(b, int_bytes());
}

// The implicit conversion: hexadecimal without a prefix.
Ptr Aml::to_str(const Ptr& v) {
    if (err_ || !v) return fail("no value"), Ptr();
    if (v->type == Type::kStr) return v;
    if (v->type == Type::kRef) return to_str(follow(v));
    Ptr o = make(Type::kStr);
    if (!o) return {};
    if (v->type == Type::kBuf) {
        for (size_t i = 0; i < v->bytes.size(); ++i) {
            if (i) o->bytes.push(' ');
            put_hex(o->bytes, v->bytes[i], 2);
        }
    } else {
        put_hex(o->bytes, to_int(v), 2 * int_bytes());
    }
    if (o->bytes.failed()) fail("out of memory");
    return err_ ? Ptr() : o;
}

// ToHexString and ToDecimalString.
Ptr Aml::listing(const Ptr& v, bool hex) {
    if (err_ || !v) return fail("no value"), Ptr();
    if (v->type == Type::kStr) return v;
    Ptr o = make(Type::kStr);
    if (!o) return {};
    const auto put = [&](uint64_t n, uint32_t digits) {
        if (!hex) return put_dec(o->bytes, n);
        o->bytes.push('0');
        o->bytes.push('x');
        put_hex(o->bytes, n, digits);
    };
    if (v->type == Type::kBuf) {
        for (size_t i = 0; i < v->bytes.size(); ++i) {
            if (i) o->bytes.push(',');
            put(v->bytes[i], 2);
        }
    } else {
        const uint64_t n = to_int(v);
        put(n, hex_digits(n));
    }
    if (o->bytes.failed()) fail("out of memory");
    return err_ ? Ptr() : o;
}

// ToInteger: decimal, or hexadecimal after 0x.
Ptr Aml::parse_int(const Ptr& v) {
    if (err_ || !v || v->type != Type::kStr) return make_int(to_int(v));
    const usr::Vec<uint8_t>& s = v->bytes;
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    const uint64_t base = i + 1 < s.size() && s[i] == '0' && (s[i + 1] | 0x20) == 'x' ? 16 : 10;
    if (base == 16) i += 2;
    uint64_t r = 0;
    for (; i < s.size(); ++i) {
        const int d = digit(s[i]);
        if (d < 0 || static_cast<uint64_t>(d) >= base) break;
        r = r * base + static_cast<uint64_t>(d);
    }
    return make_int(r);
}

Ptr Aml::concat(const Ptr& a, const Ptr& b) {
    if (err_ || !a || !b) return fail("no value"), Ptr();
    if (a->type == Type::kStr) {
        const Ptr t = to_str(b), o = make(Type::kStr);
        if (err_ || !o->bytes.copy_from(a->bytes) || !o->bytes.append(t->bytes.data(), t->bytes.size())) return fail("out of memory"), Ptr();
        return o;
    }
    const Ptr x = to_buf(a), y = a->type == Type::kInt ? to_buf(make_int(to_int(b))) : to_buf(b);
    if (err_) return {};
    const Ptr o = make_buf(x->bytes.data(), x->bytes.size());
    if (o && !o->bytes.append(y->bytes.data(), y->bytes.size())) fail("out of memory");
    return o;
}

// Joins two resource templates into one with a new end tag.
Ptr Aml::concat_res(const Ptr& a, const Ptr& b) {
    if (err_ || !a || !b || a->type != Type::kBuf || b->type != Type::kBuf) return fail("resource template"), Ptr();
    const auto body = [](const usr::Vec<uint8_t>& v) {
        size_t i = 0;
        while (i < v.size() && (v[i] & 0xF8) != 0x78) {
            if (!(v[i] & 0x80)) i += 1u + (v[i] & 7);
            else if (i + 2 < v.size()) i += 3u + (v[i + 1] | v[i + 2] << 8);
            else break;
        }
        return i < v.size() ? i : v.size();
    };
    const Ptr o = make_buf(a->bytes.data(), body(a->bytes));
    if (!o || !o->bytes.append(b->bytes.data(), body(b->bytes))) return fail("out of memory"), Ptr();
    uint8_t sum = 0x79;
    for (const uint8_t x : o->bytes) sum = static_cast<uint8_t>(sum + x);
    if (!o->bytes.push(0x79) || !o->bytes.push(static_cast<uint8_t>(-sum))) return fail("out of memory"), Ptr();
    return o;
}

Ptr Aml::mid(const Ptr& v, uint64_t at, uint64_t n) {
    if (err_ || !v) return fail("no value"), Ptr();
    const Ptr s = v->type == Type::kBuf ? v : to_str(v), o = make(v->type == Type::kBuf ? Type::kBuf : Type::kStr);
    if (err_) return {};
    const uint64_t size = s->bytes.size();
    if (at > size) at = size;
    if (n > size - at) n = size - at;
    if (!o->bytes.append(s->bytes.data() + at, static_cast<size_t>(n))) return fail("out of memory"), Ptr();
    return o;
}

int Aml::compare(const Ptr& a, const Ptr& b) {
    if (err_ || !a || !b) return fail("no value"), 0;
    if (a->type == Type::kInt) {
        const uint64_t y = to_int(b);
        return a->num < y ? -1 : a->num > y;
    }
    const Ptr x = a->type == Type::kBuf ? a : to_str(a), y = a->type == Type::kBuf ? to_buf(b) : to_str(b);
    if (err_) return 0;
    for (size_t i = 0; i < x->bytes.size() && i < y->bytes.size(); ++i)
        if (x->bytes[i] != y->bytes[i]) return x->bytes[i] < y->bytes[i] ? -1 : 1;
    return x->bytes.size() < y->bytes.size() ? -1 : x->bytes.size() > y->bytes.size();
}

// --- Fields ---

void Aml::field_list(Cur c, Frame& f, const Ptr& target, const Ptr& index, uint64_t index_value, uint8_t flags) {
    const Type want = index && !index_value && target->type != Type::kRegion ? Type::kField : Type::kRegion;
    if (target->type != want || (index && index->type != Type::kField)) return (void)fail("field without a region");
    uint8_t access = flags & 15;
    uint64_t bit = 0;
    while (c.p < c.end && !err_) {
        const uint8_t b = *c.p;
        if (b == 0x00) { // gap
            ++c.p;
            bit += pkg_len(c);
        } else if (b == 0x01) {
            ++c.p;
            access = u8(c) & 15;
            (void)u8(c);
        } else if (b == 0x02) { // connection of a GPIO or serial bus
            ++c.p;
            Name n;
            if (c.p < c.end && *c.p == 0x11) ++c.p, (void)pkg(c);
            else (void)name(c, n);
        } else if (b == 0x03) {
            ++c.p;
            access = u8(c) & 15;
            (void)le(c, 2);
        } else {
            const uint32_t seg = static_cast<uint32_t>(le(c, 4)), bits = pkg_len(c);
            const Ptr o = make(Type::kField);
            if (err_ || bits > kMaxFieldBits) return (void)fail("field list");
            o->args = access, o->update = flags >> 5 & 3, o->locked = flags & 0x10, o->bits = bits, o->num = bit;
            o->target = target, o->index = index, o->index_value = index_value;
            define(f, f.scope, seg, o);
            bit += bits;
        }
    }
}

// CreateField and its fixed size forms, which count in bytes.
void Aml::buf_field(Cur& c, Frame& f, uint32_t bits) {
    const Ptr buf = follow(operand(c, f));
    uint64_t at = integer(c, f);
    if (!bits) {
        const uint64_t n = integer(c, f);
        if (!n || n > kMaxFieldBits) return (void)fail("field size");
        bits = static_cast<uint32_t>(n);
    } else if (bits > 1) {
        at *= 8;
    }
    if (err_ || !buf || buf->type != Type::kBuf) return (void)fail("field without a buffer");
    if (at > buf->bytes.size() * 8 || bits > buf->bytes.size() * 8 - at) return (void)fail("field past its buffer");
    const Ptr o = make(Type::kBufField);
    if (!o) return;
    o->target = buf, o->num = at, o->bits = bits;
    create(c, f, o);
}

uint32_t Aml::unit_bytes(const Obj& f) const {
    if (f.args >= 1 && f.args <= 4) return 1u << (f.args - 1);
    const Obj& r = *f.target;
    if (r.type != Type::kRegion) return 1;
    // Any access: the smallest unit that holds the field, dwords for a longer one.
    const uint64_t last = f.num + f.bits - 1;
    uint32_t w = 1;
    while (w < 4 && f.num / (8 * w) != last / (8 * w)) w *= 2;
    return (last / (8 * w) + 1) * w <= r.len ? w : 1;
}

void Aml::global_lock(bool take) {
    if (!take && !gl_depth_) return;
    if (take ? !gl_depth_++ : !--gl_depth_) if (m_.global_lock) m_.global_lock(m_.ctx, take);
}

// Moves all bits of a field between its region and data.
bool Aml::transfer(Obj& f, bool write, uint8_t* data) {
    if (!f.locked) return move(f, write, data);
    global_lock(true);
    const bool ok = move(f, write, data);
    global_lock(false);
    return ok;
}

bool Aml::move(Obj& f, bool write, uint8_t* data) {
    const Nest nest(*this);
    if (!nest.ok() || !f.bits) return !err_;
    if (f.index && f.target->type == Type::kRegion) write_field(*f.index, make_int(f.index_value)); // select the bank
    const uint32_t w = unit_bytes(f), wbits = w * 8;
    const uint64_t end = f.num + f.bits;
    for (uint64_t u = f.num / wbits; u * wbits < end && !err_; ++u) {
        const uint64_t base = u * wbits, from = f.num > base ? f.num : base, to = end < base + wbits ? end : base + wbits;
        const uint32_t shift = static_cast<uint32_t>(from - base), n = static_cast<uint32_t>(to - from);
        const uint64_t m = ones(n) << shift;
        uint64_t v = 0;
        if (!write) {
            if (unit(f, u * w, w, false, &v)) put_bits(data, from - f.num, n, v >> shift);
            continue;
        }
        if (n != wbits && f.update == 0 && !unit(f, u * w, w, false, &v)) break;
        if (f.update == 1) v = ~0ull;
        v = ((v & ~m) | get_bits(data, from - f.num, n) << shift) & ones(wbits);
        unit(f, u * w, w, true, &v);
    }
    return !err_;
}

bool Aml::unit(Obj& f, uint64_t byte, uint32_t bytes, bool write, uint64_t* v) {
    Obj& r = *f.target;
    if (r.type == Type::kField) { // index and data registers
        write_field(*f.index, make_int(byte));
        if (write) write_field(r, make_int(*v));
        else if (const Ptr d = read_field(r)) *v = to_int(d);
        return !err_;
    }
    if (byte > r.len || bytes > r.len - byte) return fail("access past the region");
    uint64_t addr = r.num + byte;
    if (r.args == kPciConfig) {
        uint64_t fn = 0;
        if (!pci_address(r.scope, &fn)) return false;
        addr += fn;
    }
    if (r.args != kSystemMemory && bytes > 4) return fail("access size");
    return m_.access(m_.ctx, static_cast<Space>(r.args), addr, bytes, write, v) || refused(static_cast<Space>(r.args), addr, write);
}

// Names the access in the error: space, direction and address, "io w 4d0"
bool Aml::refused(Space space, uint64_t addr, bool write) {
    if (err_) return false;
    const char* const s = space == kSystemMemory ? "mem" : space == kSystemIo ? "io" : space == kPciConfig ? "pci" : space == kEmbeddedControl ? "ec" : "space";
    size_t n = 0;
    while (s[n]) err_name_[n] = s[n], ++n;
    err_name_[n++] = ' ', err_name_[n++] = write ? 'w' : 'r', err_name_[n++] = ' ';
    uint32_t digits = 1;
    while (digits < 16 && addr >> (4 * digits)) ++digits;
    while (digits--) err_name_[n++] = "0123456789abcdef"[addr >> (4 * digits) & 15];
    err_name_[n] = 0;
    return fail("region access");
}

// segment << 32 | bus << 24 | device << 19 | function << 16 of the PCI function that scope belongs to.
bool Aml::pci_address(const Node* scope, uint64_t* addr) {
    const auto number = [this](const Node* n, const char* name, uint64_t* v) {
        Node* const k = child(n, name);
        if (!k) return false;
        const Ptr r = k->obj->type == Type::kMethod ? value(call(*k->obj, nullptr, 0)) : value(k->obj);
        if (!r || r->type != Type::kInt) return false;
        *v = r->num;
        return true;
    };
    const auto host = [&](const Node* n) {
        uint64_t id = 0;
        return (number(n, "_HID", &id) && (id == kPnp0A03 || id == kPnp0A08)) || (number(n, "_CID", &id) && (id == kPnp0A03 || id == kPnp0A08));
    };
    usr::Vec<const Node*> chain;
    const Node* at = scope;
    for (; at && !host(at) && !err_; at = at->parent) if (child(at, "_ADR") && !chain.push(at)) return fail("out of memory");
    uint64_t seg = 0, bus = 0, fn = 0;
    if (at) (void)number(at, "_SEG", &seg), (void)number(at, "_BBN", &bus);
    while (!chain.empty() && !err_) {
        uint64_t adr = 0;
        (void)number(chain.back(), "_ADR", &adr);
        chain.pop();
        fn = seg << 32 | (bus & 0xFF) << 24 | (adr >> 16 & 31) << 19 | (adr & 7) << 16;
        if (!chain.empty() && !m_.access(m_.ctx, kPciConfig, fn + 0x19, 1, false, &bus)) return refused(kPciConfig, fn + 0x19, false); // secondary bus
    }
    *addr = fn;
    return !err_;
}

Ptr Aml::read_field(Obj& f) {
    const size_t bytes = (static_cast<size_t>(f.bits) + 7) / 8;
    const Ptr o = make(Type::kBuf);
    if (!o || !o->bytes.resize(bytes)) return fail("out of memory"), Ptr();
    if (f.type == Type::kBufField) {
        const usr::Vec<uint8_t>& b = f.target->bytes;
        if (f.num + f.bits > b.size() * 8) return fail("field past its buffer"), Ptr();
        for (uint32_t i = 0; i < f.bits; i += 64) {
            const uint32_t n = f.bits - i < 64 ? f.bits - i : 64;
            put_bits(o->bytes.data(), i, n, get_bits(b.data(), f.num + i, n));
        }
    } else if (!transfer(f, false, o->bytes.data())) {
        return {};
    }
    return f.bits <= 8 * int_bytes() ? make_int(get_bits(o->bytes.data(), 0, f.bits)) : o;
}

void Aml::write_field(Obj& f, const Ptr& v) {
    const Ptr b = to_buf(v);
    if (!b) return;
    const Ptr d = make_buf(b->bytes.data(), b->bytes.size());
    const size_t bytes = (static_cast<size_t>(f.bits) + 7) / 8;
    if (!d || !d->bytes.resize(bytes > b->bytes.size() ? bytes : b->bytes.size())) return (void)fail("out of memory");
    if (f.type == Type::kField) return (void)transfer(f, true, d->bytes.data());
    usr::Vec<uint8_t>& t = f.target->bytes;
    if (f.num + f.bits > t.size() * 8) return (void)fail("field past its buffer");
    for (uint32_t i = 0; i < f.bits; i += 64) {
        const uint32_t n = f.bits - i < 64 ? f.bits - i : 64;
        put_bits(t.data(), f.num + i, n, get_bits(d->bytes.data(), i, n));
    }
}

// Adds a table that firmware keeps in a region or a buffer.
bool Aml::load_from(Obj& src) {
    usr::Vec<uint8_t> data;
    if (src.type == Type::kRegion) {
        if (src.args != kSystemMemory || src.len < 36) return fail("table region");
        const auto read = [&](size_t from, size_t to) {
            for (size_t i = from; i < to; ++i) {
                uint64_t v = 0;
                if (!m_.access(m_.ctx, kSystemMemory, src.num + i, 1, false, &v)) return fail("region access");
                data[i] = static_cast<uint8_t>(v);
            }
            return true;
        };
        if (!data.resize(36) || !read(0, 36)) return fail("out of memory");
        const size_t len = get32(data.data() + 4);
        if (len < 36 || len > src.len) return fail("table length");
        if (!data.resize(len) || !read(36, len)) return fail("out of memory");
    } else {
        const Ptr b = src.type == Type::kField || src.type == Type::kBufField ? read_field(src) : Ptr();
        const Obj& from = b ? *b : src;
        if (err_ || from.type != Type::kBuf || !data.copy_from(from.bytes)) return fail("table buffer");
    }
    if (data.size() < 36 || get32(data.data()) != 0x54445353) return fail("not an SSDT");
    const size_t len = get32(data.data() + 4);
    if (len < 36 || len > data.size()) return fail("table length");
    auto* const own = static_cast<uint8_t*>(usr::malloc(len));
    if (!own) return fail("out of memory");
    for (size_t i = 0; i < len; ++i) own[i] = data[i];
    if (!tables_.push(own)) return usr::free(own), fail("out of memory");
    Frame f;
    f.scope = root_;
    run({own + 36, own + len}, f);
    return !err_;
}

} // namespace acpi
