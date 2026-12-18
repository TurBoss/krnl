// SMBus host-controller discovery from /dev/pci with devmgr ownership handshake
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "busses/busses.h"

#include "common/ring_client.h"

namespace i2c {

Line& Line::s(const char* t) {
    while (t && *t && n + 1 < sizeof(b)) b[n++] = *t++;
    b[n] = '\0';
    return *this;
}

Line& Line::u(uint64_t v) {
    char tmp[24];
    int k = 0;
    do {
        tmp[k++] = static_cast<char>('0' + v % 10u);
        v /= 10u;
    } while (v && k < 23);
    while (k > 0 && n + 1 < sizeof(b)) b[n++] = tmp[--k];
    b[n] = '\0';
    return *this;
}

Line& Line::hex(uint64_t v, int digits) {
    static constexpr char kHex[] = "0123456789abcdef";
    for (int d = digits - 1; d >= 0 && n + 1 < sizeof(b); --d) b[n++] = kHex[(v >> (4 * d)) & 0xFu];
    b[n] = '\0';
    return *this;
}

Line& Line::bdf(const abi::PciDevInfo& p) {
    return hex(p.bus, 2).s(":").hex(p.slot, 2).s(".").hex(p.func, 1);
}

bool pci_cfg_read32(abi::IoRing& ring, uint32_t bdf, uint16_t off, uint32_t* out) {
    uint32_t v = 0;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&v), sizeof(v), 4, 0);
    q.aux[0] = bdf;
    q.aux[1] = off & 0xFFCu;
    if (usr::ring_call(ring, q) != 0) return false;
    *out = v;
    return true;
}

bool pci_cfg_write8(abi::IoRing& ring, uint32_t bdf, uint16_t off, uint8_t v) {
    const uint32_t shift = 8u * (off & 3u);
    abi::PciCfgWrite w{static_cast<uint32_t>(v) << shift, 0xFFu << shift};
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&w), sizeof(w), abi::kDevMapPciCfgWrite, 0);
    q.aux[0] = bdf;
    q.aux[1] = off & 0xFFCu;
    return usr::ring_call(ring, q) == 0;
}

bool pci_cfg_read8(abi::IoRing& ring, uint32_t bdf, uint16_t off, uint8_t* out) {
    uint32_t v = 0;
    if (!pci_cfg_read32(ring, bdf, off, &v)) return false;
    *out = static_cast<uint8_t>(v >> (8 * (off & 3u)));
    return true;
}

bool pci_cfg_read16(abi::IoRing& ring, uint32_t bdf, uint16_t off, uint16_t* out) {
    uint32_t v = 0;
    if (!pci_cfg_read32(ring, bdf, off, &v)) return false;
    *out = static_cast<uint16_t>(v >> (8 * (off & 2u)));
    return true;
}

namespace {

uint32_t hexval(const char* s, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; ++i) {
        const char c = s[i];
        const uint32_t d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                         : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : 0xFFu;
        if (d > 15) return ~0u;
        v = (v << 4) | d;
    }
    return v;
}

// /dev/pci is a kernel text node; grow the buffer until the listing fits.
bool read_pci_list(abi::IoRing& ring, Vec<char>& buf) {
    for (size_t cap = 4096; cap <= (1u << 20); cap *= 2) {
        if (!buf.resize(cap)) return false;
        const int32_t fd = usr::p9_open(ring, "/dev/pci", abi::kOpenRead);
        if (fd < 0) return false;
        const int32_t n = usr::p9_read(ring, fd, buf.data(), cap - 1);
        usr::close(ring, fd);
        if (n < 0) return false;
        if (static_cast<size_t>(n) < cap - 1) {
            buf.resize(static_cast<size_t>(n) + 1);
            buf[static_cast<size_t>(n)] = '\0';
            return true;
        }
    }
    return false;
}

// kErrPerm before devmgr has bound the controller to this task; it asks for a scan afterwards.
int32_t map_owned(abi::IoRing& ring, uint32_t bdf, abi::PciDevInfo* info) {
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(info), sizeof(*info), 3, 0);
    q.aux[0] = bdf;
    const int32_t r = usr::ring_call(ring, q);
    return r == 0 && !info->present ? static_cast<int32_t>(abi::kErrNoEnt) : r;
}

bool known(const Vec<SmbusHost*>& hosts, uint32_t bdf) {
    for (const SmbusHost* h : hosts) if (h->ad.pci_bdf == bdf) return true;
    return false;
}

} // namespace

size_t probe_pci_hosts(abi::IoRing& ring, Vec<SmbusHost*>& out) {
    Vec<char> list;
    if (!read_pci_list(ring, list)) return 0;
    size_t added = 0;
    const char* p = list.data();
    while (*p) {
        const char* ln = p;
        while (*p && *p != '\n') ++p;
        const size_t len = static_cast<size_t>(p - ln);
        if (*p == '\n') ++p;
        if (len < 17 || ln[2] != ':' || ln[5] != '.' || ln[12] != ':') continue;
        const uint32_t bus = hexval(ln, 2), slot = hexval(ln + 3, 2), func = hexval(ln + 6, 1);
        const uint32_t vendor = hexval(ln + 8, 4), device = hexval(ln + 13, 4);
        if ((bus | slot | func | vendor | device) == ~0u) continue;
        if (!smbus_supported(static_cast<uint16_t>(vendor), static_cast<uint16_t>(device))) continue;
        PciFn fn;
        fn.ring = &ring;
        fn.bdf = abi::pci_encode_bdf(static_cast<uint8_t>(bus), static_cast<uint8_t>(slot), static_cast<uint8_t>(func));
        if (known(out, fn.bdf)) continue;
        if (const int32_t r = map_owned(ring, fn.bdf, &fn.info); r < 0) {
            if (r != abi::kErrPerm) Line().s("[i2c] ").hex(bus, 2).s(":").hex(slot, 2).s(".").hex(func, 1).s(" cannot be used").log();
            continue;
        }
        added += i801_lookup(fn.info.vendor, fn.info.device) ? i801_probe(fn, out)
               : ali15x3_lookup(fn.info.vendor, fn.info.device) ? ali15x3_probe(fn, out)
               : piix4_probe(fn, out);
    }
    return added;
}

} // namespace i2c
