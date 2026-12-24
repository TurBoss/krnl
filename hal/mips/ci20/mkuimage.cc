// Wraps a raw kernel binary into a legacy U-Boot image for bootm
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

// Header of 64 bytes, all fields big endian (U-Boot include/image.h, struct legacy_img_hdr)
constexpr uint32_t kMagic = 0x27051956u;
constexpr uint8_t kOsLinux = 5, kArchMips = 5, kTypeKernel = 2, kCompNone = 0;
constexpr size_t kHeaderSize = 64, kNameSize = 32;

uint32_t crc32(const uint8_t* p, size_t n) {
    uint32_t crc = ~0u;
    for (size_t i = 0; i < n; ++i) {
        crc ^= p[i];
        for (int bit = 0; bit < 8; ++bit) crc = crc >> 1 ^ (crc & 1u ? 0xEDB88320u : 0u);
    }
    return ~crc;
}

void put_be32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 5) {
        fprintf(stderr, "usage: %s kernel.bin uImage load-address entry-address\n", argv[0]);
        return 2;
    }
    FILE* in = fopen(argv[1], "rb");
    if (!in) {
        perror(argv[1]);
        return 1;
    }
    std::vector<uint8_t> data;
    uint8_t buf[65536];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), in)) > 0;) data.insert(data.end(), buf, buf + n);
    fclose(in);
    if (data.empty()) {
        fprintf(stderr, "%s: empty\n", argv[1]);
        return 1;
    }

    uint8_t hdr[kHeaderSize] = {};
    put_be32(hdr + 0, kMagic);
    put_be32(hdr + 12, static_cast<uint32_t>(data.size()));
    put_be32(hdr + 16, static_cast<uint32_t>(strtoul(argv[3], nullptr, 0)));
    put_be32(hdr + 20, static_cast<uint32_t>(strtoul(argv[4], nullptr, 0)));
    put_be32(hdr + 24, crc32(data.data(), data.size()));
    hdr[28] = kOsLinux;
    hdr[29] = kArchMips;
    hdr[30] = kTypeKernel;
    hdr[31] = kCompNone;
    strncpy(reinterpret_cast<char*>(hdr + 32), "krnl", kNameSize - 1);
    put_be32(hdr + 4, crc32(hdr, sizeof(hdr))); // over the header with this field zero

    FILE* out = fopen(argv[2], "wb");
    if (!out) {
        perror(argv[2]);
        return 1;
    }
    const bool ok = fwrite(hdr, 1, sizeof(hdr), out) == sizeof(hdr) && fwrite(data.data(), 1, data.size(), out) == data.size();
    if (fclose(out) != 0 || !ok) {
        perror(argv[2]);
        return 1;
    }
    return 0;
}
