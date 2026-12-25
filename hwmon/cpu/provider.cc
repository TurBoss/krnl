// CPU temperature provider runtime: kernel register ops, CPUID model, logging and /dev/hwmon serving
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "cpu/provider.h"
#include "abi/hwreg.h"
#include "common/ring_client.h"
#include "usr/usr.h"

#include <cpuid.h>

namespace hwmon::cpu {

namespace {

struct Snapshot {
    char*  p = nullptr;
    size_t n = 0;
    size_t cap = 0;
};

void text_sink(void* ctx, const char* s, size_t len) {
    auto* t = static_cast<Snapshot*>(ctx);
    if (t->n + len + 1 > t->cap) {
        size_t cap = t->cap ? t->cap : 1024;
        while (t->n + len + 1 > cap) cap *= 2;
        char* np = static_cast<char*>(usr::malloc(cap));
        if (!np) return;
        for (size_t i = 0; i < t->n; ++i) np[i] = t->p[i];
        usr::free(t->p);
        t->p = np;
        t->cap = cap;
    }
    for (size_t i = 0; i < len; ++i) t->p[t->n + i] = s[i];
    t->n += len;
    t->p[t->n] = '\0';
}

} // namespace

void init(Runtime& rt) {
    usr::ring_init(rt.ring);
    usr::init_heap(&rt.ring);
    for (uint32_t t = 0; t < 100u && rt.cons_fd < 0; ++t) rt.cons_fd = usr::p9_open(rt.ring, "/dev/cons", abi::kOpenWrite);
}

void exit(Runtime& rt, uint32_t code) { usr::exit(rt.ring, code); }

Line& Line::s(const char* t) {
    while (*t && n + 1 < sizeof(b)) b[n++] = *t++;
    return *this;
}

Line& Line::c(char ch) {
    if (n + 1 < sizeof(b)) b[n++] = ch;
    return *this;
}

Line& Line::u(uint64_t v) {
    char tmp[24];
    size_t k = 0;
    do {
        tmp[k++] = static_cast<char>('0' + v % 10u);
        v /= 10u;
    } while (v);
    while (k) c(tmp[--k]);
    return *this;
}

Line& Line::i(int64_t v) {
    if (v < 0) {
        c('-');
        return u(static_cast<uint64_t>(-v));
    }
    return u(static_cast<uint64_t>(v));
}

Line& Line::hex(uint32_t v) {
    s("0x");
    bool lead = true;
    for (int sh = 28; sh >= 0; sh -= 4) {
        const uint32_t d = (v >> sh) & 0xFu;
        if (lead && d == 0 && sh) continue;
        lead = false;
        c(static_cast<char>(d < 10 ? '0' + d : 'a' + d - 10));
    }
    return *this;
}

Line& Line::temp(int32_t mc) {
    if (mc < 0) {
        c('-');
        mc = -mc;
    }
    u(static_cast<uint32_t>(mc) / 1000u);
    const uint32_t frac = static_cast<uint32_t>(mc) % 1000u / 100u;
    if (frac) c('.').u(frac);
    return c('C');
}

void log(Runtime& rt, Line& l) {
    l.c('\n');
    if (rt.cons_fd >= 0) usr::write(rt.ring, rt.cons_fd, l.b, l.n);
    l.n = 0;
}

int32_t rdmsr(Runtime& rt, uint32_t cpu, uint32_t msr, uint64_t* out) {
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(out), sizeof(*out), abi::kDevMapCpuReg, 300);
    q.aux[0] = cpu;
    q.aux[1] = msr;
    return usr::ring_call(rt.ring, q);
}

int32_t sideband(Runtime& rt, uint32_t space, uint32_t node, uint32_t addr, uint32_t* out) {
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(out), sizeof(*out), abi::kDevMapSideband, 301);
    q.aux[0] = node;
    q.aux[1] = addr;
    q.aux[2] = space;
    return usr::ring_call(rt.ring, q);
}

int32_t pci_cfg(Runtime& rt, uint8_t bus, uint8_t slot, uint8_t func, uint16_t off, uint32_t* out) {
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(out), sizeof(*out), 4, 302);
    q.aux[0] = (static_cast<uint32_t>(bus) << 8) | (static_cast<uint32_t>(slot & 0x1Fu) << 3) | (func & 0x7u);
    q.aux[1] = off;
    return usr::ring_call(rt.ring, q);
}

CpuModel identify() {
    CpuModel m;
    uint32_t a = 0, b = 0, c = 0, d = 0;
    __cpuid(0, a, b, c, d);
    const uint32_t max_leaf = a;
    if (b == 0x756E6547u && d == 0x49656E69u && c == 0x6C65746Eu) m.vendor = Vendor::kIntel;      // GenuineIntel
    else if (b == 0x68747541u && d == 0x69746E65u && c == 0x444D4163u) m.vendor = Vendor::kAmd;   // AuthenticAMD
    else if (b == 0x6F677948u && d == 0x6E65476Eu && c == 0x656E6975u) m.vendor = Vendor::kHygon; // HygonGenuine
    if (max_leaf >= 1) {
        __cpuid(1, a, b, c, d);
        const uint32_t base_fam = (a >> 8) & 0xFu;
        m.family = base_fam == 0xF ? base_fam + ((a >> 20) & 0xFFu) : base_fam;
        m.model = (a >> 4) & 0xFu;
        if (base_fam == 0x6 || base_fam == 0xF) m.model |= ((a >> 16) & 0xFu) << 4;
        m.stepping = a & 0xFu;
        m.hypervisor = (c >> 31) != 0;
    }
    if (max_leaf >= 6) {
        __cpuid(6, a, b, c, d);
        m.leaf6_eax = a;
    }
    __cpuid(0x80000000u, a, b, c, d);
    const uint32_t max_ext = a;
    if (max_ext >= 0x80000001u) {
        __cpuid(0x80000001u, a, b, c, d);
        m.ext1_ebx = b;
    }
    if (max_ext >= 0x80000004u) {
        size_t n = 0;
        for (uint32_t leaf = 0x80000002u; leaf <= 0x80000004u; ++leaf) {
            uint32_t r[4];
            __cpuid(leaf, r[0], r[1], r[2], r[3]);
            for (uint32_t w : r) {
                for (int k = 0; k < 4; ++k) {
                    const char ch = static_cast<char>((w >> (8 * k)) & 0xFFu);
                    if (ch && (n || ch != ' ')) m.brand[n++] = ch;
                }
            }
        }
        while (n && m.brand[n - 1] == ' ') --n;
        m.brand[n] = '\0';
    }
    return m;
}

char* read_text(Runtime& rt, const char* path, size_t* len) {
    // Kernel text files restart at offset 0 per plain read: grow until the read is short.
    for (size_t cap = 1024; cap <= (1u << 20); cap *= 2) {
        const int32_t fd = usr::p9_open(rt.ring, path, abi::kOpenRead);
        if (fd < 0) return nullptr;
        char* buf = static_cast<char*>(usr::malloc(cap + 1));
        const int32_t n = buf ? usr::p9_read(rt.ring, fd, buf, cap) : -1;
        usr::close(rt.ring, fd);
        if (n < 0) {
            usr::free(buf);
            return nullptr;
        }
        if (static_cast<size_t>(n) < cap) {
            buf[n] = '\0';
            *len = static_cast<size_t>(n);
            return buf;
        }
        usr::free(buf);
    }
    return nullptr;
}

int32_t param(Runtime& rt, const char* name, int32_t def) {
    size_t len = 0;
    char* text = read_text(rt, "/proc/cmdline", &len);
    if (!text) return def;
    int32_t v = def;
    for (size_t i = 0; i < len;) {
        while (i < len && (text[i] == ' ' || text[i] == '\n')) ++i;
        size_t k = 0;
        while (name[k] && i + k < len && text[i + k] == name[k]) ++k;
        const char* p = text + i + k;
        if (!name[k] && (*p == '\0' || *p == ' ' || *p == '\n')) {
            v = 1;
        } else if (!name[k] && *p == '=') {
            int32_t n = 0;
            for (++p; *p >= '0' && *p <= '9'; ++p) n = n * 10 + (*p - '0');
            v = n;
        }
        while (i < len && text[i] != ' ' && text[i] != '\n') ++i;
    }
    usr::free(text);
    return v;
}

void serve(Runtime& rt, const char* path, Registry& reg) {
    serve(rt, path, {[](void* r, Sink sink, void* out) { format(*static_cast<Registry*>(r), sink, out); }, &reg, false});
}

void serve(Runtime& rt, const char* path, const Text& text) {
    const int32_t ep = usr::ring_call(rt.ring, usr::with_mode(usr::make_sqe(abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(path),
                                                             static_cast<uint32_t>(usr::cstr_len(path)), 0, 310), 0644));
    if (ep < 0) {
        Line l;
        log(rt, l.s("[hwmon] cannot serve ").s(path).s(" (").i(ep).c(')'));
        exit(rt, 1);
    }
    usr::ShmVaMap shm{};
    Snapshot snap;
    abi::IpcMsg msg{};
    bool has_reply = false;
    uint32_t reply_id = 0, reply_status = 0, reply_len = 0;
    uintptr_t reply_addr = 0;
    for (;;) {
        const int32_t r = usr::ipc_reply_and_recv(rt.ring, static_cast<uint32_t>(ep), &msg, has_reply, reply_id,
                                                  reply_status, reply_addr, reply_len);
        has_reply = false;
        reply_addr = 0;
        reply_len = 0;
        if (r <= 0) continue;
        has_reply = true;
        reply_id = msg.req_id;
        reply_status = 0;
        if (msg.op != static_cast<uint32_t>(abi::OpCode::kRead)) {
            if (msg.op == static_cast<uint32_t>(abi::OpCode::kWrite)) reply_status = static_cast<uint32_t>(abi::kErrPerm);
            continue;
        }
        if (text.root_only && !abi::client_root(msg)) {
            reply_status = static_cast<uint32_t>(abi::kErrPerm);
            continue;
        }
        if (msg.file_offset == 0) {
            snap.n = 0;
            text.fill(text.ctx, text_sink, &snap);
        }
        const size_t avail = msg.file_offset < snap.n ? snap.n - static_cast<size_t>(msg.file_offset) : 0;
        const size_t n = avail < msg.len ? avail : msg.len;
        const char* src = snap.p ? snap.p + msg.file_offset : "";
        if (msg.shm_id) {
            char* base = (msg.shm_offset <= 4096u && msg.len <= 4096u - msg.shm_offset) ? shm.map(rt.ring, msg.shm_id) : nullptr;
            if (!base) {
                reply_status = static_cast<uint32_t>(abi::kErrInval);
                continue;
            }
            char* dst = base + msg.shm_offset;
            for (size_t i = 0; i < n; ++i) dst[i] = src[i];
            // A short slice is NUL-terminated: readers stop at NUL after a 0-byte SHM reply.
            if (n < msg.len) dst[n] = '\0';
        } else {
            reply_addr = reinterpret_cast<uintptr_t>(src);
            reply_len = static_cast<uint32_t>(n);
        }
        reply_status = static_cast<uint32_t>(n);
    }
}

} // namespace hwmon::cpu
