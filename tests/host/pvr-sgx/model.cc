// Register model of a PowerVR SGX535 / SGX540, see model.h
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "model.h"
#include <csignal>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

namespace model {
namespace {

constexpr uint32_t kPage = 4096, kLine = 32;
Sgx* g_sgx = nullptr;
struct { bool active = false, write = false; uint32_t off = 0; } g_step;

uint64_t fnv(const void* p, size_t n, uint64_t h = 14695981039346656037ull) {
    const auto* b = static_cast<const uint8_t*>(p);
    for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}

void on_segv(int, siginfo_t* si, void* uc_) {
    auto* uc = static_cast<ucontext_t*>(uc_);
    const auto at = reinterpret_cast<uintptr_t>(si->si_addr);
    const auto base = g_sgx ? reinterpret_cast<uintptr_t>(g_sgx->view_) : 0;
    if (!base || at < base || at >= base + Sgx::kMap || g_step.active) {
        std::fprintf(stderr, "crash at address %#lx, pc %#llx\n", at, static_cast<unsigned long long>(uc->uc_mcontext.gregs[REG_RIP]));
        signal(SIGSEGV, SIG_DFL);
        return;
    }
    const auto off = static_cast<uint32_t>(at - base);
    if (off & 3) { std::fprintf(stderr, "register access at %#x is not a dword\n", off); _exit(3); }
    g_step = {true, (uc->uc_mcontext.gregs[REG_ERR] & 2) != 0, off};
    const uint32_t v = g_step.write ? g_sgx->peek(off) : g_sgx->load(off);
    std::memcpy(g_sgx->alias_ + off, &v, 4);
    mprotect(g_sgx->view_ + (off & ~(kPage - 1)), kPage, PROT_READ | PROT_WRITE);
    uc->uc_mcontext.gregs[REG_EFL] |= 0x100; // one instruction
}

void on_trap(int, siginfo_t*, void* uc_) {
    auto* uc = static_cast<ucontext_t*>(uc_);
    uc->uc_mcontext.gregs[REG_EFL] &= ~0x100ll;
    if (!g_step.active) return;
    g_step.active = false;
    mprotect(g_sgx->view_ + (g_step.off & ~(kPage - 1)), kPage, PROT_NONE);
    if (g_step.write) {
        uint32_t v;
        std::memcpy(&v, g_sgx->alias_ + g_step.off, 4);
        g_sgx->store(g_step.off, v);
    }
}

} // namespace

Sgx::Sgx(uint32_t gen, uint32_t revision)
    : gen_(gen), revision_(revision), regs_(kMap / 4), next_pa_(gen == 540 ? 0x30000000u : 0x01000000u) {
    const int fd = memfd_create("sgx", 0);
    if (fd < 0 || ftruncate(fd, kMap)) std::abort();
    view_ = static_cast<uint8_t*>(mmap(nullptr, kMap, PROT_NONE, MAP_SHARED, fd, 0));
    alias_ = static_cast<uint8_t*>(mmap(nullptr, kMap, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    close(fd);
    regs_[(gen == 540 ? 0x20 : 0x10) / 4] = gen == 540 ? 0x01140000 : 0x01130000;
    regs_[(gen == 540 ? 0x24 : 0x14) / 4] = revision;
    if (gen == 540) regs_[0x1c / 4] = 1, regs_[0x0720 / 4] = 0x10; // USE pipes disabled; a full parameter buffer is of all regions
    regs_[0xc00 / 4] = 0x0001ff00;       // no requestor translated
    g_sgx = this;
    struct sigaction sa {};
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sa.sa_sigaction = on_segv;
    sigaction(SIGSEGV, &sa, nullptr);
    sa.sa_sigaction = on_trap;
    sigaction(SIGTRAP, &sa, nullptr);
}

Sgx::~Sgx() {
    while (!allocs_.empty()) drop(allocs_.begin());
    munmap(view_, kMap);
    munmap(alias_, kMap);
    g_sgx = nullptr;
}

void Sgx::error(const char* fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    errors.emplace_back(b);
}

// --- DMA memory ---

Sgx::Alloc& Sgx::make(uint32_t pages, bool wc, uint32_t* pas) {
    const size_t bytes = size_t{pages} * kPage;
    auto map = [&] { return static_cast<uint8_t*>(mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0)); };
    Alloc a{map(), nullptr, nullptr, pages, 0, wc, false};
    // The JZ4780's write-combined mappings are cached for reads: writes go out at once, a line read before stays
    const bool one = wc && gen_ != 540;
    a.ram = one ? a.cpu : map();
    a.snap = one ? nullptr : map();
    for (uint32_t i = 0; i < pages; ++i) {
        pas[i] = next_pa_;
        pages_[next_pa_ / kPage] = a.ram + size_t{i} * kPage;
        next_pa_ += (i % 7 == 3) ? 3 * kPage : kPage; // not contiguous
    }
    return allocs_[reinterpret_cast<uintptr_t>(a.cpu)] = a;
}

void Sgx::drop(std::map<uintptr_t, Alloc>::iterator it) {
    const Alloc& a = it->second;
    const size_t bytes = size_t{a.pages} * kPage;
    for (auto p = pages_.begin(); p != pages_.end();)
        p = p->second >= a.ram && p->second < a.ram + bytes ? pages_.erase(p) : std::next(p);
    if (a.ram != a.cpu) munmap(a.ram, bytes);
    if (a.snap) munmap(a.snap, bytes);
    munmap(a.cpu, bytes);
    allocs_.erase(it);
}

bool Sgx::alloc_page(uint32_t& pa, uintptr_t& va) {
    Alloc& a = make(1, gen_ == 540, &pa);
    a.page = true;
    va = reinterpret_cast<uintptr_t>(a.cpu);
    return true;
}

void Sgx::free_page(uintptr_t va) {
    const auto it = allocs_.find(va);
    if (it == allocs_.end() || !it->second.page) return error("free of a page that is not allocated");
    drop(it);
}

bool Sgx::alloc_buf(uint32_t pages, uint32_t* pas, uintptr_t& va, uint32_t& handle, bool wc) {
    Alloc& a = make(pages, wc, pas);
    va = reinterpret_cast<uintptr_t>(a.cpu);
    handle = a.handle = next_handle_++;
    handles_[handle] = va;
    return true;
}

void Sgx::free_buf(uint32_t handle) {
    const auto h = handles_.find(handle);
    if (h == handles_.end()) return error("free of a buffer that is not allocated");
    drop(allocs_.find(h->second));
    handles_.erase(h);
}

uint32_t Sgx::add_contiguous(uint32_t pages, uintptr_t& va) {
    std::vector<uint32_t> pas(pages);
    const uint32_t first = next_pa_ = (next_pa_ + 0xfffff) & ~0xfffffu;
    Alloc& a = make(pages, true, pas.data());
    for (uint32_t i = 0; i < pages; ++i) pages_.erase(pas[i] / kPage);
    for (uint32_t i = 0; i < pages; ++i) pages_[first / kPage + i] = a.ram + size_t{i} * kPage;
    va = reinterpret_cast<uintptr_t>(a.cpu);
    return first;
}

void Sgx::cache_sync(const void* addr, size_t bytes) {
    const auto at = reinterpret_cast<uintptr_t>(addr);
    auto it = allocs_.upper_bound(at);
    if (it == allocs_.begin()) return error("cache maintenance outside of DMA memory");
    --it;
    Alloc& a = it->second;
    const size_t size = size_t{a.pages} * kPage, off = at - it->first;
    if (off >= size || bytes > size - off) return error("cache maintenance past its allocation");
    char line[80];
    std::snprintf(line, sizeof line, "C %zx+%zx of %x", off, bytes, a.pages);
    trace.emplace_back(line);
    if (!a.snap) return;
    for (size_t l = off & ~size_t{kLine - 1}; l < off + bytes; l += kLine) {
        if (a.wc) {
            for (size_t b = l; b < l + kLine; ++b) if (a.cpu[b] != a.snap[b]) a.ram[b] = a.cpu[b];
        } else if (std::memcmp(a.cpu + l, a.snap + l, kLine)) std::memcpy(a.ram + l, a.cpu + l, kLine);
        if (std::memcmp(a.cpu + l, a.ram + l, kLine)) std::memcpy(a.cpu + l, a.ram + l, kLine);
        if (std::memcmp(a.snap + l, a.ram + l, kLine)) std::memcpy(a.snap + l, a.ram + l, kLine);
    }
}

// What the CPU wrote through write-combined mappings reaches memory; its cached copies stay as they are
void Sgx::write_through(bool pages_only) {
    for (auto& [va, a] : allocs_) {
        if (!a.wc || !a.snap || (pages_only && !a.page)) continue;
        for (size_t l = 0; l < size_t{a.pages} * kPage; l += kPage) {
            if (!std::memcmp(a.cpu + l, a.snap + l, kPage)) continue;
            for (size_t b = l; b < l + kPage; ++b)
                if (a.cpu[b] != a.snap[b]) a.ram[b] = a.snap[b] = a.cpu[b];
        }
    }
}

// --- The BIF ---

uint8_t* Sgx::phys(uint32_t pa) const {
    const auto it = pages_.find(pa / kPage);
    return it == pages_.end() ? nullptr : it->second + pa % kPage;
}

uint8_t* Sgx::translate(uint32_t va, bool probe) {
    uint8_t* at = nullptr;
    if (gen_ != 540 || va < 0x10000000u) {
        const uint8_t* pd = phys(regs_[0xc84 / 4] & ~(kPage - 1));
        uint32_t pde = 0, pte = 0;
        if (pd) std::memcpy(&pde, pd + (va >> 22) * 4, 4);
        const uint8_t* pt = (pde & 1) ? phys(pde & ~(kPage - 1)) : nullptr;
        if (pt) std::memcpy(&pte, pt + ((va >> 12) & 1023) * 4, 4);
        at = (pte & 1) ? phys(pte & ~(kPage - 1)) : nullptr;
    }
    if (probe) return at ? at + va % kPage : nullptr;
    const auto [it, fresh] = tlb_.try_emplace(va / kPage, at);
    if (!fresh && it->second != at) error("the BIF still holds an old translation of %08x", va);
    if (!at) {
        error("fault at %08x", va);
        regs_[0xc04 / 4] = 1, regs_[0xc08 / 4] = va & ~(kPage - 1);
        return nullptr;
    }
    return at + va % kPage;
}

bool Sgx::gpu_read(uint32_t va, void* out, uint32_t bytes) {
    auto* o = static_cast<uint8_t*>(out);
    while (bytes) {
        const uint32_t n = std::min(bytes, kPage - va % kPage);
        const uint8_t* p = translate(va);
        if (!p) return false;
        std::memcpy(o, p, n);
        va += n, o += n, bytes -= n;
    }
    return true;
}

bool Sgx::gpu_write(uint32_t va, const void* in, uint32_t bytes) {
    const auto* i = static_cast<const uint8_t*>(in);
    while (bytes) {
        const uint32_t n = std::min(bytes, kPage - va % kPage);
        uint8_t* p = translate(va);
        if (!p) return false;
        std::memcpy(p, i, n);
        va += n, i += n, bytes -= n;
    }
    return true;
}

// Every mapped page and page table as the device sees them
void Sgx::snapshot(const char* what) {
    static const uint8_t zero[kPage] = {};
    char line[96];
    const uint8_t* pd = phys(regs_[0xc84 / 4] & ~(kPage - 1));
    if (!pd) return error("%s without a page directory", what);
    std::snprintf(line, sizeof line, "M %s pd %016llx", what, static_cast<unsigned long long>(fnv(pd, kPage)));
    trace.emplace_back(line);
    for (uint32_t d = 0; d < 1024; ++d) {
        uint32_t pde;
        std::memcpy(&pde, pd + d * 4, 4);
        const uint8_t* pt = (pde & 1) ? phys(pde & ~(kPage - 1)) : nullptr;
        if (!pt) continue;
        std::snprintf(line, sizeof line, "T %08x %016llx", d << 22, static_cast<unsigned long long>(fnv(pt, kPage)));
        trace.emplace_back(line);
        for (uint32_t t = 0; t < 1024; ++t) {
            uint32_t pte;
            std::memcpy(&pte, pt + t * 4, 4);
            const uint8_t* p = (pte & 1) ? phys(pte & ~(kPage - 1)) : nullptr;
            if (!p || !std::memcmp(p, zero, kPage)) continue;
            std::snprintf(line, sizeof line, "P %08x %016llx", d << 22 | t << 12, static_cast<unsigned long long>(fnv(p, kPage)));
            trace.emplace_back(line);
        }
    }
}

// --- PDS ---

std::vector<uint32_t> Sgx::fetch_dma(uint32_t addr, uint32_t ctl) {
    std::vector<uint32_t> v(((ctl >> 4 & 15) + 1) * ((ctl & 15) + 1));
    if (!(ctl & 0x80000000u)) error("DOUTD of %08x without its last-DMA bit: %08x", addr, ctl);
    if (!gpu_read(addr, v.data(), static_cast<uint32_t>(v.size() * 4))) v.assign(v.size(), 0);
    return v;
}

bool Sgx::run_pds(uint32_t va, uint32_t ndata, uint32_t index, PdsOut& out) {
    out = {};
    uint32_t data[64] = {};
    if (ndata > 64 || !gpu_read(va, data, ndata * 4)) { error("PDS program at %08x: %u data dwords", va, ndata); return false; }
    auto ds = [&](uint32_t bank, uint32_t i) { const uint32_t d = interleave(bank, i); return d < ndata ? data[d] : 0; };
    uint32_t ir0 = 0;
    for (uint32_t pc = 0; pc < 32; ++pc) {
        const uint32_t w = gpu_read32(va + (ndata + pc) * 4);
        if (w == 0xaf000000u) { out.halted = true; return true; }
        if (w == 0x67800070u) { ir0 = index * (ds(1, 0) & 0xffff); continue; } // mul ir0, ds1[0], index
        const uint32_t type = w >> 27 & 7, s1 = w >> 18 & 63, s2 = w >> 13 & 31, port = w & 31;
        if (w >> 30 || (type != 0 && type != 5)) { error("PDS instruction %08x at %08x", w, va + (ndata + pc) * 4); return false; }
        auto op = [&](uint32_t shift) {
            const uint32_t sel = w >> shift & 3;
            return sel < 2 ? ds(0, 2 * s1 + sel) : ds(1, 2 * s2 + sel - 2);
        };
        const uint32_t a = op(11), b = op(9), c = op(7);
        if (port == 5) out.kicked = true, out.doutu[0] = a, out.doutu[1] = b, out.doutu[2] = c;
        else if (port == 3) out.doutd.emplace_back(type == 5 ? a + ir0 : a, b);
        else if (port == 2) out.douti.push_back(a);
        else if (port == 4) out.doutt.push_back({a, b, c});
        else error("PDS port %u at %08x", port, va);
    }
    error("PDS program at %08x does not halt", va);
    return false;
}

// The USSE program a DOUTU names: its address, checked to be code that ends
uint32_t Sgx::use_address(uint32_t w, uint32_t dm) {
    const uint32_t base = regs_[(0xa0c + (w & 15) * 4) / 4], shift = gen_ == 540 ? 24 : 25;
    const uint32_t va = ((base & ((1u << shift) - 1)) << (gen_ == 540 ? 8 : 7)) + ((w >> 4 & 15) << 15) + ((w >> 8 & 0x7ff) << 4);
    if (base >> shift != dm) error("USE base %u is of data master %u, not %u", w & 15, base >> shift, dm);
    for (uint32_t i = 0; i < 512; ++i) {
        const uint32_t hi = gpu_read32(va + i * 8 + 4);
        if (hi & 1u << 18) return va;
        if (hi >> 27 == 0x1f && (hi >> 24 & 7) == 0 && !gpu_read32(va + i * 8)) break;
    }
    error("no end in the USSE program at %08x", va);
    return va;
}

// --- Kicks ---

void Sgx::check_kick(const char* what) {
    if (regs_[0x80 / 4]) error("%s while blocks are in reset", what);
    if (regs_[0xc00 / 4] & 0x1ff02) error("%s with BIF_CTRL %08x", what, regs_[0xc00 / 4]);
    if (gen_ != 540) return;
    if (regs_[0x1c / 4]) error("%s while the USE pipes are disabled", what);
    if (regs_[0] != 0x00055555u || regs_[1] != 0x00155555u) error("%s with gated clocks", what);
    if (revision_ == 0x10300 && regs_[0xd00 / 4] != 0x8100u) error("%s with MNE_CTRL %08x (BRN_34028)", what, regs_[0xd00 / 4]);
    if (!slc_clean_) error("%s without an SLC invalidate", what);
    if (isp_unclean_) error("%s after a render without the ISP reset of BRN_31938", what);
    if (held_free_) error("%s while the 3D side holds its pages (BRN_31076)", what);
    slc_clean_ = false;
}

void Sgx::check_dpm_list(uint32_t base, uint32_t span, uint32_t prev, const char* side) {
    const uint32_t head = span & 0xffff, tail = span >> 16, term = 0x3fff;
    uint32_t n = 0, last = term, at = head;
    for (; at != term; ++n) {
        const uint32_t e = gpu_read32(base + at * 4);
        if (e >> 16 != last) return error("DPM %s list: page %x has previous %x, not %x", side, at, e >> 16, last);
        if (n > term) return error("DPM %s list does not end", side);
        if (!translate((regs_[0xc90 / 4] ? regs_[0xc90 / 4] : regs_[0xcac / 4]) + at * kPage, true)) return error("DPM %s list: page %x is not mapped", side, at);
        last = at, at = e & 0xffff;
    }
    if (last != tail) error("DPM %s list ends at %x, not %x", side, last, tail);
    if (n > 1 && prev >> 16 != tail - 1) error("DPM %s list: previous of the tail %x", side, prev >> 16);
    if (side[0] == 'T') dpm_loads.push_back(n);
}

void Sgx::tile() {
    draws.clear();
    uint32_t va = regs_[0x238 / 4], mte = 0, isp_b = 0;
    DrawInfo cur;
    for (uint32_t guard = 0; guard < 4096; ++guard) {
        const uint32_t w = gpu_read32(va);
        if (w >> 28 == 4 || w >> 28 == 6) {
            PdsOut o;
            const uint32_t w1 = gpu_read32(va + 4);
            const uint32_t sd = gen_ == 540 ? 1u << 25 : 1u << 15;
            if (!(w1 & sd)) error("TA PDS state %08x is not sequential", w1);
            if (!run_pds((w & 0x0fffffffu) << 4, 12, 0, o)) return;
            va += 8;
            if (o.doutd.size() != 1 || !o.kicked) return error("state program with %zu DMAs", o.doutd.size());
            use_address(o.doutu[0], 0);
            if (w >> 28 == 6) continue;
            cur = {};
            cur.state = fetch_dma(o.doutd[0].first, o.doutd[0].second);
            auto& s = cur.state;
            const uint32_t m = s[0];
            uint32_t n = 1;
            auto next = [&] { return n < s.size() ? s[n++] : (error("state block %08x of %zu words", m, s.size()), 0u); };
            for (uint32_t bit = 0; bit < 15; ++bit) {
                if (!(m & 1u << bit)) continue;
                if (bit == 0) cur.isp_a = next();
                else if (bit == 1) isp_b = next();
                else if (bit == 6) cur.sec = next(), cur.dms = next(), cur.pri = next();
                else if (bit == 7) next(), next();
                else if (bit == 8) for (int k = 0; k < 6; ++k) next();
                else if (bit == 12) mte = next();
                else next();
            }
            cur.isp_b = isp_b, cur.mte = mte, cur.pretransformed = mte >> 16 & 1;
            continue;
        }
        if (w >> 30 == 3) return;
        if (w >> 28 != 8) return error("VDM word %08x at %08x", w, va);
        const uint32_t count = w & 0x3fffff, idx = gpu_read32(va + 4), prog = (gpu_read32(va + 12) & 0x0fffffffu) << 4;
        va += 20;
        const uint32_t exec = regs_[0xab8 / 4];
        PdsOut o;
        if (cur.sec) {
            if (!run_pds(exec + ((cur.sec & 0xffffff) << 4), cur.sec >> 24, 0, o)) return;
            if (gen_ == 540 && !o.kicked) error("secondary program %08x without a USE kick", cur.sec);
            if (o.kicked) use_address(o.doutu[0], 1);
            for (auto& d : o.doutd) fetch_dma(d.first, d.second);
        }
        if (cur.pri) {
            if (!run_pds(exec + ((cur.pri & 0xffffff) << 4), cur.pri >> 24, 0, o)) return;
            if (!o.kicked) error("primary program %08x without a USE kick", cur.pri);
            use_address(o.doutu[0], 1);
            for (auto& t : o.doutt) gpu_read32(t.addr);
        }
        DrawInfo d = cur;
        for (uint32_t i = 0; i < count; ++i) {
            uint16_t ix = 0;
            gpu_read(idx + i * 2, &ix, 2);
            if (!run_pds(prog, 12, ix, o)) return;
            if (o.doutd.size() != 1 || !o.kicked) return error("vertex program with %zu DMAs", o.doutd.size());
            if (!i) use_address(o.doutu[0], 0);
            const auto v = fetch_dma(o.doutd[0].first, o.doutd[0].second);
            if (!d.pretransformed || v.size() < 8) continue;
            Vertex x;
            std::memcpy(&x, v.data(), sizeof x);
            d.tris.push_back(x);
        }
        draws.push_back(std::move(d));
    }
    error("the VDM stream does not end");
}

void Sgx::render() {
    const uint32_t exec = regs_[0xab8 / 4], ev = regs_[0xa5c / 4], base3d = regs_[0xcac / 4];
    (void)exec;
    uint32_t evd[16];
    if (!gpu_read(ev, evd, sizeof evd)) return;
    // The pixel event program's DOUTD is the third pair of its first bank
    const auto pbe = fetch_dma(evd[interleave(0, 2)], evd[interleave(0, 3)]);
    if (pbe.size() != (gen_ == 540 ? 5u : 4u)) return error("%zu PBE words", pbe.size());
    const uint32_t stride = gen_ == 540 ? (pbe[4] & 0x3fff) * 2 + 2 : (pbe[0] >> 15 & 0x1fff) + 1;
    if (gen_ == 540 && (pbe[0] & 0x1ff00) != 64u << 8) error("PBE count of %08x", pbe[0]);
    if (gen_ == 540) {
        const uint32_t emit = gpu_read32(use_address(evd[interleave(0, 4)], 1) + 8), aa = regs_[0x42c / 4] & 1;
        if (emit != (0xa1200084u | aa << 22)) error("end-of-tile emit %08x", emit);
        const uint32_t part = regs_[0xa74 / 4] >> 22 & 7;
        if (regs_[0x404 / 4] != 3 && part != (aa ? 2u : 6u)) error("%u pixel partitions", part);
    }
    const uint32_t rec = base3d + ((regs_[0x4c4 / 4] & 0xffffff) << 4);
    uint32_t r[17];
    if (!gpu_read(rec, r, sizeof r)) return;
    PdsOut o;
    if (gen_ == 540 && !(r[0] >> 24)) error("background object with a secondary program that has no data: %08x", r[0]);
    if (gen_ == 540) { run_pds(regs_[0xab8 / 4] + ((r[0] & 0xffffff) << 4), r[0] >> 24, 0, o); if (!o.kicked) error("background secondary without a USE kick"); }
    if (!run_pds(regs_[0xab8 / 4] + ((r[2] & 0xffffff) << 4), r[2] >> 24, 0, o)) return;
    const uint32_t use = use_address(o.doutu[0], 1), lo = gpu_read32(use), hi = gpu_read32(use + 4);
    const bool limm = hi >> 27 == 0x1f && (hi >> 24 & 7) == 4;
    const uint32_t clear = (lo & 0x1fffff) | (hi >> 4 & 31) << 21 | (hi >> 12 & 63) << 26;
    if (limm) last_clear = clear;
    else if (o.doutt.size() != 1) return error("background object without a colour or a texture");
    const uint32_t axis = regs_[0x42c / 4] ? 2 : 1;
    const uint32_t x0 = (regs_[0x40c / 4] >> 16) / axis * 16, y0 = (regs_[0x40c / 4] & 0xffff) / axis * 16;
    uint32_t x1 = ((regs_[0x410 / 4] >> 16) / axis + 1) * 16, y1 = ((regs_[0x410 / 4] & 0xffff) / axis + 1) * 16;
    // The texture of a background object is sampled over the whole box, also where the clip drops the pixels
    float u0 = 0, v0 = 0, dudx = 0, dvdy = 0;
    uint32_t tw = 0, th = 0, tpitch = 0;
    if (!limm) {
        float t[6];
        std::memcpy(t, r + 3, sizeof t);
        const float vx0 = static_cast<float>(static_cast<int>(r[11] >> 16) - 0x4000) / 16, vy0 = static_cast<float>(static_cast<int>(r[11] & 0xffff) - 0x4000) / 16;
        const float vx1 = static_cast<float>(static_cast<int>(r[13] >> 16) - 0x4000) / 16, vy1 = static_cast<float>(static_cast<int>(r[15] & 0xffff) - 0x4000) / 16;
        dudx = (t[2] - t[0]) / (vx1 - vx0), dvdy = (t[5] - t[1]) / (vy1 - vy0);
        u0 = t[0] - vx0 * dudx, v0 = t[1] - vy0 * dvdy;
        tw = (o.doutt[0].fmt >> 12 & 0xfff) + 1, th = (o.doutt[0].fmt & 0xfff) + 1;
        const uint32_t align = gen_ == 540 ? 8 : 32;
        tpitch = (tw + align - 1) & ~(align - 1);
    }
    const uint32_t zctl = regs_[0x480 / 4], zpitch = ((zctl >> 8 & 0xff) + 1) * 16;
    if (zctl & 0x14) { // the depth buffer has to be there for the whole box
        const uint32_t z = regs_[0xcb0 / 4] + regs_[(zctl & 4 ? 0x484 : 0x48c) / 4];
        for (uint32_t y = y0; y < y1 * axis; y += 16)
            for (uint32_t x = 0; x < zpitch * 16 * 4; x += kPage)
                if (!translate(z + y * zpitch * 4 + x)) { y = ~0u - 16; break; }
    }
    const uint32_t cx0 = pbe[2] & 0xfff, cy0 = pbe[2] >> 12 & 0xfff, cx1 = pbe[3] & 0xfff, cy1 = pbe[3] >> 12 & 0xfff;
    std::vector<uint32_t> row(x1 - x0);
    const bool tiler = regs_[0x404 / 4] != 3 || resume_;
    for (uint32_t y = y0; y < y1; ++y) {
        for (uint32_t x = x0; x < x1; ++x) {
            uint32_t c = clear;
            const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
            if (!limm) {
                auto at = [](float f, uint32_t n) { const int i = static_cast<int>(f * static_cast<float>(n)); return static_cast<uint32_t>(i < 0 ? 0 : i >= static_cast<int>(n) ? static_cast<int>(n) - 1 : i); };
                c = gpu_read32(o.doutt[0].addr + (at(v0 + py * dvdy, th) * tpitch + at(u0 + px * dudx, tw)) * 4);
            }
            for (size_t k = 0; tiler && k < draws.size(); ++k)
                for (size_t t = 0; t + 2 < draws[k].tris.size(); t += 3) {
                    const Vertex* v = &draws[k].tris[t];
                    auto edge = [&](const Vertex& a, const Vertex& b) { return (b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x); };
                    const float e0 = edge(v[0], v[1]), e1 = edge(v[1], v[2]), e2 = edge(v[2], v[0]);
                    if (!((e0 >= 0 && e1 >= 0 && e2 >= 0) || (e0 <= 0 && e1 <= 0 && e2 <= 0))) continue;
                    if (draws[k].isp_b & 8) ++regs_[(0x498 + (draws[k].isp_b & 7) * 4) / 4];
                    auto ch = [](float f) { return static_cast<uint32_t>(f <= 0 ? 0 : f >= 1 ? 255 : f * 255 + 0.5f); };
                    c = ch(v->a) << 24 | ch(v->r) << 16 | ch(v->g) << 8 | ch(v->b);
                }
            row[x - x0] = c;
        }
        if (y < cy0 || y > cy1) continue;
        const uint32_t a = std::max(x0, cx0), b = std::min(x1, cx1 + 1);
        if (a < b && !gpu_write((pbe[1] & ~3u) + (y * stride + a) * 4, row.data() + (a - x0), (b - a) * 4)) return;
    }
}

// --- 2D block (SGX535) ---

void Sgx::twod(uint32_t word) {
    twod_.push_back(word);
    if (word != 0xf0000000u) return;
    struct Surf { uint32_t fmt = 0, stride = 0, at = 0; } dst, src;
    uint32_t sxy = 0;
    const uint32_t base = regs_[0xc88 / 4];
    for (size_t i = 0; i < twod_.size();) {
        const uint32_t w = twod_[i];
        if (w >> 28 == 0xa) dst = {w & 0x78000, w & 0x7fff, base + twod_[i + 1]}, i += 2;
        else if (w >> 28 == 0x9) src = {w & 0x78000, w & 0x7fff, base + twod_[i + 1]}, i += 2;
        else if (w >> 28 == 0x3) sxy = w, ++i;
        else if (w >> 28 == 0x8) {
            const uint32_t bpp = dst.fmt == 0x30000 ? 1 : dst.fmt == 0x50000 ? 2 : 4;
            const uint32_t fill = twod_[i + 1], dxy = twod_[i + 2], wh = twod_[i + 3], order = w >> 23 & 3;
            const uint32_t bw = wh >> 12 & 0xfff, bh = wh & 0xfff;
            i += 4;
            const bool right = order == 1 || order == 2, bottom = order == 1 || order == 3;
            for (uint32_t y = 0; y < bh; ++y)
                for (uint32_t x = 0; x < bw; ++x) {
                    const uint32_t ox = right ? -x : x, oy = bottom ? -y : y;
                    uint32_t px = fill;
                    if ((w & 0xff) == 0xcc) gpu_read(src.at + ((sxy & 0xfff) + oy) * src.stride + ((sxy >> 12 & 0xfff) + ox) * bpp, &px, bpp);
                    if (!gpu_write(dst.at + ((dxy & 0xfff) + oy) * dst.stride + ((dxy >> 12 & 0xfff) + ox) * bpp, &px, bpp)) { twod_.clear(); return; }
                }
        } else if (w == 0x70000000u || w == 0xf0000000u) ++i;
        else { error("2D word %08x", w); break; }
    }
    twod_.clear();
    event(1u << 27);
}

// The recovery's region table: every state request rewrites it, and the host has to give the second one the upper halves
// of the first
void Sgx::dpm_regions(uint32_t request) {
    const uint32_t table = regs_[0x62c / 4];
    if (table != 0x02700000u) return; // the scene's own page table, which the host leaves alone
    if (request == 4) {
        for (uint32_t i = 0; i < 4; ++i) {
            const uint32_t v = gpu_read32(table + i * 8 + 4), want = (region_request_ - 1) << 16 | (region_request_ + i);
            if (v != want) error("region %u is %08x, not %08x", i, v, want);
        }
        ++region_checks;
    } else {
        ++region_request_;
        for (uint32_t i = 0; i < 16; ++i) {
            const uint32_t v = region_request_ << 16 | (region_request_ + i);
            gpu_write(table + i * 8 + 4, &v, 4);
        }
    }
}

// --- Registers ---

uint32_t Sgx::peek(uint32_t off) const { return regs_[off / 4]; }

uint32_t Sgx::load(uint32_t off) {
    if (off >= mmio_size()) error("read past the register window at %x", off);
    if (gen_ != 540 && off == 0xe18) return 0x80; // the slave port's FIFO is free
    return regs_[off / 4];
}

void Sgx::store(uint32_t off, uint32_t v) {
    char line[32];
    std::snprintf(line, sizeof line, "W %04x %08x", off, v);
    trace.emplace_back(line);
    if (off >= mmio_size()) return error("write past the register window at %x", off);
    if (gen_ == 540) {
        // regmap-535-540.txt: the SGX535's that the SGX540 does not have
        static const uint16_t gone[] = {0x608, 0x60c, 0x610, 0x650, 0x654, 0x688, 0x690, 0xaac, 0xc38, 0xc3c, 0xc78, 0xc7c, 0xc88, 0xca0, 0xcb4};
        for (uint16_t g : gone) if (g == off) return error("write to %x, which the SGX540 does not have", off);
        if (off >= 0xe00) return error("write to %x, a 2D register", off);
    } else if (off >= 0x4000) return twod(v);
    const uint32_t old = regs_[off / 4];
    regs_[off / 4] = v;
    if (gen_ == 540) write_through(off != 0x200 && off != 0x428 && off != 0x684 && off != 0x680 && (off & ~0xfu) != 0x690);
    switch (off) {
    case 0x80:
        if (v & 0x20) isp_unclean_ = false;
        if (v & 4) dpm_ta_ = dpm_3d_ = held_free_ = false;
        if (v & 1) tlb_.clear();
        break;
    case 0x134: regs_[off / 4] = 0, regs_[0x12c / 4] &= ~v; break;
    case 0x140: regs_[off / 4] = 0, regs_[0x138 / 4] &= ~v; break;
    case 0x114: regs_[off / 4] = 0, regs_[0x118 / 4] &= ~v; break;
    case 0xad0: regs_[0x138 / 4] |= 2; break;
    case 0xad4: regs_[0x138 / 4] |= gen_ == 540 ? 4 : 0x44; break;
    case 0xae0: regs_[0x138 / 4] |= 1; break;
    case 0x804: if (v & 0x10000000) event(1u << 26); break;
    case 0xd20: regs_[0xd14 / 4] |= 1, slc_clean_ = true; break;
    case 0xd18: regs_[0xd14 / 4] &= ~v; break;
    case 0xc00:
        if (v & 0x10) regs_[0xc04 / 4] = regs_[0xc08 / 4] = 0;
        if (gen_ == 540 && (v & 0xc) == 0xc) error("BIF invalidate and flush in one write");
        bif_pulse_ |= v & 0xc;
        if (bif_pulse_ == 0xc) tlb_.clear(), bif_pulse_ = 0;
        break;
    case 0xc84: if (gen_ == 540 && !v) error("page directory at physical 0"); break;
    case 0x684:
        regs_[0x118 / 4] |= 1, dpm_ta_ = true;
        if (gen_ == 540) check_dpm_list(regs_[0x618 / 4], regs_[0x61c / 4], regs_[0x648 / 4], "TA");
        break;
    case 0x680:
        regs_[0x118 / 4] |= 2, dpm_3d_ = true;
        if (gen_ == 540) check_dpm_list(regs_[0x600 / 4], regs_[0x604 / 4], regs_[0x64c / 4], "3D");
        break;
    case 0x688: case 0x690: regs_[0x118 / 4] |= 4; break;
    case 0x6a8: event(0x400000); break;
    case 0x694:
        if (gen_ == 540 && (v == 1 || v == 4)) dpm_regions(v);
        event(v == 1 ? 0x10 : v == 2 ? 0x40 : v == 4 ? 0x20 : 0); break;
    case 0x698: event(v == 2 ? 0x200 : v == 4 ? 0x100 : 0); break;
    case 0x69c:
        if (v == 2 || v == 4) event(1u << 12);
        else if (v == 1 && resume_) {
            if (oom_next) --oom_next, event(2);
            else resume_ = false, event(1u << 13);
        }
        break;
    case 0x6a4:
        if (!held_free_) error("a forced free with nothing held: it does not answer");
        else if (regs_[0x12c / 4] & 1) error("a forced free before the render's own is acknowledged");
        if (held_free_) held_free_ = false, event(1);
        break;
    case 0x224: if (v & 0x80000000) event(0x800 | (regs_[0x24c / 4] == 2 ? 0x200000 : 0x100000)); break;
    case 0x494: for (uint32_t i = 0; i < 8; ++i) if (v & 1u << i) regs_[(0x498 + i * 4) / 4] = 0; break;
    case 0x200:
        check_kick("tiler kick");
        if (!dpm_ta_ || !dpm_3d_) error("tiler kick without a DPM free list");
        snapshot("ta");
        tile();
        tiled_ = true;
        if (gen_ == 540) dpm_ta_ = false; // its pages come back to the 3D side's list only
        if (oom_next) --oom_next, resume_ = true, event(2);
        else event(1u << 13);
        break;
    case 0x428:
        check_kick("render kick");
        if (regs_[0x404 / 4] != 3 && !tiled_) error("render without a tiled scene");
        snapshot("3d");
        render();
        ++frames_;
        if (hang_render) { hang_render = false; break; }
        event(1u << 18);
        if (regs_[0x63c / 4]) {
            event(1);
            held_free_ = gen_ == 540 && revision_ == 0x10300 && !resume_; // BRN_31076, not after a partial render
        }
        isp_unclean_ = gen_ == 540;
        break;
    case 0x20: case 0x24: case 0x10: case 0x14:
        if ((off & 0x30) == (gen_ == 540 ? 0x20u : 0x10u)) regs_[off / 4] = old;
        break;
    default: break;
    }
}

} // namespace model
