#pragma once

#include "abi/endian.h"
#include "abi/pci.h"
#include "common/ring_client.h"

namespace fb {

struct FbDev {
    const char* name = nullptr;
    bool hw_present = false;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t pitch = 0; // bytes per scanline
    uint32_t bpp = 32;
    volatile uint32_t* pixels = nullptr;
    size_t fb_bytes = 0;
};

FbDev* probe_boot_fb(abi::IoRing& ring);
FbDev* probe_bochs_vbe_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
FbDev* probe_fb(abi::IoRing& ring);

} // namespace fb
