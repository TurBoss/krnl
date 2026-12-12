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

uint32_t parse_dec(const char* s, size_t len, size_t pos) {
    while (pos < len && s[pos] == ' ') ++pos;
    uint32_t v = 0;
    while (pos < len && s[pos] >= '0' && s[pos] <= '9') {
        v = v * 10u + static_cast<uint32_t>(s[pos] - '0');
        ++pos;
    }
    return v;
}

struct MixerState {
    uint8_t  volume = 80;
    uint8_t  mute = 0;
    uint32_t sample_rate = 48000;
    uint8_t  channels = 2;
    uint8_t  bits = 16;
    uint64_t frames_played = 0;
};

int32_t write_pcm_scaled(snd::SndDev* drv, MixerState& mx, abi::IoRing& ring, const void* data, uint32_t bytes) {
    if (bytes == 0) return 0;
    const uint32_t frame_bytes = static_cast<uint32_t>(mx.channels) * (mx.bits / 8u);
    const uint32_t frames = (frame_bytes > 0) ? (bytes / frame_bytes) : 0u;

    // Apply software volume & mute scaling on S16_LE PCM samples
    alignas(4) int16_t scaled[2048];
    uint32_t off = 0;
    while (off < bytes) {
        uint32_t chunk = bytes - off;
        if (chunk > sizeof(scaled)) chunk = sizeof(scaled);
        const auto* src = reinterpret_cast<const uint8_t*>(data) + off;
        if (mx.bits == 16) {
            const uint32_t samples = chunk / 2u;
            for (uint32_t i = 0; i < samples; ++i) {
                const int16_t s = static_cast<int16_t>(
                    static_cast<uint16_t>(src[i * 2u]) | (static_cast<uint16_t>(src[i * 2u + 1u]) << 8));
                scaled[i] = mx.mute ? 0 : static_cast<int16_t>((static_cast<int32_t>(s) * mx.volume) / 100);
            }
            if (drv && drv->write_pcm) {
                (void)drv->write_pcm(drv, ring, scaled, chunk);
            }
        } else if (drv && drv->write_pcm) {
            (void)drv->write_pcm(drv, ring, src, chunk);
        }
        off += chunk;
    }
    mx.frames_played += frames;
    if (drv && drv->frames_played > mx.frames_played) mx.frames_played = drv->frames_played;
    return static_cast<int32_t>(bytes);
}

void play_test_beep(snd::SndDev* drv, MixerState& mx, abi::IoRing& ring) {
    const uint32_t rate = mx.sample_rate ? mx.sample_rate : 48000u;
    const uint32_t half_period = (rate / 880u) ? (rate / 880u) : 54u;
    int16_t buf[512]{}; // 256 stereo frames = 1024 bytes per chunk
    uint32_t phase = 0;
    for (int chunk = 0; chunk < 8; ++chunk) { // 2048 frames (~42.6 ms)
        for (int f = 0; f < 256; ++f) {
            const int16_t s = ((phase / half_period) & 1u) ? 12000 : -12000;
            buf[f * 2]     = s;
            buf[f * 2 + 1] = s;
            ++phase;
        }
        (void)write_pcm_scaled(drv, mx, ring, buf, sizeof(buf));
    }
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    snd::SndDev* drv = snd::probe_snd(ring);
    MixerState mx{};
    if (drv) {
        if (drv->sample_rate) mx.sample_rate = drv->sample_rate;
        if (drv->channels)    mx.channels = drv->channels;
        if (drv->bits)        mx.bits = drv->bits;
        if (drv->volume)      mx.volume = drv->volume;
    }

    static constexpr char kDspPath[]   = "/dev/dsp";
    static constexpr char kAudioPath[] = "/dev/audio";
    static constexpr char kCtlPath[]   = "/dev/sndctl";
    static constexpr char kMixerPath[] = "/dev/mixer";

    const int32_t ep_ctl = usr::ring_call(ring, usr::make_sqe(
        abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(kCtlPath), sizeof(kCtlPath) - 1, 0, 241));
    const int32_t ep_dsp = usr::ring_call(ring, usr::make_sqe(
        abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(kDspPath), sizeof(kDspPath) - 1, 0, 242));
    const int32_t ep_audio = usr::ring_call(ring, usr::make_sqe(
        abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(kAudioPath), sizeof(kAudioPath) - 1, 0, 243));
    const int32_t ep_mixer = usr::ring_call(ring, usr::make_sqe(
        abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(kMixerPath), sizeof(kMixerPath) - 1, 0, 244));

    abi::IpcMsg msg{};
    for (;;) {
        const int32_t r = usr::ring_call(ring, usr::make_sqe(
            abi::OpCode::kIpcRecv, abi::kIpcRecvAny,
            reinterpret_cast<uintptr_t>(&msg), sizeof(msg), 0, 245));
        if (r <= 0) continue;

        const int32_t ep = static_cast<int32_t>(msg.reserved);
        int32_t reply_code = 0;
        char* shm = (msg.shm_id != 0) ? map_client_shm(ring, msg.shm_id, msg.shm_offset, msg.len) : nullptr;
        char* buf = shm ? (shm + msg.shm_offset) : nullptr;

        if (msg.op == static_cast<uint32_t>(abi::OpCode::kRead)) {
            if ((ep == ep_ctl || ep == ep_mixer) && buf) {
                char out[192]{};
                size_t p = 0;
                if (ep == ep_mixer) {
                    p = usr::append_str(out, p, "vol=");
                    p = usr::append_uint(out, p, mx.volume);
                    p = usr::append_str(out, p, " mute=");
                    p = usr::append_uint(out, p, mx.mute);
                    p = usr::append_str(out, p, " rate=");
                    p = usr::append_uint(out, p, mx.sample_rate);
                    p = usr::append_str(out, p, " ch=");
                    p = usr::append_uint(out, p, mx.channels);
                    p = usr::append_str(out, p, " bits=");
                    p = usr::append_uint(out, p, mx.bits);
                    p = usr::append_str(out, p, "\n");
                } else {
                    p = usr::append_str(out, p, "drv=");
                    p = usr::append_str(out, p, (drv && drv->name) ? drv->name : "virtual-pcm");
                    p = usr::append_str(out, p, " hw=");
                    p = usr::append_uint(out, p, (drv && drv->hw_present) ? 1u : 0u);
                    p = usr::append_str(out, p, " rate=");
                    p = usr::append_uint(out, p, mx.sample_rate);
                    p = usr::append_str(out, p, " ch=");
                    p = usr::append_uint(out, p, mx.channels);
                    p = usr::append_str(out, p, " bits=");
                    p = usr::append_uint(out, p, mx.bits);
                    p = usr::append_str(out, p, " vol=");
                    p = usr::append_uint(out, p, mx.volume);
                    p = usr::append_str(out, p, " mute=");
                    p = usr::append_uint(out, p, mx.mute);
                    p = usr::append_str(out, p, " frames=");
                    p = usr::append_uint(out, p, static_cast<uint32_t>(mx.frames_played));
                    p = usr::append_str(out, p, "\n");
                }
                const size_t n = (p < msg.len) ? p : msg.len;
                for (size_t i = 0; i < n; ++i) buf[i] = out[i];
                reply_code = static_cast<int32_t>(n);
            } else {
                reply_code = abi::kErrInval;
            }
        } else if (msg.op == static_cast<uint32_t>(abi::OpCode::kWrite)) {
            if ((ep == ep_dsp || ep == ep_audio) && buf && msg.len > 0) {
                reply_code = write_pcm_scaled(drv, mx, ring, buf, msg.len);
            } else if ((ep == ep_ctl || ep == ep_mixer) && buf && msg.len > 0) {
                if (starts_with(buf, msg.len, "beep")) {
                    play_test_beep(drv, mx, ring);
                    reply_code = static_cast<int32_t>(msg.len);
                } else if (starts_with(buf, msg.len, "vol ")) {
                    const uint32_t v = parse_dec(buf, msg.len, 4);
                    mx.volume = static_cast<uint8_t>(v > 100u ? 100u : v);
                    if (drv && drv->set_volume) drv->set_volume(drv, mx.volume);
                    reply_code = static_cast<int32_t>(msg.len);
                } else if (starts_with(buf, msg.len, "mute ")) {
                    mx.mute = parse_dec(buf, msg.len, 5) ? 1u : 0u;
                    reply_code = static_cast<int32_t>(msg.len);
                } else if (starts_with(buf, msg.len, "rate ")) {
                    const uint32_t rt = parse_dec(buf, msg.len, 5);
                    if (rt >= 8000u && rt <= 96000u) mx.sample_rate = rt;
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
            abi::OpCode::kIpcReply, msg.req_id, 0, 0, static_cast<uint32_t>(reply_code), 246));
    }
}
