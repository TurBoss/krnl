// LUKS1 and LUKS2 headers: reading and checking them, and the way from a passphrase to the volume key
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// LUKS On-Disk Format Specification 1.2.3 and LUKS2 On-Disk Format Specification 1.1.5, gitlab.com/cryptsetup

#pragma once

#include "common/json.h"
#include "crypto/argon2.h"
#include "crypto/hmac.h"
#include "crypto/sha1.h"
#include "crypto/sha256.h"
#include "crypto/sha512.h"
#include "crypto/xts.h"
#include "abi/utf8.h"

namespace luks {

constexpr uint32_t kSector = 512, kBinary = 4096, kStripes = 4000; // the only number of stripes in use
constexpr uint32_t kSmallest = 16384, kLargest = 4u << 20;         // a LUKS2 header, binary part and JSON; powers of two
constexpr char kCipher[] = "aes-xts-plain64";

// Memory that is erased when it goes
class Secret {
public:
    Secret() = default;
    ~Secret() { reset(); }
    Secret(const Secret&) = delete;
    Secret& operator=(const Secret&) = delete;

    bool resize(size_t n) { // keeps what is there
        if (n > room_) {
            auto* q = static_cast<uint8_t*>(usr::malloc(2 * n));
            if (!q) return false;
            if (n_) __builtin_memcpy(q, p_, n_);
            const size_t keep = n_;
            reset();
            p_ = q, n_ = keep, room_ = 2 * n;
        }
        n_ = n;
        return true;
    }
    void reset() {
        if (p_) crypto::wipe(p_, room_);
        usr::free(p_);
        p_ = nullptr, n_ = room_ = 0;
    }
    uint8_t* data() { return p_; }
    const uint8_t* data() const { return p_; }
    size_t size() const { return n_; }

private:
    uint8_t* p_ = nullptr;
    size_t n_ = 0, room_ = 0;
};

enum class Hash : uint8_t { kNone, kSha1, kSha256, kSha512 };
constexpr const char* kHashNames[] = {"unknown", "sha1", "sha256", "sha512"};
enum class Kdf : uint8_t { kPbkdf2, kArgon2i, kArgon2id };
constexpr const char* kKdfNames[] = {"pbkdf2", "argon2i", "argon2id"};

// f(H*) with the class of the hash; false for kNone
template <class F> bool with_hash(Hash h, F&& f) {
    switch (h) {
    case Hash::kSha1: f(static_cast<crypto::Sha1*>(nullptr)); return true;
    case Hash::kSha256: f(static_cast<crypto::Sha256*>(nullptr)); return true;
    case Hash::kSha512: f(static_cast<crypto::Sha512*>(nullptr)); return true;
    default: return false;
    }
}
template <class P> using HashOf = __remove_pointer(P);

inline bool pbkdf2(Hash h, uint8_t* out, size_t out_len, const void* pass, size_t pass_len, const uint8_t* salt, size_t salt_len, uint32_t rounds) {
    return with_hash(h, [&](auto* t) { crypto::pbkdf2<HashOf<decltype(t)>>(out, out_len, pass, pass_len, salt, salt_len, rounds); });
}

// The anti-forensic splitter's diffusion H1: each piece of the size of the hash is replaced by its numbered hash.
template <class H> void diffuse(uint8_t* d, size_t n) {
    uint8_t index[4], h[H::kHash];
    for (uint32_t i = 0; n; ++i) {
        const size_t part = n < sizeof(h) ? n : sizeof(h);
        abi::wr_be32(index, i);
        H().update(index, sizeof(index)).update(d, part).final(h);
        __builtin_memcpy(d, h, part);
        d += part, n -= part;
    }
    crypto::wipe(h, sizeof(h));
}

// Hashes the first stripes into `d`, whose XOR with the last stripe is the key: the same for splitting and merging.
inline bool diffuse_stripes(Hash h, uint8_t* d, const uint8_t* stripes, size_t key_size) {
    __builtin_memset(d, 0, key_size);
    return with_hash(h, [&](auto* t) {
        for (uint32_t s = 0; s + 1 < kStripes; ++s) {
            for (size_t i = 0; i < key_size; ++i) d[i] ^= stripes[s * key_size + i];
            diffuse<HashOf<decltype(t)>>(d, key_size);
        }
    });
}

struct Bytes { uint32_t at = 0, n = 0; }; // in Volume::pool

struct Slot {
    uint32_t number = 0;
    uint32_t priority = 1;         // 0 is for explicit use only, 2 comes first
    const char* problem = nullptr; // why it cannot be used
    Kdf kdf = Kdf::kPbkdf2;
    Hash kdf_hash = Hash::kNone, af_hash = Hash::kNone;
    uint32_t iterations = 0, memory = 0, lanes = 0; // memory in KiB, for Argon2
    Bytes salt{};
    uint32_t key_size = 0, area_key = 0; // of the volume key and of the key that encrypts the area
    uint64_t area = 0;                   // position on the disk

    size_t area_bytes() const { return (static_cast<size_t>(key_size) * kStripes + kSector - 1) / kSector * kSector; }
};

struct Volume {
    uint32_t version = 0;
    char uuid[40]{}, label[48]{};
    uint64_t sequence = 0;
    bool other_copy = true;        // LUKS2: both copies of the header are good
    uint64_t offset = 0, size = 0, iv = 0; // of the data: bytes, bytes or 0 up to the end of the disk, units of 512 bytes
    uint32_t sector_size = kSector, key_size = 0;
    bool discards = false;
    Hash digest_hash = Hash::kNone;
    uint32_t digest_iterations = 0;
    Bytes digest_salt{}, digest{};
    usr::Vec<char> cipher{};
    usr::Vec<Slot> slots{};
    usr::Vec<uint8_t> pool{};
    usr::Vec<char> problem{}; // what is wrong with the header, or in a good one keeps the volume from being opened

    const uint8_t* bytes(Bytes b) const { return pool.data() + b.at; }
    bool fail(const char* text) {
        problem.clear();
        (void)problem.append(text, __builtin_strlen(text) + 1);
        return false;
    }
    bool refused() const { return !problem.empty(); }
    [[gnu::format(printf, 2, 3)]] void refuse(const char* pattern, ...) { // the first reason stays
        if (refused()) return;
        va_list ap;
        va_start(ap, pattern);
        abi::vformat([this](const char* s, size_t n) { (void)problem.append(s, n); }, pattern, ap);
        va_end(ap);
        (void)problem.push('\0');
    }
    bool add(Bytes& b, const uint8_t* p, size_t n) {
        b = {static_cast<uint32_t>(pool.size()), static_cast<uint32_t>(n)};
        return pool.append(p, n);
    }
};

inline bool terminated(const uint8_t* s, size_t room) {
    for (size_t i = 0; i < room; ++i) if (!s[i]) return true;
    return false;
}
inline Hash hash_named(const char* s) {
    for (uint8_t i = 1; i < 4; ++i) if (!__builtin_strcmp(s, kHashNames[i])) return static_cast<Hash>(i);
    return Hash::kNone;
}

// --- LUKS1 ---

inline bool parse1(const uint8_t* h, Volume& v) {
    constexpr uint32_t kHeader = 592, kDigest = 20, kSalt = 32, kEnabled = 0x00AC71F3, kDisabled = 0x0000DEAD;
    if (!terminated(h + 8, 32) || !terminated(h + 40, 32) || !terminated(h + 72, 32) || !terminated(h + 168, 40)) return v.fail("the header is damaged");
    const char *name = reinterpret_cast<const char*>(h + 8), *mode = reinterpret_cast<const char*>(h + 40), *hash = reinterpret_cast<const char*>(h + 72);
    __builtin_memcpy(v.uuid, h + 168, sizeof(v.uuid));
    (void)v.cipher.fmt("%s-%s", name, mode);
    if (!v.cipher.push('\0') || !v.add(v.digest, h + 112, kDigest) || !v.add(v.digest_salt, h + 132, kSalt)) return v.fail("no memory");
    v.offset = uint64_t{abi::rd_be32(h + 104)} * kSector;
    v.key_size = abi::rd_be32(h + 108);
    v.digest_hash = hash_named(hash);
    v.digest_iterations = abi::rd_be32(h + 164);
    if (!v.digest_iterations || !v.key_size) return v.fail("the header is damaged");
    if (!v.offset) v.refuse("the header is that of another device (detached)");
    if (__builtin_strcmp(v.cipher.data(), kCipher)) v.refuse("cipher %s is not supported, only %s", v.cipher.data(), kCipher);
    if (!crypto::AesXts::key_size_ok(v.key_size)) v.refuse("%s with a key of %u bits is not supported", v.cipher.data(), v.key_size * 8u);
    if (v.digest_hash == Hash::kNone) v.refuse("hash %s is not supported", hash);
    if (v.refused()) return true;
    for (uint32_t i = 0; i < 8; ++i) {
        const uint8_t* k = h + 208 + 48 * i;
        const uint32_t active = abi::rd_be32(k);
        if (active == kDisabled) continue;
        Slot s;
        s.number = i;
        s.kdf_hash = s.af_hash = v.digest_hash;
        s.iterations = abi::rd_be32(k + 4);
        s.area = uint64_t{abi::rd_be32(k + 40)} * kSector;
        s.key_size = s.area_key = v.key_size;
        if (active != kEnabled || !s.iterations || abi::rd_be32(k + 44) != kStripes || s.area < kHeader || s.area + s.area_bytes() > v.offset)
            return v.fail("a key slot is damaged");
        if (!v.add(s.salt, k + 8, kSalt) || !v.slots.push(s)) return v.fail("no memory");
    }
    return true;
}

// --- LUKS2 ---

inline bool from_base64(const usr::Json::Node* v, Volume& to, Bytes& out) {
    if (!v || v->type != usr::Json::Type::kString) return false;
    out = {static_cast<uint32_t>(to.pool.size()), 0};
    uint32_t acc = 0, have = 0, chars = 0, pads = 0;
    for (const char* s = v->text; s < v->text_end;) {
        const int c = usr::Json::take(s);
        const int x = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
        ++chars;
        if (c == '=') ++pads;
        if (pads && c == '=') continue;
        if (pads || x < 0) return false;
        acc = acc << 6 | static_cast<uint32_t>(x), have += 6;
        if (have < 8) continue;
        have -= 8;
        if (!to.pool.push(static_cast<uint8_t>(acc >> have))) return false;
    }
    out.n = static_cast<uint32_t>(to.pool.size()) - out.at;
    return out.n && chars % 4 == 0 && pads < 3 && pads * 2 == have && !(acc & ((1u << have) - 1));
}

inline void to_base64(usr::Vec<char>& out, const uint8_t* p, size_t n) {
    static constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t w = static_cast<uint32_t>(p[i]) << 16 | (i + 1 < n ? p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        for (size_t k = 0; k < 4; ++k) (void)out.push(i + k > n ? '=' : kDigits[w >> (18 - 6 * k) & 63]);
    }
}

class Metadata { // the JSON area
public:
    using Node = usr::Json::Node;
    using Type = usr::Json::Type;

    Metadata(Volume& v, uint64_t header) : v_(v), header_(header) {}

    bool parse(const char* text, size_t room) {
        size_t n = 0;
        while (n < room && text[n]) ++n;
        if (n == room || !j_.parse(text, n)) return v_.fail("the metadata is damaged");
        const Node* const root = j_.root();
        const Node *config = j_.get(root, "config"), *slots = j_.get(root, "keyslots"), *segments = j_.get(root, "segments"), *digests = j_.get(root, "digests");
        uint64_t json_size = 0;
        const Node* const objects[] = {config, slots, segments, digests};
        for (const Node* o : objects) if (!o || o->type != Type::kObject) return v_.fail("the metadata is incomplete");
        if (!usr::Json::number_text(j_.get(config, "json_size"), json_size) || json_size != header_ - kBinary ||
            !usr::Json::number_text(j_.get(config, "keyslots_size"), areas_) || areas_ % kBinary || areas_ > ~uint64_t{0} / 2)
            return v_.fail("the sizes in the metadata are wrong");
        static constexpr char kDiscards[] = "allow-discards";
        v_.discards = j_.lists(j_.get(config, "flags"), kDiscards, kDiscards + sizeof(kDiscards) - 1);
        const Node* needs = j_.get(config, "requirements"); // cryptsetup writes {"mandatory": [..]}, the specification has an array
        if (needs && needs->type == Type::kObject) needs = j_.get(needs, "mandatory");
        if (j_.get(config, "requirements") && (!needs || needs->type != Type::kArray)) return v_.fail("the requirements in the metadata are damaged");
        if (const Node* need = j_.first(needs)) v_.refuse("the volume needs \"%s\", which is not supported", print(need).data());

        const Node* const segment = j_.first(segments);
        if (!segment) {
            v_.refuse("the volume has no data segment");
            return true;
        }
        if (j_.next(segment)) v_.refuse("the volume has several segments, a re-encryption is not finished");
        return read_segment(segment) && read_digest(digests, segment, slots);
    }

private:
    bool read_segment(const Node* s) {
        const Node *size = j_.get(s, "size"), *cipher = j_.get(s, "encryption");
        if (!usr::Json::is(j_.get(s, "type"), "crypt")) {
            v_.refuse("segment type \"%s\" is not supported", print(j_.get(s, "type")).data());
            return true;
        }
        uint64_t sector = 0;
        if (!usr::Json::number_text(j_.get(s, "offset"), v_.offset) || !usr::Json::number_text(j_.get(s, "iv_tweak"), v_.iv) || !cipher ||
            !usr::Json::number(j_.get(s, "sector_size"), sector) || (!usr::Json::is(size, "dynamic") && (!usr::Json::number_text(size, v_.size) || !v_.size)))
            return v_.fail("the data segment is damaged");
        if ((sector != 512 && sector != 1024 && sector != 2048 && sector != 4096) || v_.offset % kSector || v_.size % sector) return v_.fail("the data segment is damaged");
        if (v_.offset && v_.offset < 2 * header_ + areas_) return v_.fail("the data overlaps the header");
        v_.sector_size = static_cast<uint32_t>(sector);
        v_.cipher = print(cipher);
        if (!v_.offset) v_.refuse("the header is that of another device (detached)");
        if (j_.get(s, "integrity")) v_.refuse("integrity protection is not supported");
        if (!usr::Json::is(cipher, kCipher)) v_.refuse("cipher %s is not supported, only %s", v_.cipher.data(), kCipher);
        return true;
    }

    bool read_digest(const Node* digests, const Node* segment, const Node* slots) {
        const Node* d = j_.first(digests);
        while (d && !j_.lists(j_.get(d, "segments"), segment->key, segment->key_end)) d = j_.next(d);
        if (!d) return v_.fail("the volume key has no digest");
        if (!usr::Json::is(j_.get(d, "type"), "pbkdf2")) {
            v_.refuse("digest type \"%s\" is not supported", print(j_.get(d, "type")).data());
            return true;
        }
        v_.digest_hash = hash_of(j_.get(d, "hash"));
        if (v_.digest_hash == Hash::kNone) v_.refuse("hash %s is not supported", print(j_.get(d, "hash")).data());
        if (!number32(j_.get(d, "iterations"), v_.digest_iterations) || !from_base64(j_.get(d, "salt"), v_, v_.digest_salt) ||
            !from_base64(j_.get(d, "digest"), v_, v_.digest) || v_.digest.n < 20)
            return v_.fail("the digest of the volume key is damaged");
        const Node* const members = j_.get(d, "keyslots");
        for (const Node* s = j_.first(slots); s; s = j_.next(s)) {
            uint64_t number = 0;
            if (!usr::Json::digits(s->key, s->key_end, number) || number > ~0u) return v_.fail("a key slot is damaged");
            if (!j_.lists(members, s->key, s->key_end)) continue; // of another key
            Slot slot;
            slot.number = static_cast<uint32_t>(number);
            slot.problem = read_slot(s, slot);
            if (!slot.problem && !v_.key_size) v_.key_size = slot.key_size;
            if (!slot.problem && slot.key_size != v_.key_size) slot.problem = "another key size";
            if (!v_.slots.push(slot)) return v_.fail("no memory");
        }
        return true;
    }

    // Returns what keeps the slot from being used.
    const char* read_slot(const Node* s, Slot& out) {
        const Node *area = j_.get(s, "area"), *kdf = j_.get(s, "kdf"), *af = j_.get(s, "af"), *priority = j_.get(s, "priority");
        uint64_t size = 0;
        uint32_t stripes = 0;
        if (priority) {
            uint64_t p = 0;
            if (!usr::Json::number(priority, p) || p > 2) return "damaged";
            out.priority = static_cast<uint32_t>(p);
        }
        if (!usr::Json::is(j_.get(s, "type"), "luks2")) return "unknown type";
        if (!number32(j_.get(s, "key_size"), out.key_size) || !number32(j_.get(area, "key_size"), out.area_key) || !number32(j_.get(af, "stripes"), stripes) ||
            !usr::Json::number_text(j_.get(area, "offset"), out.area) || !usr::Json::number_text(j_.get(area, "size"), size) ||
            !from_base64(j_.get(kdf, "salt"), v_, out.salt))
            return "damaged";
        if (!usr::Json::is(j_.get(area, "type"), "raw") || !usr::Json::is(j_.get(area, "encryption"), kCipher) || !crypto::AesXts::key_size_ok(out.area_key))
            return "unsupported encryption";
        if (!crypto::AesXts::key_size_ok(out.key_size)) return "unsupported key size";
        out.af_hash = hash_of(j_.get(af, "hash"));
        if (!usr::Json::is(j_.get(af, "type"), "luks1") || stripes != kStripes || out.af_hash == Hash::kNone) return "unsupported key splitting";
        const uint64_t areas = 2 * header_;
        if (out.area < areas || out.area % kSector || size > areas_ || out.area - areas > areas_ - size || size < out.area_bytes()) return "outside of the header";

        const Node* const type = j_.get(kdf, "type");
        if (usr::Json::is(type, "pbkdf2")) {
            out.kdf_hash = hash_of(j_.get(kdf, "hash"));
            if (!number32(j_.get(kdf, "iterations"), out.iterations)) return "damaged";
            return out.kdf_hash == Hash::kNone ? "unsupported hash" : nullptr;
        }
        out.kdf = usr::Json::is(type, "argon2i") ? Kdf::kArgon2i : Kdf::kArgon2id;
        if (out.kdf == Kdf::kArgon2id && !usr::Json::is(type, "argon2id")) return "unsupported key derivation";
        if (!number32(j_.get(kdf, "time"), out.iterations) || !number32(j_.get(kdf, "memory"), out.memory) || !number32(j_.get(kdf, "cpus"), out.lanes)) return "damaged";
        return crypto::Argon2{crypto::Argon2::kId, out.iterations, out.memory, out.lanes}.valid() ? nullptr : "damaged";
    }

    static bool number32(const Node* v, uint32_t& out) { // from 1
        uint64_t n = 0;
        if (!usr::Json::number(v, n) || !n || n > ~0u) return false;
        out = static_cast<uint32_t>(n);
        return true;
    }
    static Hash hash_of(const Node* v) {
        for (uint8_t i = 1; i < 4; ++i) if (usr::Json::is(v, kHashNames[i])) return static_cast<Hash>(i);
        return Hash::kNone;
    }
    // As a C string that a terminal can show
    static usr::Vec<char> print(const Node* v) {
        usr::Vec<char> text, out;
        if (v && v->type == Type::kString) usr::Json::each_byte(*v, [&](char c) { (void)text.push(c); });
        utf8::printable(text.data(), text.size(), [&](const char* c, size_t bytes) { (void)out.append(c, bytes); });
        if (!out.push('\0')) return {};
        return out;
    }

    Volume& v_;
    const uint64_t header_;
    uint64_t areas_ = 0;
    usr::Json j_;
};

inline bool checksum(Hash h, uint8_t* header, size_t size, uint8_t (&out)[64]) { // erases the one in the header
    __builtin_memset(header + 448, 0, 64);
    __builtin_memset(out, 0, sizeof(out));
    return with_hash(h, [&](auto* t) { HashOf<decltype(t)>().update(header, size).final(out); });
}

// Reads and checks one copy of the header; null in `out` if it is not good.
template <class Read> bool read_copy(Read&& read, uint64_t at, bool second, usr::Vec<uint8_t>& out) {
    out.clear();
    if (!out.resize(kBinary) || !read(at, out.data(), kBinary)) return false;
    const uint64_t size = abi::rd_be64(out.data() + 8);
    if (__builtin_memcmp(out.data(), second ? "SKUL\xba\xbe" : "LUKS\xba\xbe", 6) || abi::rd_be16(out.data() + 6) != 2) return false;
    if (size < kSmallest || size > kLargest || (size & (size - 1)) || (second && at != size) || abi::rd_be64(out.data() + 256) != at) return false;
    if (!terminated(out.data() + 24, 48) || !terminated(out.data() + 72, 32) || !terminated(out.data() + 168, 40)) return false;
    if (!out.resize(static_cast<size_t>(size)) || !read(at + kBinary, out.data() + kBinary, static_cast<size_t>(size) - kBinary)) return false;
    uint8_t want[64], have[64];
    __builtin_memcpy(want, out.data() + 448, sizeof(want));
    return checksum(hash_named(reinterpret_cast<const char*>(out.data() + 72)), out.data(), out.size(), have) && !__builtin_memcmp(want, have, sizeof(want));
}

// False, with the reason in v.problem, without a good header. `read(position, buffer, bytes)` returns whether all could be read.
template <class Read> bool load(Read&& read, Volume& v) {
    usr::Vec<uint8_t> first, second;
    if (!first.resize(kBinary)) return v.fail("no memory");
    if (!read(uint64_t{0}, first.data(), kBinary)) return v.fail("cannot read the header");
    const bool magic = !__builtin_memcmp(first.data(), "LUKS\xba\xbe", 6);
    const uint32_t version = abi::rd_be16(first.data() + 6);
    if (magic && version == 1) {
        v.version = 1;
        return parse1(first.data(), v);
    }
    const bool good = read_copy(read, 0, false, first);
    bool spare = false;
    if (good) spare = read_copy(read, first.size(), true, second) && second.size() == first.size();
    for (uint64_t at = kSmallest; !good && !spare && at <= kLargest; at *= 2) spare = read_copy(read, at, true, second);
    if (!good && !spare) return v.fail(magic && version != 2 ? "this version of LUKS is not known" : magic ? "both copies of the header are damaged" : "this is no LUKS volume");
    const auto sequence = [](const usr::Vec<uint8_t>& h) { return abi::rd_be64(h.data() + 16); };
    const usr::Vec<uint8_t>& h = good && (!spare || sequence(first) >= sequence(second)) ? first : second;
    v.version = 2;
    v.other_copy = good && spare;
    v.sequence = sequence(h);
    __builtin_memcpy(v.label, h.data() + 24, sizeof(v.label));
    __builtin_memcpy(v.uuid, h.data() + 168, sizeof(v.uuid));
    return Metadata(v, h.size()).parse(reinterpret_cast<const char*>(h.data()) + kBinary, h.size() - kBinary);
}

// --- Keys ---

// The key that encrypts the area of the slot. `argon2(parameters, out, len, pass, pass_len, salt, salt_len)` has the memory and the threads.
template <class Derive> bool slot_key(const Slot& s, const uint8_t* salt, const Secret& pass, Secret& out, Derive&& argon2) {
    if (!out.resize(s.area_key)) return false;
    if (s.kdf == Kdf::kPbkdf2) return pbkdf2(s.kdf_hash, out.data(), s.area_key, pass.data(), pass.size(), salt, s.salt.n, s.iterations);
    const crypto::Argon2 a{s.kdf == Kdf::kArgon2i ? crypto::Argon2::kI : crypto::Argon2::kId, s.iterations, s.memory, s.lanes};
    return argon2(a, out.data(), s.area_key, pass.data(), pass.size(), salt, s.salt.n);
}

inline bool digest_matches(const Volume& v, const Secret& key) {
    usr::Vec<uint8_t> have;
    return have.resize(v.digest.n) &&
           pbkdf2(v.digest_hash, have.data(), have.size(), key.data(), key.size(), v.bytes(v.digest_salt), v.digest_salt.n, v.digest_iterations) &&
           crypto::equal(have.data(), v.bytes(v.digest), have.size());
}

enum class Unlock { kOk, kWrongPass, kNoMemory, kReadError };

template <class Read, class Derive> Unlock unlock(Read&& read, const Volume& v, const Slot& s, const Secret& pass, Secret& key, Derive&& argon2) {
    Secret area_key, stripes;
    if (!stripes.resize(s.area_bytes()) || !key.resize(s.key_size)) return Unlock::kNoMemory;
    if (!read(s.area, stripes.data(), stripes.size())) return Unlock::kReadError;
    if (!slot_key(s, v.bytes(s.salt), pass, area_key, argon2)) return Unlock::kNoMemory;
    crypto::AesXts(area_key.data(), area_key.size()).decrypt(stripes.data(), stripes.data(), stripes.size(), kSector, 0);
    if (!diffuse_stripes(s.af_hash, key.data(), stripes.data(), s.key_size)) return Unlock::kNoMemory;
    for (size_t i = 0; i < s.key_size; ++i) key.data()[i] ^= stripes.data()[(kStripes - 1) * static_cast<size_t>(s.key_size) + i];
    if (digest_matches(v, key)) return Unlock::kOk;
    key.reset();
    return Unlock::kWrongPass;
}

// --- New volumes ---

struct Costs { uint32_t passes, memory, lanes, digest_iterations; }; // Argon2id of the key slot, memory in KiB; PBKDF2 of the digest

constexpr uint64_t kDataOffset = 16u << 20; // as cryptsetup has it

// Writes a LUKS2 volume with a random key in slot 0. All that was in front of the data is erased. Returns null or what failed.
// `write(position, data, bytes)`, `random(to, bytes)` and `argon2` as above
template <class Write, class Random, class Derive>
const char* create(Write&& write, Random&& random, uint32_t sector_size, const Costs& costs, const Secret& pass, Derive&& argon2) {
    constexpr uint32_t kHeader = kSmallest, kKey = 64, kSalt = 32, kDigest = 32;
    constexpr uint64_t kAreas = kDataOffset - 2 * kHeader;
    Secret key, area_key, area;
    Slot slot;
    slot.kdf = Kdf::kArgon2id;
    slot.iterations = costs.passes, slot.memory = costs.memory, slot.lanes = costs.lanes;
    slot.salt.n = kSalt;
    slot.key_size = slot.area_key = kKey;
    slot.area = 2 * kHeader;
    uint8_t salt[kSalt], digest_salt[kSalt], digest[kDigest], id[16];
    if (!key.resize(kKey) || !area.resize(slot.area_bytes())) return "no memory";
    if (!random(key.data(), kKey) || !random(area.data(), area.size()) || !random(salt, kSalt) || !random(digest_salt, kSalt) || !random(id, sizeof(id))) return "no random numbers";
    if (!slot_key(slot, salt, pass, area_key, argon2)) return "not enough memory for the key derivation";
    uint8_t* const last = area.data() + (kStripes - 1) * size_t{kKey};
    (void)diffuse_stripes(Hash::kSha256, last, area.data(), kKey);
    for (size_t i = 0; i < kKey; ++i) last[i] ^= key.data()[i];
    crypto::AesXts(area_key.data(), kKey).encrypt(area.data(), area.data(), area.size(), kSector, 0);
    (void)pbkdf2(Hash::kSha256, digest, kDigest, key.data(), kKey, digest_salt, kSalt, costs.digest_iterations);

    usr::Vec<char> j;
    const auto base64 = [&](const uint8_t* p, size_t n) { (void)j.push('"'), to_base64(j, p, n), (void)j.push('"'); };
    (void)j.fmt("{\"keyslots\":{\"0\":{\"type\":\"luks2\",\"key_size\":%u,\"af\":{\"type\":\"luks1\",\"stripes\":%u,\"hash\":\"sha256\"},", kKey, kStripes);
    (void)j.fmt("\"area\":{\"type\":\"raw\",\"offset\":\"%u\",\"size\":\"%u\",\"encryption\":\"%s\",\"key_size\":%u},",
                2 * kHeader, static_cast<uint32_t>((slot.area_bytes() + kBinary - 1) / kBinary * kBinary), kCipher, kKey);
    (void)j.fmt("\"kdf\":{\"type\":\"argon2id\",\"time\":%u,\"memory\":%u,\"cpus\":%u,\"salt\":", costs.passes, costs.memory, costs.lanes);
    base64(salt, kSalt);
    (void)j.fmt("}}},\"tokens\":{},\"segments\":{\"0\":{\"type\":\"crypt\",\"offset\":\"%u\",\"size\":\"dynamic\",\"iv_tweak\":\"0\",\"encryption\":\"%s\",\"sector_size\":%u}},",
                static_cast<uint32_t>(kDataOffset), kCipher, sector_size);
    (void)j.fmt("\"digests\":{\"0\":{\"type\":\"pbkdf2\",\"keyslots\":[\"0\"],\"segments\":[\"0\"],\"hash\":\"sha256\",\"iterations\":%u,\"salt\":", costs.digest_iterations);
    base64(digest_salt, kSalt);
    (void)j.fmt(",\"digest\":");
    base64(digest, kDigest);
    (void)j.fmt("}},\"config\":{\"json_size\":\"%u\",\"keyslots_size\":\"%u\"}}", kHeader - kBinary, static_cast<uint32_t>(kAreas));

    usr::Vec<uint8_t> h, blank;
    if (j.failed() || !blank.resize(1u << 16)) return "no memory";
    for (uint64_t at = 0; at < kDataOffset; at += blank.size()) if (!write(at, blank.data(), blank.size())) return "cannot write";
    if (!write(slot.area, area.data(), area.size())) return "cannot write";
    for (uint32_t copy = 2; copy-- > 0;) { // the first copy last, as it makes the volume
        const uint32_t at = copy * kHeader;
        h.clear();
        if (!h.resize(kHeader) || !random(h.data() + 104, 64)) return "no random numbers";
        __builtin_memcpy(h.data(), at ? "SKUL\xba\xbe" : "LUKS\xba\xbe", 6);
        abi::wr_be16(h.data() + 6, 2);
        abi::wr_be64(h.data() + 8, kHeader);
        abi::wr_be64(h.data() + 16, 1);
        __builtin_memcpy(h.data() + 72, "sha256", 6);
        char* u = reinterpret_cast<char*>(h.data()) + 168;
        for (size_t i = 0; i < sizeof(id); ++i) { // a random UUID, version 4
            const unsigned b = i == 6 ? (id[i] & 15) | 0x40 : i == 8 ? (id[i] & 63) | 0x80 : id[i];
            if (i == 4 || i == 6 || i == 8 || i == 10) *u++ = '-';
            *u++ = "0123456789abcdef"[b >> 4], *u++ = "0123456789abcdef"[b & 15];
        }
        abi::wr_be64(h.data() + 256, at);
        __builtin_memcpy(h.data() + kBinary, j.data(), j.size());
        uint8_t sum[64];
        (void)checksum(Hash::kSha256, h.data(), h.size(), sum);
        __builtin_memcpy(h.data() + 448, sum, sizeof(sum));
        if (!write(at, h.data(), h.size())) return "cannot write";
    }
    return nullptr;
}

} // namespace luks
