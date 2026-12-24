// Apple AGX firmware ABI: versions, and structure layouts computed per version from field schemas
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"
#include "common/mem.h"
#include "core/vec.h"
#include "drivers/apple-agx/regs.h"

namespace fb::apple_agx::fw {

// Firmware ABI points at which structures change (Asahi drm/asahi #[ver] conditions), in order
enum class V : uint8_t { k12_3, k12_4, k13_0b4, k13_2, k13_3, k13_5b4, k13_5, kCount };
// GPU cores of the firmware interface: G14X are the G14 S/C/D parts (t602x)
enum class G : uint8_t { k13, k14, k14x, kCount };

struct Ver {
    V v = V::k13_5;
    G g = G::k13;
};

// Chip, firmware-compat combinations with firmware structures (drm/asahi driver.rs:181-196)
// compat: the "apple,firmware-compat" cells m1n1 sets from the macOS firmware version
// HwDataB behind io_mappings, from chip_id: gpu_region_base (m1n1's name; uat_ttb_base, fw/initdata.rs:643-744)
constexpr uint32_t hwdatab_ttb_from_chip(V v) { return v >= V::k13_0b4 ? 0x110 : 0x108; }

inline bool select_ver(const ChipInfo& chip, const uint32_t compat[3], Ver& out) {
    if (compat[2] != 0) return false;
    const bool g14x = chip.gen == Gen::kG14 && chip.variant != Variant::kG;
    const G g = chip.gen == Gen::kG13 ? G::k13 : g14x ? G::k14x : chip.gen == Gen::kG14 ? G::k14 : G::kCount;
    if (g == G::kCount) return false;
    if (compat[0] == 12 && compat[1] == 3 && g == G::k13) return out = {V::k12_3, g}, true;
    if (compat[0] == 12 && compat[1] == 4 && g == G::k14) return out = {V::k12_4, g}, true;
    if (compat[0] == 13 && compat[1] == 5) return out = {V::k13_5, g}, true;
    return false;
}

constexpr const char* ver_name(V v) {
    switch (v) {
    case V::k12_3: return "12.3";
    case V::k12_4: return "12.4";
    case V::k13_0b4: return "13.0b4";
    case V::k13_2: return "13.2";
    case V::k13_3: return "13.3";
    case V::k13_5b4: return "13.5b4";
    case V::k13_5: return "13.5";
    case V::kCount: break;
    }
    return "?";
}

// Set of (V, G) points a field exists in: bit v * 3 + g
struct Cond {
    uint32_t m = 0;
    constexpr bool test(Ver x) const {
        return (m >> (static_cast<uint32_t>(x.v) * 3u + static_cast<uint32_t>(x.g))) & 1u;
    }
};
constexpr uint32_t kCondAll = (1u << (static_cast<uint32_t>(V::kCount) * 3u)) - 1u;
constexpr Cond operator&(Cond a, Cond b) { return {a.m & b.m}; }
constexpr Cond operator|(Cond a, Cond b) { return {a.m | b.m}; }
constexpr Cond operator~(Cond a) { return {~a.m & kCondAll}; }
constexpr Cond cond_v(bool (*pred)(uint32_t v)) {
    uint32_t m = 0;
    for (uint32_t v = 0; v < static_cast<uint32_t>(V::kCount); ++v)
        if (pred(v)) m |= 7u << (v * 3u);
    return {m};
}
constexpr Cond v_ge(V x) {
    uint32_t m = 0;
    for (uint32_t v = static_cast<uint32_t>(x); v < static_cast<uint32_t>(V::kCount); ++v) m |= 7u << (v * 3u);
    return {m};
}
constexpr Cond v_lt(V x) { return ~v_ge(x); }
constexpr Cond v_eq(V x) { return {7u << (static_cast<uint32_t>(x) * 3u)}; }
constexpr Cond g_eq(G x) {
    uint32_t m = 0;
    for (uint32_t v = 0; v < static_cast<uint32_t>(V::kCount); ++v) m |= 1u << (v * 3u + static_cast<uint32_t>(x));
    return {m};
}
constexpr Cond g_ge(G x) {
    Cond c{};
    for (uint32_t g = static_cast<uint32_t>(x); g < static_cast<uint32_t>(G::kCount); ++g) c = c | g_eq(static_cast<G>(g));
    return c;
}
constexpr Cond g_lt(G x) { return ~g_ge(x); }
constexpr Cond kAll{kCondAll};

// Field kinds with their Rust repr(C) sizes and alignments: U64/GpuPointer are packed(1), AtomicU64 aligned
enum class Kind : uint8_t { kU8, kU16, kU32, kP64, kA64, kStruct };
struct Schema;
struct KindRef {
    Kind k;
    const Schema* sub;
};
inline constexpr KindRef U8{Kind::kU8, nullptr}, U16{Kind::kU16, nullptr}, U32{Kind::kU32, nullptr},
    P64{Kind::kP64, nullptr}, A64{Kind::kA64, nullptr};
#define AGX_SUB(S) ::fb::apple_agx::fw::KindRef{::fb::apple_agx::fw::Kind::kStruct, &S::kSchema}

struct FieldDef {
    const char* name;
    KindRef kind;
    uint32_t count;
    Cond cond;
};

struct Schema {
    const char* name;
    const FieldDef* fields;
    uint16_t count;
};

#define AGX_FW_ENUM(name, kind, count, cond) name,
#define AGX_FW_DEF(name, kind, count, cond) {#name, kind, count, cond},
// One firmware structure: namespace S with field ids S::<name> and S::kSchema
#define AGX_FW_STRUCT(S, LIST)                                                                         \
    namespace S {                                                                                      \
    enum F : uint16_t { LIST(AGX_FW_ENUM) kCount };                                                    \
    inline constexpr ::fb::apple_agx::fw::FieldDef kFields[] = {LIST(AGX_FW_DEF)};                     \
    inline constexpr ::fb::apple_agx::fw::Schema kSchema{#S, kFields, static_cast<uint16_t>(kCount)}; \
    }

constexpr uint32_t kAbsent = 0xFFFFFFFFu;

// Offsets of one schema for one version; elem: size of one element of field i
struct Layout {
    const Schema* schema = nullptr;
    uint32_t size = 0, align = 1;
    gpu::Vec<uint32_t> off, elem;
    gpu::Vec<const Layout*> sub;
};

// The layouts of all schemas used, for one firmware version
class Layouts {
public:
    explicit Layouts(Ver v) : ver_(v) {}
    Layouts(const Layouts&) = delete;
    Layouts& operator=(const Layouts&) = delete;
    ~Layouts() {
        for (size_t i = 0; i < all_.size(); ++i) usr::destroy(all_[i]);
    }
    Ver ver() const { return ver_; }
    bool has(Cond c) const { return c.test(ver_); }
    // Computed on first use; nullptr only when out of memory
    const Layout* get(const Schema& s) const {
        for (size_t i = 0; i < all_.size(); ++i)
            if (all_[i]->schema == &s) return all_[i];
        Layout* l = usr::make<Layout>();
        if (!l) return nullptr;
        if (!build(s, *l) || !all_.push(l)) {
            usr::destroy(l);
            return nullptr;
        }
        return l;
    }

private:
    bool build(const Schema& s, Layout& l) const {
        l.schema = &s;
        if (!l.off.resize(s.count) || !l.elem.resize(s.count) || !l.sub.resize(s.count)) return false;
        uint32_t at = 0, align = 1;
        for (uint32_t i = 0; i < s.count; ++i) {
            const FieldDef& f = s.fields[i];
            l.sub[i] = nullptr;
            uint32_t size = 0, a = 1;
            switch (f.kind.k) {
            case Kind::kU8: size = 1; break;
            case Kind::kU16: size = a = 2; break;
            case Kind::kU32: size = a = 4; break;
            case Kind::kP64: size = 8; break;
            case Kind::kA64: size = a = 8; break;
            case Kind::kStruct: {
                const Layout* sub = get(*f.kind.sub);
                if (!sub) return false;
                l.sub[i] = sub, size = sub->size, a = sub->align;
                break;
            }
            }
            l.elem[i] = size;
            if (!f.cond.test(ver_)) {
                l.off[i] = kAbsent;
                continue;
            }
            at = (at + a - 1u) & ~(a - 1u);
            l.off[i] = at;
            at += size * f.count;
            if (a > align) align = a;
        }
        l.align = align;
        l.size = (at + align - 1u) & ~(align - 1u);
        return true;
    }

    Ver ver_;
    mutable gpu::Vec<Layout*> all_;
};

// A firmware structure in memory: CPU view and GPU address; writes to fields absent in the version are dropped
struct Obj {
    uint8_t* cpu = nullptr;
    uint64_t gpu = 0;
    const Layout* l = nullptr;

    bool ok() const { return cpu && l; }
    bool has(uint16_t f) const { return l && f < l->off.size() && l->off[f] != kAbsent; }
    uint32_t off(uint16_t f, uint32_t i = 0) const { return l->off[f] + i * l->elem[f]; }
    uint64_t va(uint16_t f, uint32_t i = 0) const { return has(f) ? gpu + off(f, i) : 0; }
    uint8_t* at(uint16_t f, uint32_t i = 0) const { return has(f) ? cpu + off(f, i) : nullptr; }
    Obj sub(uint16_t f, uint32_t i = 0) const {
        if (!has(f) || !l->sub[f]) return {};
        return {cpu + off(f, i), gpu + off(f, i), l->sub[f]};
    }
    void u8(uint16_t f, uint8_t v, uint32_t i = 0) const {
        if (uint8_t* p = at(f, i)) *p = v;
    }
    void u16(uint16_t f, uint16_t v, uint32_t i = 0) const {
        if (uint8_t* p = at(f, i)) abi::wr_le16(p, v);
    }
    void u32(uint16_t f, uint32_t v, uint32_t i = 0) const {
        if (uint8_t* p = at(f, i)) abi::wr_le32(p, v);
    }
    void f32(uint16_t f, float v, uint32_t i = 0) const {
        uint32_t b;
        __builtin_memcpy(&b, &v, 4);
        u32(f, b, i);
    }
    void u64(uint16_t f, uint64_t v, uint32_t i = 0) const {
        if (uint8_t* p = at(f, i)) abi::wr_le64(p, v);
    }
    void fill(uint16_t f, uint8_t v) const {
        if (uint8_t* p = at(f)) __builtin_memset(p, v, l->elem[f] * field_count(f));
    }
    uint32_t r32(uint16_t f, uint32_t i = 0) const { return has(f) ? abi::rd_le32(cpu + off(f, i)) : 0; }
    uint64_t r64(uint16_t f, uint32_t i = 0) const { return has(f) ? abi::rd_le64(cpu + off(f, i)) : 0; }
    uint32_t field_count(uint16_t f) const { return l->schema->fields[f].count; }
};

} // namespace fb::apple_agx::fw
