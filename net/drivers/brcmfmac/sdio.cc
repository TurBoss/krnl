// Broadcom FullMAC Wi-Fi on SDIO: BCM4330 (MIPS Creator CI20), BCM43430 and BCM43455 (Raspberry Pi)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "common/sdio_msc.h"
#include "common/sdio_sdhci.h"
#include "drivers/brcmfmac/fullmac.h"

namespace net {
namespace {

using namespace usr;

struct Device : brcm::SdioFullmac {
    using SdioFullmac::SdioFullmac;
    ~Device() {
        destroy(msc);
        destroy(sdhci);
    }
    MscSdioHost* msc = nullptr;
    SdhciSdioHost* sdhci = nullptr;
    char board[sizeof(abi::PlatformDevInfo::compat)]{}; // the firmware may come later
};

} // namespace

NicDev* probe_brcmfmac_sdio(abi::IoRing& ring, const abi::PlatformDevInfo& info) {
    if (info.kind != abi::kPlatformBcmSdioWifi || !info.mmio_va || info.mmio_size < 0x100u) return nullptr;
    init_heap(&ring);
    auto* d = make<Device>(ring);
    if (!d) return nullptr;
    constexpr char kIngenic[] = "ingenic,jz4780-mmc";
    const bool ingenic = __builtin_memcmp(info.compat, kIngenic, sizeof(kIngenic)) == 0;
    SdioHost* host = nullptr;
    if (ingenic) host = d->msc = make<MscSdioHost>(ring, info.mmio_va, info.clock_hz, info.irq);
    else host = d->sdhci = make<SdhciSdioHost>(ring, info.mmio_va, info.clock_hz, info.irq);
    __builtin_memcpy(d->board, ingenic ? "img,ci20" : info.compat, ingenic ? sizeof("img,ci20") : sizeof(d->board));
    uint8_t mac[6];
    __builtin_memcpy(mac, info.mac, 6);
    NicDev* nic = nullptr;
    // the boards are named as in their device trees, like the NVRAM files of linux-firmware
    if (host && d->start(host, d->board, mac)) {
        wifi::WifiRadio radio = d->radio(mac);
        radio.destroy = [](void* c) { destroy(static_cast<Device*>(static_cast<brcm::SdioFullmac*>(c))); };
        nic = wifi::wifi_create_nic(ring, radio);
    }
    if (!nic) destroy(d);
    return nic;
}

} // namespace net
