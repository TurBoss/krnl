// vrtl: finds the code to translate, and keeps it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "jit.h"

#include "interp.h"
#include "libc/string.h"
#include "machine.h"

#include <algorithm>

namespace vrtl {

Flow flow(const Insn& in) {
    const uint32_t op = in.op, which = in.reg & 7u;
    if ((op & 0xF0u) == 0x70 && !(op & kOp0F)) return Flow::kBranch;
    if ((op & 0x1F0u) == (kOp0F | 0x80u)) return Flow::kBranch;
    if (op == (kOp0F | 0x31) || (op >= 0xE4 && op <= 0xE7)) return Flow::kStop; // RDTSC & fixed-port I/O (PIT/PIC): avoid compile pauses during calibration
    switch (op) {
    case 0xE0: case 0xE1: case 0xE2: case 0xE3: return Flow::kBranch;
    case 0xE9: case 0xEB: return Flow::kJump;
    case 0xC2: case 0xC3: case 0xE8: return Flow::kLeave;
    case 0xFF: return which == 2 || which == 4 ? Flow::kLeave : which == 3 || which == 5 ? Flow::kStop : Flow::kPlain;
    case 0x07: case 0x17: case 0x1F: case 0x8E: case 0x9A: case 0x9B: case 0xC4: case 0xC5: case 0xCA: case 0xCB:
    case 0xCC: case 0xCD: case 0xCF: case 0xEA: case kOp0F | 0xA1: case kOp0F | 0xA9:
    case kOp0F | 0x00: case kOp0F | 0x01: case kOp0F | 0x06: case kOp0F | 0x08: case kOp0F | 0x09: case kOp0F | 0x0B:
    case kOp0F | 0x20: case kOp0F | 0x21: case kOp0F | 0x22: case kOp0F | 0x23: case kOp0F | 0x30: case kOp0F | 0x32:
    case kOp0F | 0xA2: case kOp0F | 0xAE:
    case kOp0F | 0xB2: case kOp0F | 0xB4: case kOp0F | 0xB5:
    case 0x9D: case 0xFA: case 0xFB: return Flow::kStop; // may change segments or end the interpreter's run
    default: return Flow::kPlain;
    }
}

uint32_t branch_target(const Insn& in, uint32_t rip) {
    const uint32_t to = rip + in.len + static_cast<uint32_t>(in.imm);
    return in.size == 2 ? to & 0xFFFFu : to;
}

size_t Jit::Hash::operator()(const Key& k) const {
    const uint64_t v = (uint64_t{k.va} << 32 | k.base) ^ (uint64_t{k.shape.mode} << 16 | uint64_t{k.shape.stack} << 8 | k.shape.flat);
    return static_cast<size_t>((v * 0x9E3779B97F4A7C15ull) >> 32);
}

Jit::Key Jit::key(uint32_t va) const { return {va, static_cast<uint32_t>(_i._g.cs.base), _i._shape}; }

int32_t Jit::budget() const { return _i._machine.vm().software() ? kSoftBudget : kBudget; }

const uint8_t* Jit::code_map(uint64_t ram_size) {
    const size_t slots = static_cast<size_t>((ram_size + (1u << kCodeGranuleShift) - 1u) >> kCodeGranuleShift);
    if (_code_map.size() < slots) _code_map.resize(slots, 0);
    return _code_map.data();
}

const uint8_t* Jit::page_map(uint64_t ram_size) {
    const size_t pages = static_cast<size_t>((ram_size + kPage - 1u) / kPage);
    if (_code_pages.size() < pages) _code_pages.resize(pages, 0);
    return _code_pages.data();
}

void Jit::clear_dispatch() {
    for (JitState::Dispatch& d : _dispatch) d = JitState::Dispatch{};
    _dispatch_ctxs.clear();
    _next_dispatch_id = 1;
}

uintptr_t Jit::dispatch_tag_for(uint32_t base, uint32_t limit, const JitShape& shape) {
    if constexpr (sizeof(uintptr_t) < 8) {
        if (_dispatch_ctxs.empty() || _dispatch_ctxs[0].base != base || _dispatch_ctxs[0].limit != limit || !(_dispatch_ctxs[0].shape == shape)) {
            clear_dispatch();
            _dispatch_ctxs.push_back({base, limit, 0, shape});
        }
        return 0;
    } else {
        for (const DispatchCtx& c : _dispatch_ctxs)
            if (c.base == base && c.limit == limit && c.shape == shape) return static_cast<uintptr_t>(c.id) << 32;
        if (_next_dispatch_id == 0xFFFFFFFEu) clear_dispatch();
        const uint32_t id = _next_dispatch_id++;
        _dispatch_ctxs.push_back({base, limit, id, shape});
        return static_cast<uintptr_t>(id) << 32;
    }
}

void Jit::register_dispatch(const Region& r, uint32_t cs_limit) {
    const uintptr_t tag = dispatch_tag_for(r.base, cs_limit, r.shape);
    _i._state.dispatch_tag = tag;
    JitState::Dispatch& d = _dispatch[dispatch_index(r.rip)];
    d.tag = tag | r.rip;
    d.code = r.code;
}

void Jit::clear() {
    ++_code_gen;
    for (CacheEntry& e : _cache) e = CacheEntry{};
    clear_dispatch();
    for (Interpreter::Cached& c : _i._insns) c.region = nullptr;
    _regions.clear();
    _patched.clear();
    _code_vas.clear();
    _page_bits.clear();
    _page_regions.clear();
    if (!_code_pages.empty()) memset(_code_pages.data(), 0, _code_pages.size());
    if (!_code_map.empty()) memset(_code_map.data(), 0, _code_map.size());
    _i._state.flush();
}

Region* Jit::find(uint32_t va) {
    const Key k = key(va);
    CacheEntry& e = _cache[cache_index(k)];
    if (e.gen == _code_gen && e.region && e.key == k) return e.region;
    const auto it = _regions.find(k);
    Region* const r = it != _regions.end() && it->second->code ? it->second.get() : nullptr;
    if (r) e = {k, r, _code_gen};
    return r;
}

Region* Jit::translate(uint32_t va) {
    const Key k = key(va);
    if (const auto it = _regions.find(k); it != _regions.end()) {
        Region& r = *it->second;
        if (r.code) {
            _cache[cache_index(k)] = {k, &r, _code_gen};
            return &r;
        }
        if (r.wait) return --r.wait, nullptr;
        if (!explore(r, kTier1Insns)) {
            if (_i._insns[k.va % Interpreter::kInsns].region == &r) _i._insns[k.va % Interpreter::kInsns].region = nullptr;
            _regions.erase(it);
            return nullptr;
        }
        keep_code(r);
        const uint32_t level = _i._machine.vm().software() ? 0u : 2u;
        const bool ok = compile(r, level);
        ++(ok ? _counts.translated : _counts.failed);
        if (!ok) {
            if (_i._insns[k.va % Interpreter::kInsns].region == &r) _i._insns[k.va % Interpreter::kInsns].region = nullptr;
            _regions.erase(it);
            return nullptr;
        }
        r.tier = level == 2u ? 2 : 1, r.entries = 0, r.executed = 0;
        ++_translate_gen;
        _cache[cache_index(k)] = {k, &r, _code_gen};
        return &r;
    }
    if (_regions.size() >= kMaxRegions) clear();
    auto r = std::make_unique<Region>();
    r->rip = static_cast<uint32_t>(_i._g.rip), r->base = k.base, r->shape = k.shape;
    const uint32_t level = _i._machine.vm().software() ? 0u : 2u;
    if (!explore(*r, level == 2u ? kRegionInsns : kTier1Insns)) return nullptr;
    keep_code(*r);
    const bool ok = compile(*r, level);
    ++(ok ? _counts.translated : _counts.failed);
    if (!ok) return nullptr;
    r->tier = level == 2u ? 2 : 1, r->entries = 0, r->executed = 0;
    ++_translate_gen;
    Region* const ptr = r.get();
    _regions.emplace(k, std::move(r));
    _cache[cache_index(k)] = {k, ptr, _code_gen};
    return ptr;
}

// Follows the direct branches, the nearest code first.
bool Jit::explore(Region& r, uint32_t max_insns) {
    r.insns.clear();
    std::unordered_map<uint32_t, uint32_t> at{};
    std::vector<uint32_t> starts{r.rip};
    for (size_t i = 0; i < starts.size(); ++i) {
        for (uint32_t rip = starts[i]; r.insns.size() < max_insns && !at.count(rip);) {
            JitInsn n{rip, _patched.count(r.base + rip) != 0};
            uint8_t joined[kMaxInsn];
            const uint8_t* code = nullptr;
            const size_t bytes = _i.code(r.base + rip, code, joined);
            if (!bytes || !decode(code, bytes, r.shape.mode, n.in) || uint64_t{rip} + n.in.len - 1u > _i._g.cs.limit) break;
            const Flow f = flow(n.in);
            const bool direct = f == Flow::kBranch || f == Flow::kJump || n.in.op == 0xE8;
            const uint32_t end = r.base + rip + n.in.len; // a patched field is read at once
            if (n.patched && (end - n.in.imm_bytes - n.in.disp_bytes) / kPage != (end - 1u) / kPage) break;
            if (f == Flow::kStop || (direct && (n.patched || branch_target(n.in, rip) > _i._g.cs.limit)) || (n.patched && n.in.op == 0xC2)) break;
            at[rip] = static_cast<uint32_t>(r.insns.size());
            r.insns.push_back(n);
            const uint32_t next = rip + n.in.len;
            if (f == Flow::kBranch || f == Flow::kJump) starts.push_back(branch_target(n.in, rip));
            if (f == Flow::kBranch) starts.push_back(next);
            if (f != Flow::kPlain) break;
            rip = next;
        }
    }
    if (r.insns.empty()) return false;

    std::vector<uint8_t> leads(r.insns.size());
    for (const uint32_t rip : starts)
        if (const auto it = at.find(rip); it != at.end()) leads[it->second] = 1;
    r.blocks.clear();
    for (uint32_t i = 0; i < r.insns.size(); ++i) {
        const JitInsn* const before = i ? &r.insns[i - 1u] : nullptr;
        if (leads[i] || flow(before->in) != Flow::kPlain || before->rip + before->in.len != r.insns[i].rip) r.blocks.push_back({.first = i});
        ++r.blocks.back().count;
    }
    connect(r, at);
    return true;
}

void Jit::connect(Region& r, const std::unordered_map<uint32_t, uint32_t>& at) {
    auto edge = [&](const JitBlock& from, uint32_t rip) {
        const auto it = at.find(rip);
        if (it == at.end()) return -1;
        const auto to = std::upper_bound(r.blocks.begin(), r.blocks.end(), it->second, [](uint32_t i, const JitBlock& b) { return i < b.first; }) - 1;
        ++to->edges;
        const uint32_t source = r.insns[from.first + from.count - 1u].rip;
        if (rip <= source) // each loop has such an edge
            to->loop = std::max(to->loop, static_cast<uint32_t>(std::count_if(r.insns.begin(), r.insns.end(), [&](const JitInsn& n) { return n.rip >= rip && n.rip <= source; })));
        return static_cast<int32_t>(to - r.blocks.begin());
    };
    r.blocks[0].edges = 1;
    for (JitBlock& b : r.blocks) {
        const JitInsn& n = r.insns[b.first + b.count - 1u];
        const Flow f = flow(n.in);
        b.next_rip = n.rip + n.in.len;
        if (f == Flow::kBranch || f == Flow::kJump) b.taken_rip = branch_target(n.in, n.rip), b.taken = edge(b, b.taken_rip);
        if (f == Flow::kBranch || f == Flow::kPlain) b.next = edge(b, b.next_rip);
    }
}

// What enter() compares, and the fields it reads again
void Jit::keep_code(Region& r) {
    std::vector<JitInsn*> order{};
    for (JitInsn& n : r.insns) order.push_back(&n);
    std::sort(order.begin(), order.end(), [](const JitInsn* a, const JitInsn* b) { return a->rip < b->rip; });
    r.chunks.clear(), r.bytes.clear(), r.fields.clear();
    r.last = 0;
    auto add = [&](uint32_t va, uint32_t bytes) {
        while (bytes) {
            const uint32_t n = std::min(bytes, kPage - va % kPage);
            Region::Chunk* const c = r.chunks.empty() ? nullptr : &r.chunks.back();
            if (c && c->va + c->bytes == va && va % kPage) c->bytes += n;
            else r.chunks.push_back({va, static_cast<uint32_t>(r.bytes.size()), n, 0, nullptr});
            for (uint32_t i = 0; i < n; ++i) r.bytes.push_back(0);
            va += n, bytes -= n;
        }
    };
    for (JitInsn* const n : order) {
        const uint32_t va = r.base + n->rip, kept = n->patched ? n->in.len - n->in.disp_bytes - n->in.imm_bytes : n->in.len;
        r.last = std::max(r.last, n->rip + n->in.len - 1u);
        add(va, kept);
        if (!n->patched) continue;
        if (n->in.disp_bytes) r.fields.push_back({va + kept, n->in.disp_bytes, &n->in.disp, nullptr});
        if (n->in.imm_bytes) r.fields.push_back({va + kept + n->in.disp_bytes, n->in.imm_bytes, &n->in.imm, nullptr});
    }
    for (const Region::Chunk& c : r.chunks)
        if (const auto* p = _i.page(c.va, false); p && p->host) memcpy(&r.bytes[c.at], p->host + c.va % kPage, c.bytes);
    _i._ok = true;
}

void Jit::mark_code_page(uint64_t gpa) {
    const uint64_t page = gpa / kPage;
    if (code_page(gpa)) return;
    if (page >= _code_pages.size()) _code_pages.resize(static_cast<size_t>(page + 1u));
    _code_pages[static_cast<size_t>(page)] = 1;
    _i._state.flush();
}

bool Jit::has_code_bytes(uint64_t gpa, uint32_t bytes) const {
    if (!bytes) return false;
    if (!code_page(gpa) && !code_page(gpa + bytes - 1u)) return false;
    for (uint32_t done = 0; done < bytes;) {
        const uint64_t cur = gpa + done;
        const uint32_t pg = static_cast<uint32_t>(cur >> JitState::kPageShift);
        const uint32_t off = static_cast<uint32_t>(cur & (kPage - 1u));
        const uint32_t chunk = std::min<uint32_t>(bytes - done, kPage - off);
        if (const auto it = _page_bits.find(pg); it != _page_bits.end()) {
            const auto& bits = it->second;
            for (uint32_t i = 0; i < chunk; ++i) {
                const uint32_t b = off + i;
                if (bits[b >> 3] & (1u << (b & 7u))) return true;
            }
        }
        done += chunk;
    }
    return false;
}

void Jit::invalidate_page(uint64_t gpa) {
    ++_counts.invalidations;
    const uint32_t pg = static_cast<uint32_t>(gpa >> JitState::kPageShift);
    if (pg < _code_pages.size()) _code_pages[pg] = 0;
    if (!_code_map.empty()) {
        const size_t first = static_cast<size_t>(pg) << (JitState::kPageShift - kCodeGranuleShift);
        const size_t count = 1u << (JitState::kPageShift - kCodeGranuleShift);
        if (first < _code_map.size()) memset(&_code_map[first], 0, std::min(count, _code_map.size() - first));
    }
    _page_bits.erase(pg);
    for (auto vit = _code_vas.begin(); vit != _code_vas.end();)
        vit->second == pg ? vit = _code_vas.erase(vit) : ++vit;
    const auto it = _page_regions.find(pg);
    if (it == _page_regions.end()) return;
    for (Region* const r : it->second) {
        r->verified_gen = 0;
        const Key k{r->base + r->rip, r->base, r->shape};
        CacheEntry& e = _cache[cache_index(k)];
        if (e.region == r) e.gen = 0, e.region = nullptr;
        JitState::Dispatch& d = _dispatch[dispatch_index(r->rip)];
        if (d.code == r->code) d = JitState::Dispatch{};
    }
    _page_regions.erase(it);
}

void Jit::mark_code_range(Region& r, uint64_t gpa, uint32_t bytes) {
    if (!bytes) return;
    mark_code_page(gpa >= 3u ? gpa - 3u : 0u);
    mark_code_page(gpa + bytes - 1u);
    if (!_code_map.empty()) {
        const uint64_t first = (gpa >= 3u ? gpa - 3u : 0u) >> kCodeGranuleShift;
        const uint64_t last = (gpa + bytes - 1u) >> kCodeGranuleShift;
        if (first < _code_map.size()) {
            const uint64_t end = std::min<uint64_t>(last, _code_map.size() - 1u);
            for (uint64_t s = first; s <= end; ++s) _code_map[static_cast<size_t>(s)] = 1;
        }
    }
    for (uint32_t done = 0; done < bytes;) {
        const uint64_t cur = gpa + done;
        const uint32_t pg = static_cast<uint32_t>(cur >> JitState::kPageShift);
        const uint32_t off = static_cast<uint32_t>(cur & (kPage - 1u));
        const uint32_t chunk = std::min<uint32_t>(bytes - done, kPage - off);
        auto& bits = _page_bits[pg];
        for (uint32_t i = 0; i < chunk; ++i) {
            const uint32_t b = off + i;
            bits[b >> 3] = static_cast<uint8_t>(bits[b >> 3] | (1u << (b & 7u)));
        }
        auto& list = _page_regions[pg];
        if (std::find(list.begin(), list.end(), &r) == list.end()) list.push_back(&r);
        done += chunk;
    }
}

void Jit::rebuild_page_bits(uint32_t pg) {
    const auto it = _page_regions.find(pg);
    if (it == _page_regions.end()) return;
    auto& bits = _page_bits[pg];
    bits.fill(0);
    auto set_bits = [&](uint64_t gpa, uint32_t bytes) {
        if ((gpa >> JitState::kPageShift) != pg) return;
        const uint32_t off = static_cast<uint32_t>(gpa & (kPage - 1u));
        const uint32_t end = std::min<uint32_t>(kPage, off + bytes);
        for (uint32_t b = off; b < end; ++b) bits[b >> 3] = static_cast<uint8_t>(bits[b >> 3] | (1u << (b & 7u)));
    };
    for (const Region* const r : it->second) {
        if (!r->code || !r->verified_gen) continue;
        for (const Region::Chunk& c : r->chunks)
            if (c.host) set_bits(c.gpa, c.bytes);
    }
}

// Finds what the program patches, and gives up the translation.
void Jit::changed(Region& r) {
    for (const JitInsn& n : r.insns) {
        uint8_t joined[kMaxInsn];
        const uint8_t* code = nullptr;
        Insn now{};
        const size_t bytes = _i.code(r.base + n.rip, code, joined);
        if (bytes && decode(code, bytes, r.shape.mode, now) && now.same_form(n.in) && (now.imm != n.in.imm || now.disp != n.in.disp)) patched(r.base + n.rip);
    }
    const Key k{r.base + r.rip, r.base, r.shape};
    CacheEntry& e = _cache[cache_index(k)];
    if (e.region == &r) e.gen = 0, e.region = nullptr;
    JitState::Dispatch& d = _dispatch[dispatch_index(r.rip)];
    if (d.code == r.code) d = JitState::Dispatch{};
    std::vector<uint32_t> pages;
    for (const Region::Chunk& c : r.chunks)
        if (c.host) {
            const uint32_t pg = static_cast<uint32_t>(c.gpa >> JitState::kPageShift);
            if (std::find(pages.begin(), pages.end(), pg) == pages.end()) pages.push_back(pg);
        }
    r.drop();
    for (const uint32_t pg : pages) rebuild_page_bits(pg);
    constexpr uint32_t kMost = 16;
    r.changed = std::min(r.changed + 1u, kMost);
    r.wait = (1u << r.changed) - 1u;
}

bool Jit::enter(Region& r) {
    if (!r.code || r.last > _i._g.cs.limit) return false;
    if (r.tier == 1 && r.executed >= kTier2Insns) {
        r.tier = 2;
        if (explore(r, kRegionInsns)) {
            keep_code(r);
            if (compile(r, 2)) {
                ++_counts.translated;
                r.verified_gen = 0;
                if (r.last > _i._g.cs.limit) return false;
            } else {
                r.drop();
                return false;
            }
        }
    }
    if (r.verified_gen != _code_gen) {
        for (Region::Chunk& c : r.chunks) {
            const Interpreter::Page* const p = _i.page(c.va, false);
            if (!p || !p->host) return _i._ok = true, false;
            c.host = p->host + c.va % kPage;
            c.gpa = p->gpa + c.va % kPage;
            if (memcmp(c.host, &r.bytes[c.at], c.bytes)) return changed(r), false;
            _code_vas[c.va >> JitState::kPageShift] = c.gpa >> JitState::kPageShift;
            mark_code_range(r, c.gpa, c.bytes);
        }
        for (Region::Field& f : r.fields) {
            if (direct_field(r.shape, f.va)) continue; // loaded directly from guest RAM in JIT
            const Interpreter::Page* const p = _i.page(f.va, false);
            if (!p || !p->host) return _i._ok = true, false;
            f.host = p->host + f.va % kPage;
            mark_code_range(r, p->gpa + f.va % kPage, f.bytes);
            uint64_t v = 0;
            memcpy(&v, f.host, f.bytes);
            *f.value = extend(v, f.bytes);
        }
        r.verified_gen = _code_gen;
    }
    _i._state.region = &r;
    _i._state.budget = budget();
    _i._state.retry = 0;
    const Key k = {r.base + r.rip, r.base, r.shape};
    _cache[cache_index(k)] = {k, &r, _code_gen};
    register_dispatch(r, _i._g.cs.limit);
    ++_counts.entered;
    return true;
}

bool Jit::overlaps(const Region& r, const uint8_t* host, uint32_t bytes) {
    auto in = [&](const auto& c) { return c.host && host < c.host + c.bytes && c.host < host + bytes; };
    return std::any_of(r.chunks.begin(), r.chunks.end(), in) || std::any_of(r.fields.begin(), r.fields.end(), in);
}

} // namespace vrtl
