// vrtl: runs DOS programs, Linux and krnl in virtual machines of the kernel (VM86, AMD SVM, Intel VT-x)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "dos.h"
#include "machine.h"
#include "virtio_blk.h"
#include "virtio_net.h"
#include "window.h"

#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"

using namespace vrtl;

namespace {

int usage() {
    fputs("usage: vrtl [-m MiB] [-smp CPUS] -kernel FILE [-append ARGS] [-initrd FILE] [-disk FILE[,ro]]... [-net user]\n"
          "       vrtl [-m MiB] [-screen auto|window|none] [-jit on|off] FILE [ARGS]\n"
          "Runs a Linux bzImage or a Multiboot kernel with a serial console, or a DOS program,\n"
          "whose drive C is the current directory.\n"
          "Ctrl-A x ends it.\n",
          stderr);
    return 2;
}

struct Devices {
    PciBus pci;
    usr::Vec<PciDevice*> all;
    ~Devices() {
        for (PciDevice* d : all) delete d;
    }
    bool add(PciDevice* d) {
        if (!d || !all.push(d)) return false;
        if (!pci.add(*d)) fputs("vrtl: too many devices\n", stderr);
        return pci.size() == all.size();
    }
};

// FILE or FILE,ro
bool add_disk(Vm& vm, Devices& devices, char* spec, uint32_t cpus) {
    constexpr char kReadOnly[] = ",ro";
    const size_t n = strlen(spec), suffix = sizeof(kReadOnly) - 1u;
    const bool read_only = n > suffix && !strcmp(spec + n - suffix, kReadOnly);
    if (read_only) spec[n - suffix] = 0;
    return devices.add(VirtioBlk::open(vm, spec, read_only, cpus < VirtioBlk::kMaxQueues ? cpus : VirtioBlk::kMaxQueues));
}

bool number(const char* option, const char* value, unsigned long min, unsigned long max, unsigned long& v) {
    char* end = nullptr;
    v = strtoul(value, &end, 10);
    if (end != value && !*end && v >= min && v <= max) return true;
    fprintf(stderr, "vrtl: %s takes %lu to %lu\n", option, min, max);
    return false;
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
    usr::Vec<char*> disks;
    bool net = false, window = true, window_text = false, jit = true;
    unsigned long mib = 128, cpus = 1;
    constexpr unsigned long kMaxCpus = 254; // with 8 bits of an APIC ID
    constexpr unsigned long kMinMib = 2, kMaxMib = 3072; // below the PCI hole
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i += 2) {
        if (i + 1 >= argc) return usage();
        char* value = argv[i + 1];
        if (!strcmp(argv[i], "-kernel")) kernel = value;
        else if (!strcmp(argv[i], "-append")) append = value;
        else if (!strcmp(argv[i], "-initrd")) initrd = value;
        else if (!strcmp(argv[i], "-disk")) disks.push(value);
        else if (!strcmp(argv[i], "-net") && !strcmp(value, "user")) net = true;
        else if (!strcmp(argv[i], "-screen") && (!strcmp(value, "auto") || !strcmp(value, "window") || !strcmp(value, "none"))) window = value[0] != 'n', window_text = value[0] == 'w';
        else if (!strcmp(argv[i], "-jit") && (!strcmp(value, "on") || !strcmp(value, "off"))) jit = !strcmp(value, "on");
        else if (!strcmp(argv[i], "-m")) {
            if (!number(argv[i], value, kMinMib, kMaxMib, mib)) return 2;
        } else if (!strcmp(argv[i], "-smp")) {
            if (!number(argv[i], value, 1, kMaxCpus, cpus)) return 2;
        } else return usage();
    }
    if ((kernel == nullptr) == (i == argc)) return usage();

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
        fprintf(stderr, "\r\nvrtl: program %s\r\n", stop_name(stop));
        return 1;
    }
    Image image, ramdisk;
    if (!image.read(kernel) || (initrd && !ramdisk.read(initrd)) || !vm.create(static_cast<uint64_t>(mib) << 20)) return 1;
    if (!(vm.caps().caps & abi::kVmCapProtected32)) {
        fprintf(stderr, "vrtl: %s cannot run protected mode, only DOS programs\n", abi::vm_backend_name(vm.caps().backend));
        return 1;
    }
    if (cpus > vm.caps().max_vcpus) {
        fprintf(stderr, "vrtl: the kernel has only %u CPUs for a VM\n", vm.caps().max_vcpus);
        return 1;
    }
    if (!load_kernel(vm, image, ramdisk, append)) return 1;
    Devices devices;
    for (char* spec : disks)
        if (!add_disk(vm, devices, spec, static_cast<uint32_t>(cpus))) return 1;
    if (net && !devices.add(new VirtioNet(vm))) return 1;
    Machine machine(vm, console, devices.pci);
    if (!machine.set_cpus(static_cast<uint32_t>(cpus))) return 1;
    console.open();
    machine.translate(jit);
    const Machine::Stop stop = machine.run();
    fprintf(stderr, "\r\nvrtl: guest %s\r\n", stop_name(stop));
    console.close();
    exit(stop == Machine::Stop::kError ? 1 : 0); // the threads of the devices still run
}
