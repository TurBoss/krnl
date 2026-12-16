// USB Audio Class (UAC 1.0) isochronous playback driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/usb.h"
#include "drivers/snd_drv.h"

// Native USB Audio Class 1.0 (UAC1) Driver (C-Media CM6501 & QEMU usb-audio).
// Activates the AudioStreaming alt-setting, configures sample rate via SET_CUR,
// and streams 16-bit PCM frames over Isochronous-OUT (OHCI IsoTD / UHCI IsoTD).

namespace snd {
namespace {

struct UsbAudioDev {
    SndDev      base;
    usb::UsbBus bus;
};

UsbAudioDev g_usb_audio{};

bool usb_audio_set_volume(SndDev* self, uint8_t vol) {
    if (vol > 100u) vol = 100u;
    self->volume = vol;
    return true;
}

int32_t usb_audio_write_pcm(SndDev* self, abi::IoRing& /*ring*/, const void* pcm, size_t bytes) {
    auto* d = reinterpret_cast<UsbAudioDev*>(self);
    usb::UsbHcd* hcd = d->bus.hcd;
    if (!hcd || !hcd->isoc_out || !d->bus.audio.present || !pcm || bytes == 0u) return 0;

    const auto& ep = d->bus.audio;
    const uint32_t frame_bytes = static_cast<uint32_t>(ep.channels) * (ep.bits / 8u);
    if (frame_bytes == 0u) return 0;
    uint16_t pkt_bytes = static_cast<uint16_t>((ep.sample_rate * frame_bytes) / 1000u);
    if (pkt_bytes == 0u || pkt_bytes > ep.max_pkt) pkt_bytes = ep.max_pkt;
    if (pkt_bytes > 512u) pkt_bytes = 512u;

    const auto* src = static_cast<const uint8_t*>(pcm);
    const int32_t vol = static_cast<int32_t>(d->base.volume);
    uint8_t scaled[512]{};

    size_t sent = 0;
    while (sent < bytes) {
        uint16_t chunk = static_cast<uint16_t>((bytes - sent > pkt_bytes) ? pkt_bytes : (bytes - sent));
        if (ep.bits == 16u && vol < 100) {
            for (uint16_t i = 0; i + 1u < chunk; i = static_cast<uint16_t>(i + 2u)) {
                const int16_t s = static_cast<int16_t>(abi::rd_le16(src + sent + i));
                const int16_t v = static_cast<int16_t>((static_cast<int32_t>(s) * vol) / 100);
                abi::wr_le16(scaled + i, static_cast<uint16_t>(v));
            }
            if (hcd->isoc_out(hcd, ep.dev_addr, ep.speed, ep.ep_num, ep.max_pkt, scaled, chunk) < 0) {
                break;
            }
        } else {
            if (hcd->isoc_out(hcd, ep.dev_addr, ep.speed, ep.ep_num, ep.max_pkt, src + sent, chunk) < 0) {
                break;
            }
        }
        sent += chunk;
    }

    d->base.frames_played += sent / frame_bytes;
    return static_cast<int32_t>(sent);
}

} // namespace

SndDev* probe_usb_audio_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo, uint32_t pid) {
    // One device, and only OHCI and UHCI have isochronous transfers.
    if (g_usb_audio.bus.hcd || (pinfo.prog_if != usb::kProgIfOhci && pinfo.prog_if != usb::kProgIfUhci)) return nullptr;
    usb::UsbHcd* hcd = usb::open_controller(ring, pinfo, pid);
    if (!hcd) return nullptr;
    usb::UsbBus bus{};
    if (!hcd->isoc_out || !usb::enumerate_bus(hcd, ring, &bus) || !bus.audio.present) {
        usb::close_controller(hcd);
        return nullptr;
    }

    const auto& ep = bus.audio;
    uint16_t mps0 = 64u;
    for (uint8_t i = 0; i < bus.dev_count; ++i) {
        if (bus.devs[i].addr == ep.dev_addr) { mps0 = bus.devs[i].ep0_max_pkt; break; }
    }

    // 1. Activate AudioStreaming alternate setting via SET_INTERFACE
    usb::SetupPacket set_if{};
    set_if.bmRequestType = 0x01u; // Host-to-Device | Standard | Interface
    set_if.bRequest      = usb::kReqSetInterface;
    set_if.wValue        = abi::cpu_to_le16(ep.alt_setting);
    set_if.wIndex        = abi::cpu_to_le16(ep.iface_num);
    set_if.wLength       = 0u;
    if (hcd->control_xfer(hcd, ep.dev_addr, ep.speed, mps0, set_if, nullptr, 0u) < 0) {
        usb::close_controller(hcd);
        return nullptr;
    }
    usb::keep_controller(hcd, "snd-srv");

    // 2. Best-effort UAC1 SET_CUR Sampling Frequency Control on the isochronous OUT endpoint
    uint8_t freq3[3] = {
        static_cast<uint8_t>(ep.sample_rate & 0xFFu),
        static_cast<uint8_t>((ep.sample_rate >> 8) & 0xFFu),
        static_cast<uint8_t>((ep.sample_rate >> 16) & 0xFFu),
    };
    usb::SetupPacket set_rate{};
    set_rate.bmRequestType = 0x22u; // Host-to-Device | Class | Endpoint
    set_rate.bRequest      = 0x01u; // SET_CUR
    set_rate.wValue        = abi::cpu_to_le16(0x0100u); // SAMPLING_FREQ_CONTROL
    set_rate.wIndex        = abi::cpu_to_le16(ep.ep_num);
    set_rate.wLength       = abi::cpu_to_le16(3u);
    (void)hcd->control_xfer(hcd, ep.dev_addr, ep.speed, mps0, set_rate, freq3, 3u);

    UsbAudioDev& d = g_usb_audio;
    d = UsbAudioDev{};
    d.bus                = static_cast<usb::UsbBus&&>(bus);
    d.base.name          = "usb-audio";
    d.base.hw_present    = true;
    d.base.sample_rate   = ep.sample_rate;
    d.base.channels      = ep.channels;
    d.base.bits          = ep.bits;
    d.base.volume        = 100u;
    d.base.frames_played = 0u;
    d.base.write_pcm     = usb_audio_write_pcm;
    d.base.set_volume    = usb_audio_set_volume;
    return &d.base;
}

} // namespace snd
