// vrtl: runs DOS programs, Linux and krnl in virtual machines of the kernel (VM86, AMD SVM, Intel VT-x)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "container.h"
#include "devices.h"
#include "dos.h"
#include "machine.h"
#include "options.h"
#include "virtio_9p.h"
#include "virtio_fs.h"
#include "virtio_gpu.h"
#include "virtio_snd.h"
#include "virtio_vsock.h"
#include "term_screen.h"
#include "vga_screen.h"

#include "libc/signal.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"

using namespace vrtl;

namespace {

int usage(FILE* to) {
    fputs("usage: vrtl [OPTIONS] --kernel FILE\n"
          "       vrtl [OPTIONS] PROGRAM [ARGS]\n"
          "       vrtl run [OPTIONS] IMAGE [COMMAND [ARGS]]\n"
          "Runs a Linux bzImage or a Multiboot kernel with a serial console, a DOS program whose drive C\n"
          "is the current directory, or a program of a container image (see vrtl run --help).\n"
          "Ctrl-A x ends it.\n"
          "  -m, --memory MIB\n"
          "      --no-jit                    interpret what the CPU cannot run, do not translate it\n"
          "      --sound auto|none           auto has a sound card if the host has one\n"
          "  -d, --disk FILE[,ro]            an image or block device: a VirtIO disk of a kernel, a hard disk of INT 13h\n"
          "  -h, --help\n"
          "Kernels:\n"
          "  -k, --kernel FILE\n"
          "  -a, --append ARGS               the command line of the kernel\n"
          "  -i, --initrd FILE\n"
          "      --smp CPUS\n"
          "      --share NAME=DIRECTORY[,ro]    by virtio-fs\n"
          "      --9p NAME=DIRECTORY[,ro]       by 9P\n"
          "      --net none|user|bridge=INTERFACE\n"
          "      --mac ADDRESS\n"
          "  -p, --publish [ADDRESS:]PORT:GUEST-PORT[/udp]\n"
          "      --vsock on|[ADDRESS:]PORT:GUEST-PORT\n"
          "      --screen auto|none          auto has a graphics card with keyboard and mouse if the host has a display\n"
          "DOS programs:\n"
          "      --screen auto|window|term|none   auto has a window for graphics only, term draws text modes on the\n"
          "                                  terminal and has a window for graphics\n"
          "      --ems MIB                   expanded memory (8), 0: none\n",
          to);
    return to == stdout ? 0 : 2;
}

constexpr option kOptions[] = {
    {"memory", required_argument, nullptr, 'm'}, {"jit", no_argument, nullptr, 0},           {"no-jit", no_argument, nullptr, 0},       {"help", no_argument, nullptr, 'h'},
    {"kernel", required_argument, nullptr, 'k'}, {"append", required_argument, nullptr, 'a'}, {"initrd", required_argument, nullptr, 'i'}, {"smp", required_argument, nullptr, 0},
    {"disk", required_argument, nullptr, 'd'},   {"share", required_argument, nullptr, 0},   {"9p", required_argument, nullptr, 0},     {"net", required_argument, nullptr, 0},
    {"mac", required_argument, nullptr, 0},      {"publish", required_argument, nullptr, 'p'}, {"vsock", required_argument, nullptr, 0},  {"screen", required_argument, nullptr, 0},
    {"sound", required_argument, nullptr, 0},
    {"ems", required_argument, nullptr, 0},
    {nullptr, 0, nullptr, 0},
};

} // namespace

extern "C" int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    if (argc > 1 && !strcmp(argv[1], "run")) return run_container(argc - 1, argv + 1);
    const char *kernel = nullptr, *append = "", *initrd = nullptr;
    NetSpec net;
    std::vector<PublishedPort> vsock_ports;
    bool vsock = false, vsock_connect = false;
    std::vector<ShareSpec> shares, shares_9p;
    std::vector<const char*> disks;
    bool window = true, window_text = false, term = false, jit = true, sound = true;
    unsigned long mib = 128, cpus = 1, ems = 8;
    constexpr unsigned long kMinMib = 2;
    const char *name = nullptr, *value = nullptr;
    for (int got; (got = next_option(argc, argv, kOptions, name, value)) != 0;) {
        if (got < 0) return 2;
        auto is = [&name](const char* option) { return !strcmp(name, option); };
        if (is("help")) return usage(stdout);
        if (is("kernel")) kernel = value;
        else if (is("append")) append = value;
        else if (is("initrd")) initrd = value;
        else if (is("disk")) disks.push_back(value);
        else if (parse_switch(name, "jit", jit) || net.parse(name, value)) continue;
        else if (ShareSpec s; (is("share") || is("9p")) && s.parse(value)) (is("share") ? shares : shares_9p).push_back(s);
        else if (PublishedPort p; is("vsock") && (!strcmp(value, "on") || (p.parse(value) && !p.udp))) {
            vsock = true;
            if (!strcmp(value, "on")) vsock_connect = true;
            else if (p.guest) vsock_ports.push_back(p);
        }
        else if (is("screen") && (!strcmp(value, "auto") || !strcmp(value, "window") || !strcmp(value, "term") || !strcmp(value, "none"))) window = value[0] != 'n', window_text = value[0] == 'w', term = value[0] == 't';
        else if (is("sound") && (!strcmp(value, "auto") || !strcmp(value, "none"))) sound = value[0] == 'a';
        else if ((is("memory") && parse_number(name, value, kMinMib, kMaxMib, mib)) || (is("smp") && parse_number(name, value, 1, kMaxCpus, cpus)) || (is("ems") && parse_number(name, value, 0, Ems::kMostMib, ems))) continue;
        else return bad_option(name, value), 2;
    }
    if ((kernel == nullptr) == (optind == argc)) return usage(stderr);
    if (!net.valid()) return fputs("vrtl: the options of the network do not fit together\n", stderr), 2;

    Vm vm;
    Console console;
    if (!kernel) {
        abi::VmCaps caps{};
        const bool extended = Vm::query(caps) && (caps.caps & (abi::kVmCapProtected32 | abi::kVmCapUser32));
        if (!vm.create(extended ? static_cast<uint64_t>(mib) << 20 : kRealMemory, true)) return 1;
        PciBus none;
        Dos dos(vm, console);
        for (const char* spec : disks)
            if (!dos.add_disk(spec)) return 1;
        VgaScreen graphics(vm.ring(), argv[optind], window_text);
        TermScreen text(console);
        Screens screen(term ? &text : nullptr, &graphics);
        Machine machine(vm, console, none, &dos, window ? &screen : nullptr);
        machine.translate(jit);
        if (sound && Sb16::available()) machine.add_sound();
        dos.set_ems(static_cast<uint32_t>(ems));
        console.open();
        if (!dos.start(machine, argv[optind], argc - optind - 1, argv + optind + 1)) return 1;
        const Machine::Stop stop = machine.run();
        if (stop == Machine::Stop::kPowerOff) return dos.exit_code();
        console.flush();
        fprintf(stderr, "\r\nvrtl: program %s\r\n", Machine::stop_name(stop));
        return 1;
    }
    Image image, ramdisk;
    if (!image.read(kernel) || (initrd && !ramdisk.read(initrd)) || !vm.create(static_cast<uint64_t>(mib) << 20)) return 1;
    if (!can_run_kernel(vm, static_cast<uint32_t>(cpus)) || !load_kernel(vm, image, ramdisk, append)) return 1;
    Devices devices;
    VirtioInput* input = nullptr;
    for (const char* spec : disks)
        if (!devices.add_disk(vm, spec, static_cast<uint32_t>(cpus))) return 1;
    for (const ShareSpec& s : shares)
        if (!devices.add(VirtioFs::open(vm, s))) return 1;
    for (const ShareSpec& s : shares_9p)
        if (!devices.add(Virtio9p::open(vm, s))) return 1;
    if (!devices.add_net(vm, net, static_cast<uint32_t>(cpus))) return 1;
    if (!devices.add_common(vm)) return 1;
    if (sound && SoundOut::available() && !devices.add(new VirtioSound(vm))) return 1;
    if (vsock) {
        VirtioVsock* device = new VirtioVsock(vm);
        if (!devices.add(device)) return 1;
        if (vsock_connect) device->sockets().allow_connections();
        for (const PublishedPort& p : vsock_ports)
            if (!device->sockets().publish(p)) return 1;
    }
    VirtioGpu* gpu = nullptr;
    if (window && VirtioGpu::possible(vm)) {
        gpu = new VirtioGpu(vm, kernel), input = new VirtioInput(vm);
        if (!devices.add(gpu) || !devices.add(input)) return 1;
    }
    Machine machine(vm, console, devices.pci);
    if (gpu) gpu->connect(machine, *input);
    if (!machine.set_cpus(static_cast<uint32_t>(cpus))) return 1;
    console.open();
    machine.translate(jit);
    const Machine::Stop stop = machine.run();
    fprintf(stderr, "\r\nvrtl: guest %s\r\n", Machine::stop_name(stop));
    console.close();
    exit(stop == Machine::Stop::kError ? 1 : 0); // the threads of the devices still run
}
