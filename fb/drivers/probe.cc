#include "drivers/fb_drv.h"

namespace fb {
namespace {

struct PciFbDriverEntry {
    uint16_t vendor;
    uint16_t device;
    FbDev* (*probe)(abi::IoRing&, const abi::PciDevInfo&);
};

constexpr PciFbDriverEntry kPciFbDrivers[] = {
    {abi::kPciVendBochs, abi::kPciDevBochsVga, probe_bochs_vbe_pci},
};

FbDev g_mem_fb{};

uint16_t parse_hex_n(const char* s, int digs) {
    uint16_t v = 0;
    for (int i = 0; i < digs; ++i) {
        const char c = s[i];
        uint16_t d = 0;
        if (c >= '0' && c <= '9') d = static_cast<uint16_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint16_t>(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') d = static_cast<uint16_t>(10 + c - 'A');
        v = static_cast<uint16_t>((v << 4) | d);
    }
    return v;
}

uintptr_t mem_fb_va_base() {
#if __SIZEOF_POINTER__ == 8
    return 0x0000001000040000ULL;
#else
    return 0x10040000U;
#endif
}

} // namespace

FbDev* probe_fb(abi::IoRing& ring) {
    // 0. Prefer firmware/bootloader-initialized framebuffer (e.g., UEFI GOP) at boot resolution.
    if (FbDev* d = probe_boot_fb(ring)) return d;

    // 1. Scan /dev/pci against the registered display driver table.
    const int32_t pfd = usr::p9_open(ring, "/dev/pci", abi::kOpenRead);
    if (pfd >= 0) {
        char pbuf[1024]{};
        const int32_t pn = usr::p9_read(ring, pfd, pbuf, sizeof(pbuf) - 1);
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(pfd), 0, 0, 0, 108));
        if (pn > 0) {
            pbuf[pn] = '\0';
            const char* p = pbuf;
            while (*p != '\0') {
                const char* ln = p;
                while (*p != '\0' && *p != '\n') ++p;
                const size_t ll = static_cast<size_t>(p - ln);
                if (*p == '\n') ++p;
                if (ll < 17 || ln[2] != ':' || ln[5] != '.' || ln[12] != ':') continue;
                const uint16_t vend = parse_hex_n(ln + 8, 4);
                const uint16_t did  = parse_hex_n(ln + 13, 4);
                for (const auto& drv : kPciFbDrivers) {
                    if (drv.vendor == vend && drv.device == did) {
                        const uint8_t bus  = static_cast<uint8_t>(parse_hex_n(ln, 2));
                        const uint8_t slot = static_cast<uint8_t>(parse_hex_n(ln + 3, 2));
                        const uint8_t func = static_cast<uint8_t>(ln[6] - '0');
                        abi::PciDevInfo pinfo{};
                        abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0,
                                                   reinterpret_cast<uintptr_t>(&pinfo),
                                                   sizeof(pinfo), 3, 109);
                        q.aux[0] = abi::pci_encode_bdf(bus, slot, func);
                        if (usr::ring_call(ring, q) == 0 && pinfo.present) {
                            if (FbDev* d = drv.probe(ring, pinfo)) return d;
                        }
                    }
                }
            }
        }
    }

    // 2. Headless fallback: demand-mapped 320x200x32 virtual framebuffer in user VA.
    constexpr uint32_t kW = 320;
    constexpr uint32_t kH = 200;
    constexpr size_t kBytes = static_cast<size_t>(kW) * kH * 4u;
    const uintptr_t va = mem_fb_va_base();
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kMap, 0, va, static_cast<uint32_t>(kBytes),
                                           abi::kProtRead | abi::kProtWrite | abi::kMapLazy, 110)) == 0) {
        g_mem_fb = FbDev{};
        g_mem_fb.name = "mem-fb";
        g_mem_fb.hw_present = false;
        g_mem_fb.width = kW;
        g_mem_fb.height = kH;
        g_mem_fb.bpp = 32;
        g_mem_fb.pitch = kW * 4u;
        g_mem_fb.pixels = reinterpret_cast<volatile uint32_t*>(va);
        g_mem_fb.fb_bytes = kBytes;
        return &g_mem_fb;
    }
    return nullptr;
}

} // namespace fb
