// fsck.exfat: checks and repairs exFAT file systems
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/block_dev.h"
#include "fs/fat.h"
#include "fsck_exfat.h"
#include "libc/getopt.h"
#include "libc/time.h"

extern "C" int main(int argc, char** argv) {
    bool repair = false, save = false, is_wrong = false;
    for (int c; (c = getopt(argc, argv, "anpyfh")) != -1;) {
        if (c == 'n') repair = false;
        else if (c == 'a' || c == 'p' || c == 'y') repair = true;
        else if (c == 'f') save = true;
        else is_wrong = true;
    }
    if (is_wrong || argc - optind != 1) {
        fprintf(stderr, "usage: fsck.exfat [-n | -y] [-f] device\n"
                        "  -n: only check, as without an option; -y, -a, -p: repair\n"
                        "  -f: a repair keeps lost clusters as files FSCKnnnn.REC\n");
        return usr::kFsckUsage;
    }
    usr::BlockDev d;
    if (!d.open_or_tell("fsck.exfat", argv[optind], repair)) return usr::kFsckFailed;
    const usr::VolumeIo io = d.io();
    uint16_t day = 0, second = 0;
    fat::encode_time(static_cast<uint64_t>(time(nullptr)), &day, &second);
    exfat::Checker c{io, repair, save, static_cast<uint32_t>(day) << 16 | second};
    int status = c.run();
    if (!d.finish() && repair) status = usr::kFsckFailed;
    if (status == usr::kFsckDamaged && !repair) printf("use fsck.exfat -y to repair it\n");
    return status;
}
