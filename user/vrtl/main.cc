// vrtl: runs DOS programs, Linux and krnl in virtual machines of the kernel (VM86, AMD SVM, Intel VT-x)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "container.h"
#include "devices.h"
#include "dos.h"
#include "machine.h"
#include "virtio_9p.h"
#include "virtio_fs.h"
#include "virtio_rng.h"
#include "virtio_vsock.h"
#include "window.h"

#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"

using namespace vrtl;

namespace {

int usage() {
    fputs("usage: vrtl [-m MiB] [-smp CPUS] -kernel FILE [-append ARGS] [-initrd FILE] [-disk FILE[,ro]]...\n"
          "            [-share NAME=DIRECTORY[,ro]]... [-9p NAME=DIRECTORY[,ro]]...\n"
          "            [-net none|user|bridge=INTERFACE] [-publish [ADDRESS:]PORT:GUEST-PORT[/udp]]... [-mac ADDRESS]\n"
          "            [-vsock on|[ADDRESS:]PORT:GUEST-PORT]...\n"
          "       vrtl run [OPTIONS] IMAGE [COMMAND [ARGS]]\n"
          "       vrtl [-m MiB] [-screen auto|window|none] [-jit on|off] FILE [ARGS]\n"
          "Runs a Linux bzImage or a Multiboot kernel with a serial console, or a DOS program,\n"
          "whose drive C is the current directory.\n"
          "Ctrl-A x ends it.\n",
          stderr);
    return 2;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    if (argc > 1 && !strcmp(argv[1], "run")) return run_container(argc - 2, argv + 2);
    const char *kernel = nullptr, *append = "", *initrd = nullptr;
    NetSpec net;
    std::vector<PublishedPort> vsock_ports;
    bool vsock = false;
    std::vector<ShareSpec> shares, shares_9p;
    usr::Vec<char*> disks;
    bool window = true, window_text = false, jit = true;
    unsigned long mib = 128, cpus = 1;
    constexpr unsigned long kMinMib = 2;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i += 2) {
        if (i + 1 >= argc) return usage();
        char* value = argv[i + 1];
        if (!strcmp(argv[i], "-kernel")) kernel = value;
        else if (!strcmp(argv[i], "-append")) append = value;
        else if (!strcmp(argv[i], "-initrd")) initrd = value;
        else if (!strcmp(argv[i], "-disk")) disks.push(value);
        else if (net.parse(argv[i], value)) continue;
        else if (ShareSpec s; (!strcmp(argv[i], "-share") || !strcmp(argv[i], "-9p")) && s.parse(value)) (argv[i][1] == 's' ? shares : shares_9p).push_back(s);
        else if (PublishedPort p; !strcmp(argv[i], "-vsock") && (!strcmp(value, "on") || (p.parse(value) && !p.udp))) {
            vsock = true;
            if (p.guest) vsock_ports.push_back(p);
        }
        else if (!strcmp(argv[i], "-screen") && (!strcmp(value, "auto") || !strcmp(value, "window") || !strcmp(value, "none"))) window = value[0] != 'n', window_text = value[0] == 'w';
        else if (parse_switch(argv[i], "-jit", value, jit)) continue;
        else if (!strcmp(argv[i], "-m")) {
            if (!parse_number(argv[i], value, kMinMib, kMaxMib, mib)) return 2;
        } else if (!strcmp(argv[i], "-smp")) {
            if (!parse_number(argv[i], value, 1, kMaxCpus, cpus)) return 2;
        } else return usage();
    }
    if ((kernel == nullptr) == (i == argc) || !net.valid()) return usage();

    Vm vm;
    Console console;
    if (!kernel) {
        abi::VmCaps caps{};
        const bool extended = Vm::query(caps) && (caps.caps & (abi::kVmCapProtected32 | abi::kVmCapUser32));
        if (!vm.create(extended ? static_cast<uint64_t>(mib) << 20 : kRealMemory, true)) return 1;
        PciBus none;
        Dos dos(vm, console);
        Window screen(vm.ring(), argv[i], window_text);
        Machine machine(vm, console, none, &dos, window ? &screen : nullptr);
        machine.translate(jit);
        console.open();
        if (!dos.start(machine, argv[i], argc - i - 1, argv + i + 1)) return 1;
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
    for (char* spec : disks)
        if (!devices.add_disk(vm, spec, static_cast<uint32_t>(cpus))) return 1;
    for (const ShareSpec& s : shares)
        if (!devices.add(VirtioFs::open(vm, s))) return 1;
    for (const ShareSpec& s : shares_9p)
        if (!devices.add(Virtio9p::open(vm, s))) return 1;
    if (!devices.add_net(vm, net, static_cast<uint32_t>(cpus))) return 1;
    if (!devices.add(VirtioRng::open(vm))) return 1;
    if (vsock) {
        VirtioVsock* device = new VirtioVsock(vm);
        if (!devices.add(device)) return 1;
        device->sockets().allow_connections();
        for (const PublishedPort& p : vsock_ports)
            if (!device->sockets().publish(p)) return 1;
    }
    Machine machine(vm, console, devices.pci);
    if (!machine.set_cpus(static_cast<uint32_t>(cpus))) return 1;
    console.open();
    machine.translate(jit);
    const Machine::Stop stop = machine.run();
    fprintf(stderr, "\r\nvrtl: guest %s\r\n", Machine::stop_name(stop));
    console.close();
    exit(stop == Machine::Stop::kError ? 1 : 0); // the threads of the devices still run
}
