// AMD RDNA. Adopt the firmware's linear scanout without touching DCN.
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-rdna/rdna_device.h"
#include "drivers/amd-rdna/rdna_fw.h"
#include "drivers/common/wc_read.h"

namespace fb {
namespace rdna {
namespace {

struct Chip {
    uint16_t id;
    Isa isa;
    const char* name;
    const char* firmware;
};
constexpr Chip kChips[] = {
    {abi::kPciDevAmdNavi23, Isa::kGfx103, "amd-navi23", "dimgrey_cavefish"},
};

// GC 10.3 MMIO segments 0 and 1.
constexpr uint32_t kGc = 0x1260, kGc1 = 0xa000;
constexpr uint32_t kFbBase = kGc + 0x16fc, kFbTop = kGc + 0x16fd, kFbOffset = kGc + 0x16e7;
constexpr uint32_t kLow = kGc + 0x1701, kHigh = kGc + 0x1702;
constexpr uint32_t kCpStat = kGc + 0xf40, kMec = kGc + 0xf55, kMe = kGc + 0xf56;
constexpr uint32_t kBoot = kGc1 + 0x4e8d, kContext = kGc + 0x15fc;
constexpr uint32_t kMemSize = 0xd20 + 0xc3; // NBIO RCC_CONFIG_MEMSIZE, MiB

Device device;

void status(FbDev* self, gpu::Vec<char>& out) {
    auto& d = *reinterpret_cast<Device*>(self);
    auto hex = [&](const char* key, uint32_t value) {
        while (*key) (void)out.push(*key++);
        for (int n = 28; n >= 0; n -= 4) (void)out.push("0123456789abcdef"[value >> n & 15u]);
    };
    for (const char* s = " gfx="; *s; ++s) (void)out.push(*s);
    for (const char* s = d.graphics_info; *s; ++s) (void)out.push(*s);
    hex(" pixel=", d.probe_pixel);
    hex(" depth=", d.probe_z);
    hex(" gfx_rptr=", d.gfx.rptr);
    hex(" gfx_wptr=", static_cast<uint32_t>(d.gfx.wptr));
    hex(" gfx_stat=", d.gfx.status);
    hex(" gfx_off=", d.gfx.offset);
    hex(" addr_cfg=", d.read(0x263e));
    hex(" rasters=", d.draws);
    hex(" sampled=", d.sampled);
    hex(" direct=", d.direct);
    hex(" native_vs=", d.native_vs);
    hex(" indexed=", d.indexed);
    hex(" direct_vb=", d.direct_vb);
    hex(" direct_ib=", d.direct_ib);
    hex(" clears=", d.clears);
    hex(" z_loads=", d.z_loads);
    hex(" z_stores=", d.z_stores);
    if (!d.gfx.ready) {
        hex(" active0=", d.read(0x31a0));
        hex(" active1=", d.read(0x31a1));
        hex(" csib=", d.read(0xeca4));
    }
    hex(" fb_base=", d.read(kFbBase));
    hex(" fb_top=", d.read(kFbTop));
    hex(" fb_offset=", d.read(kFbOffset));
    hex(" mem_mib=", d.read(kMemSize));
    hex(" sys_low=", d.read(kLow));
    hex(" sys_high=", d.read(kHigh));
    hex(" ctx0=", d.read(kContext));
    hex(" cp_stat=", d.read(kCpStat));
    hex(" mec=", d.read(kMec));
    hex(" me=", d.read(kMe));
    hex(" rlc_boot=", d.read(kBoot));
    hex(" psp_boot=", d.read(0x16063));
    hex(" psp_cmd=", d.read(0x16080));
    hex(" psp_status=", d.psp_status);
    hex(" psp_wptr=", d.read(0x16083));
    hex(" psp_alive=", d.read(0x16091));
    hex(" q_wptr=", static_cast<uint32_t>(d.queue.wptr));
    if (!d.queue.ready && (d.queue.offset || d.queue.active)) {
        hex(" q_base=", d.queue.base);
        hex(" q_rptr=", d.queue.rptr);
        hex(" q_hw_wptr=", d.queue.hw_wptr);
        hex(" q_active=", d.queue.active);
        hex(" q_error=", d.queue.error);
        hex(" q_eop_rd=", d.queue.eop_rptr);
        hex(" q_eop_wr=", d.queue.eop_wptr);
        hex(" q_bell=", d.queue.bell);
    }
}

const char* start(Device& d, const Chip& chip, uint64_t visible, uint64_t front_end) {
    if (sizeof(uintptr_t) < 8 || !d.doorbell || d.doorbell_bytes < 4096) return "no compute doorbell";

    // VMID 0 uses the firmware's existing MC aperture, not the PCI address.
    // Respect both the physical memory limit (excludes firmware reservations)
    // and the CPU-visible part of BAR0, including with resizable BAR enabled.
    const uint32_t base = d.read(kFbBase), top = d.read(kFbTop), mb = d.read(kMemSize);
    if (top < base || top > 0xffffff || !mb || mb > (top - base + 1u) * 16u) return "invalid VRAM range";
    const uint64_t usable = uint64_t{mb} << 20;
    if (visible > usable) visible = usable;
    if (visible > UINT32_MAX) visible = UINT32_MAX;
    if (front_end >= visible || visible - front_end < (64u << 20)) return "limited VRAM aperture";
    d.floor = static_cast<uint32_t>(front_end);
    d.bytes = static_cast<uint32_t>(visible);
    d.mc = uint64_t{base} << 24;
    d.physical = uint64_t{d.read(kFbOffset)} << 24;
    if (d.read(kLow) > d.mc >> 18 || d.read(kHigh) < (d.mc + visible - 1) >> 18 || (d.read(kContext) & 1u))
        return "no VMID0 aperture";

    // Keep the PSP, its command pages and trusted memory separate from
    // the queue across gpu-srv restarts, regardless of the TOC's size.
    const uint32_t firmware_floor = d.bytes - (32u << 20);
    // Never take over another driver's firmware or live command queues.
    if ((d.read(kMec) & 0x50000000) != 0x50000000 || (d.read(kMe) & 0x15000000) != 0x15000000 ||
        d.read(kCpStat)) return "command processor busy";
    if (d.read(kBoot) & 0x80000000) {
        if (!firmware_resident(d)) return "unknown resident firmware";
    } else {
        const char* why = nullptr;
        d.floor = firmware_floor;
        if (!load_firmware(d, chip.firmware, why)) return why;
        if (!d.wait(kBoot, 0x80000000, 0x80000000, 2000000) || !d.wait(kCpStat, ~0u, 0, 2000000))
            return "RLC autoload timeout";
    }
    d.floor = static_cast<uint32_t>(front_end);
    d.bytes = firmware_floor;
    if (const char* why = attach_compute(d)) return why;
    attach_raster(d);
    // Expose only the gap between the front buffer and the lowest private
    // allocation. All BO offsets used by the server are relative to pixels.
    if (d.base.pipe_raster) {
        d.base.vram_bytes = d.bytes - (reinterpret_cast<uintptr_t>(d.base.pixels) - d.vram);
        d.base.tex_pitch_align = 256;
    }
    return nullptr;
}

FbDev* probe(Device& d, abi::IoRing& ring, const abi::PciDevInfo& p, const Chip& chip) {
    const uint64_t off = p.fb_boot_off, visible = p.bar[0].map_size;
    const uint64_t size = uint64_t{p.fb_boot_height} * p.fb_boot_pitch;
    if (!abi::pci_bar_va(p, 0) || !abi::pci_bar_va(p, 5) || p.bar[5].map_size < 0x80000 ||
        p.fb_boot_bar != 0 || off >= visible || (off & 3u) || p.fb_boot_bpp != 32 || !p.fb_boot_width ||
        !size || size > visible - off || p.fb_boot_pitch < uint64_t{p.fb_boot_width} * 4u || (p.fb_boot_pitch & 3u))
        return nullptr;
    d.ring = &ring;
    d.isa = chip.isa;
    d.vram = abi::pci_bar_va(p, 0);
    d.mmio = abi::pci_bar_va(p, 5);
    d.doorbell = abi::pci_bar_va(p, 2);
    d.doorbell_bytes = static_cast<uint32_t>(p.bar[2].map_size);
    auto& b = d.base;
    b.name = chip.name;
    b.hw_present = true;
    b.width = p.fb_boot_width;
    b.height = p.fb_boot_height;
    b.pitch = p.fb_boot_pitch;
    b.bpp = p.fb_boot_bpp;
    b.pixels = reinterpret_cast<volatile uint32_t*>(d.vram + off);
    b.fb_bytes = b.vram_bytes = static_cast<size_t>(size);
    b.hw_status = status;
    attach_wc_read(b, p.bar[0]);
    const char* why = start(d, chip, visible, off + size);
    b.hw_info = why ? why : "wave32 compute";
    return &b;
}

} // namespace
} // namespace rdna

FbDev* probe_amd_rdna_pci(abi::IoRing& ring, const abi::PciDevInfo& p) {
    for (const auto& chip : rdna::kChips)
        if (p.vendor == abi::kPciVendAti && p.device == chip.id && p.cls == abi::kPciClassDisplay)
            return rdna::probe(rdna::device, ring, p, chip);
    return nullptr;
}

} // namespace fb
