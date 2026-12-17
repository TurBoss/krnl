// Host test for PSP firmware parsing and the boot mailbox. Optionally pass a
// directory with the uncompressed dimgrey_cavefish_*.bin firmware files.
// SPDX-License-Identifier: GPL-2.0-only

#include "host_alloc.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>
#include "drivers/amd-rdna/rdna_fw.cc"

namespace fb::rdna {
namespace {
uint32_t regs[0x20000], vram[8 * kMiB / 4];
uint32_t step, frames;
bool stall;
const Images* expected;

uint32_t* mapped(const Device& d, uint64_t mc) {
    assert(mc >= d.mc && mc < d.mc + sizeof(vram));
    assert(!(mc & 4095));
    return vram + (mc - d.mc) / 4;
}

uint64_t addr(const uint32_t* p) {
    return abi::le32_to_cpu(p[0]) | (uint64_t{abi::le32_to_cpu(p[1])} << 32);
}
} // namespace

bool Device::wait(uint32_t reg, uint32_t mask, uint32_t value, uint32_t timeout) const {
    assert(timeout);
    if ((read(reg) & mask) != value) delay(1);
    return (read(reg) & mask) == value;
}

// Run the PSP counterpart synchronously at the driver's polling points.
void Device::delay(uint32_t) const {
    if (stall) return;
    if (step < 4) {
        constexpr uint32_t order[] = {0x80000, 0x10000000, 0x10000, 0x20000};
        const Bytes data = expected->boot[step].data;
        assert(read(0x16063) == order[step]);
        assert(std::memcmp(mapped(*this, uint64_t{read(0x16064)} << 20), data.ptr, data.size) == 0);
        write(0x16063, 0x80000000);
        if (++step == 4) {
            write(0x16091, 1);
            write(0x16080, 0x80000000);
        }
        return;
    }
    if (step == 4) {
        assert(read(0x16080) == 0x20000 && read(0x16087) == 4096);
        write(0x16080, 0x80020000);
        ++step;
        return;
    }

    uint32_t* q = mapped(*this, read(0x16085) | (uint64_t{read(0x16086)} << 32));
    assert(read(0x16083) == 16u * (frames + 1));
    const uint32_t* frame = q + 16u * frames;
    uint32_t* cmd = mapped(*this, addr(frame));
    uint32_t* fence = mapped(*this, addr(frame + 3));
    assert(cmd == q + 1024 && fence == q + 2048 && abi::le32_to_cpu(frame[5]) == frames + 1);
    const uint32_t id = abi::le32_to_cpu(cmd[2]), flags = abi::le32_to_cpu(cmd[10]);
    if (frames == 0) {
        assert(id == 0x20 && abi::le32_to_cpu(cmd[9]) == expected->toc.size);
        assert(!std::memcmp(mapped(*this, addr(cmd + 7)), expected->toc.ptr, expected->toc.size));
        cmd[220] = abi::cpu_to_le32(4 * kMiB);
    } else if (frames == 1) {
        assert(id == 6 && flags == 18 && abi::le32_to_cpu(cmd[9]) == expected->smu.size);
        assert(!std::memcmp(mapped(*this, addr(cmd + 7)), expected->smu.ptr, expected->smu.size));
    } else if (frames == 2) {
        assert(id == 5 && flags == 2 && abi::le32_to_cpu(cmd[9]) == 4 * kMiB);
        assert(addr(cmd + 7) == mc + bytes && addr(cmd + 11) == physical + bytes);
    } else if (frames < 3 + expected->count) {
        const Payload& image = expected->ip[frames - 3];
        assert(id == 6 && flags == image.type && abi::le32_to_cpu(cmd[9]) == image.data.size);
        assert(!std::memcmp(mapped(*this, addr(cmd + 7)), image.data.ptr, image.data.size));
    } else {
        assert(id == 0x21);
    }
    *fence = frame[5];
    ++frames;
}

static void test(const Images& images) {
    Device d{};
    d.mmio = reinterpret_cast<uintptr_t>(regs);
    d.vram = reinterpret_cast<uintptr_t>(vram);
    d.bytes = sizeof(vram);
    d.mc = 0x800000000ULL;
    d.physical = 0x100000000ULL;
    d.write(0x16063, 0x80000000);
    const char* error = nullptr;
    expected = &images;
    Psp psp{d};
    assert(psp.load(images, error) && !error);
    assert(frames == 4 + images.count);
    d.bytes = sizeof(vram); // simulate a fresh gpu-srv probe
    assert(firmware_resident(d));
    d.write(0x16085, d.read(0x16085) + 4096);
    assert(!firmware_resident(d));
    d.write(0x16085, d.read(0x16085) - 4096);
    d.write(0x16083, d.read(0x16083) - 16);
    assert(!firmware_resident(d)); // earlier command, not the autoload fence
    d.write(0x16083, d.read(0x16083) + 16);
    stall = true;
    assert(!psp.submit(0x21));
    d.write(0x16083, 1); // Invalid ring pointer must not write beyond the queue.
    assert(!psp.submit(0x21));
}

void run(const char* dir) {
    uint8_t buf[512]{};
    auto set = [&](unsigned i, uint32_t v) { abi::wr_le32(buf + 4 * i, v); };
    Images images;
    const Bytes file{buf, sizeof(buf)};
    set(0, 512); set(1, 116); set(2, 0x30001); set(5, 256); set(6, 256);
    set(9, 64); set(10, 64); set(12, 128); set(13, 32);
    set(15, 160); set(16, 32); set(18, 192); set(19, 32);
    assert(images.parse(kSos, file));
    set(18, 0xfffffff0);
    assert(!Images{}.parse(kSos, file));
    set(2, 1); set(9, 48); set(10, 16);
    assert(images.parse(kMec, file) && images.ip[0].data.size == 192);
    set(10, 0x40000010);
    assert(!Images{}.parse(kMec, file));
    set(1, 244); set(2, 0x40002); set(5, 64); set(29, 32); set(30, 320); set(51, 32); set(52, 352);
    assert(images.parse(kRlc, file) && images.count == 4);
    assert(images.ip[1].type == 27 && images.ip[2].type == 22 && images.ip[3].type == 8);
    set(30, 508);
    assert(!Images{}.parse(kRlc, file));
    set(1, 32);
    assert(!Images{}.parse(kRlc, file));
    for (uint32_t n = 0; n < sizeof(buf); ++n) assert(!Images{}.parse(kRlc, {buf, n}));
    images.smu = file.slice(256, 64);
    if (!dir) return test(images);

    std::vector<uint8_t> raw[kParts];
    Images real;
    for (unsigned i = 0; i < kParts; ++i) {
        char path[512];
        std::snprintf(path, sizeof(path), "%s/dimgrey_cavefish_%s.bin", dir, kNames[i]);
        FILE* f = std::fopen(path, "rb");
        assert(f);
        raw[i].resize(kMiB);
        const auto n = std::fread(raw[i].data(), 1, kMiB, f);
        std::fclose(f);
        assert(real.parse(static_cast<Part>(i), {raw[i].data(), static_cast<uint32_t>(n)}));
    }
    assert(real.count >= 7 && real.ip[real.count - 1].type == 8);
    test(real);
}
} // namespace fb::rdna

int main(int argc, char** argv) {
    fb::rdna::run(argc > 1 ? argv[1] : nullptr);
    std::puts("RDNA PSP firmware tests passed");
}
