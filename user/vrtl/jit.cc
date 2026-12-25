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
    switch (op) {
    case 0xE0: case 0xE1: case 0xE2: case 0xE3: return Flow::kBranch;
    case 0xE9: case 0xEB: return Flow::kJump;
    case 0xC2: case 0xC3: case 0xE8: return Flow::kLeave;
    case 0xFF: return which == 2 || which == 4 ? Flow::kLeave : which == 3 || which == 5 ? Flow::kStop : Flow::kPlain;
    case 0x07: case 0x17: case 0x1F: case 0x8E: case 0x9A: case 0x9B: case 0xC4: case 0xC5: case 0xCA: case 0xCB:
    case 0xCC: case 0xCD: case 0xCF: case 0xEA: case kOp0F | 0xA1: case kOp0F | 0xA9:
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

const uint8_t* Jit::code_map() {
    constexpr size_t kSlots = Vga::kWindow >> kCodeGranuleShift;
    if (_code_map.empty()) _code_map.assign(kSlots, 0);
    return _code_map.data();
}

void Jit::clear() {
    ++_code_gen;
    for (CacheEntry& e : _cache) e = CacheEntry{};
    for (Interpreter::Cached& c : _i._insns) c.region = nullptr;
    _regions.clear();
    _patched.clear();
    _code_pages.clear();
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
        if (!explore(r)) {
            if (_i._insns[k.va % Interpreter::kInsns].region == &r) _i._insns[k.va % Interpreter::kInsns].region = nullptr;
            _regions.erase(it);
            return nullptr;
        }
        keep_code(r);
        const bool ok = compile(r);
        ++(ok ? _counts.translated : _counts.failed);
        if (!ok) {
            if (_i._insns[k.va % Interpreter::kInsns].region == &r) _i._insns[k.va % Interpreter::kInsns].region = nullptr;
            _regions.erase(it);
            return nullptr;
        }
        _cache[cache_index(k)] = {k, &r, _code_gen};
        return &r;
    }
    if (_regions.size() >= kMaxRegions) clear();
    auto r = std::make_unique<Region>();
    r->rip = static_cast<uint32_t>(_i._g.rip), r->base = k.base, r->shape = k.shape;
    if (!explore(*r)) return nullptr;
    keep_code(*r);
    const bool ok = compile(*r);
    ++(ok ? _counts.translated : _counts.failed);
    if (!ok) return nullptr;
    Region* const ptr = r.get();
    _regions.emplace(k, std::move(r));
    _cache[cache_index(k)] = {k, ptr, _code_gen};
    return ptr;
}

// Follows the direct branches, the nearest code first.
bool Jit::explore(Region& r) {
    r.insns.clear();
    std::unordered_map<uint32_t, uint32_t> at{};
    std::vector<uint32_t> starts{r.rip};
    for (size_t i = 0; i < starts.size(); ++i) {
        for (uint32_t rip = starts[i]; r.insns.size() < kRegionInsns && !at.count(rip);) {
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
            else r.chunks.push_back({va, static_cast<uint32_t>(r.bytes.size()), n, nullptr});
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

void Jit::mark_code_range(uint64_t gpa, uint32_t bytes) {
    mark_code_page(gpa);
    if (!bytes || gpa >= Vga::kWindow) return;
    (void)code_map();
    // Any <=4-byte store starting at va overlaps [gpa, gpa+bytes) only if va in [gpa-3, gpa+bytes-1].
    const uint64_t first = (gpa >= 3u ? gpa - 3u : 0u) >> kCodeGranuleShift;
    const uint64_t last = std::min<uint64_t>(gpa + bytes - 1u, Vga::kWindow - 1u) >> kCodeGranuleShift;
    for (uint64_t s = first; s <= last; ++s) _code_map[static_cast<size_t>(s)] = 1;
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
    r.drop();
    invalidate_code();
    constexpr uint32_t kMost = 16;
    r.changed = std::min(r.changed + 1u, kMost);
    r.wait = (1u << r.changed) - 1u;
}

bool Jit::enter(Region& r) {
    if (!r.code || r.last > _i._g.cs.limit) return false;
    if (r.verified_gen != _code_gen) {
        for (Region::Chunk& c : r.chunks) {
            const Interpreter::Page* const p = _i.page(c.va, false);
            if (!p || !p->host) return _i._ok = true, false;
            c.host = p->host + c.va % kPage;
            if (memcmp(c.host, &r.bytes[c.at], c.bytes)) return changed(r), false;
            mark_code_range(p->gpa + c.va % kPage, c.bytes);
        }
        for (Region::Field& f : r.fields) {
            const Interpreter::Page* const p = _i.page(f.va, false);
            if (!p || !p->host) return _i._ok = true, false;
            f.host = p->host + f.va % kPage;
            mark_code_range(p->gpa + f.va % kPage, f.bytes);
            uint64_t v = 0;
            memcpy(&v, f.host, f.bytes);
            *f.value = extend(v, f.bytes);
        }
        r.verified_gen = _code_gen;
    }
    _i._state.region = &r;
    _i._state.budget = budget();
    _i._state.retry = 0;
    ++_counts.entered;
    return true;
}

bool Jit::overlaps(const Region& r, const uint8_t* host, uint32_t bytes) {
    auto in = [&](const auto& c) { return host < c.host + c.bytes && c.host < host + bytes; };
    return std::any_of(r.chunks.begin(), r.chunks.end(), in) || std::any_of(r.fields.begin(), r.fields.end(), in);
}

} // namespace vrtl
