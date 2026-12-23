// vrtl: runs DOS programs, Linux and krnl in virtual machines of the kernel (VM86, AMD SVM, Intel VT-x)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "machine.h"

#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"

using namespace vrtl;

namespace {

int usage() {
    fputs("usage: vrtl [-m MiB] -kernel FILE [-append ARGS] [-initrd FILE]\n"
          "       vrtl FILE.com [ARGS]\n"
          "Runs a Linux bzImage or a Multiboot kernel with a serial console, or a DOS program.\n"
          "Ctrl-A x ends it.\n",
          stderr);
    return 2;
}

const char* stop_name(Machine::Stop s) {
    switch (s) {
    case Machine::Stop::kPowerOff: return "powered off";
    case Machine::Stop::kReset: return "reset";
    case Machine::Stop::kHalted: return "halted";
    case Machine::Stop::kQuit: return "ended";
    default: return "failed";
    }
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const char *kernel = nullptr, *append = "", *initrd = nullptr;
    unsigned long mib = 128;
    constexpr unsigned long kMinMib = 2, kMaxMib = 3072; // below the PCI hole
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i += 2) {
        if (i + 1 >= argc) return usage();
        const char* value = argv[i + 1];
        if (!strcmp(argv[i], "-kernel")) kernel = value;
        else if (!strcmp(argv[i], "-append")) append = value;
        else if (!strcmp(argv[i], "-initrd")) initrd = value;
        else if (!strcmp(argv[i], "-m")) {
            char* end = nullptr;
            mib = strtoul(value, &end, 10);
            if (*end || mib < kMinMib || mib > kMaxMib) {
                fprintf(stderr, "vrtl: -m takes %lu to %lu MiB\n", kMinMib, kMaxMib);
                return 2;
            }
        } else return usage();
    }
    if ((kernel == nullptr) == (i == argc)) return usage();

    Vm vm;
    Console console;
    if (!kernel) {
        Image program;
        if (!program.read(argv[i]) || !vm.create(kDosMemory)) return 1;
        console.open();
        const int code = run_dos(vm, console, program, argc - i - 1, argv + i + 1);
        return code < 0 ? 1 : code;
    }
    Image image, disk;
    if (!image.read(kernel) || (initrd && !disk.read(initrd)) || !vm.create(static_cast<uint64_t>(mib) << 20)) return 1;
    if (!(vm.caps().caps & abi::kVmCapProtected32)) {
        fprintf(stderr, "vrtl: %s cannot run protected mode, only DOS programs\n", abi::vm_backend_name(vm.caps().backend));
        return 1;
    }
    if (!load_kernel(vm, image, disk, append)) return 1;
    console.open();
    const Machine::Stop stop = Machine(vm, console).run();
    fprintf(stderr, "\r\nvrtl: guest %s\r\n", stop_name(stop));
    return stop == Machine::Stop::kError ? 1 : 0;
}
