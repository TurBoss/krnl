// vrtl: runs Linux and krnl in virtual machines of the kernel (AArch64 EL2)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "devices.h"
#include "machine.h"
#include "options.h"

#include "libc/signal.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"

using namespace vrtl;

namespace {

int usage(FILE* to) {
    fputs("usage: vrtl [OPTIONS] --kernel FILE\n"
          "Runs an AArch64 Linux image or an ELF kernel with a serial console. Ctrl-A x ends it.\n"
          "  -m, --memory MIB\n"
          "  -k, --kernel FILE\n"
          "  -a, --append ARGS               the command line of the kernel\n"
          "  -i, --initrd FILE\n"
          "      --smp CPUS                      up to 8 where the host has a GICv2\n"
          "  -d, --disk FILE[,ro]            an image or block device: a VirtIO disk\n"
          "      --share NAME=DIRECTORY[,ro]    by virtio-fs\n"
          "      --9p NAME=DIRECTORY[,ro]       by 9P\n"
          "      --net none|user|bridge=INTERFACE\n"
          "      --mac ADDRESS\n"
          "  -p, --publish [ADDRESS:]PORT:GUEST-PORT[/udp]\n"
          "      --vsock on|[ADDRESS:]PORT:GUEST-PORT\n"
          "      --sound auto|none           auto has a sound card if the host has one\n"
          "  -h, --help\n",
          to);
    return to == stdout ? 0 : 2;
}

constexpr option kOptions[] = {
    {"memory", required_argument, nullptr, 'm'}, {"help", no_argument, nullptr, 'h'},         {"kernel", required_argument, nullptr, 'k'},
    {"append", required_argument, nullptr, 'a'}, {"initrd", required_argument, nullptr, 'i'}, {"smp", required_argument, nullptr, 0},
    {"disk", required_argument, nullptr, 'd'},   {"share", required_argument, nullptr, 0},    {"9p", required_argument, nullptr, 0},
    {"net", required_argument, nullptr, 0},      {"mac", required_argument, nullptr, 0},      {"publish", required_argument, nullptr, 'p'},
    {"vsock", required_argument, nullptr, 0},    {"sound", required_argument, nullptr, 0},    {nullptr, 0, nullptr, 0},
};

} // namespace

extern "C" int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    constexpr unsigned long kMinMib = 16;
    abi::VmCaps caps{};
    // RAM is above all devices: up to the last address a guest has
    const unsigned long max_mib = Vm::query(caps) && caps.max_gpa > Machine::kRam + (kMinMib << 20) ? static_cast<unsigned long>((caps.max_gpa - Machine::kRam) >> 20) : kMinMib;
    const char *kernel = nullptr, *append = "", *initrd = nullptr;
    const unsigned long max_cpus = Machine::max_cpus(caps) ? Machine::max_cpus(caps) : 1;
    GuestSpec spec;
    unsigned long mib = 128, cpus = 1;
    const char *name = nullptr, *value = nullptr;
    for (int got; (got = next_option(argc, argv, kOptions, name, value)) != 0;) {
        if (got < 0) return 2;
        auto is = [&name](const char* option) { return !strcmp(name, option); };
        if (is("help")) return usage(stdout);
        if (is("kernel")) kernel = value;
        else if (is("append")) append = value;
        else if (is("initrd")) initrd = value;
        else if (spec.parse(name, value) || (is("memory") && parse_number(name, value, kMinMib, max_mib, mib)) || (is("smp") && parse_number(name, value, 1, max_cpus, cpus))) continue;
        else return bad_option(name, value), 2;
    }
    if (!kernel || optind != argc) return usage(stderr);
    if (!spec.net.valid()) return fputs("vrtl: the options of the network do not fit together\n", stderr), 2;

    Vm vm;
    Console console;
    Image image, ramdisk;
    if (!image.read(kernel) || (initrd && !ramdisk.read(initrd)) || !vm.create(static_cast<uint64_t>(mib) << 20, false, Machine::kRam)) return 1;
    Devices devices(Machine::kPciMemory, Machine::kPciIrq);
    if (!spec.add(vm, devices, static_cast<uint32_t>(cpus))) return 1;
    Machine machine(vm, console, devices.pci, static_cast<uint32_t>(cpus));
    if (!machine.load(image, ramdisk, append)) return 1;
    console.open();
    const Stop stop = machine.run();
    fprintf(stderr, "\r\nvrtl: guest %s\r\n", stop_name(stop));
    console.close();
    exit(stop == Stop::kError ? 1 : 0); // the threads of the devices still run
}
