// AMD PSP 11 boot and GFX10 firmware loading.
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/amd-rdna/rdna_fw.h"
#include "drivers/amd-rdna/rdna_device.h"
#include "drivers/common/amd_fw.h"
#include "abi/endian.h"

namespace fb::rdna {
namespace {

// Wire formats and sequencing from AMD's amdgpu_ucode.h, psp_gfx_if.h,
// psp_v11_0.c and amdgpu_psp.c. All file and queue fields are little-endian.
constexpr uint32_t kMiB = 1u << 20;
struct Bytes {
    const uint8_t* ptr = nullptr;
    uint32_t size = 0;

    uint32_t word(uint32_t i) const { return abi::rd_le32(ptr + 4u * i); }
    Bytes slice(uint32_t start, uint32_t len) const {
        if (!len || ((start | len) & 3u) || start > size || len > size - start) return {};
        return {ptr + start, len};
    }
};

enum Part { kSos, kSmc, kSdma, kCe, kPfp, kMe, kMec, kRlc, kParts };
constexpr const char* kNames[kParts] = {"sos", "smc", "sdma", "ce", "pfp", "me", "mec", "rlc"};

struct Payload {
    uint32_t type;
    Bytes data;
    const char* name;
};

struct Images {
    Payload boot[4]{};
    Bytes toc{}, smu{};
    Payload ip[20]{};
    uint32_t count = 0;

    bool add(uint32_t type, Bytes data, const char* name) {
        if (!data.size || data.size > kMiB || count == sizeof(ip) / sizeof(ip[0])) return false;
        ip[count++] = {type, data, name};
        return true;
    }

    // PSP v1.3 has a system driver followed by the secure OS. The remaining
    // descriptors are relative to the start of the payload, not the file.
    bool sos(Bytes header, Bytes data) {
        if (header.word(2) != 0x30001 || header.size < 116u) return false;
        boot[0] = {0x80000, data.slice(header.word(15), header.word(16)), "PSP key database"};
        boot[1] = {0x10000000, data.slice(header.word(18), header.word(19)), "PSP SPL"};
        boot[2] = {0x10000, data.slice(0, header.word(9)), "PSP system driver"};
        boot[3] = {0x20000, data.slice(header.word(9), header.word(10)), "PSP secure OS"};
        toc = data.slice(header.word(12), header.word(13));
        for (const auto& image : boot) if (!image.data.size) return false;
        return toc.size != 0;
    }

    // RLC v2 auxiliary arrays have absolute file offsets. The load order is
    // significant: G is the last image, immediately before AUTOLOAD_RLC.
    bool rlc(Bytes header, Bytes file, Bytes data) {
        const uint32_t minor = header.word(2) >> 16;
        if ((header.word(2) & 0xffffu) != 2 || minor < 2 || minor > 4) return false;
        struct Entry { uint32_t minor, size_dw, type; const char* name; };
        static constexpr Entry sections[] = {
            {4, 51, 27, "global TAP"}, {4, 53, 28, "SE0 TAP"}, {4, 55, 29, "SE1 TAP"},
            {4, 57, 65, "SE2 TAP"}, {4, 59, 66, "SE3 TAP"},
            {1, 29, 22, "RLC CNTL"}, {1, 33, 20, "RLC GPM"}, {1, 37, 21, "RLC SRM"},
            {2, 39, 26, "RLC IRAM"}, {2, 41, 48, "RLC DRAM"},
            {3, 45, 25, "RLC P"}, {3, 49, 7, "RLC V"},
        };
        for (const auto& s : sections) {
            if (minor < s.minor) continue;
            if (header.size < (s.size_dw + 2u) * 4u) return false;
            const uint32_t n = header.word(s.size_dw), offset = header.word(s.size_dw + 1);
            if (n && (offset < header.size || !add(s.type, file.slice(offset, n), s.name))) return false;
        }
        return add(8, data, "RLC G");
    }

    bool parse(Part part, Bytes file) {
        if (file.size < 32u || file.size > kMiB || file.word(0) != file.size) return false;
        const Bytes header = file.slice(0, file.word(1));
        const Bytes data = file.slice(file.word(6), file.word(5));
        if (header.size < 32u || !data.size || file.word(6) < header.size) return false;
        const uint32_t version = header.word(2);
        switch (part) {
            case kSos: return sos(header, data);
            case kSmc:
                if ((version != 2u && version != 0x10002u) || header.size < 44u) return false;
                smu = data;
                return true;
            case kSdma: return version == 1u && header.size >= 48u && add(9, data, "SDMA");
            case kRlc: return rlc(header, file, data);
            default: break;
        }
        if (version != 1u || header.size < 44u) return false;
        // The PSP autoload path consumes only the MEC code. It handles the
        // jump table itself, and both MECs use the same firmware on Navi 23.
        if (part == kMec) {
            const uint32_t start = header.word(9), words = header.word(10);
            if (start > data.size / 4u || words != data.size / 4u - start) return false;
            return add(4, data.slice(0, 4u * start), "MEC");
        }
        return add(part == kCe ? 3 : part == kPfp ? 2 : 1, data, kNames[part]);
    }
};

// MP0 v11 C2PMSG registers. Bootloader addresses are in MiB, the ring
// doorbell is in dwords and all addresses inside a frame are byte addresses.
constexpr uint32_t kBoot = 35, kControl = 64, kWritePtr = 67, kAlive = 81;
constexpr uint32_t kResponse = 0x80000000u;
constexpr uint32_t kPage = 4096;
constexpr uint32_t kStatus = 864u / 4;

void address(volatile uint32_t* p, uint64_t value) {
    p[0] = abi::cpu_to_le32(static_cast<uint32_t>(value));
    p[1] = abi::cpu_to_le32(static_cast<uint32_t>(value >> 32));
}

struct Psp {
    Device& dev;
    uint32_t staging = 0, queue = 0, seq = 0, staged = kMiB;

    volatile uint32_t* memory(uint32_t off) const {
        return reinterpret_cast<volatile uint32_t*>(dev.vram + off);
    }

    void upload(Bytes data) {
        auto* dst = memory(staging);
        for (uint32_t i = 0; i < data.size / 4u; ++i) dst[i] = abi::cpu_to_le32(data.word(i));
        // The boot mailbox carries no length. Leave the rest of the staging
        // area zeroed even when a short image follows a longer one.
        for (uint32_t i = data.size / 4u; i < staged / 4u; ++i) dst[i] = 0;
        staged = data.size;
        dev.flush();
    }

    bool response(uint32_t reg) const {
        return dev.wait(dev.regs.psp + reg, kResponse, kResponse, 2000000) && !(dev.read(dev.regs.psp + reg) & 0xffffu);
    }

    bool start(const Images& fw, const char*& error) {
        error = "PSP VRAM";
        if ((dev.mc & (kMiB - 1)) || dev.mc > (1ULL << 52) - dev.bytes ||
            (dev.physical & (kPage - 1)) || dev.physical > UINT64_MAX - dev.bytes) return false;
        staging = dev.alloc(kMiB, kMiB);
        queue = dev.alloc(3 * kPage, kPage);
        if (!staging || !queue) return false;

        error = "PSP already running";
        if (dev.read(dev.regs.psp + kAlive)) return false; // No reset or takeover of an existing ring.
        error = "PSP bootloader";
        if (!response(kBoot)) return false;
        for (const auto& image : fw.boot) {
            error = image.name;
            upload(image.data);
            dev.write(dev.regs.psp + 36, static_cast<uint32_t>((dev.mc + staging) >> 20));
            dev.write(dev.regs.psp + kBoot, image.type);
            if (image.type == 0x20000) {
                // Give the secure OS time to take over the mailbox.
                dev.delay(20000);
                for (unsigned i = 0; i < 2000 && !dev.read(dev.regs.psp + kAlive); ++i) dev.delay(1000);
                const uint32_t alive = dev.read(dev.regs.psp + kAlive);
                if (!alive || alive == UINT32_MAX) return false;
            } else if (!response(kBoot)) return false;
        }

        error = "PSP KM ring";
        if (!response(kControl)) return false;
        for (uint32_t i = 0; i < 3 * kPage / 4u; ++i) memory(queue)[i] = 0;
        dev.flush();
        const uint64_t mc = dev.mc + queue;
        dev.write(dev.regs.psp + 69, static_cast<uint32_t>(mc));
        dev.write(dev.regs.psp + 70, static_cast<uint32_t>(mc >> 32));
        dev.write(dev.regs.psp + 71, kPage);
        dev.write(dev.regs.psp + kControl, 0x20000);
        dev.delay(20000);
        return response(kControl);
    }

    // One outstanding GPCOM command. The ring, command/response buffer and
    // fence each occupy their own page. No buffer is reused before its fence.
    bool submit(uint32_t op, uint64_t mc = 0, uint32_t size = 0, uint32_t flags = 0, uint64_t pa = 0) {
        const uint32_t wptr = dev.read(dev.regs.psp + kWritePtr);
        if (wptr >= kPage / 4u || (wptr & 15u)) return false;
        auto* frame = memory(queue) + wptr;
        auto* cmd = memory(queue + kPage);
        auto* fence = memory(queue + 2 * kPage);
        for (uint32_t i = 0; i < 1024u / 4; ++i) cmd[i] = 0;
        cmd[2] = abi::cpu_to_le32(op);
        address(cmd + 7, mc);
        cmd[9] = abi::cpu_to_le32(size);
        cmd[10] = abi::cpu_to_le32(flags);
        address(cmd + 11, pa);
        address(frame, dev.mc + queue + kPage);
        address(frame + 3, dev.mc + queue + 2 * kPage);
        frame[5] = abi::cpu_to_le32(++seq);
        dev.flush();
        dev.write(dev.regs.psp + kWritePtr, (wptr + 16u) % (kPage / 4u));
        for (unsigned i = 0; i < 2000; ++i) {
            dev.invalidate();
            if (abi::le32_to_cpu(*fence) == seq) {
                dev.psp_status = abi::le32_to_cpu(cmd[kStatus]);
                return dev.psp_status == 0;
            }
            dev.delay(1000);
        }
        return false;
    }

    bool load(const Images& fw, const char*& error) {
        if (!start(fw, error)) return false;
        error = "PSP table of contents";
        upload(fw.toc);
        if (!submit(0x20, dev.mc + staging, fw.toc.size)) return false;
        const uint32_t needed = abi::le32_to_cpu(memory(queue + kPage)[kStatus + 4]);
        // MP0 11.0.12 uses centralized C-state management. The power
        // controller must be running before the trusted aperture is set up.
        error = "SMU";
        upload(fw.smu);
        if (!submit(6, dev.mc + staging, fw.smu.size, 18)) return false;
        error = "PSP trusted memory";
        if (!needed || needed > dev.bytes) return false;
        const uint32_t tmr_size = (needed + kPage - 1u) & ~(kPage - 1u);
        const uint32_t tmr = dev.alloc(tmr_size, kMiB);
        if (!tmr || !submit(5, dev.mc + tmr, tmr_size, 2, dev.physical + tmr)) return false;

        for (uint32_t i = 0; i < fw.count; ++i) {
            const auto& image = fw.ip[i];
            error = image.name;
            upload(image.data);
            if (!submit(6, dev.mc + staging, image.data.size, image.type)) return false;
        }
        error = "PSP RLC autoload";
        if (!submit(0x21)) return false;
        error = nullptr;
        return true;
    }
};

struct Files {
    uint8_t* raw[kParts]{};
    ~Files() { for (auto* file : raw) if (file) usr::free(file); }
};

} // namespace

bool firmware_resident(Device& dev) {
    const uint32_t alive = dev.read(dev.regs.psp + kAlive);
    if (!alive || alive == UINT32_MAX || dev.read(dev.regs.psp + kControl) != 0x80020000u || dev.read(dev.regs.psp + 71) != kPage)
        return false;
    const uint64_t base = dev.read(dev.regs.psp + 69) | (uint64_t{dev.read(dev.regs.psp + 70)} << 32);
    const uint32_t wptr = dev.read(dev.regs.psp + kWritePtr);
    if (dev.bytes < kMiB + 3 * kPage || base != dev.mc + ((dev.bytes - kMiB) & ~(kMiB - 1)) - 3 * kPage ||
        wptr < 4 * 16 || wptr >= kPage / 4 || (wptr & 15)) return false;
    dev.invalidate();
    const auto* words = reinterpret_cast<const volatile uint32_t*>(dev.vram + (base - dev.mc));
    const auto* last = words + wptr - 16;
    const auto* cmd = words + kPage / 4;
    auto addr = [](const volatile uint32_t* p) {
        return abi::le32_to_cpu(p[0]) | (uint64_t{abi::le32_to_cpu(p[1])} << 32);
    };
    // The last submitted command must be the successful RLC autoload.
    return addr(last) == base + kPage && addr(last + 3) == base + 2 * kPage &&
           abi::le32_to_cpu(last[5]) == wptr / 16 && last[5] == words[2 * kPage / 4] &&
           abi::le32_to_cpu(cmd[2]) == 0x21 && cmd[kStatus] == 0;
}

bool load_firmware(Device& dev, const char* prefix, const char*& error) {
    error = "PSP device";
    if (!prefix || !dev.ring || !dev.mmio || !dev.vram || dev.isa != Isa::kGfx103) return false;
    // Validate the complete set before touching the boot mailbox. PSP firmware
    // authentication is performed by the hardware at each subsequent step.
    Files files;
    Images images;
    amd::FirmwareReader reader(*dev.ring);
    for (unsigned i = 0; i < kParts; ++i) {
        error = kNames[i];
        size_t size = 0;
        if (!reader.load(prefix, error, &files.raw[i], &size)) {
            error = "missing firmware";
            return false;
        }
        if (!images.parse(static_cast<Part>(i), {files.raw[i], static_cast<uint32_t>(size)})) {
            error = "invalid firmware";
            return false;
        }
    }
    return Psp{dev}.load(images, error);
}

} // namespace fb::rdna
