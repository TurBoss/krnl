// Random reads, writes, pulled disks, write errors and power cuts on logical volumes that Linux made, against a model of what each
// sector may have. The disks have a cache that is lost with the power.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
//   raid_test <seed> <steps> <end> <image>...     end: clean, degraded:<disk> (that one is left behind), crash, or
//   mirror for volumes of that type: Linux has to decide about a disk that was missing, so they do not become complete
// The images are changed as the disks are at the end. Prints a line "volume <name> <hash>" with what Linux has to find.

#include "blk-srv/lvm2.h"
#include "common/klog.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void  free(void* p) { std::free(p); }
void* realloc(void* p, size_t n) { return std::realloc(p, n); }
void  init_heap(abi::IoRing*) {}
} // namespace usr

namespace {

constexpr size_t kSector = 512;
using Sector = std::array<uint8_t, kSector>;

abi::IoRing g_ring{};
std::mt19937_64 g_random;
uint64_t g_errors = 0; // transfers that were made to fail in this step
uint64_t g_step = 0, g_now = 1000000;
bool g_verbose = false, g_mirror = false;

uint64_t below(uint64_t n) { return g_random() % n; }
bool chance(uint32_t percent) { return below(100) < percent; }

[[noreturn]] void fail(const std::string& what) {
    std::printf("FAIL at step %llu: %s\n", static_cast<unsigned long long>(g_step), what.c_str());
    std::_Exit(1);
}

struct Disk {
    // A new one each time the disk is plugged in, so that use of an old one is noticed
    struct Port {
        blk::BlkDev dev{};
        Disk* disk = nullptr;
    };
    std::string path;
    std::vector<uint8_t> data;
    std::unordered_map<uint64_t, Sector> cache;
    std::unique_ptr<Port> port;
    std::set<uint64_t> unreadable;
    int writes_until_error = -1; // from then on all fail
    bool one_error = false;

    static Disk* of(blk::BlkDev* dev) { return reinterpret_cast<Port*>(dev)->disk; }

    bool transfer(bool write, uint64_t lba, uint8_t* buf, size_t len) {
        if (!port || len % kSector || lba * kSector + len > data.size()) return false;
        if (write && writes_until_error >= 0 && writes_until_error-- == 0) {
            writes_until_error = one_error ? -1 : 0;
            ++g_errors;
            return false;
        }
        for (size_t i = 0; i < len / kSector; ++i) {
            const uint64_t at = lba + i;
            if (write) {
                std::memcpy(cache[at].data(), buf + i * kSector, kSector);
                unreadable.erase(at);
                continue;
            }
            if (unreadable.count(at)) return false;
            const auto it = cache.find(at);
            std::memcpy(buf + i * kSector, it != cache.end() ? it->second.data() : &data[at * kSector], kSector);
        }
        return true;
    }
    bool sync() {
        if (!port || writes_until_error == 0) return false;
        lose_cache(100);
        return true;
    }
    void lose_cache(uint32_t percent_written) {
        for (const auto& [at, sector] : cache) if (chance(percent_written)) std::memcpy(&data[at * kSector], sector.data(), kSector);
        cache.clear();
    }
    void plug() {
        port = std::make_unique<Port>();
        port->disk = this;
        blk::BlkDev& d = port->dev;
        d.name = "test";
        d.sectors = data.size() / kSector;
        d.sector_size = kSector;
        d.max_copy_bytes = d.max_dma_bytes = 65536;
        d.read_sector = [](blk::BlkDev* s, abi::IoRing&, uint64_t lba, char* out, size_t len) { return of(s)->transfer(false, lba, reinterpret_cast<uint8_t*>(out), len); };
        d.write_sector = [](blk::BlkDev* s, abi::IoRing&, uint64_t lba, const char* in, size_t len) {
            return of(s)->transfer(true, lba, reinterpret_cast<uint8_t*>(const_cast<char*>(in)), len);
        };
        d.sync = [](blk::BlkDev* s, abi::IoRing&) { return of(s)->sync(); };
        d.io_direct_sg = [](blk::BlkDev* s, abi::IoRing&, bool write, uint64_t lba, const blk::SgSeg* segs, size_t n) {
            for (size_t i = 0; i < n; lba += segs[i++].byte_len / kSector)
                if (!of(s)->transfer(write, lba, reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(segs[i].phys_addr)), segs[i].byte_len)) return false;
            return true;
        };
    }
    void unplug() {
        lose_cache(static_cast<uint32_t>(below(3) * 50));
        port.reset();
        writes_until_error = -1;
    }
};

// What the sectors of a volume may have. Version 0 is what was there at the start.
struct Model {
    std::vector<uint8_t> first;
    std::map<uint64_t, std::set<uint32_t>> now, later; // reads now, and after the power was off; all others have version 0
    uint32_t versions = 0;
    uint64_t traced = ~uint64_t{0};

    static std::set<uint32_t>& of(std::map<uint64_t, std::set<uint32_t>>& m, uint64_t sector) {
        auto [it, made] = m.try_emplace(sector);
        if (made) it->second.insert(0);
        return it->second;
    }
    static void pattern(uint8_t* out, uint64_t sector, uint32_t version) {
        uint64_t x = sector * 0x9e3779b97f4a7c15u ^ version * 0xff51afd7ed558ccdu, words[kSector / 8] = {sector | uint64_t{0xabcd} << 48, version};
        for (size_t i = 2; i < kSector / 8; ++i) x = x * 6364136223846793005u + 1442695040888963407u, words[i] = x ^ x >> 29;
        std::memcpy(out, words, kSector);
    }
    bool is(const uint8_t* data, uint64_t sector, uint32_t version) const {
        uint8_t want[kSector];
        if (!version) return std::memcmp(data, &first[sector * kSector], kSector) == 0;
        pattern(want, sector, version);
        return std::memcmp(data, want, kSector) == 0;
    }
    // The version that was read, or -1
    int64_t check(const uint8_t* data, uint64_t sector) {
        const auto it = now.find(sector);
        if (it == now.end()) return is(data, sector, 0) ? 0 : -1;
        for (const uint32_t v : it->second) if (is(data, sector, v)) return v;
        return -1;
    }
    void wrote(uint64_t sector, uint32_t version, bool ok) {
        if (sector == traced) std::printf("%llu: traced sector: version %u %s\n", static_cast<unsigned long long>(g_step), version, ok ? "written" : "refused");
        if (ok) of(now, sector) = {version};
        else of(now, sector).insert(version);
        of(later, sector).insert(version);
    }
    void synced() {
        later = now;
        if (traced != ~uint64_t{0}) std::printf("%llu: traced sector: synced\n", static_cast<unsigned long long>(g_step));
    }
    void power_cut() { now = later; }
};

std::vector<std::unique_ptr<Disk>> g_disks;
std::map<std::string, Model> g_models;
std::vector<blk::BlkDev*> g_volumes;
std::set<std::string> g_redundant;

uint32_t disk_number(const blk::BlkDev* dev) {
    for (uint32_t i = 0; i < g_disks.size(); ++i) if (g_disks[i]->port && &g_disks[i]->port->dev == dev) return i;
    return 99;
}

std::string state(const blk::BlkDev* v) {
    usr::Vec<char> text;
    return blk::lvm_describe(v, disk_number, text) ? std::string(text.data(), text.size()) : "";
}

bool complete(const blk::BlkDev* v) {
    const std::string s = state(v);
    return s.empty() || (s.find("state=complete") != s.npos && s.find("sync=") == s.npos);
}

blk::BlkDev* find_volume(const std::string& name) {
    for (blk::BlkDev* v : g_volumes) if (name == v->name) return v;
    return nullptr;
}

void say(const std::string& what) {
    if (!g_verbose) return;
    std::printf("%llu: %s\n", static_cast<unsigned long long>(g_step), what.c_str());
    for (const blk::BlkDev* v : g_volumes) if (const std::string s = state(v); !s.empty()) std::printf("    %s: %s\n", v->name, s.c_str());
}

void probe() {
    std::vector<blk::PvSource> pvs;
    for (const auto& d : g_disks) if (d->port) pvs.push_back({&d->port->dev, 0, d->port->dev.sectors, kSector});
    usr::Vec<blk::BlkDev*> found;
    (void)blk::discover_lvm2(g_ring, pvs.data(), pvs.size(), found, g_volumes.data(), g_volumes.size());
    for (blk::BlkDev* v : found) g_volumes.push_back(v);
}

// Else a disk that is out may alone have the newest data, and no other can know that.
bool all_redundant_alive() {
    for (const std::string& name : g_redundant) if (!find_volume(name)) return false;
    return true;
}

void pull(size_t number) {
    Disk& d = *g_disks[number];
    d.lose_cache(static_cast<uint32_t>(below(3) * 50));
    const std::unique_ptr<Disk::Port> old = std::move(d.port); // transfers fail from here on
    for (size_t i = 0; i < g_volumes.size();) {
        blk::BlkDev* const v = g_volumes[i];
        if (blk::lvm_detach(v, g_ring, &old->dev)) {
            ++i;
            continue;
        }
        g_models[v->name].power_cut();
        v->release(v, g_ring);
        g_volumes.erase(g_volumes.begin() + static_cast<ptrdiff_t>(i));
    }
    d.writes_until_error = -1;
}

void power_cut() {
    for (blk::BlkDev* v : g_volumes) v->release(v, g_ring);
    g_volumes.clear();
    for (const auto& d : g_disks) d->unplug(), d->unreadable.clear(); // with unreadable superblocks it would be as if a disk was missing
    for (auto& [name, m] : g_models) m.power_cut();
}

bool transfer(blk::BlkDev* v, bool write, uint64_t sector, uint8_t* buf, size_t len) {
    if (v->io_direct_sg && chance(50)) {
        const size_t cut = below(len / kSector) * kSector;
        const blk::SgSeg segs[2] = {{reinterpret_cast<uintptr_t>(buf), static_cast<uint32_t>(cut ? cut : len)}, {reinterpret_cast<uintptr_t>(buf + cut), static_cast<uint32_t>(len - cut)}};
        if (v->io_direct_sg(v, g_ring, write, sector, segs, cut ? 2 : 1)) return true; // else it is repeated as blk-srv does
    }
    return write ? v->write_sector && v->write_sector(v, g_ring, sector, reinterpret_cast<char*>(buf), len) : v->read_sector(v, g_ring, sector, reinterpret_cast<char*>(buf), len);
}

// A parity that was in doubt when the disk went: what depends on it is refused.
bool doubtful(const blk::BlkDev* v) { return state(v).find("doubtful=") != std::string::npos; }

bool errors_pending() {
    if (g_errors) return true;
    for (const auto& d : g_disks) if (d->writes_until_error >= 0 || !d->unreadable.empty()) return true;
    return false;
}

void write_some(blk::BlkDev* v) {
    Model& m = g_models[v->name];
    static uint64_t next = 0;
    std::vector<uint8_t> buf((1 + below(chance(20) ? 128 : 16)) * kSector);
    const uint64_t n = buf.size() / kSector, at = (chance(40) ? next : chance(50) ? below(200) : below(v->sectors)) % (v->sectors - n + 1);
    const uint32_t version = ++m.versions;
    for (uint64_t i = 0; i < n; ++i) Model::pattern(&buf[i * kSector], at + i, version);
    const bool ok = transfer(v, true, at, buf.data(), buf.size());
    for (uint64_t i = 0; i < n; ++i) m.wrote(at + i, version, ok);
    if (!ok && !errors_pending() && !doubtful(v)) fail(std::string("write to ") + v->name + " refused: " + state(v));
    next = at + n;
}

void read_at(blk::BlkDev* v, uint64_t at, size_t n) {
    Model& m = g_models[v->name];
    std::vector<uint8_t> buf(n * kSector);
    if (!transfer(v, false, at, buf.data(), buf.size())) {
        if (!errors_pending() && !doubtful(v)) fail(std::string("read of ") + v->name + " at " + std::to_string(at) + " refused: " + state(v));
        return;
    }
    for (uint64_t i = 0; i < n; ++i) {
        if (m.check(&buf[i * kSector], at + i) >= 0) continue;
        uint64_t words[2];
        std::memcpy(words, &buf[i * kSector], sizeof(words));
        std::string may;
        for (const uint32_t x : Model::of(m.now, at + i)) may += " " + std::to_string(x);
        fail(std::string(v->name) + " sector " + std::to_string(at + i) + " has version " + std::to_string(words[1]) + ", not" + may + ": " + state(v));
    }
}

void sync(blk::BlkDev* v) {
    if (v->sync(v, g_ring)) g_models[v->name].synced();
    else if (!errors_pending() && !doubtful(v)) fail(std::string("sync of ") + v->name + " refused: " + state(v));
}

void work(uint64_t steps) {
    for (; steps; --steps) {
        uint64_t wait = ~uint64_t{0};
        for (const blk::BlkDev* v : g_volumes) wait = std::min(wait, blk::lvm_next_work(v, g_now));
        if (wait == ~uint64_t{0}) return;
        g_now += wait + 100;
        for (blk::BlkDev* v : g_volumes) blk::lvm_work(v, g_ring, g_now);
    }
}

// All disks are there and work: all volumes have to come, and to become complete.
void recover() {
    g_errors = 0;
    for (const auto& d : g_disks) d->writes_until_error = -1, d->unreadable.clear();
    for (const auto& d : g_disks) if (!d->port) d->plug();
    probe();
    for (const auto& [name, m] : g_models) if (!find_volume(name)) fail(name + " is not there with all disks");
    for (blk::BlkDev* v : g_volumes) {
        write_some(v);
        if (!blk::lvm_resync(v, g_ring)) fail(std::string("no resynchronization of ") + v->name);
    }
    work(100000);
    for (blk::BlkDev* v : g_volumes) if (!complete(v)) fail(std::string(v->name) + " does not become complete: " + state(v));
}

// Afterwards each sector has one version, that of all legs.
void read_all() {
    for (blk::BlkDev* v : g_volumes) {
        Model& m = g_models[v->name];
        std::vector<uint8_t> buf(65536);
        for (uint64_t at = 0; at < v->sectors; at += buf.size() / kSector) {
            read_at(v, at, buf.size() / kSector);
            if (!v->read_sector(v, g_ring, at, reinterpret_cast<char*>(buf.data()), buf.size())) fail("read refused");
            for (uint64_t i = 0; i < buf.size() / kSector; ++i) if (m.now.count(at + i)) m.now[at + i] = {static_cast<uint32_t>(m.check(&buf[i * kSector], at + i))};
        }
        sync(v);
    }
}

void random_step() {
    const uint64_t what = below(1000);
    if (g_volumes.empty() || what < 4) {
        size_t out = 0;
        for (const auto& d : g_disks) out += !d->port;
        if (out || g_volumes.empty()) {
            for (const auto& d : g_disks) if (!d->port) d->plug();
            probe();
            say("all plugged in");
        }
        return;
    }
    blk::BlkDev* const v = g_volumes[below(g_volumes.size())];
    if (what < 550) return write_some(v);
    if (what < 800) {
        const uint64_t n = 1 + below(64);
        return read_at(v, chance(50) ? below(200) : below(v->sectors - n + 1), n);
    }
    if (what < 860) return sync(v);
    if (what < 930) return work(1 + below(chance(20) ? 500 : 20));
    if (what < 945) { // one disk comes back
        for (const auto& d : g_disks) {
            if (d->port) continue;
            d->plug();
            if (all_redundant_alive()) break;
        }
        probe();
        say("disk plugged in");
        return;
    }
    const size_t number = below(g_disks.size());
    Disk& d = *g_disks[number];
    if (what < 960) {
        size_t out = 0;
        for (const auto& o : g_disks) out += !o->port;
        if (!d.port || (out && chance(80))) return;
        pull(number);
        say("disk " + std::to_string(number) + " pulled");
    } else if (what < 966) {
        d.writes_until_error = static_cast<int>(below(10));
        d.one_error = chance(50);
        say("disk " + std::to_string(number) + " will have a write error");
    } else if (what < 970) {
        for (uint64_t at = 2048 + below(d.data.size() / kSector - 4096), n = 1 + below(4000); n; --n, ++at) d.unreadable.insert(at);
        say("disk " + std::to_string(number) + " has unreadable sectors");
    } else if (what < 975) { // the errors end
        for (const auto& o : g_disks) o->unreadable.clear(), o->writes_until_error = -1;
        for (blk::BlkDev* o : g_volumes) (void)blk::lvm_resync(o, g_ring);
        say("errors gone");
    } else if (what < 985) {
        const bool all = chance(60) || !all_redundant_alive();
        std::set<size_t> stale;
        bool whole = true;
        for (const blk::BlkDev* o : g_volumes) whole = whole && complete(o);
        for (size_t i = 0; i < g_disks.size() && !all; ++i) if (!g_disks[i]->port) stale.insert(i);
        power_cut();
        const size_t missing = stale.empty() && whole && !all ? below(g_disks.size()) : g_disks.size();
        for (size_t i = 0; i < g_disks.size(); ++i) if (i != missing && !stale.count(i)) g_disks[i]->plug();
        probe();
        say("power cut");
        if (missing < g_disks.size() || !stale.empty() || errors_pending()) return;
        for (const auto& [name, m] : g_models) if (!find_volume(name)) fail(name + " is not there with all disks after a power cut");
    } else if (what < 987 && !g_mirror) {
        recover();
        read_all();
        say("all complete");
    }
}

uint64_t hash(blk::BlkDev* v) {
    uint64_t h = 1469598103934665603u, words[8192];
    for (uint64_t at = 0; at < v->sectors; at += 128) {
        if (!v->read_sector(v, g_ring, at, reinterpret_cast<char*>(words), sizeof(words))) fail("read refused at the end");
        for (const uint64_t w : words) h = (h ^ w) * 1099511628211u;
    }
    return h;
}

// Both legs are used without the other: from then on neither may count as the good one.
void apart() {
    const auto start = [](const std::vector<size_t>& with) {
        power_cut();
        for (const size_t i : with) g_disks[i]->plug();
        probe();
        for (blk::BlkDev* v : g_volumes) {
            const uint64_t before = g_models[v->name].versions;
            for (int i = 0; i < 20; ++i) write_some(v);
            sync(v);
            say(std::string(v->name) + " written from version " + std::to_string(before));
        }
        return g_volumes.size();
    };
    std::vector<size_t> others{0};
    for (size_t i = 2; i < g_disks.size(); ++i) others.push_back(i);
    if (!start(others)) fail("no volume starts with its first leg");
    std::set<std::string> first, both;
    for (const blk::BlkDev* v : g_volumes) first.insert(v->name);
    g_models.clear();
    (void)start({1});
    for (const blk::BlkDev* v : g_volumes) if (first.count(v->name)) both.insert(v->name);
    if (both.empty()) fail("no volume starts with its second leg");
    power_cut();
    for (const auto& d : g_disks) d->plug();
    probe();
    for (const blk::BlkDev* v : g_volumes) if (both.count(v->name)) fail(std::string(v->name) + " is used, though its legs differ: " + state(v));
    power_cut();
    std::printf("raid_test: %zu volumes refused after use of each leg without the other: ok\n", both.size());
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 5) return std::fprintf(stderr, "raid_test <seed> <steps> clean|degraded:<disk>|crash|mirror|apart <image>...\n"), 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_random.seed(std::strtoull(argv[1], nullptr, 0));
    const uint64_t steps = std::strtoull(argv[2], nullptr, 0);
    const std::string end = argv[3];
    g_mirror = end == "mirror";
    g_verbose = std::getenv("V") != nullptr;
    if (g_verbose) usr::g_klog_sink = [](const char* text, size_t n) { std::printf("    klog: %.*s\n", static_cast<int>(n), text); };
    usr::ring_init(g_ring);
    for (int i = 4; i < argc; ++i) {
        auto d = std::make_unique<Disk>();
        d->path = argv[i];
        FILE* f = std::fopen(argv[i], "rb");
        if (!f || std::fseek(f, 0, SEEK_END)) return std::perror(argv[i]), 2;
        d->data.resize(static_cast<size_t>(std::ftell(f)));
        std::rewind(f);
        if (std::fread(d->data.data(), 1, d->data.size(), f) != d->data.size()) return std::perror(argv[i]), 2;
        std::fclose(f);
        d->plug();
        g_disks.push_back(std::move(d));
    }
    probe();
    for (blk::BlkDev* v : g_volumes) {
        if (!state(v).empty()) g_redundant.insert(v->name);
        std::printf("%s: %llu sectors %s\n", v->name, static_cast<unsigned long long>(v->sectors), state(v).c_str());
        Model& m = g_models[v->name];
        if (const char* t = std::getenv("T")) // <volume>,<sector>
            if (const char* comma = std::strchr(t, ','); comma && std::string(t, static_cast<size_t>(comma - t)) == v->name) m.traced = std::strtoull(comma + 1, nullptr, 0);
        m.first.resize(v->sectors * kSector);
        for (uint64_t at = 0; at < v->sectors; at += 128)
            if (!v->read_sector(v, g_ring, at, reinterpret_cast<char*>(&m.first[at * kSector]), 65536)) fail("read refused at the start");
    }
    if (g_volumes.empty()) fail("no volumes");
    if (end == "apart") return apart(), 0;
    for (g_step = 1; g_step <= steps; ++g_step) {
        g_errors = 0;
        random_step();
        for (blk::BlkDev* v : g_volumes) if (const uint64_t at = g_models[v->name].traced; at < v->sectors) read_at(v, at, 1);
    }

    if (!g_mirror) {
        recover();
        read_all();
    }
    if (end == "clean") {
        work(100000);
    } else if (end.rfind("degraded:", 0) == 0) {
        pull(std::strtoul(end.c_str() + 9, nullptr, 0));
        for (int i = 0; i < 500 && !g_volumes.empty(); ++i) write_some(g_volumes[below(g_volumes.size())]);
        for (blk::BlkDev* v : g_volumes) sync(v);
    } else if (end == "crash") {
        for (int i = 0; i < 200; ++i) write_some(g_volumes[below(g_volumes.size())]);
        for (blk::BlkDev* v : g_volumes) sync(v);
    } else if (g_mirror) {
        g_errors = 0;
        for (const auto& d : g_disks) d->writes_until_error = -1, d->unreadable.clear();
        for (const auto& d : g_disks) if (!d->port) d->plug();
        probe();
        for (const auto& [name, m] : g_models) if (!find_volume(name)) fail(name + " is not there with all disks");
        work(100000);
        for (blk::BlkDev* v : g_volumes) for (uint64_t at = 0; at < v->sectors; at += 128) read_at(v, at, 128);
    }
    for (blk::BlkDev* v : g_volumes) {
        std::printf("volume %s %016llx %s\n", v->name, static_cast<unsigned long long>(hash(v)), state(v).c_str());
        if (end != "crash" && !blk::lvm_quiesce(v, g_ring)) fail("it does not become quiet");
        v->release(v, g_ring);
    }
    g_volumes.clear();
    for (const auto& d : g_disks) {
        d->lose_cache(end == "crash" ? 50 : 100);
        FILE* f = std::fopen(d->path.c_str(), "r+b");
        if (!f || std::fwrite(d->data.data(), 1, d->data.size(), f) != d->data.size() || std::fclose(f)) return std::perror(d->path.c_str()), 2;
    }
    std::printf("raid_test: %llu steps, seed %s: ok\n", static_cast<unsigned long long>(steps), argv[1]);
    return 0;
}
