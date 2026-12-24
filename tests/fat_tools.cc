// The cores of mkfs.fat and fsck.fat on images of the host, and damage for them to find; scripts/test-fat-tools.sh runs it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// usage: fat_tools make <image> [bits [sectors per cluster]] | check <image> | repair <image> | save <image> | damage <image> <seed> | cut <image> <writes>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <random>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "ext2bin/fsck_fat.h"
#include "ext2bin/mkfs_fat.h"

namespace usr {
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
} // namespace usr

namespace {

struct Image {
    int  fd;
    long left = -1; // writes until the power fails, if not negative
};

bool read_image(void* c, uint64_t off, void* buf, size_t len) { return pread(static_cast<Image*>(c)->fd, buf, len, static_cast<off_t>(off)) == static_cast<ssize_t>(len); }
bool write_image(void* c, uint64_t off, const void* buf, size_t len) {
    auto& i = *static_cast<Image*>(c);
    if (i.left == 0) return false;
    if (i.left > 0) --i.left;
    return pwrite(i.fd, buf, len, static_cast<off_t>(off)) == static_cast<ssize_t>(len);
}
void print(void*, const char* line, size_t len) { std::printf("%.*s\n", static_cast<int>(len), line); }

// Changes the FAT, the entries of directories, and the first sectors, as a crash or a bad driver would.
void damage(const usr::VolumeIo& io, unsigned seed) {
    std::mt19937 random(seed);
    fat::Checker c{io, false, false};
    uint8_t boot[fat::kSector];
    if (!io.get(0, boot, sizeof(boot)) || !c.g.parse(boot) || !c.load_table()) std::exit(8);
    std::vector<uint32_t> used, dirs;
    for (uint32_t n = 2; n < c.g.max_clus; ++n) if (c.get(n) != 0) used.push_back(n);
    for (const uint32_t n : used) {
        bool is_dir = false;
        if (c.starts_as_dir(n, is_dir) && is_dir) dirs.push_back(n);
    }
    dirs.push_back(c.g.root_clus);
    const auto any = [&](const std::vector<uint32_t>& v) { return v[random() % v.size()]; };
    const uint32_t boot_sector = random() % 2 ? 6 : 0; // one of the two has to be left
    for (unsigned count = 1 + random() % 6; count > 0; --count) {
        const unsigned what = random() % 12;
        if (what < 5 && !used.empty()) { // a wrong link
            const uint32_t values[] = {0, 1, any(used), any(used), fat::kBad, fat::kLast, static_cast<uint32_t>(c.g.max_clus + random() % 9), static_cast<uint32_t>(2 + random() % (c.g.max_clus - 2))};
            c.set(random() % 6 ? any(used) : 2 + random() % (c.g.max_clus - 2), values[random() % 8]);
        } else if (what < 10) { // a wrong entry
            const uint32_t dir = any(dirs);
            const uint64_t at = uint64_t{dir ? c.g.clus_to_sec(dir) : c.g.root_sec} * fat::kSector;
            uint8_t sector[fat::kSector];
            if (!io.get(at, sector, sizeof(sector))) std::exit(8);
            uint8_t* const e = sector + random() % fat::kSectorEntries * fat::kEntrySize;
            switch (random() % 8) {
            case 0: e[0] = fat::kDirFree; break;
            case 1: fat::set_entry_clus(e, random() % (c.g.max_clus + 3)); break;
            case 2: fat::wr_le32(e + fat::kDirSize, random() % 3 ? random() % 200000 : random()); break;
            case 3: e[random() % fat::kNameSize] = static_cast<uint8_t>(random()); break;
            case 4: e[fat::kDirAttr] ^= static_cast<uint8_t>(random() % 2 ? fat::kAttrDir : random()); break;
            case 5: e[random() % fat::kEntrySize] = static_cast<uint8_t>(random()); break;
            case 6: std::memcpy(e, sector + random() % fat::kSectorEntries * fat::kEntrySize, fat::kEntrySize); break;
            default: for (size_t i = 0; i < fat::kEntrySize; ++i) e[i] = static_cast<uint8_t>(random());
            }
            if (!io.put(at, sector, sizeof(sector))) std::exit(8);
        } else if (what == 10 && c.g.fat_bits == 32) { // the boot sector, its backup or FSInfo
            uint8_t none[fat::kSector]{};
            const uint32_t sectors[] = {boot_sector, c.g.fs_info};
            if (!io.put(sectors[random() % 2] * fat::kSector, none, sizeof(none))) std::exit(8);
        } else { // one copy of the FAT
            uint8_t junk[fat::kSector];
            for (uint8_t& b : junk) b = static_cast<uint8_t>(random());
            if (!io.put(c.table_at(random() % c.g.num_fats), junk, sizeof(junk))) std::exit(8);
        }
    }
    for (uint32_t f = 0; c.table_changed && f < c.g.num_fats; ++f) {
        if (random() % 4 && !io.put(c.table_at(f), c.table.data(), c.table.size())) std::exit(8);
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) return usr::kFsckUsage;
    const std::string what = argv[1];
    Image image{open(argv[2], O_RDWR)};
    struct stat st;
    if (image.fd < 0 || fstat(image.fd, &st) != 0) return usr::kFsckFailed;
    const usr::VolumeIo io{&image, read_image, write_image, print};
    if (what == "make") {
        fat::MakeParams p;
        p.bytes = static_cast<uint64_t>(st.st_size);
        p.bits = argc > 3 ? static_cast<uint32_t>(std::atoi(argv[3])) : 0;
        p.clus_secs = argc > 4 ? static_cast<uint32_t>(std::atoi(argv[4])) : 0;
        p.serial = 0x12345678;
        p.has_label = fat::make_label("krnl test", p.label);
        fat::encode_time(1766534400, &p.date, &p.time); // 2025-12-24
        fat::Maker m{io, p};
        const char* error = m.plan();
        if (!error) error = m.write();
        if (error) return std::printf("%s\n", error), 1;
        std::printf("FAT%u, %u clusters of %u bytes, data from sector %u\n", m.g.fat_bits, m.g.max_clus - 2, m.g.clus_size, m.g.data_start_sec);
        return 0;
    }
    if (what == "damage" && argc > 3) return damage(io, static_cast<unsigned>(std::atoi(argv[3]))), 0;
    if (what == "cut" && argc > 3) image.left = std::atoi(argv[3]);
    return std::make_unique<fat::Checker>(fat::Checker{io, what != "check", what == "save"})->run();
}
