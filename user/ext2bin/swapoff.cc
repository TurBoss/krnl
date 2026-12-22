// swapoff: disable active swap space and page swapped pages back into RAM
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/errno.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/sys/swap.h"

extern "C" int main(int argc, char** argv) {
    const char* path = (argc >= 2 && strcmp(argv[1], "-a") != 0) ? argv[1] : "";
    if (swapoff(path) != 0) {
        fprintf(stderr, "swapoff: failed (errno=%d)\n", errno);
        return 1;
    }
    return 0;
}
