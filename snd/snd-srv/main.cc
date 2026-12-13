// ALSA-style multi-card audio server (/dev/snd/pcmC*D0p, controlC*, seq)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/audio.h"
#include "common/ring_client.h"
#include "drivers/snd_drv.h"

namespace {

uintptr_t shm_va_base() {
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
    return 0x0000001000120000ULL;
#else
    return 0x10120000U;
#endif
}

constexpr size_t kMaxMappedShm = 64;
uintptr_t g_shm_va[kMaxMappedShm];

char* map_client_shm(abi::IoRing& ring, uint32_t shm_id, uint32_t off = 0, uint32_t len = 0) {
    if (shm_id == 0 || shm_id >= kMaxMappedShm) return nullptr;
    if (off > 4096u || len > 4096u - off) return nullptr;
    if (g_shm_va[shm_id] == 0) {
        const uintptr_t va = shm_va_base() + static_cast<uintptr_t>(shm_id) * usr::kShmStride;
        if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, shm_id, va, 4096u, 0, 240)) != 0) {
            return nullptr;
        }
        g_shm_va[shm_id] = va;
    }
    return reinterpret_cast<char*>(g_shm_va[shm_id]);
}

bool starts_with(const char* s, size_t len, const char* pre) {
    size_t i = 0;
    while (pre[i] != '\0') {
        if (i >= len || s[i] != pre[i]) return false;
        ++i;
    }
    return true;
}

uint32_t parse_dec(const char* s, size_t len, size_t& pos) {
    while (pos < len && s[pos] == ' ') ++pos;
    uint32_t v = 0;
    while (pos < len && s[pos] >= '0' && s[pos] <= '9') {
        v = v * 10u + static_cast<uint32_t>(s[pos] - '0');
        ++pos;
    }
    return v;
}

struct CardState {
    snd::SndDev* drv = nullptr;
    int32_t      ep_pcm = -1;
    int32_t      ep_ctl = -1;
    uint8_t      volume = 80;
    uint8_t      mute = 0;
    uint32_t     sample_rate = 48000;
    uint8_t      channels = 2;
    uint8_t      bits = 16;
    uint64_t     frames_played = 0;
};

int32_t write_pcm_scaled(CardState& c, abi::IoRing& ring, const void* data, uint32_t bytes) {
    if (bytes == 0) return 0;
    const uint32_t frame_bytes = static_cast<uint32_t>(c.channels) * (c.bits / 8u);
    const uint32_t frames = (frame_bytes > 0) ? (bytes / frame_bytes) : 0u;
    const bool has_hw_mixer = (c.drv && c.drv->set_volume != nullptr);

    alignas(4) int16_t scaled[2048];
    uint32_t off = 0;
    while (off < bytes) {
        uint32_t chunk = bytes - off;
        if (chunk > sizeof(scaled)) chunk = sizeof(scaled);
        const auto* src = reinterpret_cast<const uint8_t*>(data) + off;
        if (c.bits == 16) {
            chunk &= ~uint32_t(1u);
            if (chunk == 0u) break;
            if (!c.mute && (has_hw_mixer || c.volume >= 100u)) {
                if (c.drv && c.drv->write_pcm) {
                    (void)c.drv->write_pcm(c.drv, ring, src, chunk);
                }
            } else {
                const uint32_t samples = chunk / 2u;
                for (uint32_t i = 0; i < samples; ++i) {
                    const int16_t s = static_cast<int16_t>(
                        static_cast<uint16_t>(src[i * 2u]) | (static_cast<uint16_t>(src[i * 2u + 1u]) << 8));
                    scaled[i] = c.mute ? 0 : static_cast<int16_t>((static_cast<int32_t>(s) * c.volume) / 100);
                }
                if (c.drv && c.drv->write_pcm) {
                    (void)c.drv->write_pcm(c.drv, ring, scaled, chunk);
                }
            }
        } else if (c.drv && c.drv->write_pcm) {
            (void)c.drv->write_pcm(c.drv, ring, src, chunk);
        }
        off += chunk;
    }
    c.frames_played += frames;
    if (c.drv && c.drv->frames_played > c.frames_played) c.frames_played = c.drv->frames_played;
    return static_cast<int32_t>(bytes);
}

void play_synth_tone(CardState& c, abi::IoRing& ring, uint32_t freq_hz, uint32_t dur_ms) {
    if (freq_hz < 20u) freq_hz = 440u;
    if (freq_hz > 24000u) freq_hz = 24000u;
    if (dur_ms == 0u) dur_ms = 20u;
    if (dur_ms > 2000u) dur_ms = 2000u;
    const uint32_t rate = c.sample_rate ? c.sample_rate : 48000u;
    const uint32_t total_frames = (rate * dur_ms) / 1000u;
    uint32_t half_period = rate / (freq_hz * 2u);
    if (half_period == 0u) half_period = 1u;

    int16_t buf[512]{}; // 256 stereo frames = 1024 bytes
    uint32_t sent = 0;
    while (sent < total_frames) {
        uint32_t chunk = total_frames - sent;
        if (chunk > 256u) chunk = 256u;
        for (uint32_t i = 0; i < chunk; ++i) {
            const int16_t s = (((sent + i) / half_period) & 1u) ? 10000 : -10000;
            buf[i * 2u]      = s;
            buf[i * 2u + 1u] = s;
        }
        (void)write_pcm_scaled(c, ring, buf, chunk * 4u);
        sent += chunk;
    }
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    snd::SndDev* probed[snd::kMaxSndCards]{};
    const size_t card_count = snd::probe_all_snd(ring, probed, snd::kMaxSndCards);
    if (card_count == 0) {
        usr::queue_exit(ring, 0);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    CardState cards[snd::kMaxSndCards]{};
    // Register /dev/snd/pcmC<N>D0p endpoints first so queued PCM writes drain before control/seq reads.
    for (size_t i = 0; i < card_count; ++i) {
        cards[i].drv = probed[i];
        if (probed[i]) {
            if (probed[i]->sample_rate) cards[i].sample_rate = probed[i]->sample_rate;
            if (probed[i]->channels)    cards[i].channels = static_cast<uint8_t>(probed[i]->channels);
            if (probed[i]->bits)        cards[i].bits = static_cast<uint8_t>(probed[i]->bits);
            if (probed[i]->volume)      cards[i].volume = probed[i]->volume;
        }
        char pcm_path[32] = "/dev/snd/pcmC0D0p";
        pcm_path[13] = static_cast<char>('0' + i);
        cards[i].ep_pcm = usr::ring_call(ring, usr::make_sqe(
            abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(pcm_path), 17, 0,
            static_cast<uint64_t>(240 + i)));
    }
    for (size_t i = 0; i < card_count; ++i) {
        char ctl_path[32] = "/dev/snd/controlC0";
        ctl_path[17] = static_cast<char>('0' + i);
        cards[i].ep_ctl = usr::ring_call(ring, usr::make_sqe(
            abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(ctl_path), 18, 0,
            static_cast<uint64_t>(248 + i)));
    }
    static constexpr char kSeqPath[] = "/dev/snd/seq";
    const int32_t ep_seq = usr::ring_call(ring, usr::make_sqe(
        abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(kSeqPath), sizeof(kSeqPath) - 1, 0, 255));

    size_t seq_card = 0;
    uint32_t seq_events = 0;

    abi::IpcMsg msg{};
    for (;;) {
        const int32_t r = usr::ring_call(ring, usr::make_sqe(
            abi::OpCode::kIpcRecv, abi::kIpcRecvAny,
            reinterpret_cast<uintptr_t>(&msg), sizeof(msg), 0, 256));
        if (r <= 0) continue;

        const int32_t ep = static_cast<int32_t>(msg.reserved);
        int32_t reply_code = 0;
        char* shm = (msg.shm_id != 0) ? map_client_shm(ring, msg.shm_id, msg.shm_offset, msg.len) : nullptr;
        char* buf = shm ? (shm + msg.shm_offset) : nullptr;

        int32_t pcm_idx = -1;
        int32_t ctl_idx = -1;
        for (size_t i = 0; i < card_count; ++i) {
            if (ep == cards[i].ep_pcm) { pcm_idx = static_cast<int32_t>(i); break; }
            if (ep == cards[i].ep_ctl) { ctl_idx = static_cast<int32_t>(i); break; }
        }

        if (msg.op == static_cast<uint32_t>(abi::OpCode::kRead)) {
            if (ctl_idx >= 0 && buf) {
                const CardState& c = cards[ctl_idx];
                char out[192]{};
                size_t p = 0;
                p = usr::append_str(out, p, "card=");
                p = usr::append_uint(out, p, static_cast<uint32_t>(ctl_idx));
                p = usr::append_str(out, p, " drv=");
                p = usr::append_str(out, p, (c.drv && c.drv->name) ? c.drv->name : "unknown");
                p = usr::append_str(out, p, " hw=");
                p = usr::append_uint(out, p, (c.drv && c.drv->hw_present) ? 1u : 0u);
                p = usr::append_str(out, p, " rate=");
                p = usr::append_uint(out, p, c.sample_rate);
                p = usr::append_str(out, p, " ch=");
                p = usr::append_uint(out, p, c.channels);
                p = usr::append_str(out, p, " bits=");
                p = usr::append_uint(out, p, c.bits);
                p = usr::append_str(out, p, " vol=");
                p = usr::append_uint(out, p, c.volume);
                p = usr::append_str(out, p, " mute=");
                p = usr::append_uint(out, p, c.mute);
                p = usr::append_str(out, p, " frames=");
                p = usr::append_uint(out, p, static_cast<uint32_t>(c.frames_played));
                p = usr::append_str(out, p, "\n");
                const size_t n = (p < msg.len) ? p : msg.len;
                for (size_t i = 0; i < n; ++i) buf[i] = out[i];
                if (n < msg.len) buf[n] = '\0';
                reply_code = static_cast<int32_t>(n);
            } else if (ep == ep_seq && buf) {
                char out[128]{};
                size_t p = 0;
                p = usr::append_str(out, p, "cards=");
                p = usr::append_uint(out, p, static_cast<uint32_t>(card_count));
                p = usr::append_str(out, p, " active_card=");
                p = usr::append_uint(out, p, static_cast<uint32_t>(seq_card));
                p = usr::append_str(out, p, " events=");
                p = usr::append_uint(out, p, seq_events);
                p = usr::append_str(out, p, "\n");
                const size_t n = (p < msg.len) ? p : msg.len;
                for (size_t i = 0; i < n; ++i) buf[i] = out[i];
                if (n < msg.len) buf[n] = '\0';
                reply_code = static_cast<int32_t>(n);
            } else {
                reply_code = abi::kErrInval;
            }
        } else if (msg.op == static_cast<uint32_t>(abi::OpCode::kWrite)) {
            if (pcm_idx >= 0 && buf && msg.len > 0) {
                reply_code = write_pcm_scaled(cards[pcm_idx], ring, buf, msg.len);
            } else if (ctl_idx >= 0 && buf && msg.len > 0) {
                CardState& c = cards[ctl_idx];
                if (starts_with(buf, msg.len, "beep")) {
                    play_synth_tone(c, ring, 440u, 40u);
                    reply_code = static_cast<int32_t>(msg.len);
                } else if (starts_with(buf, msg.len, "vol ")) {
                    size_t pos = 4;
                    const uint32_t v = parse_dec(buf, msg.len, pos);
                    c.volume = static_cast<uint8_t>(v > 100u ? 100u : v);
                    if (c.drv && c.drv->set_volume) c.drv->set_volume(c.drv, c.volume);
                    reply_code = static_cast<int32_t>(msg.len);
                } else if (starts_with(buf, msg.len, "mute ")) {
                    size_t pos = 5;
                    c.mute = parse_dec(buf, msg.len, pos) ? 1u : 0u;
                    reply_code = static_cast<int32_t>(msg.len);
                } else if (starts_with(buf, msg.len, "rate ")) {
                    size_t pos = 5;
                    const uint32_t rt = parse_dec(buf, msg.len, pos);
                    if (rt >= 8000u && rt <= 96000u) {
                        c.sample_rate = rt;
                        if (c.drv) c.drv->sample_rate = rt;
                    }
                    reply_code = static_cast<int32_t>(msg.len);
                } else {
                    reply_code = abi::kErrInval;
                }
            } else if (ep == ep_seq && buf && msg.len > 0) {
                if (starts_with(buf, msg.len, "card ")) {
                    size_t pos = 5;
                    const uint32_t cid = parse_dec(buf, msg.len, pos);
                    if (cid < card_count) {
                        seq_card = cid;
                        reply_code = static_cast<int32_t>(msg.len);
                    } else {
                        reply_code = abi::kErrInval;
                    }
                } else if (starts_with(buf, msg.len, "note ")) {
                    size_t pos = 5;
                    const uint32_t freq = parse_dec(buf, msg.len, pos);
                    const uint32_t ms = parse_dec(buf, msg.len, pos);
                    play_synth_tone(cards[seq_card], ring, freq, ms ? ms : 20u);
                    ++seq_events;
                    reply_code = static_cast<int32_t>(msg.len);
                } else {
                    reply_code = abi::kErrInval;
                }
            } else {
                reply_code = abi::kErrInval;
            }
        } else if (msg.op == static_cast<uint32_t>(abi::OpCode::kStat)) {
            reply_code = abi::kErrInval;
        }

        usr::ring_call(ring, usr::make_sqe(
            abi::OpCode::kIpcReply, msg.req_id, 0, 0, static_cast<uint32_t>(reply_code), 257));
    }
}
