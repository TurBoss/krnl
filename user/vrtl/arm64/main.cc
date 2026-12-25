// vrtl: runs AArch64 kernels (EL2) and DOS programs (x86 interpreter + RIR ARM64 JIT)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "devices.h"
#include "machine.h"
#include "options.h"
#include "../x86/dos.h"
#include "../x86/term_screen.h"
#include "../x86/vga_screen.h"

#include "libc/signal.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"

using namespace vrtl;

namespace {

int usage(FILE* to) {
    fputs("usage: vrtl [OPTIONS] --kernel FILE\n"
          "       vrtl [OPTIONS] PROGRAM [ARGS]\n"
          "Runs an AArch64 Linux image or ELF kernel (EL2), or a DOS program via the x86 interpreter and RIR JIT.\n"
          "Ctrl-A x ends it.\n"
          "  -m, --memory MIB\n"
          "      --no-jit                    interpret x86 code, do not translate it with RIR\n"
          "      --jit-stats                 print x86 RIR JIT translation counts on exit\n"
          "  -k, --kernel FILE\n"
          "  -a, --append ARGS               the command line of the kernel\n"
          "  -i, --initrd FILE\n"
          "      --smp CPUS                      up to 8 where the host has a GICv2\n"
          "  -d, --disk FILE[,ro]            an image or block device: a VirtIO disk or INT 13h hard disk\n"
          "      --share NAME=DIRECTORY[,ro]    by virtio-fs\n"
          "      --9p NAME=DIRECTORY[,ro]       by 9P\n"
          "      --net none|user|bridge=INTERFACE\n"
          "      --mac ADDRESS\n"
          "  -p, --publish [ADDRESS:]PORT:GUEST-PORT[/udp]\n"
          "      --vsock on|[ADDRESS:]PORT:GUEST-PORT\n"
          "      --sound auto|none           auto has a sound card if the host has one\n"
          "      --screen auto|window|term|none\n"
          "      --ems MIB                   expanded memory for DOS (8), 0: none\n"
          "  -h, --help\n",
          to);
    return to == stdout ? 0 : 2;
}

constexpr option kOptions[] = {
    {"memory", required_argument, nullptr, 'm'}, {"jit", no_argument, nullptr, 0},           {"no-jit", no_argument, nullptr, 0},
    {"jit-stats", no_argument, nullptr, 0},      {"help", no_argument, nullptr, 'h'},        {"kernel", required_argument, nullptr, 'k'},
    {"append", required_argument, nullptr, 'a'}, {"initrd", required_argument, nullptr, 'i'}, {"smp", required_argument, nullptr, 0},
    {"disk", required_argument, nullptr, 'd'},   {"share", required_argument, nullptr, 0},    {"9p", required_argument, nullptr, 0},
    {"net", required_argument, nullptr, 0},      {"mac", required_argument, nullptr, 0},      {"publish", required_argument, nullptr, 'p'},
    {"vsock", required_argument, nullptr, 0},    {"sound", required_argument, nullptr, 0},    {"screen", required_argument, nullptr, 0},
    {"ems", required_argument, nullptr, 0},      {nullptr, 0, nullptr, 0},
};

} // namespace

extern "C" int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    constexpr unsigned long kMinKernelMib = 16, kMinDosMib = 2;
    abi::VmCaps caps{};
    // RAM is above all devices: up to the last address a guest has
    const unsigned long max_mib = Vm::query(caps) && caps.max_gpa > arm64::Machine::kRam + (kMinKernelMib << 20)
                                      ? static_cast<unsigned long>((caps.max_gpa - arm64::Machine::kRam) >> 20)
                                      : 1024;
    const char *kernel = nullptr, *append = "", *initrd = nullptr;
    const unsigned long max_cpus = arm64::Machine::max_cpus(caps) ? arm64::Machine::max_cpus(caps) : 1;
    GuestSpec spec;
    bool window = true, window_text = false, term = false, jit = true, jit_stats = false, memory_set = false;
    unsigned long mib = 128, cpus = 1, ems = 8;
    const char *name = nullptr, *value = nullptr;
    for (int got; (got = next_option(argc, argv, kOptions, name, value)) != 0;) {
        if (got < 0) return 2;
        auto is = [&name](const char* option) { return !strcmp(name, option); };
        if (is("help")) return usage(stdout);
        if (is("kernel")) kernel = value;
        else if (is("append")) append = value;
        else if (is("initrd")) initrd = value;
        else if (is("jit")) jit = true;
        else if (is("no-jit")) jit = false;
        else if (is("jit-stats")) jit_stats = true;
        else if (is("ems") && parse_number(name, value, 0, 32, ems)) continue;
        else if (is("screen")) {
            if (!strcmp(value, "auto")) window = true, window_text = term = false;
            else if (!strcmp(value, "window")) window = window_text = true, term = false;
            else if (!strcmp(value, "term")) window = term = true, window_text = false;
            else if (!strcmp(value, "none")) window = window_text = term = false;
            else return bad_option(name, value), 2;
        } else if (is("memory") && parse_number(name, value, kMinDosMib, max_mib, mib)) {
            memory_set = true;
        } else if (spec.parse(name, value) || (is("smp") && parse_number(name, value, 1, max_cpus, cpus))) continue;
        else return bad_option(name, value), 2;
    }
    if (kernel ? optind != argc : optind >= argc) return usage(stderr);
    if (!spec.net.valid()) return fputs("vrtl: the options of the network do not fit together\n", stderr), 2;

    Vm vm;
    Console console;
    if (!kernel) {
        const uint64_t bytes = static_cast<uint64_t>(memory_set ? mib : 16) << 20;
        if (!vm.create_software(bytes)) return 1;
        PciBus none;
        Dos dos(vm, console);
        for (const char* disk : spec.disks)
            if (!dos.add_disk(disk)) return 1;
        VgaScreen graphics(vm.ring(), argv[optind], window_text);
        TermScreen text(console);
        Screens screen(term ? &text : nullptr, &graphics);
        Machine machine(vm, console, none, &dos, window ? &screen : nullptr);
        machine.translate(jit);
        if (spec.sound && Sb16::available()) machine.add_sound();
        dos.set_ems(static_cast<uint32_t>(ems));
        console.open();
        if (!dos.start(machine, argv[optind], argc - optind - 1, argv + optind + 1)) return 1;
        const uint64_t t0 = now_ns();
        const Stop stop = machine.run();
        const uint64_t elapsed_us = (now_ns() - t0) / 1000u;
        if (jit_stats) {
            const Jit::Counts c = machine.cpu(0).interpreter().jit().counts();
            fprintf(stderr, "\r\nvrtl: jit=%s translated=%u failed=%u entered=%llu elapsed_us=%llu\r\n",
                    jit ? "on" : "off", c.translated, c.failed,
                    static_cast<unsigned long long>(c.entered), static_cast<unsigned long long>(elapsed_us));
        }
        if (stop == Stop::kPowerOff) return dos.exit_code();
        console.flush();
        fprintf(stderr, "\r\nvrtl: program %s\r\n", stop_name(stop));
        return 1;
    }
    if (memory_set && mib < kMinKernelMib) return bad_option("memory", "too small"), 2;
    Image image, ramdisk;
    if (!image.read(kernel) || (initrd && !ramdisk.read(initrd)) || !vm.create(static_cast<uint64_t>(mib) << 20, false, arm64::Machine::kRam)) return 1;
    Devices devices(arm64::Machine::kPciMemory, arm64::Machine::kPciIrq);
    if (!spec.add(vm, devices, static_cast<uint32_t>(cpus))) return 1;
    arm64::Machine machine(vm, console, devices.pci, static_cast<uint32_t>(cpus));
    if (!machine.load(image, ramdisk, append)) return 1;
    console.open();
    const Stop stop = machine.run();
    fprintf(stderr, "\r\nvrtl: guest %s\r\n", stop_name(stop));
    console.close();
    exit(stop == Stop::kError ? 1 : 0); // the threads of the devices still run
}
