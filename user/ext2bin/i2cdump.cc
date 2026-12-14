// i2cdump: dump the 256 registers of an I2C/SMBus device through i2c-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "i2c_client.h"

namespace {

void usage() {
    fprintf(stderr, "usage: i2cdump [-y] [-f] BUS ADDR [MODE]\n"
                    "  MODE: b (byte data, default), w (word data), i (I2C block), c (consecutive receive byte)\n"
                    "  c on a protected address needs -f (root) for the pointer reset\n");
}

} // namespace

extern "C" int main(int argc, char** argv) {
    bool force = false;
    const int i = i2ctool::options(argc, argv, &force);
    long addr = 0;
    if (i < 0 || argc - i < 2 || argc - i > 3 || !i2ctool::parse_num(argv[i + 1], 0x03, 0x77, &addr)) {
        usage();
        return 2;
    }
    const char mode = argc - i == 3 ? argv[i + 2][0] : 'b';
    if (mode != 'b' && mode != 'w' && mode != 'i' && mode != 'c') {
        usage();
        return 2;
    }
    const int fd = i2ctool::open_bus(argv[i]);
    if (fd < 0) return 1;
    const uint16_t a = static_cast<uint16_t>(addr);
    // valid[] marks registers that were read successfully.
    uint8_t data[256], valid[256];
    memset(valid, 0, sizeof(valid));
    if (mode == 'c') {
        // Receive byte continues from the device's internal pointer; set it to 0 first.
        const uint16_t fl = force ? abi::kI2cReqForce : 0;
        if (i2ctool::smbus(fd, a, false, abi::I2cSmbusOp::kByte, 0, fl, nullptr, 0, nullptr, 0, nullptr) < 0) {
            fprintf(stderr, "i2cdump: cannot reset the address pointer (protected address?)\n");
        }
        for (int r = 0; r < 256; ++r) {
            valid[r] = i2ctool::smbus(fd, a, true, abi::I2cSmbusOp::kByte, 0, 0, nullptr, 0, &data[r], 1, nullptr) >= 0;
        }
    } else if (mode == 'i') {
        for (int r = 0; r < 256; r += 32) {
            abi::I2cReq q{};
            q.op = static_cast<uint16_t>(abi::I2cReqOp::kSmbus);
            q.addr = a;
            q.read = 1;
            q.smbus = static_cast<uint8_t>(abi::I2cSmbusOp::kI2cBlockData);
            q.cmd = static_cast<uint8_t>(r);
            q.len = 32;
            size_t got = 0;
            if (i2ctool::call(fd, q, nullptr, 0, data + r, 32, &got) >= 0) memset(valid + r, 1, got);
        }
    } else if (mode == 'w') {
        printf("     0,8  1,9  2,a  3,b  4,c  5,d  6,e  7,f\n");
        for (int row = 0; row < 256; row += 8) {
            printf("%02x: ", row);
            for (int r = row; r < row + 8; ++r) {
                uint8_t w[2];
                if (i2ctool::smbus(fd, a, true, abi::I2cSmbusOp::kWordData, static_cast<uint8_t>(r), 0, nullptr, 0, w, 2, nullptr) >= 0) {
                    printf("%04x ", w[0] | (w[1] << 8));
                } else {
                    printf("XXXX ");
                }
            }
            printf("\n");
        }
        close(fd);
        return 0;
    } else {
        for (int r = 0; r < 256; ++r) {
            valid[r] = i2ctool::smbus(fd, a, true, abi::I2cSmbusOp::kByteData, static_cast<uint8_t>(r), 0, nullptr, 0, &data[r], 1, nullptr) >= 0;
        }
    }
    close(fd);
    printf("     0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f    0123456789abcdef\n");
    for (int row = 0; row < 256; row += 16) {
        printf("%02x: ", row);
        for (int r = row; r < row + 16; ++r) {
            if (valid[r]) printf("%02x ", data[r]);
            else printf("XX ");
        }
        printf("   ");
        for (int r = row; r < row + 16; ++r) {
            const uint8_t c = data[r];
            fputc(!valid[r] ? 'X' : (c == 0x00 || c == 0xff) ? '.' : (c < 32 || c >= 127) ? '?' : c, stdout);
        }
        printf("\n");
    }
    return 0;
}
