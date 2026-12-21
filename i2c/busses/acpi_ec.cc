// SMBus controllers of the ACPI namespace: ACPI0001 and ACPI0005, behind the embedded controller
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "acpi/client/client.h"
#include "busses/busses.h"
#include "busses/ec_smbus.h"
#include "user/common/mem.h"

namespace i2c {

namespace {

struct AcpiBus {
    explicit AcpiBus(abi::IoRing& r) : ring(r), page(r) {}

    static bool read(void* ctx, uint32_t reg, uint8_t* out, uint32_t n) {
        AcpiBus& b = *static_cast<AcpiBus*>(ctx);
        if (b.page.read(b.fd, reg, true, n) != static_cast<int32_t>(n)) return false;
        __builtin_memcpy(out, b.page.data(), n);
        return true;
    }
    static bool write(void* ctx, const uint8_t* pairs, uint32_t bytes) {
        const AcpiBus& b = *static_cast<AcpiBus*>(ctx);
        abi::Sqe q = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(b.fd), reinterpret_cast<uintptr_t>(pairs), bytes, 0, 50);
        q.flags = abi::kSqeFlagWaitReply;
        return usr::call_service(b.ring, q) == static_cast<int32_t>(bytes);
    }
    static void sleep(void* ctx, uint32_t ms) { usr::sleep_ms(static_cast<AcpiBus*>(ctx)->ring, ms); }

    abi::IoRing& ring;
    usr::SharedPage page;
    int32_t fd = -1;
    EcSmbus bus;
};

bool known(const Vec<SmbusHost*>& hosts, uint8_t base) {
    for (const SmbusHost* h : hosts) if (h->ad.driver == abi::kI2cDriverAcpiEc && h->ad.io_base == base) return true;
    return false;
}

} // namespace

size_t probe_acpi_hosts(abi::IoRing& ring, Vec<SmbusHost*>& out) {
    const size_t before = out.size();
    acpi::Client acpi(ring);
    static constexpr const char* kIds[] = {"ACPI0001", "ACPI0005"};
    for (const char* const id : kIds) {
        acpi.each(id, [&](const char* path) {
            uint64_t ec = 0; // first register and query number
            if (!acpi.eval_int(path, "_EC", &ec) || known(out, static_cast<uint8_t>(ec >> 8))) return;
            void* const mem = usr::malloc(sizeof(AcpiBus));
            if (!mem) return;
            AcpiBus* const b = new (mem) AcpiBus(ring);
            b->fd = usr::p9_open(ring, "/dev/acpi/ec", abi::kOpenRead | abi::kOpenWrite);
            b->bus.base = static_cast<uint8_t>(ec >> 8), b->bus.ctx = b;
            b->bus.read = AcpiBus::read, b->bus.write = AcpiBus::write, b->bus.sleep_ms = AcpiBus::sleep;
            ec_smbus_init(b->bus, path, id[7] == '5');
            uint8_t busy = 0;
            if (b->fd >= 0 && AcpiBus::read(b, b->bus.base, &busy, 1) && out.push(&b->bus.host)) return;
            Line().s("[i2c] ").s(path).s(": no access to the embedded controller").log();
            if (b->fd >= 0) usr::close(ring, b->fd);
            b->~AcpiBus();
            usr::free(b);
        });
    }
    return out.size() - before;
}

} // namespace i2c
