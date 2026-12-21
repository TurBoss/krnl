// IA-64 UEFI PE32+ boot handoff (discovers ACPI RSDP & RAM top, calls ExitBootServices).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <stdint.h>
#include <stddef.h>

namespace {

constexpr uint64_t kEfiSystemTableSig = 0x5453595320494249ULL; // "IBI SYST"

struct EfiGuid {
    uint32_t data1;
    uint16_t data2;
    uint16_t data3;
    uint8_t data4[8];
};

constexpr EfiGuid kAcpi20Guid = {
    0x8868e871u, 0xe4f1u, 0x11d3u,
    {0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81}
};
constexpr EfiGuid kAcpi10Guid = {
    0xeb9d2d30u, 0x2d88u, 0x11d3u,
    {0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}
};

struct EfiTableHeader {
    uint64_t signature;
    uint32_t revision;
    uint32_t header_size;
    uint32_t crc32;
    uint32_t reserved;
};

struct EfiConfigTable {
    EfiGuid vendor_guid;
    void* vendor_table;
};

struct EfiMemoryDescriptor {
    uint32_t type;
    uint32_t pad;
    uint64_t physical_start;
    uint64_t virtual_start;
    uint64_t number_of_pages;
    uint64_t attribute;
};

using EfiStatus = uint64_t;
using EfiHandle = void*;
using GetMemoryMapFn = EfiStatus (*)(uint64_t*, EfiMemoryDescriptor*, uint64_t*, uint64_t*, uint32_t*);
using ExitBootServicesFn = EfiStatus (*)(EfiHandle, uint64_t);

struct EfiBootServices {
    EfiTableHeader hdr;
    void* pad0[4];                 // +24..+48: RaiseTPL..FreePages
    GetMemoryMapFn get_memory_map; // +56
    void* pad1[21];                // +64..+224: AllocatePool..UnloadImage
    ExitBootServicesFn exit_boot_services; // +232
};

struct EfiSystemTable {
    EfiTableHeader hdr;
    void* firmware_vendor;
    uint32_t firmware_revision;
    uint32_t pad;
    EfiHandle con_in_handle;
    void* con_in;
    EfiHandle con_out_handle;
    void* con_out;
    EfiHandle std_err_handle;
    void* std_err;
    void* runtime_services;
    EfiBootServices* boot_services;
    uint64_t number_of_table_entries;
    EfiConfigTable* configuration_table;
};

static bool guid_eq(const EfiGuid& a, const EfiGuid& b) {
    if (a.data1 != b.data1 || a.data2 != b.data2 || a.data3 != b.data3) return false;
    for (int i = 0; i < 8; ++i) {
        if (a.data4[i] != b.data4[i]) return false;
    }
    return true;
}

} // namespace

struct Ia64EfiHandoff {
    uint64_t rsdp_phys;
    uint64_t mem_top;
};

// Called from _efi_entry while UEFI Boot Services are still active.
// Returns {rsdp_phys, mem_top} in r8, r9 per IA-64 C ABI.
extern "C" Ia64EfiHandoff ia64_efi_handoff(uint64_t image_handle, uint64_t system_table_addr) {
    Ia64EfiHandoff out{0, 0};
    auto* st = reinterpret_cast<EfiSystemTable*>(static_cast<uintptr_t>(system_table_addr));
    if (!st || st->hdr.signature != kEfiSystemTableSig) return out;

    // 1. Locate ACPI 2.0 (preferred) or ACPI 1.0 RSDP from EFI Configuration Tables.
    if (st->configuration_table && st->number_of_table_entries < 4096) {
        uint64_t acpi1 = 0;
        for (uint64_t i = 0; i < st->number_of_table_entries; ++i) {
            const auto& ent = st->configuration_table[i];
            if (guid_eq(ent.vendor_guid, kAcpi20Guid)) {
                out.rsdp_phys = reinterpret_cast<uintptr_t>(ent.vendor_table);
                break;
            }
            if (guid_eq(ent.vendor_guid, kAcpi10Guid) && acpi1 == 0) {
                acpi1 = reinterpret_cast<uintptr_t>(ent.vendor_table);
            }
        }
        if (out.rsdp_phys == 0) out.rsdp_phys = acpi1;
    }

    // 2. Query EFI memory map and exit Boot Services.
    EfiBootServices* bs = st->boot_services;
    if (bs && bs->get_memory_map && bs->exit_boot_services) {
        alignas(16) uint8_t mmap_buf[16384];
        for (int attempt = 0; attempt < 4; ++attempt) {
            uint64_t mmap_size = sizeof(mmap_buf);
            uint64_t map_key = 0;
            uint64_t desc_size = 0;
            uint32_t desc_ver = 0;
            EfiStatus s = bs->get_memory_map(
                &mmap_size,
                reinterpret_cast<EfiMemoryDescriptor*>(mmap_buf),
                &map_key, &desc_size, &desc_ver);
            if (s != 0 || desc_size < sizeof(EfiMemoryDescriptor)) break;

            uint64_t top = 0;
            for (uint64_t off = 0; off + desc_size <= mmap_size; off += desc_size) {
                const auto* d = reinterpret_cast<const EfiMemoryDescriptor*>(mmap_buf + off);
                // Conventional (7), BootServicesCode/Data (3,4), LoaderCode/Data (1,2)
                if (d->type == 1 || d->type == 2 || d->type == 3 || d->type == 4 || d->type == 7) {
                    const uint64_t end = d->physical_start + (d->number_of_pages << 12);
                    if (end <= 0x100000000ULL && end > top) top = end;
                }
            }
            out.mem_top = top;

            if (bs->exit_boot_services(reinterpret_cast<EfiHandle>(static_cast<uintptr_t>(image_handle)),
                                       map_key) == 0) {
                break;
            }
        }
    }

    // Mask external interrupts before tearing down UEFI IVT/stacks.
    asm volatile("rsm psr.i ;; srlz.d ;;" ::: "memory");
    return out;
}
