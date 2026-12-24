// usr::ZstdCompressor against libzstd and our own decoder: random kinds of data, and any files; see scripts/test-btrfs.sh
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// usage: zstd_test [seed [file...]], with files it also measures

#include <zstd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>
#include <vector>

#include "usr/usr.h"

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

#include "common/compress.h"

namespace {

using Bytes = std::vector<uint8_t>;
constexpr size_t kMost = usr::ZstdCompressor::kMostInput;

#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
            std::exit(1);                                                \
        }                                                                \
    } while (0)

Bytes make_data(std::mt19937& random) {
    Bytes out(1 + random() % (random() % 3 ? 5000 : kMost));
    const unsigned kind = random() % 7, letters = 1 + random() % 256, far = 1 + random() % out.size();
    std::vector<Bytes> words(1 + random() % 300);
    for (Bytes& w : words) {
        w.resize(1 + random() % (random() % 9 ? 12 : 400));
        for (uint8_t& b : w) b = static_cast<uint8_t>(random() % letters);
    }
    for (size_t i = 0; i < out.size();) {
        if (kind == 0) out[i++] = static_cast<uint8_t>(random());
        else if (kind == 1) out[i++] = static_cast<uint8_t>(letters);
        else if (kind == 2) out[i++] = static_cast<uint8_t>(random() % letters & random() % letters); // some bytes are rare
        else if (kind == 3) out[i] = i >= far && random() % 200 ? out[i - far] : static_cast<uint8_t>(random()), ++i;
        else if (kind == 4) out[i] = static_cast<uint8_t>(i % 4 ? 0 : i / 4 * letters), ++i;
        else {
            const Bytes& w = words[random() % (kind == 5 ? words.size() : 1 + random() % words.size())];
            for (size_t k = 0; k < w.size() && i < out.size(); ++k) out[i++] = w[k];
        }
    }
    return out;
}

// Both decoders must give the data back; without enough room there is no result, and no write behind it.
size_t check(usr::ZstdCompressor& z, const Bytes& in, std::mt19937& random) {
    Bytes out(in.size() + 64), back(in.size());
    const size_t size = z.compress(in.data(), in.size(), out.data(), out.size());
    CHECK(size <= out.size());
    if (size == 0) return in.size();
    size_t got = 0;
    CHECK(ZSTD_getFrameContentSize(out.data(), size) == in.size());
    CHECK(ZSTD_decompress(back.data(), back.size(), out.data(), size) == in.size() && back == in);
    std::fill(back.begin(), back.end(), 0);
    CHECK(usr::decompress_zstd(out.data(), size, back.data(), back.size(), &got) && got == in.size() && back == in);
    const size_t less = random() % 2 ? size - 1 : random() % size;
    const std::unique_ptr<uint8_t[]> tight(new uint8_t[less]);
    const size_t again = z.compress(in.data(), in.size(), tight.get(), less);
    CHECK(again <= less && (again == 0 || (ZSTD_decompress(back.data(), back.size(), tight.get(), again) == in.size() && back == in)));
    return size;
}

void measure(usr::ZstdCompressor& z, const char* name) {
    std::ifstream file(name, std::ios::binary);
    const Bytes in(std::istreambuf_iterator<char>(file), {});
    if (in.empty()) return;
    Bytes out(ZSTD_compressBound(kMost)), back(kMost);
    using Clock = std::chrono::steady_clock;
    size_t sizes[3]{}, got = 0;
    double times[3]{}, unpack[2]{};
    ZSTD_CCtx* const theirs = ZSTD_createCCtx();
    for (size_t at = 0; at < in.size(); at += kMost) {
        const size_t n = std::min(kMost, in.size() - at);
        for (int i = 0; i < 3; ++i) { // ours, libzstd at levels 1 and 3
            const auto start = Clock::now();
            const size_t size = i == 0 ? z.compress(in.data() + at, n, out.data(), out.size()) : ZSTD_compressCCtx(theirs, out.data(), out.size(), in.data() + at, n, i == 1 ? 1 : 3);
            times[i] += std::chrono::duration<double>(Clock::now() - start).count();
            sizes[i] += size ? size : n;
            if (i || !size) continue;
            const auto ours = Clock::now();
            CHECK(usr::decompress_zstd(out.data(), size, back.data(), n, &got) && got == n && std::memcmp(back.data(), in.data() + at, n) == 0);
            unpack[0] += std::chrono::duration<double>(Clock::now() - ours).count();
            const auto lib = Clock::now();
            CHECK(ZSTD_decompress(back.data(), n, out.data(), size) == n && std::memcmp(back.data(), in.data() + at, n) == 0);
            unpack[1] += std::chrono::duration<double>(Clock::now() - lib).count();
        }
    }
    ZSTD_freeCCtx(theirs);
    const double mb = static_cast<double>(in.size()) / 1e6;
    std::printf("%s: %.1f MB, ours %.1f%% at %.0f MB/s, libzstd -1 %.1f%% at %.0f, -3 %.1f%% at %.0f; unpacked at %.0f MB/s, by libzstd at %.0f\n", name, mb,
                sizes[0] / mb / 1e4, mb / times[0], sizes[1] / mb / 1e4, mb / times[1], sizes[2] / mb / 1e4, mb / times[2], mb / unpack[0], mb / unpack[1]);
}

} // namespace

int main(int argc, char** argv) {
    usr::ZstdCompressor z;
    std::mt19937 random(argc > 1 ? static_cast<unsigned>(std::atoi(argv[1])) : 1u);
    if (argc > 2) {
        for (int i = 2; i < argc; ++i) measure(z, argv[i]);
        return 0;
    }
    size_t from = 0, to = 0, count = 0;
    for (; from < (60u << 20); ++count) {
        const Bytes in = make_data(random);
        from += in.size(), to += check(z, in, random);
    }
    uint8_t byte = 0, out[64]{};
    CHECK(z.compress(&byte, 0, out, sizeof(out)) == 0 && z.compress(&byte, 1, out, 5) == 0 && z.compress(out, sizeof(out), out, 0) == 0);
    std::printf("zstd: %zu buffers passed, %zu bytes to %zu\n", count, from, to);
}
