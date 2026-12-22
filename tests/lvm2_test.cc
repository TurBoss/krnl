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

bool mem_io_direct_sg(blk::BlkDev* self, abi::IoRing&, bool is_write, uint64_t lba,
                      const blk::SgSeg* segs, size_t seg_count) {
    auto* d = reinterpret_cast<MemDisk*>(self);
    if ((is_write && d->fail_writes) || (!is_write && d->fail_reads)) return false;
    size_t off = static_cast<size_t>(lba) * 512u;
    for (size_t i = 0; i < seg_count; ++i) {
        if (off + segs[i].byte_len > kDiskBytes) return false;
        auto* ptr = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(segs[i].phys_addr));
        if (is_write) std::memcpy(d->data + off, ptr, segs[i].byte_len);
        else std::memcpy(ptr, d->data + off, segs[i].byte_len);
        off += segs[i].byte_len;
    }
    return true;
}

void init_mem_disk(MemDisk& d, const char* name) {
    std::memset(&d, 0, sizeof(d));
    d.dev.name = name;
    d.dev.sectors = kDiskSectors;
    d.dev.sector_size = 512u;
    d.dev.max_copy_bytes = 65536u;
    d.dev.read_sector = mem_read;
    d.dev.write_sector = mem_write;
    d.dev.io_direct_sg = mem_io_direct_sg;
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

    MemDisk pv0, pv1, pv2;
    init_mem_disk(pv0, "pv0");
    init_mem_disk(pv1, "pv1");
    init_mem_disk(pv2, "pv2");

    // Extent size = 8 sectors (4 KiB), pe_start = 32 sectors (16 KiB).
    // 5 LVs: linear (spanning pv0+pv1), striped (2-way, stripe_size=4), raid0 (2-way, stripe_size=4),
    // raid1 (2-way mirror via _rimage_0 / _rimage_1), and raid5 (3-way left-symmetric via _rimage_0..2).
    static constexpr char kVgText[] =
        "testvg {\n"
        "  id = \"VG0001-0000-0000-0000-0000-0000-000001\"\n"
        "  seqno = 6\n"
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
        "    pv2 {\n"
        "      id = \"PV2222-2222-2222-2222-2222-2222-222222\"\n"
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
        "    lv_r5_rimage_0 {\n"
        "      status = [\"READ\", \"WRITE\"]\n"
        "      segment_count = 1\n"
        "      segment1 {\n"
        "        start_extent = 0\n"
        "        extent_count = 2\n"
        "        type = \"striped\"\n"
        "        stripe_count = 1\n"
        "        stripes = [ \"pv0\", 8 ]\n"
        "      }\n"
        "    }\n"
        "    lv_r5_rimage_1 {\n"
        "      status = [\"READ\", \"WRITE\"]\n"
        "      segment_count = 1\n"
        "      segment1 {\n"
        "        start_extent = 0\n"
        "        extent_count = 2\n"
        "        type = \"striped\"\n"
        "        stripe_count = 1\n"
        "        stripes = [ \"pv1\", 8 ]\n"
        "      }\n"
        "    }\n"
        "    lv_r5_rimage_2 {\n"
        "      status = [\"READ\", \"WRITE\"]\n"
        "      segment_count = 1\n"
        "      segment1 {\n"
        "        start_extent = 0\n"
        "        extent_count = 2\n"
        "        type = \"striped\"\n"
        "        stripe_count = 1\n"
        "        stripes = [ \"pv2\", 8 ]\n"
        "      }\n"
        "    }\n"
        "    lv_r5 {\n"
        "      status = [\"READ\", \"WRITE\", \"VISIBLE\"]\n"
        "      segment_count = 1\n"
        "      segment1 {\n"
        "        start_extent = 0\n"
        "        extent_count = 4\n"
        "        type = \"raid5\"\n"
        "        stripe_count = 3\n"
        "        stripe_size = 4\n"
        "        region_size = 1024\n"
        "        raids = [\n"
        "          \"lv_r5_rmeta_0\", \"lv_r5_rimage_0\",\n"
        "          \"lv_r5_rmeta_1\", \"lv_r5_rimage_1\",\n"
        "          \"lv_r5_rmeta_2\", \"lv_r5_rimage_2\"\n"
        "        ]\n"
        "      }\n"
        "    }\n"
        "  }\n"
        "}\n";

    write_pv_and_mda(pv0, "PV000000000000000000000000000000", kVgText);
    write_pv_and_mda(pv1, "PV111111111111111111111111111111", kVgText);
    write_pv_and_mda(pv2, "PV222222222222222222222222222222", kVgText);

    const blk::PvSource pvs[3] = {
        {&pv0.dev, 0, kDiskSectors, 512u},
        {&pv1.dev, 0, kDiskSectors, 512u},
        {&pv2.dev, 0, kDiskSectors, 512u},
    };
    usr::Vec<blk::BlkDev*> lvs;
    const size_t n = blk::discover_lvm2(ring, pvs, 3u, lvs);
    CHECK(n == 5u);

    blk::BlkDev* lin    = find_lv(lvs, "lvm:testvg-lv_lin");
    blk::BlkDev* stripe = find_lv(lvs, "lvm:testvg-lv_stripe");
    blk::BlkDev* r0     = find_lv(lvs, "lvm:testvg-lv_r0");
    blk::BlkDev* r1     = find_lv(lvs, "lvm:testvg-lv_r1");
    blk::BlkDev* r5     = find_lv(lvs, "lvm:testvg-lv_r5");
    CHECK(lin && stripe && r0 && r1 && r5);
    CHECK(blk::is_lvm_dev(r5) && !blk::is_lvm_dev(&pv0.dev));
    CHECK(find_lv(lvs, "lvm:testvg-lv_r1_rimage_0") == nullptr);
    CHECK(find_lv(lvs, "lvm:testvg-lv_r5_rimage_0") == nullptr);
    CHECK(lin->sectors == 32u && stripe->sectors == 32u && r0->sectors == 32u &&
          r1->sectors == 16u && r5->sectors == 32u);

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

    // 4. RAID1: write mirrors to BOTH pv0 PE 6 (LBA 80) and pv1 PE 6 (LBA 80); failover + resync.
    std::memset(wbuf, 0xF6, sizeof(wbuf));
    CHECK(r1->write_sector(r1, ring, 3, wbuf, 512));
    CHECK(pv0.data[83u * 512u] == 0xF6u);
    CHECK(pv1.data[83u * 512u] == 0xF6u);

    pv0.fail_reads = true;
    std::memset(rbuf, 0, sizeof(rbuf));
    CHECK(r1->read_sector(r1, ring, 3, rbuf, 512));
    CHECK(static_cast<uint8_t>(rbuf[0]) == 0xF6u);
    pv0.fail_reads = false;

    // Corrupt mirror leg pv1 and resync RAID1.
    std::memset(pv1.data + 83u * 512u, 0x00, 512);
    CHECK(blk::resync_lvm_lv(r1, ring));
    CHECK(pv1.data[83u * 512u] == 0xF6u);

    // 5. RAID5 (3-PV left-symmetric, stripe_size=4, PE 8 = LBA 96):
    // Row 0 (leg_lba 0..3, LBA 96..99):  D0=pv0 (sec 0..3),   D1=pv1 (sec 4..7),   P=pv2
    // Row 1 (leg_lba 4..7, LBA 100..103): D0=pv2 (sec 8..11),  D1=pv0 (sec 12..15), P=pv1
    // Row 2 (leg_lba 8..11, LBA 104..107): D0=pv1 (sec 16..19), D1=pv2 (sec 20..23), P=pv0
    std::memset(wbuf, 0x3A, sizeof(wbuf));
    CHECK(r5->write_sector(r5, ring, 0, wbuf, 512)); // Row 0 D0 -> pv0 LBA 96
    std::memset(wbuf, 0x5C, sizeof(wbuf));
    CHECK(r5->write_sector(r5, ring, 4, wbuf, 512)); // Row 0 D1 -> pv1 LBA 96
    CHECK(pv0.data[96u * 512u] == 0x3Au);
    CHECK(pv1.data[96u * 512u] == 0x5Cu);
    CHECK(pv2.data[96u * 512u] == (0x3Au ^ 0x5Cu)); // Parity verified!

    std::memset(wbuf, 0x71, sizeof(wbuf));
    CHECK(r5->write_sector(r5, ring, 8, wbuf, 512));  // Row 1 D0 -> pv2 LBA 100
    std::memset(wbuf, 0x29, sizeof(wbuf));
    CHECK(r5->write_sector(r5, ring, 12, wbuf, 512)); // Row 1 D1 -> pv0 LBA 100
    CHECK(pv2.data[100u * 512u] == 0x71u);
    CHECK(pv0.data[100u * 512u] == 0x29u);
    CHECK(pv1.data[100u * 512u] == (0x71u ^ 0x29u)); // Parity verified!

    // Normal RAID5 reads.
    CHECK(r5->read_sector(r5, ring, 0, rbuf, 512) && static_cast<uint8_t>(rbuf[0]) == 0x3Au);
    CHECK(r5->read_sector(r5, ring, 8, rbuf, 512) && static_cast<uint8_t>(rbuf[0]) == 0x71u);

    // Degraded RAID5 single-disk read reconstruction (pv0 fails -> reconstruct sec 0 from pv1 ^ pv2).
    pv0.fail_reads = true;
    std::memset(rbuf, 0, sizeof(rbuf));
    CHECK(r5->read_sector(r5, ring, 0, rbuf, 512));
    CHECK(static_cast<uint8_t>(rbuf[0]) == 0x3Au);
    // Degraded RAID5 RMW write while pv0 is unreadable: update sec 4 (D1 on pv1) -> updates pv1 + parity pv2.
    std::memset(wbuf, 0x6D, sizeof(wbuf));
    CHECK(r5->write_sector(r5, ring, 4, wbuf, 512));
    CHECK(pv1.data[96u * 512u] == 0x6Du);
    CHECK(pv2.data[96u * 512u] == (0x3Au ^ 0x6Du));
    pv0.fail_reads = false;

    // Degraded RAID5 read reconstruction on Row 1 (pv2 fails -> reconstruct sec 8 from pv0 ^ pv1).
    pv2.fail_reads = true;
    std::memset(rbuf, 0, sizeof(rbuf));
    CHECK(r5->read_sector(r5, ring, 8, rbuf, 512));
    CHECK(static_cast<uint8_t>(rbuf[0]) == 0x71u);
    pv2.fail_reads = false;

    // RAID5 resync: corrupt parity on pv2 LBA 96 and pv1 LBA 100, then resync and verify parity restored.
    std::memset(pv2.data + 96u * 512u, 0xFF, 512);
    std::memset(pv1.data + 100u * 512u, 0xFF, 512);
    CHECK(blk::resync_lvm_lv(r5, ring));
    CHECK(pv2.data[96u * 512u] == (0x3Au ^ 0x6Du));
    CHECK(pv1.data[100u * 512u] == (0x71u ^ 0x29u));

    // 6. Direct SG zero-copy passthrough (linear, striped cross-boundary, raid1; null for raid5).
    CHECK(lin->io_direct_sg != nullptr);
    CHECK(stripe->io_direct_sg != nullptr);
    CHECK(r0->io_direct_sg != nullptr);
    CHECK(r1->io_direct_sg != nullptr);
    CHECK(r5->io_direct_sg == nullptr);
    {
        uint8_t sg_w0[1024], sg_w1[1024], sg_r0[1024]{}, sg_r1[1024]{};
        std::memset(sg_w0, 0x42, sizeof(sg_w0));
        std::memset(sg_w1, 0x99, sizeof(sg_w1));
        const blk::SgSeg wsegs[2] = {
            {reinterpret_cast<uintptr_t>(sg_w0), sizeof(sg_w0)},
            {reinterpret_cast<uintptr_t>(sg_w1), sizeof(sg_w1)},
        };
        const blk::SgSeg rsegs[2] = {
            {reinterpret_cast<uintptr_t>(sg_r0), sizeof(sg_r0)},
            {reinterpret_cast<uintptr_t>(sg_r1), sizeof(sg_r1)},
        };
        // Striped write starting at sector 2 (4 sectors = 2 KiB -> 2 sectors on pv0, 2 on pv1).
        CHECK(stripe->io_direct_sg(stripe, ring, true, 2u, wsegs, 2u));
        CHECK(pv0.data[50u * 512u] == 0x42u);
        CHECK(pv1.data[48u * 512u] == 0x99u);
        CHECK(stripe->io_direct_sg(stripe, ring, false, 2u, rsegs, 2u));
        CHECK(sg_r0[0] == 0x42u && sg_r1[0] == 0x99u);
        // RAID1 SG write mirrors to both legs.
        CHECK(r1->io_direct_sg(r1, ring, true, 4u, wsegs, 2u));
        CHECK(pv0.data[84u * 512u] == 0x42u && pv1.data[84u * 512u] == 0x42u);
        CHECK(pv0.data[86u * 512u] == 0x99u && pv1.data[86u * 512u] == 0x99u);
    }

    // 7. Hot-plug rescan deduplication via existing_names: no duplicate LVs added.
    const char* existing[5] = {lin->name, stripe->name, r0->name, r1->name, r5->name};
    CHECK(blk::discover_lvm2(ring, pvs, 3u, lvs, existing, 5u) == 0u);
    CHECK(lvs.size() == 5u);

    for (blk::BlkDev* d : lvs) if (d->release) d->release(d, ring);

    // 7. Partial VG activation: omit pv1 from pvs[]; only raid1 and raid5 should activate (degraded).
    const blk::PvSource partial_pvs[2] = {
        {&pv0.dev, 0, kDiskSectors, 512u},
        {&pv2.dev, 0, kDiskSectors, 512u},
    };
    usr::Vec<blk::BlkDev*> deg_lvs;
    const size_t deg_n = blk::discover_lvm2(ring, partial_pvs, 2u, deg_lvs);
    CHECK(deg_n == 2u);
    CHECK(find_lv(deg_lvs, "lvm:testvg-lv_lin") == nullptr);
    CHECK(find_lv(deg_lvs, "lvm:testvg-lv_stripe") == nullptr);
    CHECK(find_lv(deg_lvs, "lvm:testvg-lv_r0") == nullptr);

    blk::BlkDev* deg_r1 = find_lv(deg_lvs, "lvm:testvg-lv_r1");
    blk::BlkDev* deg_r5 = find_lv(deg_lvs, "lvm:testvg-lv_r5");
    CHECK(deg_r1 && deg_r5);

    // Read from degraded RAID1 (served from pv0).
    std::memset(rbuf, 0, sizeof(rbuf));
    CHECK(deg_r1->read_sector(deg_r1, ring, 3, rbuf, 512));
    CHECK(static_cast<uint8_t>(rbuf[0]) == 0xF6u);

    // Read from degraded RAID5: sec 4 lived on missing pv1 -> reconstructed from pv0 ^ pv2!
    std::memset(rbuf, 0, sizeof(rbuf));
    CHECK(deg_r5->read_sector(deg_r5, ring, 4, rbuf, 512));
    CHECK(static_cast<uint8_t>(rbuf[0]) == 0x6Du);

    for (blk::BlkDev* d : deg_lvs) if (d->release) d->release(d, ring);

    std::printf("lvm2_test: ALL PASS (linear, striped, raid0, raid1, raid5, resync, partial VG)\n");
    return 0;
}
