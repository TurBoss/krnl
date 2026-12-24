// The cores of mkfs.exfat and fsck.exfat on images of the host, files that the service writes, and damage; scripts/test-exfat-tools.sh runs it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// usage: exfat_tools make <image> [cluster [sector [boundary]]] | fill <image> <seed> | list <image> | check <image> | repair <image> | save <image> |
//        damage <image> <seed> [space|size] | cut <image> <writes>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <random>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "ext2bin/fsck_exfat.h"
#include "ext2bin/mkfs_exfat.h"
#include "fs/fat-srv/exfat_write.h"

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

[[noreturn]] void die(const char* why) { std::printf("%s\n", why), std::exit(8); }

// What the core of fat-srv needs of a volume
struct Disk {
    uint8_t* bytes;
    size_t   size;
    uint8_t* sec_get(uint32_t n) { return n < size / 512 ? bytes + size_t{n} * 512 : nullptr; }
    bool sec_write(uint32_t, const uint8_t*) { return true; }
    bool fsync_all() { return true; }
    void discard_sectors(uint32_t, uint32_t) {}
    bool transfer(bool write, uint32_t sec, char* dst, const char* src, uint32_t len) {
        uint8_t* const p = sec_get(sec);
        if (!p || len > size - size_t{sec} * 512) return false;
        if (!write) std::memcpy(dst, p, len);
        else if (src) std::memcpy(p, src, len);
        else std::memset(p, 0, len);
        return true;
    }
};

struct Service {
    Disk disk;
    exfat::WritableVolume v;
    std::vector<exfat::Fold> folds;

    Service(int fd, size_t size) : disk{static_cast<uint8_t*>(mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)), size} {
        if (disk.bytes == MAP_FAILED || !v.mount(disk, disk.sec_get(0))) die("fat-srv cannot mount it");
        v.has_folds = v.read_folds(disk, [&](exfat::Fold f) { return folds.push_back(f), true; });
        v.folds = folds.data(), v.fold_count = static_cast<uint32_t>(folds.size());
    }

    exfat::File top() const {
        exfat::File f;
        f.first_clus = v.root, f.attr = exfat::kAttrDir;
        return f;
    }

    // Files that grow by turns, so that some of them are in pieces, and some that are removed
    void fill(unsigned seed) {
        constexpr uint32_t kStamp = 0x5B98'6000;
        std::mt19937 random(seed);
        if (!v.has_folds || !v.prepare(disk)) die("fat-srv cannot write on it");
        struct Entry { exfat::File file; size_t dir; std::string name; };
        std::vector<exfat::File> dirs{top()};
        std::vector<Entry> files;
        const uint32_t cluster = v.sectors * 512;
        const auto must = [](bool ok) { if (!ok) die("fat-srv fails to write"); };
        for (int i = 0; i < 9; ++i) {
            const size_t in = random() % dirs.size();
            const std::string name = i % 3 ? "directory " + std::to_string(i) : "Größe und \U0001F4C1 " + std::to_string(i);
            exfat::File made, parent = dirs[in];
            must(v.create(disk, parent, name.data(), name.size(), made, kStamp, true) == 0);
            dirs[in] = parent;
            dirs.push_back(made);
        }
        for (int i = 0; i < 90; ++i) {
            const size_t in = random() % dirs.size();
            const std::string name = "file " + std::to_string(i) + (i % 4 ? "" : " with a longer name that needs some more entries.txt");
            Entry e{{}, in, name};
            must(v.create(disk, dirs[in], name.data(), name.size(), e.file, kStamp) == 0);
            files.push_back(e);
        }
        std::vector<char> data(std::max(cluster * 2, 3000u));
        for (int i = 0; i < 260; ++i) {
            Entry& e = files[random() % files.size()];
            const auto len = static_cast<uint32_t>(1 + random() % (random() % 3 ? 3000 : data.size()));
            for (uint32_t k = 0; k < len; ++k) data[k] = static_cast<char>(k * 7 + i);
            must(v.write(disk, e.file, random() % 9 ? e.file.size : e.file.size + random() % 9000, data.data(), len, kStamp));
        }
        for (int i = 0; i < 12; ++i) {
            const size_t gone = random() % files.size();
            must(v.remove(disk, files[gone].file) && v.release(disk, files[gone].file));
            files.erase(files.begin() + static_cast<long>(gone));
        }
        must(v.mark(disk, false));
    }

    void list(const exfat::File& dir, const std::string& path, std::vector<std::string>& out) {
        std::vector<std::pair<std::string, exfat::File>> found;
        if (!v.scan(disk, dir, [&](const exfat::Volume::Entry& e) { return found.emplace_back(path + "/" + std::string(e.name, e.used), e.file), false; })) die("fat-srv cannot read a directory");
        for (const auto& [name, f] : found) {
            if ((f.attr & exfat::kAttrDir) != 0) {
                out.push_back(name + "/");
                list(f, name, out);
                continue;
            }
            uint64_t hash = 14695981039346656037ull;
            std::vector<char> data(65536);
            for (uint64_t at = 0; at < f.size;) {
                const int32_t n = v.read(disk, f, at, data.data(), static_cast<uint32_t>(data.size()));
                if (n <= 0) die(("fat-srv cannot read " + name).c_str());
                for (int32_t i = 0; i < n; ++i) hash = (hash ^ static_cast<uint8_t>(data[static_cast<size_t>(i)])) * 1099511628211ull;
                at += static_cast<uint64_t>(n);
            }
            char text[64];
            std::snprintf(text, sizeof(text), " %llu %016llx", static_cast<unsigned long long>(f.size), static_cast<unsigned long long>(hash));
            out.push_back(name + text);
        }
    }
};

// Changes the FAT, the bitmap, entries of directories and the boot regions, as a crash or a bad driver would.
// "space": only what can be made again from the rest, so that no file may change. "size": the size of one file or directory, no other may change.
void damage(const usr::VolumeIo& io, unsigned seed, const std::string& kind) {
    std::mt19937 random(seed);
    exfat::Checker c{io, false, false, 0};
    usr::Vec<uint8_t> region;
    const uint32_t sector = 512;
    if (!c.read_region(0, sector, region, c.g)) die("not one to damage");
    const usr::VolumeIo quiet{io.ctx, io.read, io.write, nullptr};
    exfat::Checker good{quiet, false, false, 0};
    if (good.run() != 0) die("damaged before");
    std::vector<uint32_t> used, dirs;
    for (uint32_t n = 2; c.g.contains(n); ++n) if (good.is_marked(n)) used.push_back(n);
    for (const uint32_t n : used) {
        uint8_t head[exfat::kEntrySize * 16];
        if (!io.get(c.g.cluster_at(n), head, sizeof(head))) die("read error");
        if (head[0] == exfat::kTypeFile && head[exfat::kEntrySize] == exfat::kTypeStream) dirs.push_back(n);
    }
    dirs.push_back(c.g.root);
    const auto any = [&](const std::vector<uint32_t>& v) { return v[random() % v.size()]; };
    const bool main_boot = random() % 2; // one of the two has to be left
    const auto edit = [&](uint64_t at, auto&& change) {
        uint8_t b[512];
        if (!io.get(at / 512 * 512, b, sizeof(b))) die("read error");
        change(b + at % 512, b);
        if (!io.put(at / 512 * 512, b, sizeof(b))) die("write error");
    };
    const uint64_t bitmap = c.g.cluster_at(good.bitmap_first), root = c.g.cluster_at(c.g.root);
    if (kind == "size") {
        for (;;) {
            uint8_t b[512];
            const uint64_t at = c.g.cluster_at(any(dirs)) + random() % (c.g.cluster_size() / 512) * 512;
            if (!io.get(at, b, sizeof(b))) die("read error");
            uint8_t* const e = b + random() % 15 * exfat::kEntrySize;
            if (e[0] != exfat::kTypeFile || exfat::rd_le64(e + exfat::kEntrySize + exfat::kEntryLength) == 0) continue;
            exfat::wr_le64(e + exfat::kEntrySize + exfat::kEntryLength, random() % 2 ? random() * uint64_t{c.g.cluster_size()} : random() % (4u << 20));
            if (!io.put(at, b, sizeof(b))) die("write error");
            return;
        }
    }
    const bool space = kind == "space";
    for (unsigned count = 1 + random() % 6; count > 0; --count) {
        unsigned what = random() % 16;
        if (space) what = 10 + random() % 6;
        if (what < 3) { // a wrong link
            const uint32_t values[] = {0, 1, any(used), any(used), exfat::kBadCluster, exfat::kLastCluster, c.g.clusters + 2 + static_cast<uint32_t>(random() % 9)};
            const uint32_t to = values[random() % 7];
            edit(c.g.fat_at() + any(used) * 4ull, [&](uint8_t* p, uint8_t*) { exfat::wr_le32(p, to); });
        } else if (what < 10) { // a wrong entry, sometimes with a right checksum
            const uint64_t at = c.g.cluster_at(any(dirs));
            const bool seal = random() % 2;
            edit(at + random() % 2 * 512 * (c.g.cluster_size() > 512), [&](uint8_t* b, uint8_t*) {
                uint8_t* const e = b + random() % 16 * exfat::kEntrySize;
                switch (random() % 9) {
                case 0: e[0] = static_cast<uint8_t>(random() % 2 ? 0 : e[0] & 0x7F); break;
                case 1: exfat::wr_le32(e + exfat::kEntryCluster, static_cast<uint32_t>(random() % (c.g.clusters + 5))); break;
                case 2: exfat::wr_le64(e + exfat::kEntryLength, random() % 3 ? random() % 200000 : random() * 77ull); break;
                case 3: e[random() % exfat::kEntrySize] = static_cast<uint8_t>(random()); break;
                case 4: e[exfat::kFileAttr] ^= exfat::kAttrDir; break;
                case 5: e[1] = static_cast<uint8_t>(random() % 2 ? e[1] ^ 2 : random()); break;
                case 6: std::memmove(e, b + random() % 16 * exfat::kEntrySize, exfat::kEntrySize); break;
                case 7: std::memmove(e, b + random() % 14 * exfat::kEntrySize, std::min<size_t>(3 * exfat::kEntrySize, static_cast<size_t>(b + 512 - e))); break;
                default: for (size_t i = 0; i < exfat::kEntrySize; ++i) e[i] = static_cast<uint8_t>(random());
                }
                for (int i = 0; seal && i < 14 && (e[0] & 0x20) == 0; ++i) { // other programs do not accept additional entries they do not know
                    uint8_t* const set = b + i * exfat::kEntrySize;
                    if (set[0] == exfat::kTypeFile && i + set[exfat::kFileSecondaries] < 16) exfat::wr_le16(set + exfat::kFileSum, exfat::Checker::sum_of(set));
                }
            });
        } else if (what < 12) { // the bitmap
            for (unsigned n = 1 + random() % 9; n > 0; --n) {
                const uint32_t i = random() % 2 ? any(used) - 2 : static_cast<uint32_t>(random() % c.g.clusters);
                edit(bitmap + i / 8, [&](uint8_t* p, uint8_t*) { *p ^= static_cast<uint8_t>(1u << i % 8); });
            }
        } else if (what == 12) { // the backup of the boot region, or the region
            edit((main_boot ? 0 : 12 * 512) + random() % 12 * 512, [&](uint8_t*, uint8_t* b) { for (int i = 0; i < 512; ++i) b[i] = static_cast<uint8_t>(random()); });
        } else if (what == 13) { // the volume in use
            edit(0, [&](uint8_t* b, uint8_t*) { b[exfat::kBsFlags] = 2, b[exfat::kBsPercent] = 0xFF; });
        } else { // the entries of the bitmap and the upper case table, or the table
            const uint8_t type = random() % 2 ? exfat::kTypeBitmap : exfat::kTypeUpcase;
            if (type == exfat::kTypeUpcase && random() % 2) {
                edit(c.g.cluster_at(good.upcase_first) + random() % 5836, [&](uint8_t* p, uint8_t*) { *p ^= 0x10; });
                continue;
            }
            edit(root, [&](uint8_t* b, uint8_t*) {
                for (uint8_t* e = b; e < b + 512; e += exfat::kEntrySize) {
                    if (e[0] == type) random() % 2 ? e[0] = type & 0x7F : e[exfat::kEntryCluster + random() % 12] ^= static_cast<uint8_t>(1 + random() % 255);
                }
            });
        }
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
    const auto arg = [&](int i) { return argc > i ? static_cast<uint32_t>(std::strtoul(argv[i], nullptr, 0)) : 0; };
    if (what == "make") {
        exfat::MakeParams p;
        p.bytes = static_cast<uint64_t>(st.st_size);
        p.cluster = arg(3);
        if (arg(4)) p.sector = arg(4);
        p.boundary = arg(5);
        p.serial = 0x12345678;
        if (!exfat::make_label("krnl Größe", 12, p)) return 1;
        exfat::Maker m{io, p};
        const char* error = m.plan();
        if (!error) error = m.write();
        if (error) return std::printf("%s\n", error), 1;
        std::printf("%u clusters of %u bytes, FAT at %u, clusters at %u\n", m.g.clusters, m.g.cluster_size(), m.g.fat_offset, m.g.heap_offset);
        return 0;
    }
    if (what == "fill") return Service(image.fd, static_cast<size_t>(st.st_size)).fill(arg(3)), 0;
    if (what == "list") {
        Service s(image.fd, static_cast<size_t>(st.st_size));
        std::vector<std::string> out;
        s.list(s.top(), "", out);
        std::sort(out.begin(), out.end());
        for (const std::string& l : out) std::puts(l.c_str());
        return 0;
    }
    if (what == "damage" && argc > 3) return damage(io, arg(3), argc > 4 ? argv[4] : ""), 0;
    if (what == "cut" && argc > 3) image.left = static_cast<long>(arg(3));
    return std::make_unique<exfat::Checker>(exfat::Checker{io, what != "check", what == "save", 0x5B986000})->run();
}
