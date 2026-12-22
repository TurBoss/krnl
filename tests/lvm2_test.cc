// Host unit test for LVM2 discovery and linear / striped / raid0 / raid1 I/O + failover
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdint.h>

#include "abi/endian.h"
#include "abi/ring.h"
#include "blk-srv/lvm2.h"

// Minimal freestanding usr:: allocator & ring stubs for host testing.
namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void  free(void* p) { std::free(p); }
void* realloc(void* p, size_t n) { return std::realloc(p, n); }
void  init_heap(abi::IoRing*) {}
} // namespace usr

namespace {

// Standard LVM2 CRC-32 (same polynomial/table as lvm2.cc).
uint32_t calc_lvm_crc(uint32_t initial, const uint8_t* buf, size_t size) {
    static const uint32_t crctab[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu,
    };
    uint32_t crc = initial;
    for (size_t i = 0; i < size; ++i) {
        crc ^= buf[i];
        crc = (crc >> 4) ^ crctab[crc & 0xFu];
        crc = (crc >> 4) ^ crctab[crc & 0xFu];
    }
    return crc;
}

constexpr uint32_t kInitialCrc = 0xf597a6cfu;
constexpr size_t   kDiskSectors = 256u; // 128 KiB per synthetic PV
constexpr size_t   kDiskBytes   = kDiskSectors * 512u;

struct MemDisk {
    blk::BlkDev dev{};
    uint8_t     data[kDiskBytes]{};
    bool        fail_reads = false;
    bool        fail_writes = false;
};

bool mem_read(blk::BlkDev* self, abi::IoRing&, uint64_t lba, char* out, size_t len) {
    auto* d = reinterpret_cast<MemDisk*>(self);
    if (d->fail_reads || lba * 512u + len > kDiskBytes) return false;
    std::memcpy(out, d->data + lba * 512u, len);
    return true;
}

bool mem_write(blk::BlkDev* self, abi::IoRing&, uint64_t lba, const char* in, size_t len) {
    auto* d = reinterpret_cast<MemDisk*>(self);
    if (d->fail_writes || lba * 512u + len > kDiskBytes) return false;
    std::memcpy(d->data + lba * 512u, in, len);
    return true;
}

void init_mem_disk(MemDisk& d, const char* name) {
    std::memset(&d, 0, sizeof(d));
    d.dev.name = name;
    d.dev.sectors = kDiskSectors;
    d.dev.sector_size = 512u;
    d.dev.read_sector = mem_read;
    d.dev.write_sector = mem_write;
}

void write_pv_and_mda(MemDisk& d, const char* uuid32, const char* vg_text) {
    // Sector 1: LABELONE + PV header
    uint8_t* sec1 = d.data + 512u;
    std::memcpy(sec1 + 0, "LABELONE", 8);
    abi::wr_le64(sec1 + 8, 1ULL);       // sector_xl = 1
    abi::wr_le32(sec1 + 20, 32u);       // offset_xl = 32
    std::memcpy(sec1 + 24, "LVM2 001", 8);

    // PV header at offset 32:
    std::memcpy(sec1 + 32, uuid32, 32);
    abi::wr_le64(sec1 + 64, kDiskBytes); // device_size_xl
    // Data area descriptor at +72: pe_start = 4096 (sector 8), size = 0 (rest of disk)
    abi::wr_le64(sec1 + 72, 16384ULL);   // pe_start = 16 KiB (sector 32)
    abi::wr_le64(sec1 + 80, 0ULL);
    // Terminator for data areas at +88..+103 (zeros)
    // Metadata area descriptor at +104: offset = 4096 (sector 8), size = 8192
    abi::wr_le64(sec1 + 104, 4096ULL);
    abi::wr_le64(sec1 + 112, 8192ULL);
    // Terminator for MDAs at +120..+135 (zeros)
    const uint32_t lbl_crc = calc_lvm_crc(kInitialCrc, sec1 + 20, 512u - 20u);
    abi::wr_le32(sec1 + 16, lbl_crc);

    // MDA header at byte 4096 (sector 8):
    uint8_t* mda = d.data + 4096u;
    std::memcpy(mda + 4, " LVM2 x[5A%r0N*>", 16);
    abi::wr_le32(mda + 20, 1u);         // version = 1
    abi::wr_le64(mda + 24, 4096ULL);    // start = 4096
    abi::wr_le64(mda + 32, 8192ULL);    // size = 8192

    const size_t tlen = std::strlen(vg_text);
    std::memcpy(mda + 512u, vg_text, tlen);
    const uint32_t txt_crc = calc_lvm_crc(kInitialCrc, mda + 512u, tlen);
    // raw_locns[0] at +40: offset=512, size=tlen, checksum=txt_crc, flags=0
    abi::wr_le64(mda + 40, 512ULL);
    abi::wr_le64(mda + 48, tlen);
    abi::wr_le32(mda + 56, txt_crc);
    abi::wr_le32(mda + 60, 0u);
    const uint32_t mda_crc = calc_lvm_crc(kInitialCrc, mda + 4, 512u - 4u);
    abi::wr_le32(mda + 0, mda_crc);
}

blk::BlkDev* find_lv(const usr::Vec<blk::BlkDev*>& lvs, const char* name) {
    for (blk::BlkDev* d : lvs) {
        if (d->name && std::strcmp(d->name, name) == 0) return d;
    }
    return nullptr;
}

#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); return 1; } } while (0)

} // namespace

int main() {
    abi::IoRing ring{};
    usr::ring_init(ring);

    MemDisk pv0, pv1;
    init_mem_disk(pv0, "pv0");
    init_mem_disk(pv1, "pv1");

    // Extent size = 8 sectors (4 KiB), pe_start = 32 sectors (16 KiB).
    // 4 LVs: linear (spanning pv0+pv1), striped (2-way, stripe_size=4), raid0 (2-way, stripe_size=4),
    // and raid1 (2-way mirror via _rimage_0 / _rimage_1).
    static constexpr char kVgText[] =
        "testvg {\n"
        "  id = \"VG0001-0000-0000-0000-0000-0000-000001\"\n"
        "  seqno = 5\n"
        "  extent_size = 8\n"
        "  physical_volumes {\n"
        "    pv0 {\n"
        "      id = \"PV0000-0000-0000-0000-0000-0000-000000\"\n"
        "      pe_start = 32\n"
        "      pe_count = 20\n"
        "    }\n"
        "    pv1 {\n"
        "      id = \"PV1111-1111-1111-1111-1111-1111-111111\"\n"
        "      pe_start = 32\n"
        "      pe_count = 20\n"
        "    }\n"
        "  }\n"
        "  logical_volumes {\n"
        "    lv_lin {\n"
        "      status = [\"READ\", \"WRITE\", \"VISIBLE\"]\n"
        "      segment_count = 2\n"
        "      segment1 {\n"
        "        start_extent = 0\n"
        "        extent_count = 2\n"
        "        type = \"striped\"\n"
        "        stripe_count = 1\n"
        "        stripes = [ \"pv0\", 0 ]\n"
        "      }\n"
        "      segment2 {\n"
        "        start_extent = 2\n"
        "        extent_count = 2\n"
        "        type = \"striped\"\n"
        "        stripe_count = 1\n"
        "        stripes = [ \"pv1\", 0 ]\n"
        "      }\n"
        "    }\n"
        "    lv_stripe {\n"
        "      status = [\"READ\", \"WRITE\", \"VISIBLE\"]\n"
        "      segment_count = 1\n"
        "      segment1 {\n"
        "        start_extent = 0\n"
        "        extent_count = 4\n"
        "        type = \"striped\"\n"
        "        stripe_count = 2\n"
        "        stripe_size = 4\n"
        "        stripes = [ \"pv0\", 2, \"pv1\", 2 ]\n"
        "      }\n"
        "    }\n"
        "    lv_r0 {\n"
        "      status = [\"READ\", \"WRITE\", \"VISIBLE\"]\n"
        "      segment_count = 1\n"
        "      segment1 {\n"
        "        start_extent = 0\n"
        "        extent_count = 4\n"
        "        type = \"raid0\"\n"
        "        stripe_count = 2\n"
        "        stripe_size = 4\n"
        "        stripes = [ \"pv0\", 4, \"pv1\", 4 ]\n"
        "      }\n"
        "    }\n"
        "    lv_r1_rimage_0 {\n"
        "      status = [\"READ\", \"WRITE\"]\n"
        "      segment_count = 1\n"
        "      segment1 {\n"
        "        start_extent = 0\n"
        "        extent_count = 2\n"
        "        type = \"striped\"\n"
        "        stripe_count = 1\n"
        "        stripes = [ \"pv0\", 6 ]\n"
        "      }\n"
        "    }\n"
        "    lv_r1_rimage_1 {\n"
        "      status = [\"READ\", \"WRITE\"]\n"
        "      segment_count = 1\n"
        "      segment1 {\n"
        "        start_extent = 0\n"
        "        extent_count = 2\n"
        "        type = \"striped\"\n"
        "        stripe_count = 1\n"
        "        stripes = [ \"pv1\", 6 ]\n"
        "      }\n"
        "    }\n"
        "    lv_r1 {\n"
        "      status = [\"READ\", \"WRITE\", \"VISIBLE\"]\n"
        "      segment_count = 1\n"
        "      segment1 {\n"
        "        start_extent = 0\n"
        "        extent_count = 2\n"
        "        type = \"raid1\"\n"
        "        region_size = 1024\n"
        "        raids = [ \"lv_r1_rmeta_0\", \"lv_r1_rimage_0\", \"lv_r1_rmeta_1\", \"lv_r1_rimage_1\" ]\n"
        "      }\n"
        "    }\n"
        "  }\n"
        "}\n";

    write_pv_and_mda(pv0, "PV000000000000000000000000000000", kVgText);
    write_pv_and_mda(pv1, "PV111111111111111111111111111111", kVgText);

    const blk::PvSource pvs[2] = {
        {&pv0.dev, 0, kDiskSectors, 512u},
        {&pv1.dev, 0, kDiskSectors, 512u},
    };
    usr::Vec<blk::BlkDev*> lvs;
    const size_t n = blk::discover_lvm2(ring, pvs, 2u, lvs);
    CHECK(n == 4u);

    blk::BlkDev* lin    = find_lv(lvs, "lvm:testvg-lv_lin");
    blk::BlkDev* stripe = find_lv(lvs, "lvm:testvg-lv_stripe");
    blk::BlkDev* r0     = find_lv(lvs, "lvm:testvg-lv_r0");
    blk::BlkDev* r1     = find_lv(lvs, "lvm:testvg-lv_r1");
    CHECK(lin && stripe && r0 && r1);
    CHECK(find_lv(lvs, "lvm:testvg-lv_r1_rimage_0") == nullptr);
    CHECK(lin->sectors == 32u && stripe->sectors == 32u && r0->sectors == 32u && r1->sectors == 16u);

    // 1. Linear: write to sector 0 (pv0 PE 0 = LBA 32) and sector 16 (pv1 PE 0 = LBA 32).
    char wbuf[512], rbuf[512];
    std::memset(wbuf, 0xA1, sizeof(wbuf));
    CHECK(lin->write_sector(lin, ring, 0, wbuf, 512));
    CHECK(pv0.data[32u * 512u] == 0xA1u);
    std::memset(wbuf, 0xB2, sizeof(wbuf));
    CHECK(lin->write_sector(lin, ring, 16, wbuf, 512));
    CHECK(pv1.data[32u * 512u] == 0xB2u);
    CHECK(lin->read_sector(lin, ring, 16, rbuf, 512) && static_cast<uint8_t>(rbuf[0]) == 0xB2u);

    // 2. Striped: stripe_size=4 -> sectors 0..3 on pv0 PE 2 (LBA 48), sectors 4..7 on pv1 PE 2 (LBA 48).
    std::memset(wbuf, 0xC3, sizeof(wbuf));
    CHECK(stripe->write_sector(stripe, ring, 0, wbuf, 512));
    CHECK(pv0.data[48u * 512u] == 0xC3u);
    std::memset(wbuf, 0xD4, sizeof(wbuf));
    CHECK(stripe->write_sector(stripe, ring, 4, wbuf, 512));
    CHECK(pv1.data[48u * 512u] == 0xD4u);
    CHECK(stripe->read_sector(stripe, ring, 4, rbuf, 512) && static_cast<uint8_t>(rbuf[0]) == 0xD4u);

    // 3. RAID0: stripe_size=4 -> sectors 0..3 on pv0 PE 4 (LBA 64), sectors 4..7 on pv1 PE 4 (LBA 64).
    std::memset(wbuf, 0xE5, sizeof(wbuf));
    CHECK(r0->write_sector(r0, ring, 5, wbuf, 512));
    CHECK(pv1.data[65u * 512u] == 0xE5u);
    CHECK(r0->read_sector(r0, ring, 5, rbuf, 512) && static_cast<uint8_t>(rbuf[0]) == 0xE5u);

    // 4. RAID1: write mirrors to BOTH pv0 PE 6 (LBA 80) and pv1 PE 6 (LBA 80); failover when pv0 fails.
    std::memset(wbuf, 0xF6, sizeof(wbuf));
    CHECK(r1->write_sector(r1, ring, 3, wbuf, 512));
    CHECK(pv0.data[83u * 512u] == 0xF6u);
    CHECK(pv1.data[83u * 512u] == 0xF6u);

    pv0.fail_reads = true;
    std::memset(rbuf, 0, sizeof(rbuf));
    CHECK(r1->read_sector(r1, ring, 3, rbuf, 512));
    CHECK(static_cast<uint8_t>(rbuf[0]) == 0xF6u);

    for (blk::BlkDev* d : lvs) if (d->release) d->release(d, ring);
    std::printf("lvm2_test: ALL PASS (linear, striped, raid0, raid1 + failover)\n");
    return 0;
}
