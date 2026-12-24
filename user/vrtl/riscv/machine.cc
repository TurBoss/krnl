// vrtl: the RISC-V machine: its devices, its device tree and the thread of the console
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "machine.h"

#include "fdt_writer.h"

#include "libc/poll.h"
#include "libc/stdio.h"
#include "libc/string.h"

#include <string>

namespace vrtl {

namespace {

constexpr uint64_t kPage = 4096, kMega = 0x200000;
constexpr uint32_t kUartClock = 1'843'200; // the 16550's usual crystal
// Linux's boot image header (Documentation/arch/riscv/boot-image-header.rst)
constexpr size_t kImageTextOffset = 8, kImageSize = 16, kImageMagic = 0x38;
constexpr uint32_t kImageMagicValue = 0x05435352; // "RSC\x05"

uint32_t high(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
uint32_t low(uint64_t v) { return static_cast<uint32_t>(v); }

std::string node(const char* name, uint64_t at) {
    char text[48];
    snprintf(text, sizeof(text), "%s@%llx", name, static_cast<unsigned long long>(at));
    return text;
}

} // namespace

Machine::Machine(Vm& vm, Console& console, PciBus& pci, uint32_t harts) : _vm(vm), _console(console), _pci(pci), _plic(harts) {
    for (uint32_t i = 0; i < harts; ++i) _harts.push_back(std::make_unique<Hart>(*this, vm, i));
    _pci.connect(*this);
}

// What every 64-bit hart with the kernel's own user programs has; the guest may find more by itself.
std::vector<uint8_t> Machine::device_tree(const char* cmdline, uint64_t initrd, uint64_t initrd_bytes) const {
    const uint32_t plic = harts() + 1u; // phandles: 1 + n for the interrupt controller of hart n
    FdtWriter t;
    t.begin("");
    t.property("#address-cells", {2});
    t.property("#size-cells", {2});
    t.property("compatible", "riscv-virtio");
    t.property("model", "vrtl");

    t.begin("chosen");
    t.property("bootargs", cmdline);
    t.property("stdout-path", "/soc/" + node("serial", kUart));
    if (initrd_bytes) {
        t.property("linux,initrd-start", {high(initrd), low(initrd)});
        t.property("linux,initrd-end", {high(initrd + initrd_bytes), low(initrd + initrd_bytes)});
    }
    t.end();

    t.begin(node("memory", kRam));
    t.property("device_type", "memory");
    t.property("reg", {high(kRam), low(kRam), high(_vm.ram_size()), low(_vm.ram_size())});
    t.end();

    t.begin("cpus");
    t.property("#address-cells", {1});
    t.property("#size-cells", {0});
    t.property("timebase-frequency", {static_cast<uint32_t>(_vm.caps().counter_hz)});
    for (uint32_t i = 0; i < harts(); ++i) {
        static constexpr char kExtensions[] = "i\0m\0a\0f\0d\0c\0zicsr\0zifencei";
        t.begin(node("cpu", i));
        t.property("device_type", "cpu");
        t.property("reg", {i});
        t.property("status", "okay");
        t.property("compatible", "riscv");
        t.property("riscv,isa", "rv64imafdc_zicsr_zifencei");
        t.property("riscv,isa-base", "rv64i");
        t.bytes("riscv,isa-extensions", kExtensions, sizeof(kExtensions));
        t.property("mmu-type", "riscv,sv39");
        t.begin("interrupt-controller");
        t.property("#interrupt-cells", {1});
        t.property("interrupt-controller");
        t.property("compatible", "riscv,cpu-intc");
        t.property("phandle", {i + 1u});
        t.end();
        t.end();
    }
    t.end();

    t.begin("soc");
    t.property("#address-cells", {2});
    t.property("#size-cells", {2});
    t.property("compatible", "simple-bus");
    t.property("ranges");

    constexpr uint32_t kSupervisorExternal = 9;
    std::vector<uint32_t> cells;
    for (uint32_t i = 0; i < harts(); ++i) cells.insert(cells.end(), {i + 1u, kSupervisorExternal});
    t.begin(node("plic", kPlic));
    static constexpr char kPlicNames[] = "sifive,plic-1.0.0\0riscv,plic0";
    t.bytes("compatible", kPlicNames, sizeof(kPlicNames));
    t.property("reg", {high(kPlic), low(kPlic), 0, static_cast<uint32_t>(kPlicBytes)});
    t.property("#interrupt-cells", {1});
    t.property("#address-cells", {0});
    t.property("interrupt-controller");
    t.property("interrupts-extended", cells.data(), cells.size());
    t.property("riscv,ndev", {Plic::kSources - 1u});
    t.property("phandle", {plic});
    t.end();

    t.begin(node("serial", kUart));
    t.property("compatible", "ns16550a");
    t.property("reg", {high(kUart), low(kUart), 0, static_cast<uint32_t>(kUartBytes)});
    t.property("clock-frequency", {kUartClock});
    t.property("interrupts", {kUartIrq});
    t.property("interrupt-parent", {plic});
    t.end();

    // Ports and memory of the devices; interrupt A of each slot goes to one of four lines.
    constexpr uint32_t kSpacePorts = 0x01000000, kSpaceMemory = 0x02000000, kPinA = 1;
    cells.clear();
    for (uint32_t slot = 1; slot <= PciBus::kLastSlot; ++slot) cells.insert(cells.end(), {slot << 11, 0, 0, kPinA, plic, _pci.irq_for(slot)});
    t.begin(node("pci", kEcam));
    t.property("compatible", "pci-host-ecam-generic");
    t.property("device_type", "pci");
    t.property("#address-cells", {3});
    t.property("#size-cells", {2});
    t.property("#interrupt-cells", {1});
    t.property("reg", {high(kEcam), low(kEcam), 0, PciBus::kEcamBytes});
    t.property("bus-range", {0, 0});
    t.property("ranges", {kSpacePorts, 0, 0, high(kPorts), low(kPorts), 0, PciBus::kPortsEnd,
                          kSpaceMemory, 0, _pci.memory_base(), 0, _pci.memory_base(), 0, _pci.memory_bytes()});
    t.property("interrupt-map-mask", {PciBus::kLastSlot << 11, 0, 0, 7});
    t.property("interrupt-map", cells.data(), cells.size());
    t.end();

    t.end();
    t.end();
    return t.finish();
}

bool Machine::load(const Image& kernel, const Image& initrd, const char* cmdline) {
    if (!_vm.caps().counter_hz || _vm.caps().counter_hz > 0xFFFFFFFFu) return fputs("vrtl: the kernel does not tell the frequency of the time counter\n", stderr), false;
    uint64_t entry = 0, end = 0;
    if (!kernel.load_elf(_vm, entry, end)) {
        if (end) return false;
        uint32_t magic = 0;
        uint64_t offset = 0, bytes = 0;
        if (kernel.size > kImageMagic + sizeof(magic)) {
            memcpy(&magic, kernel.data + kImageMagic, sizeof(magic));
            memcpy(&offset, kernel.data + kImageTextOffset, sizeof(offset));
            memcpy(&bytes, kernel.data + kImageSize, sizeof(bytes));
        }
        if (magic != kImageMagicValue) return fputs("vrtl: the kernel is neither an ELF file nor a RISC-V Linux image\n", stderr), false;
        entry = kRam + offset, end = entry + (bytes > kernel.size ? bytes : kernel.size);
        if (!_vm.copy_to(entry, kernel.data, kernel.size)) return fputs("vrtl: the kernel does not fit the memory\n", stderr), false;
    }
    // From the end of memory down: the initial RAM disk, below it the device tree.
    const uint64_t top = kRam + _vm.ram_size();
    const uint64_t disk = (top - initrd.size) & ~(kPage - 1u);
    const std::vector<uint8_t> tree = device_tree(cmdline, disk, initrd.size);
    const uint64_t tree_at = (disk - tree.size()) & ~(kMega - 1u);
    if (initrd.size > _vm.ram_size() || tree.size() > disk - kRam || tree_at < end || !_vm.copy_to(disk, initrd.data, initrd.size) ||
        !_vm.copy_to(tree_at, tree.data(), tree.size()))
        return fputs("vrtl: the memory is too small for the kernel and its data\n", stderr), false;
    for (uint32_t i = 1; i < harts(); ++i)
        if (!_vm.add_vcpu()) return fputs("vrtl: no more harts\n", stderr), false;
    return _harts[0]->power_on(entry, tree_at);
}

void Machine::stop(Stop why) {
    Stop none = Stop::kNone;
    if (!__atomic_compare_exchange_n(&_stop, &none, why, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return;
    for (auto& h : _harts) h->signal();
    _waker.wake();
}

void Machine::update_lines() {
    _plic.set_level(kUartIrq, _uart.irq());
    bool lines[PciBus::kLines]{};
    for (size_t i = 0; i < _pci.size(); ++i)
        if (_pci[i].irq()) lines[_pci[i].irq_line() - kPciIrq] = true;
    for (uint32_t i = 0; i < PciBus::kLines; ++i) _plic.set_level(kPciIrq + i, lines[i]);
    for (uint32_t i = 0; i < harts(); ++i) _harts[i]->set_external(_plic.output(i));
}

void Machine::lines_changed() {
    Guard guard(_mutex);
    update_lines();
}

void Machine::console_write(const uint8_t* p, size_t n) {
    {
        Guard guard(_mutex);
        _console.write(p, n);
    }
    _waker.wake();
}

uint64_t Machine::device(uint64_t gpa, bool write, uint32_t bytes, uint64_t v) {
    uint32_t word = static_cast<uint32_t>(v);
    if (gpa - kUart < kUartBytes) {
        uint8_t byte = static_cast<uint8_t>(v);
        Guard guard(_mutex);
        const bool waited = _uart.waiting();
        _uart.io(static_cast<uint32_t>(gpa - kUart), !write, byte);
        update_lines();
        if ((!waited && _uart.waiting()) || (_full && _uart.room())) _waker.wake();
        return byte;
    }
    if (gpa - kPlic < kPlicBytes) {
        Guard guard(_mutex);
        if (bytes == 4) _plic.io(static_cast<uint32_t>(gpa - kPlic), !write, word);
        update_lines();
    } else if (gpa - kEcam < PciBus::kEcamBytes) {
        _pci.ecam(static_cast<uint32_t>(gpa - kEcam), !write, bytes, word);
    } else if (gpa - kPorts < PciBus::kPortsEnd) {
        if (!write) word = ~0u;
        _pci.io(static_cast<uint16_t>(gpa - kPorts), !write, bytes, word);
    } else if (bytes > 4 || !_pci.memory(gpa, !write, bytes, word)) {
        word = 0;
    }
    return word;
}

Stop Machine::run() {
    if (!_waker.open()) return Stop::kError;
    for (size_t i = 0; i < _pci.size(); ++i) _pci[i].start();
    for (auto& h : _harts)
        if (!h->start()) {
            fprintf(stderr, "vrtl: no thread for a hart\r\n");
            stop(Stop::kError);
        }
    while (!stopped()) {
        bool typing = false;
        {
            Guard guard(_mutex);
            typing = _uart.room() != 0 && !_console.at_end();
            _full = !typing;
        }
        pollfd fds[] = {{_waker.fd(), POLLIN, 0}, {0, POLLIN, 0}};
        poll(fds, typing ? 2 : 1, -1);
        _waker.clear((fds[0].revents & POLLIN) != 0);
        const int c = typing && fds[1].revents ? _console.read(0) : -1;
        if (_console.quit()) stop(Stop::kQuit);
        Guard guard(_mutex);
        if (c >= 0) {
            _uart.receive(static_cast<uint8_t>(c));
            update_lines();
        }
        _uart.flush();
        _console.flush();
    }
    for (auto& h : _harts) h->join();
    Guard guard(_mutex);
    _uart.flush();
    _console.flush();
    return _stop;
}

} // namespace vrtl
