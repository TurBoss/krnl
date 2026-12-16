// acpi: lists ACPI devices, runs methods and shows resources through the ACPI service
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "acpi/client/client.h"
#include "acpi/core/device.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace {

int copy_file(const char* path) {
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return fprintf(stderr, "acpi: cannot open %s\n", path), 1;
    char b[1024]; // libc fills larger buffers, an event has to show at once
    for (ssize_t n; (n = read(fd, b, sizeof(b))) > 0;) fwrite(b, 1, static_cast<size_t>(n), stdout), fflush(stdout);
    close(fd);
    return 0;
}

void print(acpi::Reader& r, const acpi::Reader::Item& i, int depth) {
    printf("%*s", 2 * depth, "");
    switch (i.type) {
    case abi::kAcpiInt:
        printf("0x%llx\n", static_cast<unsigned long long>(i.num));
        break;
    case abi::kAcpiString:
        printf("\"%.*s\"\n", static_cast<int>(i.len), reinterpret_cast<const char*>(i.data));
        break;
    case abi::kAcpiRef:
        printf("%.*s\n", static_cast<int>(i.len), reinterpret_cast<const char*>(i.data));
        break;
    case abi::kAcpiBuffer:
        printf("buffer %u:", i.len);
        for (uint32_t k = 0; k < i.len; ++k) printf(" %02x", i.data[k]);
        printf("\n");
        break;
    case abi::kAcpiPackage: {
        printf("package %u\n", i.len);
        acpi::Reader::Item e;
        for (uint32_t k = 0; k < i.len && r.next(e); ++k) print(r, e, depth + 1);
        break;
    }
    default:
        printf("-\n");
    }
}

// Numbers are integers, @0a1b.. a buffer, the rest strings.
void argument(acpi::Writer& w, const char* a) {
    char* end = nullptr;
    const unsigned long long v = strtoull(a, &end, 0);
    if (*a && !*end) return (void)w.num(v);
    if (*a != '@') return (void)w.data(abi::kAcpiString, a, strlen(a));
    usr::Vec<uint8_t> b;
    for (++a; a[0] && a[1]; a += 2) {
        const char x[3] = {a[0], a[1], 0};
        b.push(static_cast<uint8_t>(strtoul(x, nullptr, 16)));
    }
    w.data(abi::kAcpiBuffer, b.data(), b.size());
}

void resources(const acpi::Reader::Item& i) {
    static constexpr const char* kNames[] = {"irq", "dma", "io", "memory", "bus", "register", "gpio", "serial"};
    const bool ok = acpi::each_resource(i.data, i.len, [](const acpi::Resource& r) {
        using Kind = acpi::Resource::Kind;
        printf("%s", kNames[static_cast<size_t>(r.kind)]);
        if (r.kind == Kind::kIrq) printf(" %llu %s %s%s", static_cast<unsigned long long>(r.base), r.level ? "level" : "edge", r.low ? "low" : "high", r.shared ? " shared" : "");
        else if (r.kind == Kind::kDma) printf(" %llu", static_cast<unsigned long long>(r.base));
        else if (r.kind == Kind::kRegister) printf(" space=%u width=%u offset=%u access=%u 0x%llx", r.space, r.width, r.offset, r.access, static_cast<unsigned long long>(r.base));
        else if (r.kind <= Kind::kBus) printf(" 0x%llx +0x%llx%s", static_cast<unsigned long long>(r.base), static_cast<unsigned long long>(r.len), r.producer ? " window" : "");
        printf("\n");
    });
    if (!ok) printf("malformed resource template\n");
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const char* const what = argc > 1 ? argv[1] : "devices";
    if (!strcmp(what, "devices")) return copy_file("/acpi/devices");
    if (!strcmp(what, "namespace")) return copy_file("/acpi/namespace");
    if (!strcmp(what, "event")) return copy_file("/acpi/event");
    if (!strcmp(what, "tables")) return copy_file("/acpi/tables");
    const bool crs = !strcmp(what, "resources");
    if (argc < 3 || (!crs && strcmp(what, "eval"))) {
        fprintf(stderr, "usage: acpi [devices | namespace | tables | event | resources DEVICE | eval OBJECT [ARGUMENT..]]\n"
                        "arguments: 12 or 0x1f an integer, @00ff a buffer, else a string\n");
        return 2;
    }
    abi::IoRing ring;
    usr::ring_init(ring);
    usr::init_heap(&ring);
    acpi::Client client(ring);
    acpi::Writer args;
    for (int i = 3; i < argc; ++i) argument(args, argv[i]);
    const int32_t rc = crs ? client.eval(argv[2], "_CRS") : client.eval(argv[2], &args);
    if (rc < 0) {
        fprintf(stderr, "acpi: %s: %s\n", argv[2], rc == abi::kErrNoEnt ? "no such object" : rc == abi::kErrPerm ? "not permitted" :
                                                   rc == abi::kErrInval ? "wrong arguments" : "failed, see the console");
        return 1;
    }
    acpi::Reader r = client.reply();
    acpi::Reader::Item i;
    while (r.next(i)) crs && i.type == abi::kAcpiBuffer ? resources(i) : print(r, i, 0);
    return 0;
}
