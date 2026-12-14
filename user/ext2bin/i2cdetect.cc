// i2cdetect: list I2C adapters, show functionality, or scan a bus for responding devices
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "i2c_client.h"

namespace {

void usage() {
    fprintf(stderr, "usage: i2cdetect -l\n"
                    "       i2cdetect -F BUS\n"
                    "       i2cdetect [-y] [-a] [-q|-r] BUS [FIRST LAST]\n"
                    "  default probes like Linux: read byte at 0x30-0x37 and 0x50-0x5f, quick write elsewhere\n");
}

int list_adapters() {
    if (i2ctool::cat_text("/dev/i2c/ctl")) return 0;
    fprintf(stderr, "i2cdetect: cannot open /dev/i2c/ctl (is i2c-srv running?)\n");
    return 1;
}

struct FuncName {
    uint32_t    bit;
    const char* name;
};

constexpr FuncName kFuncs[] = {
    {abi::kI2cFuncI2c, "I2C"},
    {abi::kI2cFunc10BitAddr, "10-bit addressing"},
    {abi::kI2cFuncSmbusPec, "SMBus PEC"},
    {abi::kI2cFuncHostNotify, "SMBus Host Notify"},
    {abi::kI2cFuncQuick, "SMBus Quick Command"},
    {abi::kI2cFuncWriteByte, "SMBus Send Byte"},
    {abi::kI2cFuncReadByte, "SMBus Receive Byte"},
    {abi::kI2cFuncWriteByteData, "SMBus Write Byte"},
    {abi::kI2cFuncReadByteData, "SMBus Read Byte"},
    {abi::kI2cFuncWriteWordData, "SMBus Write Word"},
    {abi::kI2cFuncReadWordData, "SMBus Read Word"},
    {abi::kI2cFuncProcCall, "SMBus Process Call"},
    {abi::kI2cFuncWriteBlockData, "SMBus Block Write"},
    {abi::kI2cFuncReadBlockData, "SMBus Block Read"},
    {abi::kI2cFuncBlockProcCall, "SMBus Block Process Call"},
    {abi::kI2cFuncWriteI2cBlock, "I2C Block Write"},
    {abi::kI2cFuncReadI2cBlock, "I2C Block Read"},
};

int show_funcs(int fd) {
    abi::I2cAdapterInfo inf{};
    const int32_t st = i2ctool::info(fd, &inf);
    if (st < 0) {
        fprintf(stderr, "i2cdetect: %s\n", i2ctool::err_str(st));
        return 1;
    }
    printf("Functionalities implemented by %s:\n", inf.name);
    for (const FuncName& f : kFuncs) printf("%-32s %s\n", f.name, (inf.func & f.bit) ? "yes" : "no");
    return 0;
}

bool protected_addr(long a) {
    return (a >= 0x50 && a <= 0x57) || (a >= 0x30 && a <= 0x37);
}

} // namespace

extern "C" int main(int argc, char** argv) {
    bool all = false, quick = false, readb = false, funcs = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; ++i) {
        for (const char* p = argv[i] + 1; *p; ++p) {
            switch (*p) {
            case 'l': return list_adapters();
            case 'F': funcs = true; break;
            case 'a': all = true; break;
            case 'q': quick = true; break;
            case 'r': readb = true; break;
            case 'y': break;
            default: usage(); return 2;
            }
        }
    }
    if (i >= argc || (quick && readb)) {
        usage();
        return 2;
    }
    const int fd = i2ctool::open_bus(argv[i]);
    if (fd < 0) return 1;
    if (funcs) {
        const int rc = show_funcs(fd);
        close(fd);
        return rc;
    }
    long first = all ? 0x00 : 0x08, last = all ? 0x7f : 0x77;
    if (i + 2 < argc + 0 && (!i2ctool::parse_num(argv[i + 1], 0, 0x7f, &first) || !i2ctool::parse_num(argv[i + 2], first, 0x7f, &last))) {
        usage();
        close(fd);
        return 2;
    }
    abi::I2cAdapterInfo inf{};
    const uint32_t func = i2ctool::info(fd, &inf) == 0 ? inf.func : 0;
    printf("     0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f\n");
    for (long row = 0; row < 0x80; row += 16) {
        printf("%02lx:", row);
        for (long a = row; a < row + 16; ++a) {
            if (a < first || a > last) {
                printf("   ");
                continue;
            }
            // Protected (SPD/SWP) addresses are only ever probed with a read.
            const bool use_read = readb || protected_addr(a) || (!quick && ((a >= 0x30 && a <= 0x37) || (a >= 0x50 && a <= 0x5f)));
            int32_t st;
            if (use_read && (func & abi::kI2cFuncReadByte)) {
                uint8_t b = 0;
                st = i2ctool::smbus(fd, static_cast<uint16_t>(a), true, abi::I2cSmbusOp::kByte, 0, 0, nullptr, 0, &b, 1, nullptr);
            } else if (!use_read && (func & abi::kI2cFuncQuick)) {
                st = i2ctool::smbus(fd, static_cast<uint16_t>(a), false, abi::I2cSmbusOp::kQuick, 0, 0, nullptr, 0, nullptr, 0, nullptr);
            } else {
                printf("   ");
                continue;
            }
            if (st >= 0) printf(" %02lx", a);
            else if (st == abi::kI2cErrBusy) printf(" UU");
            else printf(" --");
        }
        printf("\n");
    }
    close(fd);
    return 0;
}
