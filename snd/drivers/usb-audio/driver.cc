// USB Audio Class (UAC 1.0) isochronous playback driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/mem.h"
#include "core/usb_client.h"
#include "drivers/snd_drv.h"

namespace snd {
namespace {

constexpr uint32_t kPackets = 64;   // queued ahead
constexpr uint32_t kWaitMs = 100;   // without any packet leaving the device is gone or stuck

struct UsbAudioDev {
    SndDev       base{};
    usb::UsbHcd* hcd = nullptr;
    usb::UsbAudioEndpoint ep{};
    usb::UsbPipe pipe{};
    uint32_t     frame_bytes = 4;
    uint32_t     packet_rate = 1000;
    uint32_t     fraction = 0;      // of a sample frame carried to the next packet, in 1 / packet_rate
    uint32_t     next_buf = 0;
    uint32_t     filled = 0, size = 0; // of the packet being put together, which may take several writes
};

bool usb_audio_set_volume(SndDev* self, uint8_t vol) {
    self->volume = vol > 100u ? 100u : vol;
    return true;
}

// Completed packets make room; errors are packets the controller could not send in time.
bool room(UsbAudioDev* d) {
    usb::UsbPipe& p = d->pipe;
    usb::UsbXfer x{};
    for (;;) {
        while (usb::usb_pipe_next(d->hcd, &p, &x)) {}
        if (p.tail - p.head < p.slots) return true;
        uint32_t ms = 0;
        for (const uint32_t done = p.done; p.done == done && ms < kWaitMs;) {
            if (usb::usb_pipe_wait(d->hcd, &p, 10u)) ms += 10u;
            d->hcd->pipe_poll(d->hcd, &p);
        }
        if (ms >= kWaitMs) return false;
    }
}

// The sample rate need not be a multiple of the packet rate.
uint32_t packet_size(UsbAudioDev* d) {
    const uint32_t sum = d->ep.sample_rate + d->fraction;
    d->fraction = sum % d->packet_rate;
    const uint32_t frames = sum / d->packet_rate, most = d->ep.max_pkt / d->frame_bytes;
    return (frames < most ? frames : most) * d->frame_bytes;
}

void scale(const UsbAudioDev* d, uint8_t* p) {
    if (d->ep.bits != 16u || d->base.volume >= 100u) return;
    for (uint32_t i = 0; i + 1u < d->size; i += 2u) {
        abi::wr_le16(p + i, static_cast<uint16_t>(static_cast<int16_t>(abi::rd_le16(p + i)) * d->base.volume / 100));
    }
}

int32_t usb_audio_write_pcm(SndDev* self, abi::IoRing& /*ring*/, const void* pcm, size_t bytes) {
    auto* d = reinterpret_cast<UsbAudioDev*>(self);
    if (!pcm) return 0;
    const auto* src = static_cast<const uint8_t*>(pcm);
    size_t at = 0;
    while (at < bytes) {
        if (!d->filled) {
            if (!room(d)) break;
            d->size = packet_size(d);
        }
        // Packets below the nominal size would let the device run dry, so the rest waits for the next write.
        uint8_t* dst = d->pipe.data(d->next_buf);
        const size_t n = bytes - at < d->size - d->filled ? bytes - at : d->size - d->filled;
        __builtin_memcpy(dst + d->filled, src + at, n);
        at += n;
        d->filled += static_cast<uint32_t>(n);
        if (d->filled < d->size) break;
        scale(d, dst);
        d->filled = 0;
        if (!usb::usb_pipe_submit(d->hcd, &d->pipe, d->next_buf, d->size)) break;
        d->next_buf = (d->next_buf + 1u) % d->pipe.bufs;
        d->base.frames_played += d->size / d->frame_bytes;
    }
    return static_cast<int32_t>(at);
}

bool start(UsbAudioDev* d) {
    const usb::UsbAudioEndpoint& ep = d->ep;
    const usb::UsbDevice& dev = usb::client_device(d->hcd);
    d->frame_bytes = static_cast<uint32_t>(ep.channels) * (ep.bits / 8u);
    if (!d->frame_bytes || ep.max_pkt < d->frame_bytes || !ep.sample_rate) return false;
    auto request = [&](uint8_t type, uint8_t req, uint16_t value, uint16_t index, void* data, uint16_t len) {
        return d->hcd->control_xfer(d->hcd, dev.addr, dev.speed, dev.ep0_max_pkt, usb::make_setup(type, req, value, index, len), data, len) >= 0;
    };
    if (!request(0x01u, usb::kReqSetInterface, ep.alt_setting, ep.iface_num, nullptr, 0u)) return false;
    // SET_CUR of SAMPLING_FREQ_CONTROL, which endpoints with a single rate may refuse.
    uint8_t rate[3] = {static_cast<uint8_t>(ep.sample_rate), static_cast<uint8_t>(ep.sample_rate >> 8), static_cast<uint8_t>(ep.sample_rate >> 16)};
    (void)request(0x22u, 0x01u, 0x0100u, ep.ep_num, rate, sizeof(rate));

    const uint32_t shift = ep.interval > 1u ? ep.interval - 1u : 0u;
    d->packet_rate = (dev.speed >= usb::UsbSpeed::kHigh ? 8000u : 1000u) >> (shift < 8u ? shift : 8u);
    usb::UsbPipe& p = d->pipe;
    usb::usb_pipe_endpoint(&p, dev, ep.ep_num, false, ep.max_pkt);
    p.is_isoc  = true;
    p.interval = ep.interval;
    p.slots = p.bufs = kPackets;
    p.buf_size = 64;
    while (p.buf_size < ep.max_pkt) p.buf_size *= 2u;
    return ep.sample_rate >= d->packet_rate && usb::usb_pipe_open(d->hcd, &p);
}

SndDev* open_card(const abi::UsbDevInfo& info, const usb::UsbAudioEndpoint& ep) {
    auto* d = usr::make<UsbAudioDev>();
    if (!d) return nullptr;
    d->hcd = usb::client_open(info);
    d->ep = ep;
    if (!d->hcd || !usb::client_claim(d->hcd, ep.iface_num, "snd-srv") || !start(d)) {
        usb::client_close(d->hcd);
        usr::destroy(d);
        return nullptr;
    }
    d->base.name        = "usb-audio";
    d->base.hw_present  = true;
    d->base.sample_rate = ep.sample_rate;
    d->base.channels    = ep.channels;
    d->base.bits        = ep.bits;
    d->base.write_pcm   = usb_audio_write_pcm;
    d->base.set_volume  = usb_audio_set_volume;
    return &d->base;
}

} // namespace

size_t probe_usb_audio(abi::IoRing& ring, SndDev** out, size_t max) {
    constexpr uint32_t kServiceMs = 10000;
    if (!max || !usb::client_attach(ring, kServiceMs)) return 0;
    size_t n = 0;
    abi::UsbDevInfo info{};
    for (uint32_t id = 0; n < max && usb::client_next(id, &info); id = info.id) {
        usr::Vec<uint8_t> cfg;
        usb::UsbFunctions f;
        if (!usb::client_selected_config(info, &cfg)) continue;
        usb::parse_functions(cfg.data(), static_cast<uint16_t>(cfg.size()), &f);
        if (f.audio.present && (out[n] = open_card(info, f.audio)) != nullptr) ++n;
    }
    return n;
}

} // namespace snd
