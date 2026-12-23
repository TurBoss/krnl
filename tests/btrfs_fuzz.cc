// Random changes to a real btrfs volume, compared with a model and judged by "btrfs check"; see scripts/test-btrfs.sh
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// usage: btrfs_fuzz <image> <directory with the files of the image> <seed> <operations> <largest write> [fill | flood]

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "usr/usr.h"

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

#define KRNL_LRU_CACHE_HOST_TEST
#include "btrfs.h"

namespace {

namespace stdfs = std::filesystem;
using Bytes = std::vector<uint8_t>;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond);         \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

struct Disk {
    Bytes data;
    std::set<uint64_t> open;
    uint64_t clock = 1700000000;
    struct Write {
        uint64_t off;
        Bytes before;
    };
    std::vector<Write> unsafe; // since the last flush
    size_t writes = 0, flushes = 0;
    size_t left = SIZE_MAX; // writes until the power fails

    bool write(uint64_t off, const uint8_t* in, size_t len) {
        if (off + len > data.size()) return false;
        for (size_t n = 0; len > 0; off += n, in += n, len -= n) { // a drive stores each block on its own
            n = std::min<size_t>(len, 4096 - off % 4096);
            if (left == 0) return true;
            if (left != SIZE_MAX) --left;
            unsafe.push_back({off, Bytes(data.begin() + static_cast<long>(off), data.begin() + static_cast<long>(off + n))});
            std::memcpy(data.data() + off, in, n);
        }
        ++writes;
        return true;
    }
    bool flush() {
        if (left == 0) return false;
        unsafe.clear();
        ++flushes;
        return true;
    }
    // Any of the blocks since the last flush may be lost.
    void power_cut(std::mt19937& random) {
        const unsigned kept = random() % 5;
        for (; !unsafe.empty(); unsafe.pop_back()) {
            const Write& w = unsafe.back();
            if (random() % 4 >= kept) std::copy(w.before.begin(), w.before.end(), data.begin() + static_cast<long>(w.off));
        }
        left = SIZE_MAX;
    }
};

btrfs::BtrfsBlockIo io_of(Disk& d) {
    return {&d,
            [](void* c, uint64_t off, uint8_t* out, size_t len) {
                const Bytes& b = static_cast<Disk*>(c)->data;
                return off + len <= b.size() && (len == 0 || std::memcpy(out, b.data() + off, len));
            },
            [](void* c, uint64_t off, const uint8_t* in, size_t len) {
                return static_cast<Disk*>(c)->write(off, in, len);
            },
            [](void* c) { return static_cast<Disk*>(c)->flush(); },
            [](void* c) { return ++static_cast<Disk*>(c)->clock; },
            [](void*, const char* text) { std::fprintf(stderr, "%s\n", text); },
            [](void* c, uint64_t ino) { return static_cast<Disk*>(c)->open.count(ino) != 0; }};
}

struct Fuzz {
    std::string image;
    Disk disk;
    std::unique_ptr<btrfs::BtrfsFs> fs;
    std::map<std::string, Bytes> files;
    std::set<std::string> dirs{""};
    struct Open {
        btrfs::BtrfsInode inode;
        Bytes content;
    };
    std::vector<Open> nameless; // open, but removed
    std::mt19937 random;
    size_t done = 0, refused = 0, copies = 0, groups = 0, cuts = 0;
    struct {
        uint64_t generation;
        std::map<std::string, Bytes> files;
        std::set<std::string> dirs;
    } committed; // what a power cut leaves

    // Before the model has a change: an operation commits only before it changes anything.
    void note_commit() {
        if (fs->generation != committed.generation) committed = {fs->generation, files, dirs};
    }

    void commit() {
        CHECK(fs->commit_transaction());
        note_commit();
    }

    // Between two operations or anywhere in a commit
    void power_cut() {
        if (random() % 2) {
            disk.left = random() % 200;
            (void)fs->commit_transaction();
        }
        disk.power_cut(random);
        disk.open.clear();
        nameless.clear();
        const uint64_t before = committed.generation;
        mount();
        CHECK(fs->generation == before || fs->generation == before + 1);
        if (fs->generation == before) files = committed.files, dirs = committed.dirs;
        note_commit();
        compare_all();
        judge();
        ++cuts;
    }

    void mount() {
        fs = std::make_unique<btrfs::BtrfsFs>();
        fs->io = io_of(disk);
        CHECK(fs->probe_and_mount(true) && !fs->read_only);
        // The copy of the superblock at 64 MiB can be within any block group.
        for (const auto& c : fs->chunks) {
            for (size_t i = 0; i < c.num_stripes; ++i) {
                const uint64_t at = btrfs::kSuperblocks[1] - fs->stripes[c.first_stripe + i].offset;
                if (at >= c.length || !fs->can_allocate(c, btrfs::kBgData | btrfs::kBgMetadata)) continue;
                const size_t pos = fs->used_from(c.logical + at);
                CHECK(pos < fs->used_extents.size() && fs->used_extents[pos].start == c.logical + at);
                ++copies;
            }
        }
    }

    void judge() {
        std::ofstream(image, std::ios::binary).write(reinterpret_cast<const char*>(disk.data.data()), static_cast<std::streamsize>(disk.data.size()));
        const std::string cmd = "btrfs check --readonly --check-data-csum " + image + " > " + image + ".log 2>&1";
        if (std::system(cmd.c_str()) != 0) {
            std::fprintf(stderr, "FAIL after %zu operations: %s\n", done, cmd.c_str());
            std::exit(1);
        }
    }

    btrfs::BtrfsInode inode(const std::string& path) {
        btrfs::BtrfsInode n{};
        CHECK(fs->resolve_path(path.data(), path.size(), &n));
        return n;
    }

    void compare(const btrfs::BtrfsInode& n, const Bytes& want) {
        Bytes got(want.size() + 1);
        size_t len = 0;
        const bool read = fs->read_file(n, 0, got.data(), got.size(), &len);
        got.resize(len);
        if (read && n.size == want.size() && got == want) return;
        std::fprintf(stderr, "FAIL after %zu operations: inode %llu, size %llu, read %zu, expected %zu bytes\n", done,
                     static_cast<unsigned long long>(n.ino), static_cast<unsigned long long>(n.size), len, want.size());
        std::exit(1);
    }

    void compare_all() {
        for (const auto& [path, content] : files) compare(inode(path), content);
        for (const std::string& d : dirs) CHECK(inode(d).is_dir);
        for (const Open& o : nameless) compare(o.inode, o.content);
    }

    template <class T> auto pick(T& from) { return std::next(from.begin(), static_cast<long>(random() % from.size())); }

    std::string new_name() {
        const std::string dir = *pick(dirs);
        return (dir.empty() ? "" : dir + "/") + std::string(1 + random() % (random() % 8 ? 12 : 200), static_cast<char>('a' + random() % 26)) + std::to_string(random() % 50);
    }

    // An operation that fails must have changed nothing, and may only fail for want of space.
    bool worked(bool ok) {
        CHECK(!fs->aborted);
        note_commit();
        if (!ok) ++refused;
        return ok;
    }

    void write(btrfs::BtrfsInode& n, Bytes& content, size_t largest) {
        const size_t from = random() % 4 ? random() % (content.size() + 1) : content.size() + random() % 40000;
        Bytes data(1 + random() % (random() % 3 ? largest : 3000));
        for (uint8_t& b : data) b = static_cast<uint8_t>(random());
        size_t wrote = 0;
        if (!worked(fs->write_file(n, from, data.data(), data.size(), &wrote))) return;
        CHECK(wrote > 0 && wrote <= data.size());
        data.resize(wrote); // less if free space is in small pieces
        if (content.size() < from + data.size()) content.resize(from + data.size());
        std::memcpy(content.data() + from, data.data(), data.size());
    }

    void step(size_t largest) {
        const unsigned what = random() % 100;
        if (what < 25) {
            const std::string path = new_name(), dir = path.substr(0, path.find_last_of('/') == std::string::npos ? 0 : path.find_last_of('/'));
            const std::string name = path.substr(dir.empty() ? 0 : dir.size() + 1);
            if (files.count(path) || dirs.count(path)) return;
            const bool is_dir = random() % 5 == 0;
            if (!worked(fs->create_entry(inode(dir).ino, name.data(), name.size(), is_dir ? 0040755 : 0100644, 0, 0, nullptr))) return;
            if (is_dir) dirs.insert(path);
            else files[path] = {};
        } else if (what < 60 && !files.empty()) {
            auto& [path, content] = *pick(files);
            btrfs::BtrfsInode n = inode(path);
            write(n, content, largest);
        } else if (what < 70 && !files.empty()) {
            auto& [path, content] = *pick(files);
            btrfs::BtrfsInode n = inode(path);
            const size_t size = random() % 4 ? random() % (content.size() + 1) : random() % 100000;
            if (worked(fs->truncate_file(n, size))) content.resize(size);
        } else if (what < 82 && !files.empty()) {
            const auto it = pick(files);
            btrfs::BtrfsInode n = inode(it->first);
            const bool keep = random() % 3 == 0;
            if (keep) disk.open.insert(n.ino);
            if (worked(fs->unlink_entry(it->first.data(), it->first.size()))) {
                if (keep) {
                    CHECK(fs->read_inode(n.ino, &n) && n.nlink == 0);
                    nameless.push_back({n, it->second});
                }
                files.erase(it);
            } else {
                disk.open.erase(n.ino);
            }
        } else if (what < 86 && dirs.size() > 1) {
            const std::string dir = *std::next(dirs.begin(), 1 + static_cast<long>(random() % (dirs.size() - 1)));
            const auto below = [&](const std::string& p) { return p.compare(0, dir.size() + 1, dir + "/") == 0; };
            bool empty = true;
            for (const auto& f : files) empty = empty && !below(f.first);
            for (const auto& d : dirs) empty = empty && !below(d);
            if (empty && worked(fs->unlink_entry(dir.data(), dir.size()))) dirs.erase(dir);
            else CHECK(empty || !worked(fs->unlink_entry(dir.data(), dir.size())));
        } else if (what < 94 && !files.empty()) {
            const std::string from = pick(files)->first, to = random() % 3 ? new_name() : pick(files)->first;
            if (from == to || dirs.count(to) || !worked(fs->rename_entry(from.data(), from.size(), to.data(), to.size()))) return;
            files[to] = std::move(files[from]);
            files.erase(from);
        } else if (!nameless.empty()) {
            const auto it = pick(nameless);
            if (random() % 2) return write(it->inode, it->content, largest);
            disk.open.erase(it->inode.ino);
            CHECK(fs->closed(it->inode.ino) && !fs->aborted);
            note_commit();
            nameless.erase(it);
        }
    }

    // Small files until there is no space for their items, and all removed again
    void fill() {
        const Bytes content(1200, 'x');
        std::vector<std::string> made;
        for (size_t tries = 0; tries < 20;) {
            const std::string dir = "fill" + std::to_string(made.size() / 100), path = dir + "/" + std::string(180, 'n') + std::to_string(made.size());
            btrfs::BtrfsInode n{};
            size_t wrote = 0;
            const bool there = fs->resolve_path(dir.data(), dir.size(), &n) || worked(fs->create_entry(fs->root_inode.ino, dir.data(), dir.size(), 0040755, 0, 0, &n));
            if (there && worked(fs->create_entry(n.ino, path.data() + dir.size() + 1, path.size() - dir.size() - 1, 0100644, 0, 0, &n))) {
                made.push_back(path);
                (void)worked(fs->write_file(n, 0, content.data(), content.size(), &wrote));
            } else {
                ++tries;
            }
            if (random() % 16 == 0) CHECK(fs->commit_transaction());
        }
        CHECK(made.size() > 1000);
        judge();
        CHECK(fs->commit_transaction());
        mount();
        std::shuffle(made.begin(), made.end(), random);
        for (const std::string& path : made) {
            CHECK(fs->unlink_entry(path.data(), path.size()));
            if (random() % 16 == 0) CHECK(fs->commit_transaction());
        }
        for (size_t i = 0; i <= made.size() / 100; ++i) {
            const std::string dir = "fill" + std::to_string(i);
            CHECK(fs->unlink_entry(dir.data(), dir.size()) || i == made.size() / 100);
        }
        CHECK(fs->commit_transaction());
        judge();
        std::printf("filled with %zu files\n", made.size());
    }

    // One file as large as it can get, also with the small pieces of free space, and the space back again
    void flood() {
        for (size_t before = 0, round = 0; round < 2; ++round) {
            Bytes content, data(3000000);
            btrfs::BtrfsInode n{};
            CHECK(fs->create_entry(fs->root_inode.ino, "flood", 5, 0100644, 0, 0, &n));
            size_t wrote = 0, less = 0;
            for (;; content.insert(content.end(), data.begin(), data.begin() + static_cast<long>(wrote)), less += wrote < data.size()) {
                for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i * 7 + content.size() / 4096);
                if (!worked(fs->write_file(n, content.size(), data.data(), data.size(), &wrote))) break;
            }
            compare(n, content);
            CHECK(less > 0 && content.size() > disk.data.size() / 8 && (round == 0 || content.size() > before / 10 * 9));
            before = content.size();
            judge();
            CHECK(fs->unlink_entry("flood", 5) && fs->commit_transaction());
            judge();
            std::printf("flooded with %zu bytes, %zu short writes\n", before, less);
        }
    }

    void run(size_t count, size_t largest) {
        const size_t judged = count / 8 + 1, often = random() % 2 ? 8 : 200;
        commit();
        committed = {fs->generation, files, dirs};
        for (done = 1; done <= count; ++done) {
            step(largest);
            if (done % judged == 0) judge(); // like a power cut in a transaction
            if (random() % often == 0) commit();
            if (random() % (count / 12 + 1) == 0) power_cut();
            if (random() % 400 == 0) {
                if (random() % 2) disk.open.clear(), nameless.clear(); // left behind as orphans
                if (nameless.empty()) {
                    commit();
                    mount();
                }
                compare_all();
            }
        }
        compare_all();
        disk.open.clear();
        nameless.clear();
        commit();
        mount();
        compare_all();
        commit();
        judge();
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 6) return 2;
    Fuzz f;
    f.image = argv[1];
    std::ifstream in(argv[1], std::ios::binary);
    f.disk.data.assign(std::istreambuf_iterator<char>(in), {});
    const stdfs::path tree = argv[2];
    for (const auto& e : stdfs::recursive_directory_iterator(tree)) {
        const std::string path = stdfs::relative(e.path(), tree);
        std::ifstream file(e.path(), std::ios::binary);
        if (e.is_directory()) f.dirs.insert(path);
        else f.files[path].assign(std::istreambuf_iterator<char>(file), {});
    }
    f.random.seed(static_cast<unsigned>(std::atoi(argv[3])));
    f.mount();
    f.groups = f.fs->chunks.size();
    f.compare_all();
    const std::string extra = argc > 6 ? argv[6] : "";
    if (extra == "fill") f.fill();
    f.run(static_cast<size_t>(std::atoi(argv[4])), static_cast<size_t>(std::atoi(argv[5])));
    if (extra == "flood") f.flood();

    // The files as they should be, for the comparison with what "btrfs restore" finds
    stdfs::remove_all(tree);
    stdfs::create_directories(tree);
    for (const std::string& d : f.dirs) stdfs::create_directories(tree / d);
    for (const auto& [path, content] : f.files) {
        std::ofstream(tree / path, std::ios::binary).write(reinterpret_cast<const char*>(content.data()), static_cast<std::streamsize>(content.size()));
    }
    size_t maps = 0;
    for (const auto& c : f.fs->chunks) maps += c.free_bitmaps;
    std::printf("%zu operations, %zu refused, %zu files, %zu superblocks spared, levels %u %u %u, generation %llu, %zu of %zu block groups new, %zu with bitmaps, %zu power cuts, %zu writes, %zu flushes\n",
                f.done - 1, f.refused, f.files.size(), f.copies, f.fs->fs_root.level, f.fs->extent_root.level, f.fs->csum_root.level,
                static_cast<unsigned long long>(f.fs->generation), f.fs->chunks.size() - f.groups, f.fs->chunks.size(), maps, f.cuts, f.disk.writes, f.disk.flushes);
}
