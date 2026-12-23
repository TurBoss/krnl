// Encrypted volumes: a disk or partition seen through AES-XTS as another disk
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "blk-srv/crypt.h"

#include "crypto/xts.h"

namespace blk {
namespace {

constexpr char kPrefix[] = "crypt:";
constexpr uint32_t kMost = 262144; // the largest request of a client

struct CryptDev {
    BlkDev dev{};
    BlkDev* const lower;
    const uint64_t start; // sectors of the lower device
    const uint64_t iv;
    const uint32_t unit;  // bytes that are encrypted as one
    const crypto::AesXts xts;
    usr::Vec<char> name{};
    DmaMem dma{};                // ciphertext on its way, for drivers that do DMA
    usr::Vec<uint8_t> bounce{};  // the same for the others, only for writing

    CryptDev(const PvSource& on, const abi::BlkCryptMap& map, uint64_t first, const uint8_t* key)
        : lower(on.dev), start(first), iv(map.iv), unit(map.sector_size), xts(key, map.key_len) {}

    uint64_t below(uint64_t sector) const { return start + sector * (dev.sector_size / lower->sector_size); }

    bool io(abi::IoRing& ring, bool write, uint64_t sector, uint8_t* buf, size_t len) {
        const uint32_t ss = dev.sector_size;
        if (len % ss || (dev.sectors && (sector > dev.sectors || len / ss > dev.sectors - sector))) return false;
        const size_t most = dma.bytes ? dma.bytes : bounce.size();
        for (size_t n; len; buf += n, len -= n, sector += n / ss) {
            n = len < most ? len : most;
            const uint64_t number = iv + sector * (ss / 512u);
            if (!dma.bytes) {
                auto* to = reinterpret_cast<char*>(write ? bounce.data() : buf);
                if (write) xts.encrypt(bounce.data(), buf, n, unit, number);
                if (!(write ? lower->write_sector(lower, ring, below(sector), to, n) : lower->read_sector(lower, ring, below(sector), to, n))) return false;
                if (!write) xts.decrypt(buf, buf, n, unit, number);
                continue;
            }
            auto* at = reinterpret_cast<uint8_t*>(dma.va);
            if (write) xts.encrypt(at, buf, n, unit, number);
            const DirectReq request{write, below(sector), dma.pa, static_cast<uint32_t>(n), 0};
            blk_mb();
            const bool ok = lower->io_direct_batch(lower, ring, &request, 1);
            blk_mb();
            if (!ok) return false;
            if (!write) xts.decrypt(buf, at, n, unit, number);
        }
        return true;
    }
};

CryptDev* crypt(BlkDev* dev) { return reinterpret_cast<CryptDev*>(dev); }

bool crypt_read(BlkDev* self, abi::IoRing& ring, uint64_t sector, char* buf, size_t len) {
    return crypt(self)->io(ring, false, sector, reinterpret_cast<uint8_t*>(buf), len);
}
bool crypt_write(BlkDev* self, abi::IoRing& ring, uint64_t sector, const char* buf, size_t len) {
    return crypt(self)->io(ring, true, sector, reinterpret_cast<uint8_t*>(const_cast<char*>(buf)), len);
}
bool crypt_sync(BlkDev* self, abi::IoRing& ring) {
    BlkDev* const lower = crypt(self)->lower;
    return !lower->sync || lower->sync(lower, ring);
}
bool crypt_discard(BlkDev* self, abi::IoRing& ring, uint64_t sector, uint64_t count) {
    BlkDev* const lower = crypt(self)->lower;
    return lower->discard(lower, ring, crypt(self)->below(sector), count * (self->sector_size / lower->sector_size));
}
bool crypt_media_changed(BlkDev* self) {
    BlkDev* const lower = crypt(self)->lower;
    return lower->media_changed(lower);
}
void crypt_release(BlkDev* self, abi::IoRing& ring) {
    crypt(self)->dma.free(ring);
    usr::destroy(crypt(self)); // erases the keys
}

bool good_name(const usr::Vec<char>& name) {
    for (char c : name)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '+' || c == '.')) return false;
    return !name.empty() && name[0] != '.';
}

} // namespace

BlkDev* open_crypt(abi::IoRing& ring, const PvSource& on, const char* request, size_t len, int32_t* error) {
    *error = abi::kErrInval;
    abi::BlkCryptMap map; // copied, as the client can still write to the request
    if (len < sizeof(map)) return nullptr;
    __builtin_memcpy(&map, request, sizeof(map));
    const size_t rest = len - sizeof(map);
    if (!crypto::AesXts::key_size_ok(map.key_len) || map.key_len > rest || map.name_len != rest - map.key_len || map.name_len >= abi::kPathMax / 2) return nullptr;
    usr::Vec<char> name;
    if (!name.append(request + sizeof(map) + map.key_len, map.name_len)) return *error = abi::kErrNoMem, nullptr;
    if (!good_name(name)) return nullptr;

    const uint32_t below = on.dev->sector_size, unit = map.sector_size, ss = unit > below ? unit : below;
    if (unit < 512u || unit > 4096u || (unit & (unit - 1u)) || ss > 4096u || ss % below) return nullptr;
    if (on.sector_count > ~uint64_t{0} / below) return nullptr;
    const uint64_t room = on.sector_count * below;
    if (map.offset % below || map.offset >= room || map.size > room - map.offset || map.size % ss) return nullptr;
    const uint64_t sectors = (map.size ? map.size : room - map.offset) / ss;
    if (!sectors) return nullptr;

    *error = abi::kErrNoMem;
    void* memory = usr::malloc(sizeof(CryptDev));
    if (!memory) return nullptr;
    auto* c = new (memory) CryptDev(on, map, on.start_lba + map.offset / below, reinterpret_cast<const uint8_t*>(request) + sizeof(map));
    for (uint32_t n = on.dev->max_dma_bytes < kMost ? on.dev->max_dma_bytes : kMost; on.dev->io_direct_batch && n >= ss; n /= 2u)
        if (c->dma.alloc(ring, n / ss * ss, kDma32)) break;
    const uint32_t copy = on.dev->max_copy_bytes / ss * ss;
    if ((!c->dma.bytes && !c->bounce.resize(copy > ss ? copy : ss)) || !c->name.append(kPrefix, sizeof(kPrefix) - 1u) ||
        !c->name.append(name.data(), name.size()) || !c->name.push('\0')) {
        crypt_release(&c->dev, ring);
        return nullptr;
    }
    BlkDev& d = c->dev;
    d.name = c->name.data();
    d.sector_size = ss;
    if (map.size || on.dev->sectors || on.sector_count != ~uint64_t{0} / below) d.sectors = sectors; // else as unknown as that of the disk
    d.max_copy_bytes = kMost;
    d.read_sector = crypt_read;
    if (on.dev->write_sector) d.write_sector = crypt_write;
    d.sync = crypt_sync;
    if ((map.flags & abi::kCryptDiscards) && on.dev->discard) d.discard = crypt_discard;
    if (on.dev->media_changed) d.media_changed = crypt_media_changed;
    d.release = crypt_release;
    *error = abi::kErrOk;
    return &d;
}

bool is_crypt_dev(const BlkDev* dev) { return dev && dev->read_sector == crypt_read; }

bool crypt_uses(const BlkDev* dev, const BlkDev* lower) {
    return is_crypt_dev(dev) && reinterpret_cast<const CryptDev*>(dev)->lower == lower;
}

} // namespace blk
