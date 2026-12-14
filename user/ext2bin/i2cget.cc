// i2cget: read a byte, word or block from an I2C/SMBus device through i2c-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "i2c_client.h"

namespace {

void usage() {
    fprintf(stderr, "usage: i2cget [-y] [-f] BUS ADDR [CMD [MODE [LEN]]]\n"
                    "  MODE: b (byte data, default), w (word), s (SMBus block), i (I2C block), c (receive byte)\n"
                    "  append p for PEC (bp, wp, sp)\n");
}

} // namespace

extern "C" int main(int argc, char** argv) {
    bool force = false;
    const int i = i2ctool::options(argc, argv, &force);
    if (i < 0 || argc - i < 2) {
        usage();
        return 2;
    }
    long addr = 0, cmd = -1, len = 32;
    if (!i2ctool::parse_num(argv[i + 1], 0x03, 0x77, &addr) || (argc - i > 2 && !i2ctool::parse_num(argv[i + 2], 0, 0xff, &cmd))) {
        usage();
        return 2;
    }
    char mode = cmd < 0 ? 'c' : 'b';
    bool pec = false;
    if (argc - i > 3) {
        mode = argv[i + 3][0];
        pec = argv[i + 3][1] == 'p';
    }
    if (argc - i > 4 && !i2ctool::parse_num(argv[i + 4], 1, 32, &len)) {
        usage();
        return 2;
    }
    abi::I2cSmbusOp op;
    switch (mode) {
    case 'b': op = abi::I2cSmbusOp::kByteData; break;
    case 'w': op = abi::I2cSmbusOp::kWordData; break;
    case 's': op = abi::I2cSmbusOp::kBlockData; break;
    case 'i': op = abi::I2cSmbusOp::kI2cBlockData; break;
    case 'c': op = abi::I2cSmbusOp::kByte; break;
    default: usage(); return 2;
    }
    if (op != abi::I2cSmbusOp::kByte && cmd < 0) {
        usage();
        return 2;
    }
    const int fd = i2ctool::open_bus(argv[i]);
    if (fd < 0) return 1;
    abi::I2cReq r{};
    r.op = static_cast<uint16_t>(abi::I2cReqOp::kSmbus);
    r.flags = static_cast<uint16_t>((pec ? abi::kI2cReqPec : 0) | (force ? abi::kI2cReqForce : 0));
    r.addr = static_cast<uint16_t>(addr);
    r.read = 1;
    r.smbus = static_cast<uint8_t>(op);
    r.cmd = static_cast<uint8_t>(cmd < 0 ? 0 : cmd);
    r.len = op == abi::I2cSmbusOp::kI2cBlockData ? static_cast<uint16_t>(len) : 0;
    uint8_t out[abi::kI2cSmbusBlockMax + 2];
    size_t got = 0;
    const int32_t st = i2ctool::call(fd, r, nullptr, 0, out, sizeof(out), &got);
    close(fd);
    if (st < 0) {
        fprintf(stderr, "i2cget: read failed: %s\n", i2ctool::err_str(st));
        return 1;
    }
    if (op == abi::I2cSmbusOp::kWordData && got >= 2) {
        printf("0x%04x\n", out[0] | (out[1] << 8));
    } else if (op == abi::I2cSmbusOp::kBlockData || op == abi::I2cSmbusOp::kI2cBlockData) {
        for (size_t k = 0; k < got; ++k) printf("0x%02x%c", out[k], k + 1 == got ? '\n' : ' ');
        if (!got) printf("(empty)\n");
    } else if (got >= 1) {
        printf("0x%02x\n", out[0]);
    }
    return 0;
}
