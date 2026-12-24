// PS3 AV manager (ps3av) protocol over the LV1 virtual UART: video modes, packets, mode set sequence
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Packet layouts and the command order from linux arch/powerpc/include/asm/ps3av.h, drivers/ps3/ps3av.c and
// ps3av_cmd.c (documentation, file:line at each table); timings of the modes from the ps3rsx DRM driver.

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace hw::ps3av {

inline constexpr uint16_t kVersion = 0x205;    // ps3av.h:13
inline constexpr size_t kPacketMax = 512;      // ps3av.c:28
inline constexpr uint32_t kReply = 0x80000000u, kEvent = 0x10000000u;

// Command ids [ps3av.h:15-50]
enum Cid : uint32_t {
    kAvInit = 0x1,
    kAvFin = 0x2,
    kGetHwConf = 0x3,
    kGetMonitorInfo = 0x4,
    kTvMute = 0xa,
    kAvVideoCs = 0x10001,
    kAvVideoMute = 0x10002,
    kAvVideoDisableSig = 0x10003,
    kAvHdmiMode = 0x40001,
    kVideoInit = 0x01000001,
    kVideoMode = 0x01000002,
    kAudioInit = 0x02000001,
    kAvbParam = 0x04000001,
};

// Mode id flags [ps3av.h:332-339]
enum ModeFlag : uint32_t {
    kModeMask = 0x1f,
    kModeRgb = 0x20,
    kModeDvi = 0x40,
    kModeFull = 0x80,
    kModeHdcpOff = 0x1000,
};

inline constexpr uint16_t kPortHdmi0 = 0x00, kPortAvMulti0 = 0x10; // ps3av.h:80-82
inline constexpr uint16_t kMuteOff = 0, kMuteOn = 1;
inline constexpr uint8_t kHdmiHdcpOff = 0x01, kHdmiNormal = 0xff; // ps3av.h:104-105
inline constexpr uint8_t kMonitorHdmi = 1, kMonitorDvi = 2;        // ps3av.h:305-306
inline constexpr uint32_t kRegion60 = 0x01, kRegion50 = 0x02, kRegionRgb = 0x10; // ps3av.h:347-349

// Video colour space of the video packet and its AV encoder code [ps3av.h:114-116, 248-249; ps3av_cmd.c:31-60]
enum Cs : uint8_t { kCsRgb8 = 1, kCsYuv444 = 2 };
inline constexpr uint16_t av_cs(uint8_t cs) { return cs == kCsYuv444 ? 1 : 0; }

struct Mode {
    uint8_t id;
    uint8_t vid;    // video module resolution code [ps3av.h:128-147]
    uint8_t av_vid; // AV encoder code [ps3av.h:232-246; ps3av_cmd.c:108-127]
    uint8_t cs;
    uint8_t aspect; // 0 16:9, 1 4:3
    uint8_t refresh;
    bool interlace;
    bool vesa;      // needs one broadcast mode set first [ps3av.c:568-572]
    bool hdmi_only; // no AV multi out [ps3av.c:513-514]
    uint16_t width, height;
    // native timings: pixel clock in ps, margins and sync lengths (ps3rsx_kms.c)
    uint32_t pixclock;
    uint16_t left, right, upper, lower, hsync, vsync;
    bool hsync_pos, vsync_pos;
};

// The ps3av table [ps3av.c:75-94] and the four further sysmgr_ss timings of the ps3rsx branch (ids 14-17)
inline constexpr Mode kModes[] = {
    {1, 0x01, 0x00, kCsYuv444, 1, 60, true, false, false, 720, 480, 74074, 58, 17, 30, 9, 63, 6, false, false},
    {2, 0x05, 0x01, kCsYuv444, 1, 60, false, false, false, 720, 480, 37037, 58, 17, 30, 9, 63, 6, false, false},
    {3, 0x09, 0x02, kCsYuv444, 0, 60, false, false, false, 1280, 720, 13481, 220, 70, 19, 6, 80, 5, false, false},
    {4, 0x07, 0x03, kCsYuv444, 0, 60, true, false, false, 1920, 1080, 13481, 148, 44, 36, 4, 88, 5, false, false},
    {5, 0x0b, 0x04, kCsYuv444, 0, 60, false, false, false, 1920, 1080, 6741, 148, 44, 36, 4, 88, 5, false, false},
    {6, 0x03, 0x05, kCsYuv444, 1, 50, true, false, false, 720, 576, 74074, 70, 11, 39, 5, 63, 5, false, false},
    {7, 0x06, 0x06, kCsYuv444, 1, 50, false, false, false, 720, 576, 37037, 70, 11, 39, 5, 63, 5, false, false},
    {8, 0x0a, 0x07, kCsYuv444, 0, 50, false, false, false, 1280, 720, 13468, 220, 400, 19, 6, 80, 5, false, false},
    {9, 0x08, 0x08, kCsYuv444, 0, 50, true, false, false, 1920, 1080, 13468, 148, 484, 36, 4, 88, 5, false, false},
    {10, 0x0c, 0x09, kCsYuv444, 0, 50, false, false, false, 1920, 1080, 6734, 148, 484, 36, 4, 88, 5, false, false},
    {11, 0x0d, 0x0a, kCsRgb8, 0, 60, false, true, false, 1280, 768, 12924, 160, 24, 29, 3, 136, 6, false, false},
    {12, 0x0e, 0x0b, kCsRgb8, 1, 60, false, true, false, 1280, 1024, 9259, 248, 48, 38, 1, 112, 3, true, true},
    {13, 0x0f, 0x0c, kCsRgb8, 0, 60, false, true, false, 1920, 1200, 6494, 80, 48, 26, 3, 32, 6, true, false},
    {14, 0x12, 0x03, kCsYuv444, 0, 60, true, false, false, 1920, 1080, 13468, 148, 44, 36, 4, 88, 5, false, false},
    {15, 0x13, 0x11, kCsYuv444, 0, 24, false, false, true, 1920, 1080, 13481, 148, 638, 36, 4, 44, 5, false, false},
    {16, 0x14, 0x11, kCsYuv444, 0, 24, false, false, true, 1920, 1080, 13468, 148, 638, 36, 4, 44, 5, false, false},
    {17, 0x15, 0x12, kCsRgb8, 0, 60, false, true, false, 1360, 768, 11696, 256, 64, 18, 3, 112, 6, true, true},
};

inline const Mode* mode(uint32_t id) {
    for (const Mode& m : kModes)
        if (m.id == (id & kModeMask)) return &m;
    return nullptr;
}

inline void be16(uint8_t* p, uint16_t v) { p[0] = static_cast<uint8_t>(v >> 8), p[1] = static_cast<uint8_t>(v); }
inline void be32(uint8_t* p, uint32_t v) { be16(p, static_cast<uint16_t>(v >> 16)), be16(p + 2, static_cast<uint16_t>(v)); }
inline uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }
inline uint32_t rd32(const uint8_t* p) { return static_cast<uint32_t>(rd16(p)) << 16 | rd16(p + 2); }

// Send header: version, size of what follows the size field, command id [ps3av.c:306-311]
inline size_t header(uint8_t* p, uint32_t cid, size_t len) {
    for (size_t i = 0; i < len; ++i) p[i] = 0;
    be16(p, kVersion);
    be16(p + 2, static_cast<uint16_t>(len - 4));
    be32(p + 4, cid);
    return len;
}

// Port command of 12 bytes: u16 port, u16 value [ps3av.h:470-481, 514-526]
inline size_t port_packet(uint8_t* p, uint32_t cid, uint16_t port, uint16_t value) {
    header(p, cid, 12);
    be16(p + 8, port);
    be16(p + 10, value);
    return 12;
}

// Video mode packet of one head, 48 bytes [ps3av.h:555-571; ps3av_cmd.c:371-412]
inline size_t video_mode(uint8_t* p, uint32_t head, const Mode& m) {
    header(p, kVideoMode, 48);
    be32(p + 8, head);
    be32(p + 16, m.vid == 0x01 && head == 1 ? 0x10 : m.vid); // 480I on head B is 480I_A
    be16(p + 22, m.width);
    be16(p + 26, m.height);
    be32(p + 28, m.width * 4u);
    be32(p + 32, 0); // RGB 12 bit out
    be32(p + 36, 7); // ARGB 8 bit, LUT on, RGB order
    return 48;
}

// AV encoder packet of one port, 20 bytes [ps3av.h:458-468; ps3av_cmd.c:332-369]
inline size_t av_video_cs(uint8_t* p, uint16_t port, const Mode& m, uint8_t cs) {
    header(p, kAvVideoCs, 20);
    be16(p + 8, port);
    be16(p + 10, m.av_vid);
    be16(p + 12, av_cs(cs));
    be16(p + 14, av_cs(kCsRgb8));
    p[19] = m.aspect;
    return 20;
}

struct HwConf {
    uint16_t hdmi = 0, avmulti = 0, spdif = 0;
    uint16_t port(uint32_t i) const {
        return i < hdmi ? static_cast<uint16_t>(kPortHdmi0 + i) : static_cast<uint16_t>(kPortAvMulti0 + i - hdmi);
    }
};

// Both heads and every AV port in one AVB_PARAM packet [ps3av.c:506-554; ps3av.h:664-679]; HDMI ports take RGB
inline size_t avb_param(uint8_t* p, uint32_t id, const HwConf& hw) {
    const Mode* m = mode(id);
    if (!m) return 0;
    const uint32_t ports = m->hdmi_only ? hw.hdmi : hw.hdmi + hw.avmulti;
    const size_t len = 16 + 2 * 48 + ports * 20u;
    if (len > kPacketMax) return 0;
    header(p, kAvbParam, len);
    be16(p + 8, 2);
    be16(p + 12, static_cast<uint16_t>(ports));
    size_t at = 16;
    for (uint32_t head = 0; head < 2; ++head) at += video_mode(p + at, head, *m);
    for (uint32_t i = 0; i < ports; ++i) {
        const bool hdmi = i < hw.hdmi;
        const uint8_t cs = hdmi || (id & (kModeDvi | kModeRgb)) ? uint8_t{kCsRgb8} : m->cs;
        at += av_video_cs(p + at, hw.port(i), *m, cs);
    }
    return at;
}

// Mode of a monitor's resolution bits, native ones first [ps3av.c:602-682; ps3av.h:282-303]
inline uint32_t resbits_mode(uint32_t res_50, uint32_t res_60, uint32_t res_vesa) {
    static constexpr struct { uint32_t mask; uint8_t id; } kPreferred[] = {
        {0x0008u << 8, 13}, {0x4000u << 4, 5}, {0x4000u, 10}, {0x0008u << 4, 4}, {0x0008u, 9}, {0x0004u << 8, 12},
        {0x0002u << 8, 11}, {0x0004u << 4, 3}, {0x0004u, 8}, {0x0003u << 4, 2}, {0x0003u, 7},
    };
    const uint32_t all = (res_50 & 0x400fu) | (res_60 & 0x400fu) << 4 | (res_vesa & 0x000eu) << 8;
    for (const auto& p : kPreferred)
        if (all & p.mask) return p.id;
    return 0;
}

// Region of the av_multi_out setting: 0 NTSC, 1 PAL RGB, 2 PAL YCbCr, 3 SECAM [ps3av.c:1038-1052]
inline uint32_t region(uint32_t av_multi_out) {
    return av_multi_out == 1 ? kRegion50 | kRegionRgb : av_multi_out == 2 || av_multi_out == 3 ? kRegion50 : kRegion60;
}

// 60 Hz modes some monitors announce but do not show [ps3av.c:742-776]
inline uint32_t quirk_clear_60(const uint8_t* name) {
    static constexpr struct { const char* name; uint32_t clear; } kQuirks[] = {
        {"DELL 2007WFP", 0x0008u}, {"L226WTQ", 0x4008u}, {"SyncMaster", 0x0008u},
    };
    for (const auto& q : kQuirks) {
        size_t i = 0;
        while (i < 16 && q.name[i] && q.name[i] == static_cast<char>(name[i])) ++i;
        if (!q.name[i] && (i == 16 || !name[i])) return q.clear;
    }
    return 0;
}

// From a GET_MONITOR_INFO reply (info at byte 12, packed [ps3av.h:394-449]); 0 when no HDMI or DVI monitor
inline uint32_t monitor_mode(const uint8_t* reply, size_t len, uint32_t region) {
    if (len < 72) return 0;
    const uint8_t type = reply[23];
    if (type != kMonitorHdmi && type != kMonitorDvi) return 0;
    const uint32_t clear = ~quirk_clear_60(reply + 24);
    uint32_t id = resbits_mode(rd32(reply + 52), rd32(reply + 44) & clear, rd32(reply + 68));
    if (!id) id = resbits_mode(rd32(reply + 48), rd32(reply + 40) & clear, rd32(reply + 64));
    if (!id) id = region & kRegion60 ? 2 : 7;
    return type == kMonitorDvi ? id | kModeDvi : id;
}

// Packets a display driver may send through the HAL: the queries and commands Manager uses for a mode set, an
// AVB_PARAM only with video and AV video packets. No init, finish, audio or other commands.
inline bool display_packet_ok(const uint8_t* p, size_t len) {
    if (len < 8 || len > kPacketMax || rd16(p) != kVersion || rd16(p + 2) + 4u != len) return false;
    switch (rd32(p + 4)) {
    case kGetHwConf:
    case kGetMonitorInfo:
    case kTvMute:
    case kAvVideoMute:
    case kAvVideoDisableSig:
    case kAvHdmiMode:
        return true;
    case kAvbParam: {
        if (len < 16 || rd16(p + 10) || rd16(p + 14)) return false;
        const size_t video = rd16(p + 8), av_video = rd16(p + 12);
        if (len != 16 + video * 48 + av_video * 20) return false;
        for (size_t i = 0; i < video; ++i)
            if (rd32(p + 16 + i * 48 + 4) != kVideoMode || rd16(p + 16 + i * 48 + 2) != 44) return false;
        for (size_t i = 0, at = 16 + video * 48; i < av_video; ++i, at += 20)
            if (rd32(p + at + 4) != kAvVideoCs || rd16(p + at + 2) != 16) return false;
        return true;
    }
    default:
        return false;
    }
}

// One AV manager: Io has write(p, n) -> bool, read(p, n, timeout_ms) -> bytes, sleep_ms(ms)
template <class Io> struct Manager {
    Io& io;
    HwConf hw{};
    uint32_t mode_id = 0;
    bool vesa_done = false;
    uint8_t buf[kPacketMax]{};

    // Sends a packet and waits for its reply; the reply's status, or -1 when there is none [ps3av.c:233-300]
    int32_t transact(const uint8_t* pkt, size_t len, size_t* reply_len = nullptr) {
        const uint32_t cid = rd32(pkt + 4);
        if (!io.write(pkt, len)) return -1;
        for (;;) {
            if (io.read(buf, 4, 5000) != 4) return -1;
            const size_t rest = rd16(buf + 2);
            if (rest + 4 > kPacketMax || rest < 8 || io.read(buf + 4, rest, 5000) != rest) return -1;
            const uint32_t got = rd32(buf + 4);
            if (got & kEvent) continue;
            if (got != (cid | kReply)) return -1;
            if (reply_len) *reply_len = rest + 4;
            return static_cast<int32_t>(rd32(buf + 8));
        }
    }

    int32_t simple(uint32_t cid, size_t len) {
        uint8_t p[12];
        header(p, cid, len);
        return transact(p, len);
    }

    int32_t port(uint32_t cid, uint16_t avport, uint16_t value) {
        uint8_t p[12];
        port_packet(p, cid, avport, value);
        return transact(p, 12);
    }

    // Ports of the AV backend [ps3av_cmd.c:879-895]
    bool hw_conf() {
        if (simple(kGetHwConf, 8)) return false;
        hw.hdmi = rd16(buf + 12);
        hw.avmulti = rd16(buf + 14);
        hw.spdif = rd16(buf + 16);
        return hw.hdmi + hw.avmulti > 0;
    }

    // VIDEO_INIT, AUDIO_INIT, AV_INIT, then the ports [ps3av_cmd.c:148-197]
    bool init() { return !simple(kVideoInit, 8) && !simple(kAudioInit, 8) && !simple(kAvInit, 12) && hw_conf(); }

    // The first HDMI or DVI monitor's best mode, else the AV multi out default [ps3av.c:778-819]
    uint32_t auto_mode(uint32_t region) {
        for (uint32_t i = 0; i < hw.hdmi; ++i) {
            uint8_t p[12];
            port_packet(p, kGetMonitorInfo, static_cast<uint16_t>(kPortHdmi0 + i), 0);
            size_t len = 0;
            if (transact(p, 12, &len)) continue;
            if (const uint32_t id = monitor_mode(buf, len, region)) return id;
        }
        const uint32_t id = region & kRegion60 ? 1 : 6;
        return region & kRegionRgb ? id | kModeRgb : id;
    }

    bool video_mute(uint16_t mute) {
        bool ok = true;
        for (uint32_t i = 0; i < uint32_t{hw.hdmi} + hw.avmulti; ++i) ok &= port(kAvVideoMute, hw.port(i), mute) == 0;
        return ok;
    }

    bool avb(uint32_t id) {
        uint8_t p[kPacketMax];
        const size_t len = avb_param(p, id, hw);
        return len && transact(p, len) == 0;
    }

    // Mute, signal off, the mode on both heads and all ports, unmute [ps3av.c:360-408, 556-593]
    bool set_mode(uint32_t id) {
        const Mode* m = mode(id);
        if (!m) return false;
        video_mute(kMuteOn);
        for (uint32_t i = 0; i < hw.hdmi; ++i) port(kTvMute, hw.port(i), kMuteOn);
        io.sleep_ms(100);
        for (uint32_t i = 0; i < uint32_t{hw.hdmi} + hw.avmulti; ++i) {
            port(kAvVideoDisableSig, hw.port(i), 0);
            if (i < hw.hdmi) port(kTvMute, hw.port(i), kMuteOff);
        }
        io.sleep_ms(300);
        if (m->vesa && !vesa_done) avb(2);
        vesa_done = true;
        if ((id | mode_id) & kModeHdcpOff) {
            uint8_t p[12];
            header(p, kAvHdmiMode, 12);
            p[8] = id & kModeHdcpOff ? kHdmiHdcpOff : kHdmiNormal;
            transact(p, 12);
        }
        const bool ok = avb(id);
        io.sleep_ms(1500);
        video_mute(kMuteOff);
        if (ok) mode_id = id;
        return ok;
    }
};

} // namespace hw::ps3av
