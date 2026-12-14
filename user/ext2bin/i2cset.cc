// i2cset: write bytes, words or blocks to an I2C/SMBus device through i2c-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "i2c_client.h"

namespace {

void usage() {
    fprintf(stderr, "usage: i2cset [-y] [-f] BUS ADDR CMD [VALUE...] [MODE]\n"
                    "  MODE: b (byte data, default; several values go to CMD, CMD+1, ...), w (word),\n"
                    "        s (SMBus block of all values), i (I2C block of all values), c (send CMD byte)\n"
                    "  append p for PEC; -f overrides the SPD write protection (root only)\n");
}

} // namespace

extern "C" int main(int argc, char** argv) {
    bool force = false;
    const int i = i2ctool::options(argc, argv, &force);
    if (i < 0 || argc - i < 3) {
        usage();
        return 2;
    }
    long addr = 0, cmd = 0;
    if (!i2ctool::parse_num(argv[i + 1], 0x03, 0x77, &addr) || !i2ctool::parse_num(argv[i + 2], 0, 0xff, &cmd)) {
        usage();
        return 2;
    }
    int nvals = argc - i - 3;
    char mode = 0;
    bool pec = false;
    if (nvals > 0) {
        const char* last = argv[argc - 1];
        if (last[0] >= 'a' && last[0] <= 'z' && (!last[1] || (last[1] == 'p' && !last[2]))) {
            mode = last[0];
            pec = last[1] == 'p';
            --nvals;
        }
    }
    if (!mode) mode = nvals ? 'b' : 'c';
    const long vmax = mode == 'w' ? 0xffff : 0xff;
    uint8_t* vals = static_cast<uint8_t*>(malloc(static_cast<size_t>(nvals) * 2 + 1));
    if (!vals) return 1;
    for (int k = 0; k < nvals; ++k) {
        long v = 0;
        if (!i2ctool::parse_num(argv[i + 3 + k], 0, vmax, &v)) {
            fprintf(stderr, "i2cset: invalid value '%s'\n", argv[i + 3 + k]);
            free(vals);
            return 2;
        }
        vals[2 * k] = static_cast<uint8_t>(v);
        vals[2 * k + 1] = static_cast<uint8_t>(v >> 8);
    }
    const bool block = mode == 's' || mode == 'i';
    if ((mode == 'c' && nvals) || (mode != 'c' && !nvals) || (mode == 'w' && nvals != 1) ||
        (block && nvals > static_cast<int>(abi::kI2cSmbusBlockMax)) || !(mode == 'b' || mode == 'w' || mode == 'c' || block)) {
        usage();
        free(vals);
        return 2;
    }
    const int fd = i2ctool::open_bus(argv[i]);
    if (fd < 0) {
        free(vals);
        return 1;
    }
    const uint16_t flags = static_cast<uint16_t>((pec ? abi::kI2cReqPec : 0) | (force ? abi::kI2cReqForce : 0));
    int32_t st = 0;
    if (mode == 'c') {
        st = i2ctool::smbus(fd, static_cast<uint16_t>(addr), false, abi::I2cSmbusOp::kByte, static_cast<uint8_t>(cmd), flags,
                            nullptr, 0, nullptr, 0, nullptr);
    } else if (mode == 'w') {
        st = i2ctool::smbus(fd, static_cast<uint16_t>(addr), false, abi::I2cSmbusOp::kWordData, static_cast<uint8_t>(cmd),
                            flags, vals, 2, nullptr, 0, nullptr);
    } else if (block) {
        for (int k = 0; k < nvals; ++k) vals[k] = vals[2 * k];
        st = i2ctool::smbus(fd, static_cast<uint16_t>(addr), false,
                            mode == 's' ? abi::I2cSmbusOp::kBlockData : abi::I2cSmbusOp::kI2cBlockData,
                            static_cast<uint8_t>(cmd), flags, vals, static_cast<size_t>(nvals), nullptr, 0, nullptr);
    } else {
        for (int k = 0; k < nvals && st >= 0 && cmd + k <= 0xff; ++k) {
            st = i2ctool::smbus(fd, static_cast<uint16_t>(addr), false, abi::I2cSmbusOp::kByteData,
                                static_cast<uint8_t>(cmd + k), flags, &vals[2 * k], 1, nullptr, 0, nullptr);
            // EEPROM write cycle (tWR) before the next byte.
            if (st >= 0 && nvals > 1) usleep(5000);
        }
    }
    close(fd);
    free(vals);
    if (st < 0) {
        fprintf(stderr, "i2cset: write failed: %s\n", i2ctool::err_str(st));
        return 1;
    }
    return 0;
}
