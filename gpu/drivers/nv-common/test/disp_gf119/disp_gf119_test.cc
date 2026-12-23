// Host test of the GF119+ EVO display code: core push buffer checked against cl917d.h/cl927d.h/cl917a.h, supervisor,
// TMDS/CRT/DP modesets on a synthetic VBIOS, DP link training through an AUX sink, PLLs, flips and cursor
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-common/disp_gf119.h"
#include "drivers/nv-common/pll.h"
#include "gpu/drivers/nv-common/test/disp_gf119/classdb.h"
#include "usr/usr.h"
#include "common/mem.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace fb::nv;
using fb::FbDev;
using fb::modes::ModeTiming;

namespace {

int g_pass = 0, g_fail = 0;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        if (c) {                                                                                                       \
            ++g_pass;                                                                                                  \
        } else {                                                                                                       \
            ++g_fail;                                                                                                  \
            std::printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #c);                                                   \
            std::printf(__VA_ARGS__);                                                                                  \
            std::printf("\n");                                                                                         \
        }                                                                                                              \
    } while (0)

ClassDb g_917d, g_927d, g_917a;

// ---------------------------------------------------------------------------------------------------------------
// Reference formulas, written from nouveau independently of the driver code

struct RefRaster {
    uint32_t h_active, h_synce, h_blanke, h_blanks, v_active, v_synce, v_blanke, v_blanks;
};
// dispnv50/head.c nv50_head_atomic_check_mode(), progressive
RefRaster ref_raster(const ModeTiming& m) {
    RefRaster r{};
    r.h_active = m.htotal;
    r.h_synce = m.hsync_end - m.hsync_start - 1u;
    r.h_blanke = m.htotal - m.hsync_start - 1u;
    r.h_blanks = r.h_blanke + m.hdisplay;
    r.v_active = m.vtotal;
    r.v_synce = m.vsync_end - m.vsync_start - 1u;
    r.v_blanke = m.vtotal - m.vsync_start - 1u;
    r.v_blanks = r.v_blanke + m.vdisplay;
    return r;
}

// nvkm/core/ramht.c nvkm_ramht_hash() with 9 bits
uint32_t ref_ramht_hash(uint32_t chid, uint32_t handle) {
    uint32_t hash = 0;
    while (handle) {
        hash ^= handle & 0x1ff;
        handle >>= 9;
    }
    return (hash ^ chid << 5) & 0x1ff;
}

ModeTiming timing(uint32_t clock, std::initializer_list<uint16_t> v, uint16_t flags) {
    const uint16_t* p = v.begin();
    ModeTiming m;
    m.clock = clock;
    m.hdisplay = p[0], m.hsync_start = p[1], m.hsync_end = p[2], m.htotal = p[3];
    m.vdisplay = p[4], m.vsync_start = p[5], m.vsync_end = p[6], m.vtotal = p[7];
    m.flags = flags;
    return m;
}

using fb::modes::kModeNHSync;
using fb::modes::kModeNVSync;
using fb::modes::kModePHSync;
using fb::modes::kModePVSync;
const ModeTiming kDmt1024 = timing(65000, {1024, 1048, 1184, 1344, 768, 771, 777, 806}, kModeNHSync | kModeNVSync);
const ModeTiming kRb2560 = timing(268500, {2560, 2608, 2640, 2720, 1600, 1603, 1609, 1646}, kModePHSync | kModeNVSync);
const ModeTiming kCea1080 = timing(148500, {1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125}, kModePHSync | kModePVSync);
const ModeTiming kDmt1280 = timing(108000, {1280, 1328, 1440, 1688, 1024, 1025, 1028, 1066}, kModePHSync | kModePVSync);

// ---------------------------------------------------------------------------------------------------------------
// EDID

void put_dtd(uint8_t* p, const ModeTiming& m) {
    const uint32_t c = m.clock / 10, hb = m.htotal - m.hdisplay, vb = m.vtotal - m.vdisplay;
    const uint32_t hso = m.hsync_start - m.hdisplay, hsw = m.hsync_end - m.hsync_start;
    const uint32_t vso = m.vsync_start - m.vdisplay, vsw = m.vsync_end - m.vsync_start;
    p[0] = c & 0xff, p[1] = static_cast<uint8_t>(c >> 8);
    p[2] = m.hdisplay & 0xff, p[3] = hb & 0xff, p[4] = static_cast<uint8_t>((m.hdisplay >> 8) << 4 | hb >> 8);
    p[5] = m.vdisplay & 0xff, p[6] = vb & 0xff, p[7] = static_cast<uint8_t>((m.vdisplay >> 8) << 4 | vb >> 8);
    p[8] = hso & 0xff, p[9] = hsw & 0xff, p[10] = static_cast<uint8_t>((vso & 0xf) << 4 | (vsw & 0xf));
    p[11] = static_cast<uint8_t>((hso >> 8) << 6 | (hsw >> 8) << 4 | (vso >> 4) << 2 | vsw >> 4);
    p[17] = static_cast<uint8_t>(0x18 | (m.flags & kModePVSync ? 4 : 0) | (m.flags & kModePHSync ? 2 : 0));
}

// EDID 1.4 with up to two DTDs (first preferred), a range descriptor and an optional 1280x1024 standard timing.
std::vector<uint8_t> make_edid(uint8_t input, const ModeTiming& pref, const ModeTiming* second, uint8_t max_10mhz,
                               uint8_t max_hkhz) {
    std::vector<uint8_t> e(128, 0);
    const uint8_t hdr[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    std::memcpy(e.data(), hdr, 8);
    e[8] = 0x3a, e[9] = 0xc4;
    e[18] = 1, e[19] = 4, e[20] = input, e[24] = 0x0a;
    e[36] = 0x08; // 1024x768@60
    for (int i = 0; i < 8; ++i) e[38 + i * 2] = e[39 + i * 2] = 0x01;
    e[38] = 0x81, e[39] = 0x80; // 1280x1024@60
    put_dtd(&e[54], pref);
    if (second) put_dtd(&e[72], *second);
    else e[72 + 3] = 0x10;
    uint8_t* r = &e[90];
    r[3] = 0xfd, r[5] = 50, r[6] = 76, r[7] = 30, r[8] = max_hkhz, r[9] = max_10mhz, r[10] = 0x01;
    e[108 + 3] = 0xfc;
    std::memcpy(&e[108 + 5], "GF119TEST\n   ", 13);
    uint8_t s = 0;
    for (int i = 0; i < 127; ++i) s = static_cast<uint8_t>(s + e[i]);
    e[127] = static_cast<uint8_t>(0x100 - s);
    return e;
}

// ---------------------------------------------------------------------------------------------------------------
// Synthetic VBIOS: BIT 'i', 'C' (PLL 0x40), 'U' (display table 0x21), 'd' (DP table 0x40), DCB 4.1, CCB 4.1

constexpr uint32_t kVpll = 0x00612600; // synthetic VPLL register blocks, + head * 0x800
constexpr uint32_t kScratch = 0x00099000, kScratchEnd = 0x0009e000;

struct Rom {
    std::vector<uint8_t> d = std::vector<uint8_t>(0x8000, 0);
    uint32_t next_script = 0x2000;
    void w8(uint32_t a, uint32_t v) { d[a] = static_cast<uint8_t>(v); }
    void w16(uint32_t a, uint32_t v) { w8(a, v), w8(a + 1, v >> 8); }
    void w32(uint32_t a, uint32_t v) { w16(a, v), w16(a + 2, v >> 16); }
    // INIT_ZM_REG then INIT_DONE
    uint16_t script(uint32_t reg, uint32_t val) {
        const uint32_t a = next_script;
        w8(a, 0x7a), w32(a + 1, reg), w32(a + 5, val), w8(a + 9, 0x71);
        next_script += 10;
        return static_cast<uint16_t>(a);
    }
};

struct DcbEnt {
    uint32_t conn, conf;
};

// TMDS dual link on SOR0 (CCB 0), CRT on DAC0 (CCB 1), DP link B on SOR2 (CCB 2 = AUX 1).
const DcbEnt kDcb[] = {
    {0x01000f02, 0x00000030},
    {0x01011f10, 0x00000028},
    {0x04022f26, 0x04400020},
};

Rom make_rom(uint8_t chip) {
    Rom b;
    b.w16(0, 0xaa55), b.w8(2, 0x40), b.w16(0x18, 0x80);
    std::memcpy(&b.d[0x80], "PCIR", 4);
    b.w16(0x84, 0x10de), b.w16(0x86, 0x1180), b.w16(0x8a, 0x18), b.w16(0x90, 0x40), b.w8(0x94, 0), b.w8(0x95, 0x80);
    b.w16(0x36, 0x200);
    const uint8_t bit[6] = {0xff, 0xb8, 'B', 'I', 'T', 0};
    std::memcpy(&b.d[0x100], bit, 6);
    b.w16(0x106, 0x0100), b.w8(0x108, 12), b.w8(0x109, 6), b.w8(0x10a, 4);
    const uint32_t ents[4][4] = {{'i', 0, 4, 0x180}, {'C', 1, 10, 0x190}, {'U', 1, 2, 0x1a0}, {'d', 1, 2, 0x1b0}};
    for (int i = 0; i < 4; ++i) {
        const uint32_t a = 0x10c + i * 6;
        b.w8(a, ents[i][0]), b.w8(a + 1, ents[i][1]), b.w16(a + 2, ents[i][2]), b.w16(a + 4, ents[i][3]);
    }
    b.w8(0x182, chip), b.w8(0x183, 0x80);
    b.w16(0x198, 0x400);
    b.w16(0x1a0, 0x500);
    b.w16(0x1b0, 0x700);
    // DCB 4.1
    b.w8(0x200, 0x41), b.w8(0x201, 0x17), b.w8(0x202, 4), b.w8(0x203, 8), b.w16(0x204, 0x300);
    b.w32(0x206, 0x4edcbdcb), b.w16(0x214, 0x340);
    for (uint32_t i = 0; i < 3; ++i) b.w32(0x217 + i * 8, kDcb[i].conn), b.w32(0x21b + i * 8, kDcb[i].conf);
    b.w32(0x217 + 3 * 8, 0x0000000f);
    // CCB 4.1: port | aux << 5, 0x1f unused
    b.w8(0x300, 0x41), b.w8(0x301, 5), b.w8(0x302, 3), b.w8(0x303, 5), b.w8(0x304, 0x10);
    b.w32(0x305, 0x1f << 5 | 0), b.w32(0x30a, 0x1f << 5 | 1), b.w32(0x30f, 1 << 5 | 0x1f);
    b.w8(0x340, 0x40), b.w8(0x341, 5), b.w8(0x342, 3), b.w8(0x343, 4);
    b.w8(0x345, 0x31), b.w8(0x349, 0x00), b.w8(0x34d, 0x46);
    // PLL limits 0x40: VPLL0-3, 27 MHz reference
    b.w8(0x400, 0x40), b.w8(0x401, 4), b.w8(0x402, 11), b.w8(0x403, 4);
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t a = 0x404 + i * 11;
        b.w8(a, kPllVpll0 + i), b.w16(a + 1, 0x460), b.w32(a + 3, kVpll + i * 0x800), b.w16(a + 9, 27);
    }
    b.w16(0x460, 1300), b.w16(0x462, 2600), b.w16(0x464, 13), b.w16(0x466, 54);
    b.w8(0x468, 1), b.w8(0x469, 4), b.w8(0x46a, 8), b.w8(0x46b, 255), b.w8(0x46c, 1), b.w8(0x46d, 32);

    // Display table 0x21: TMDS, CRT, DP entries with OffInt1/OffInt2 and clock dependent OnInt2/OnInt3 scripts
    b.w8(0x500, 0x21), b.w8(0x501, 5), b.w8(0x502, 2), b.w8(0x503, 3), b.w8(0x504, 0x0c);
    b.w16(0x505, 0x520), b.w16(0x507, 0x560), b.w16(0x509, 0x5a0);
    struct Ied {
        uint32_t at, type, base;
        uint8_t ocfg[2][2];
        uint32_t n;
    } ieds[3] = {{0x520, 0x0002, 0x000, {{1, 0}, {5, 1}}, 2},
                 {0x560, 0x0000, 0x100, {{0, 0}, {0, 0}}, 1},
                 {0x5a0, 0x0006, 0x200, {{8, 0}, {9, 0}}, 2}};
    uint32_t clk = 0x600;
    for (const Ied& e : ieds) {
        const uint32_t v = (e.base >> 8) + 1;
        b.w16(e.at, e.type), b.w32(e.at + 2, 0x00000fcfu | e.n << 24);
        b.w16(e.at + 6, b.script(kScratch + e.base, 0x10 * v));
        b.w16(e.at + 8, b.script(0x40000000 | (kScratch + e.base + 0x10), 0x10 * v + 1));
        b.w16(e.at + 0xa, b.script(0x40000000 | (kScratch + e.base + 0x14), 0x10 * v + 2));
        // clkcmp tables: >= 100 MHz, else
        const uint16_t on2 = static_cast<uint16_t>(clk), on3 = static_cast<uint16_t>(clk + 8);
        b.w16(clk + 0, 10000), b.w16(clk + 2, b.script(0x80000000 | (kScratch + e.base + 0x20), 0x10 * v + 3));
        b.w16(clk + 4, 0), b.w16(clk + 6, b.script(0x80000000 | (kScratch + e.base + 0x24), 0x10 * v + 4));
        b.w16(clk + 8, 10000), b.w16(clk + 10, b.script(0x80000000 | (kScratch + e.base + 0x28), 0x10 * v + 5));
        b.w16(clk + 12, 0), b.w16(clk + 14, b.script(0x80000000 | (kScratch + e.base + 0x2c), 0x10 * v + 6));
        clk += 16;
        for (uint32_t i = 0; i < e.n; ++i) {
            const uint32_t o = e.at + 0x0c + i * 6;
            b.w8(o, e.ocfg[i][0]), b.w8(o + 1, e.ocfg[i][1]), b.w16(o + 2, on2), b.w16(o + 4, on3);
        }
    }

    // DP table 0x40: one output entry, 40 drive configurations (pc 0-3 x 10 levels), link rate scripts
    b.w8(0x700, 0x40), b.w8(0x701, 8), b.w8(0x702, 2), b.w8(0x703, 1), b.w8(0x704, 0x10), b.w8(0x705, 4),
        b.w8(0x706, 4), b.w8(0x707, 10);
    b.w16(0x708, 0x7c0);
    static constexpr uint8_t kVsOff[4] = {0, 4, 7, 9};
    for (uint32_t pc = 0; pc < 4; ++pc)
        for (uint32_t vs = 0; vs < 4; ++vs)
            for (uint32_t pe = 0; vs + pe < 4; ++pe) {
                const uint32_t e = 0x70a + (pc * 10 + kVsOff[vs] + pe) * 4;
                b.w8(e, pc), b.w8(e + 1, 0x10 + vs * 4 + pe), b.w8(e + 2, 0x20 + vs * 4 + pe), b.w8(e + 3, 0x30 + vs);
            }
    const uint32_t lr = 0x60000000; // OR and link relative
    b.w16(0x7c0, 0x0006), b.w16(0x7c2, 0x0fff), b.w8(0x7c4, 0);
    b.w16(0x7c5, b.script(lr | (kScratch + 0x300), 0xa0));
    b.w16(0x7c7, b.script(lr | (kScratch + 0x304), 0xa1));
    b.w16(0x7c9, 0x7e0);
    b.w16(0x7cb, b.script(lr | (kScratch + 0x308), 0xa2));
    b.w16(0x7cd, b.script(lr | (kScratch + 0x30c), 0xa3));
    b.w16(0x7cf, b.script(lr | (kScratch + 0x310), 0xa4));
    b.w8(0x7e0, 0x14), b.w16(0x7e1, b.script(lr | (kScratch + 0x314), 0xb4));
    b.w8(0x7e3, 0x0a), b.w16(0x7e4, b.script(lr | (kScratch + 0x318), 0xb2));
    b.w8(0x7e6, 0x00), b.w16(0x7e7, b.script(lr | (kScratch + 0x31c), 0xb1));
    return b;
}

// ---------------------------------------------------------------------------------------------------------------
// Simulator

constexpr uint64_t kVramSize = 48ull << 20, kBar1Size = 32ull << 20;
constexpr uint32_t kTxLane[4] = {2, 1, 0, 3};

// Open-drain bit-bang I2C slave with an EDID at 0x50 and the E-DDC segment pointer at 0x30.
struct BitBus {
    std::vector<uint8_t> edid;
    bool scl = true, sda = true, s_sda = true;
    enum { kIdle, kAddr, kWrite, kRead } mode = kIdle;
    int bit = 0;
    bool ack_phase = false, acked = false, master_ack = false, first = false;
    uint8_t byte = 0, addr = 0;
    uint32_t seg = 0, off = 0;

    [[nodiscard]] bool line() const { return sda && s_sda; }
    void load() {
        const uint32_t i = seg * 256u + off++;
        byte = i < edid.size() ? edid[i] : 0xff;
    }
    void set(bool nscl, bool nsda) {
        const bool oscl = scl, osda = sda;
        scl = nscl, sda = nsda;
        if (oscl && nscl && osda != nsda) {
            if (!nsda) mode = kAddr, bit = 0, byte = 0, ack_phase = false, s_sda = true; // START
            else mode = kIdle, s_sda = true, seg = 0;                                  // STOP
            return;
        }
        if (!oscl && nscl) { // rising: sample
            if ((mode == kAddr || mode == kWrite) && !ack_phase && bit < 8) byte = static_cast<uint8_t>(byte << 1 | line()), ++bit;
            else if (mode == kRead && ack_phase) master_ack = !line();
            return;
        }
        if (!(oscl && !nscl)) return; // falling: drive
        if (mode == kAddr || mode == kWrite) {
            if (!ack_phase && bit == 8) {
                if (mode == kAddr) {
                    addr = byte >> 1;
                    acked = !edid.empty() && (addr == 0x50 || (addr == 0x30 && !(byte & 1)));
                    first = true;
                } else {
                    acked = true;
                    if (addr == 0x30) seg = byte;
                    else if (first) off = byte;
                    first = false;
                }
                s_sda = !acked;
                ack_phase = true;
            } else if (ack_phase) {
                ack_phase = false;
                s_sda = true;
                const bool rd = mode == kAddr && (byte & 1);
                if (!acked) mode = kIdle;
                else if (rd) mode = kRead, bit = 0, load(), s_sda = byte & 0x80;
                else mode = kWrite, bit = 0, byte = 0;
            }
        } else if (mode == kRead) {
            if (!ack_phase) {
                if (++bit < 8) s_sda = (byte >> (7 - bit)) & 1;
                else s_sda = true, ack_phase = true;
            } else {
                ack_phase = false;
                if (master_ack) bit = 0, load(), s_sda = byte & 0x80;
                else mode = kIdle, s_sda = true;
            }
        }
    }
};

// DisplayPort sink behind one AUX channel and one SOR link: DPCD, EDID over I2C-over-AUX, link training.
struct DpSink {
    bool present = false;
    uint32_t aux = 1, sor = 2, link = 2;
    uint8_t dpcd[0x1000]{};
    std::vector<uint8_t> edid;
    uint32_t seg = 0, off = 0;
    uint8_t want_vs[4] = {1, 2, 1, 0}, want_pe[4] = {1, 1, 2, 2}; // levels the sink requests per lane
    bool trained = false, eq_ok = false;
    uint32_t trainings = 0;
};

struct Sim;
Sim* g_sim = nullptr;

struct Sim {
    const ClassDb* core = nullptr;
    std::unordered_map<uint32_t, uint32_t> regs;
    std::vector<uint8_t> vram = std::vector<uint8_t>(kVramSize, 0);
    std::vector<uint8_t> rom;
    uint64_t t = 1000;
    std::map<uint32_t, uint32_t> asy, arm;
    std::vector<std::string> errors;
    std::vector<std::pair<uint32_t, uint32_t>> scratch;
    std::map<uint32_t, BitBus> buses; // GPIO I2C port -> slave
    DpSink dp;
    uint32_t core_ctrl = 0, get = 0, jumps = 0, updates = 0, supers = 0, stage = 0, super_bits = 0, handover = 0x100;
    uint32_t mask[4]{}, curs_ctrl[4]{}, curs_pos[4]{}, curs_updates = 0, caps = 0;
    bool core_stuck = false, notify_pending = false, aux_granted[4]{};
    uint64_t notify_at = 0;

    void err(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
        char b[256];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(b, sizeof(b), fmt, ap);
        va_end(ap);
        errors.push_back(b);
    }
    uint32_t& r(uint32_t reg) { return regs[reg]; }
    uint32_t v32(uint64_t a) {
        uint32_t v = 0;
        if (a + 4 <= vram.size()) std::memcpy(&v, &vram[a], 4);
        else err("VRAM read 0x%llx out of range", static_cast<unsigned long long>(a));
        return v;
    }
    void w32v(uint64_t a, uint32_t v) {
        if (a + 4 <= vram.size()) std::memcpy(&vram[a], &v, 4);
        else err("VRAM write 0x%llx out of range", static_cast<unsigned long long>(a));
    }
    uint32_t am(uint32_t m) { return arm.count(m) ? arm[m] : 0; }
    uint32_t as(uint32_t m) { return asy.count(m) ? asy[m] : 0; }

    // RAMHT lookup of a core channel handle: context DMA words, or false.
    bool ctxdma(uint32_t handle, uint32_t (&w)[6]) {
        const uint64_t inst = static_cast<uint64_t>(r(0x610010) & ~0xffu) << 8;
        for (uint32_t i = 0, h = ref_ramht_hash(0, handle); i < 512; ++i, h = (h + 1) & 0x1ff) {
            const uint32_t ctx = v32(inst + h * 8 + 4);
            if (!ctx) break;
            if (v32(inst + h * 8) != handle) continue;
            if ((ctx >> 27) != 0 || !(ctx & 1)) err("RAMHT handle 0x%x context 0x%x", handle, ctx);
            const uint64_t obj = inst + ((ctx >> 9) & 0x3ffff);
            for (uint32_t k = 0; k < 6; ++k) w[k] = v32(obj + k * 4);
            return true;
        }
        return false;
    }
    bool ctx_range(uint32_t handle, uint64_t& start, uint64_t& limit, uint32_t& kind, bool& small) {
        uint32_t w[6];
        if (!ctxdma(handle, w)) return false;
        if ((w[0] & 0xf) != 9 || w[3] || w[4] || w[5]) err("ctxdma 0x%x words %08x %08x %08x", handle, w[0], w[3], w[4]);
        kind = (w[0] >> 20) & 0xff, small = w[0] & 0x40;
        start = uint64_t{w[1]} << 8, limit = uint64_t{w[2]} << 8 | 0xff;
        return true;
    }

    // ---- EVO core channel ----

    void notify_word(uint32_t word) {
        uint64_t start = 0, limit = 0;
        uint32_t kind = 0;
        bool small = false;
        if (!ctx_range(as(core->mthd("SET_CONTEXT_DMA_NOTIFIER")), start, limit, kind, small)) {
            err("notifier context DMA missing");
            return;
        }
        const uint64_t at = start + (as(core->mthd("SET_NOTIFIER_CONTROL")) & 0xffc) + word * 4;
        if (at + 4 > limit + 1) err("notifier outside its context DMA");
        w32v(at, 1);
    }

    void method(uint32_t m, uint32_t v) {
        const std::string e = core->check(m, v);
        if (!e.empty()) err("core: %s", e.c_str());
        asy[m] = v;
        r(0x660000 + m) = v;
        if (m == core->mthd("GET_CAPABILITIES") && (as(core->mthd("SET_NOTIFIER_CONTROL")) >> 31))
            notify_word(core->value("CORE_NOTIFIER_3_CAPABILITIES_4")), ++caps;
        if (m == core->mthd("UPDATE")) update();
    }

    void process(uint32_t put) {
        if (put != get && (core_ctrl & 0x01000013) != 0x01000013)
            err("PUT 0x%x with core channel control 0x%08x", put, core_ctrl);
        const uint64_t pb = uint64_t{r(0x610494) & ~0xffu} << 8;
        if ((r(0x610494) & 3) != 1) err("push buffer not in VRAM: 0x%08x", r(0x610494));
        uint32_t guard = 0;
        while (get != put && ++guard < 0x10000) {
            const uint32_t hdr = v32(pb + get * 4);
            const uint32_t op = hdr >> 29;
            if (op == 1) {
                get = (hdr & 0xffc) >> 2;
                ++jumps;
                continue;
            }
            if (op != 0 && op != 2) {
                err("push opcode %u at %u", op, get);
                get = put;
                break;
            }
            const uint32_t cnt = (hdr >> 18) & 0x3ff, mthd = hdr & 0xffc;
            if (hdr & 0x1003f003) err("push header 0x%08x reserved bits", hdr);
            if (get + 1 + cnt > 0x400 - 12) err("method data beyond the push buffer");
            for (uint32_t i = 0; i < cnt; ++i) method(op == 0 ? mthd + i * 4 : mthd, v32(pb + (get + 1 + i) * 4));
            get += 1 + cnt;
        }
        r(0x640004) = get << 2;
    }

    bool head_on_ior(uint32_t ctrl_m, uint32_t h, std::map<uint32_t, uint32_t>& st) {
        return st.count(ctrl_m) && (st[ctrl_m] & 0xf & (1u << h));
    }

    void update() {
        ++updates;
        notify_pending = as(core->mthd("SET_NOTIFIER_CONTROL")) >> 31;
        if (stage) err("UPDATE during supervisor stage %u", stage);
        bool any = false;
        for (uint32_t h = 0; h < 4; ++h) {
            bool ior = false, raster = false, clk = false;
            for (uint32_t i = 0; i < 4; ++i) {
                const uint32_t m = core->mthd("DAC_SET_CONTROL", static_cast<int>(i));
                if ((head_on_ior(m, h, asy) || head_on_ior(m, h, arm)) && as(m) != am(m)) ior = true;
            }
            for (uint32_t i = 0; i < 8; ++i) {
                const uint32_t m = core->mthd("SOR_SET_CONTROL", static_cast<int>(i));
                if ((head_on_ior(m, h, asy) || head_on_ior(m, h, arm)) && as(m) != am(m)) ior = true;
            }
            for (const char* n : {"HEAD_SET_RASTER_SIZE", "HEAD_SET_RASTER_SYNC_END", "HEAD_SET_RASTER_BLANK_END",
                                  "HEAD_SET_RASTER_BLANK_START", "HEAD_SET_CONTROL_OUTPUT_RESOURCE"}) {
                const uint32_t m = core->mthd(n, static_cast<int>(h));
                if (as(m) != am(m)) raster = true;
            }
            const uint32_t pm = core->mthd("HEAD_SET_PIXEL_CLOCK_FREQUENCY", static_cast<int>(h));
            clk = as(pm) != am(pm);
            // modeled: 0x1000 for a changed OR/raster on the head, 0x10000 with a changed pixel clock
            mask[h] = (ior || raster || clk ? 0x1000u : 0u) | (clk ? 0x10000u : 0u);
            any |= mask[h] != 0;
        }
        if (!any) {
            commit();
            return;
        }
        stage = 1;
        raise();
    }

    void raise() {
        super_bits = 1u << (stage - 1);
        for (uint32_t h = 0; h < 4; ++h) r(0x6101d4 + h * 0x800) = mask[h];
        ++supers;
    }

    void super_ack() {
        if (!stage) {
            err("supervisor acknowledged without request");
            return;
        }
        if (super_bits) err("supervisor %u acknowledged with 0x6100ac 0x%x pending", stage, super_bits);
        for (uint32_t h = 0; h < 4; ++h)
            if (r(0x6101d4 + h * 0x800)) err("supervisor %u: head %u mask not cleared", stage, h);
        if (stage < 3) {
            ++stage;
            raise();
            return;
        }
        stage = 0;
        commit();
    }

    void commit() {
        for (const auto& [m, v] : asy) {
            arm[m] = v;
            r(0x640000 + m) = v;
        }
        check_heads();
        if (notify_pending) notify_word(core->value("CORE_NOTIFIER_3_COMPLETION_0"));
        notify_pending = false;
    }

    // ---- state checks on every commit ----

    void check_surface(uint32_t h) {
        auto hm = [&](const char* n) { return am(core->mthd(n, static_cast<int>(h))); };
        const uint64_t surf = uint64_t{hm("HEAD_SET_OFFSET")} << 8;
        const uint32_t st = hm("HEAD_SET_STORAGE"), size = hm("HEAD_SET_SIZE");
        const uint32_t hh = size >> 16, ww = size & 0xffff;
        const bool pitch = st & (1u << 24);
        const uint32_t bh = st & 0xf;
        uint64_t bytes = 0;
        uint32_t row = 0;
        if (pitch) {
            row = ((st >> 8) & 0x1fff) << 8;
            bytes = uint64_t{row} * hh;
        } else {
            row = ((st >> 8) & 0x1fff) << 6;
            const uint32_t rows = 8u << bh;
            bytes = uint64_t{row} * ((hh + rows - 1) / rows * rows);
        }
        if (row < ww * 4) err("head %u: row of %u bytes for %u pixels", h, row, ww);
        uint64_t start = 0, limit = 0;
        uint32_t kind = 0;
        bool small = false;
        if (!ctx_range(hm("HEAD_SET_CONTEXT_DMAS_ISO"), start, limit, kind, small)) {
            err("head %u: ISO context DMA missing", h);
            return;
        }
        if (surf < start || surf + bytes > limit + 1) err("head %u: surface outside its context DMA", h);
        if (kind != (pitch ? 0u : 0xfeu) || small) err("head %u: ISO kind 0x%x small %d", h, kind, small);
        if (hm("HEAD_SET_VIEWPORT_SIZE_IN") != size || hm("HEAD_SET_VIEWPORT_SIZE_OUT") != size)
            err("head %u: viewport differs from the surface", h);
        if (hm("HEAD_SET_CONTROL_CURSOR") >> 31) {
            const uint64_t c = uint64_t{am(core->mthd("HEAD_SET_OFFSETS_CURSOR", static_cast<int>(h), 0))} << 8;
            if (!ctx_range(am(core->mthd("HEAD_SET_CONTEXT_DMAS_CURSOR", static_cast<int>(h), 0)), start, limit, kind,
                           small) ||
                c < start || c + 64 * 64 * 4 > limit + 1)
                err("head %u: cursor outside its context DMA", h);
        }
    }

    double pll_khz(uint32_t h) {
        const uint32_t c = r(kVpll + h * 0x800 + 4), f = r(kVpll + h * 0x800 + 0x10) >> 16;
        const uint32_t n = (c >> 8) & 0xff, m = c & 0xff, p = (c >> 16) & 0x3f;
        if (!m || !p) return 0;
        return 27000.0 * (n + (static_cast<int16_t>(f) + 4096) / 8192.0) / (m * p);
    }

    void check_heads() {
        for (uint32_t h = 0; h < 4; ++h) {
            int dac = -1, sor = -1;
            for (uint32_t i = 0; i < 4; ++i)
                if (am(core->mthd("DAC_SET_CONTROL", static_cast<int>(i))) & (1u << h)) dac = static_cast<int>(i);
            for (uint32_t i = 0; i < 8; ++i)
                if (am(core->mthd("SOR_SET_CONTROL", static_cast<int>(i))) & (1u << h)) sor = static_cast<int>(i);
            if (dac < 0 && sor < 0) continue;
            if (dac >= 0 && sor >= 0) err("head %u drives DAC%d and SOR%d", h, dac, sor);
            if (!updates) continue; // VBIOS state
            const double hz = am(core->mthd("HEAD_SET_PIXEL_CLOCK_FREQUENCY", static_cast<int>(h))) & 0x7fffffff;
            const double pll = pll_khz(h);
            if (pll < hz / 1000 - 2 || pll > hz / 1000 + 2) err("head %u: VPLL %.1f kHz for %.0f Hz", h, pll, hz);
            if (r(0x612200 + h * 0x800) & 0xf) err("head %u: RG clock divider 0x%x", h, r(0x612200 + h * 0x800));
            if (dac >= 0 && (r(0x612280 + static_cast<uint32_t>(dac) * 0x800) & 0x07070707))
                err("DAC%d clock 0x%08x", dac, r(0x612280 + static_cast<uint32_t>(dac) * 0x800));
            if (sor >= 0) {
                const uint32_t soff = static_cast<uint32_t>(sor) * 0x800, clk = r(0x612300 + soff);
                const uint32_t proto = (am(core->mthd("SOR_SET_CONTROL", sor)) >> 8) & 0xf;
                if (proto == 1 || proto == 2 || proto == 5) {
                    const uint32_t div = proto == 5 ? 0x101 : 0;
                    if ((clk & 0x007c0707) != (0x0au << 18 | div)) err("SOR%d TMDS clock 0x%08x", sor, clk);
                } else if (proto == 8 || proto == 9) {
                    if (!dp.trained || static_cast<uint32_t>(sor) != dp.sor) err("SOR%d DP attached untrained", sor);
                    if (((clk >> 18) & 0x1f) != dp.dpcd[0x100] || (clk & 0x707)) err("SOR%d DP clock 0x%08x", sor, clk);
                }
            }
            check_surface(h);
        }
    }

    // ---- AUX channel and DP sink ----

    void dp_status() {
        DpSink& s = dp;
        const uint32_t nr = s.dpcd[0x101] & 0x1f, tp = s.dpcd[0x102] & 0xf;
        const uint32_t soff = s.sor * 0x800, loff = soff + (s.link == 2 ? 0x80 : 0);
        const uint32_t tpg = r(0x61c110 + soff), lanes = (r(0x61c10c + loff) >> 16) & 0x1f;
        const uint32_t bw = (r(0x612300 + soff) >> 18) & 0x1f;
        bool all_eq = nr != 0;
        uint8_t st[2] = {0, 0};
        for (uint32_t i = 0; i < nr && i < 4; ++i) {
            const uint8_t set = s.dpcd[0x103 + i];
            const uint32_t vs = set & 3, pe = (set >> 3) & 3, tx = kTxLane[i] * 8;
            const bool drive = ((r(0x61c118 + loff) >> tx) & 0xff) == 0x10 + vs * 4 + pe &&
                               ((r(0x61c120 + loff) >> tx) & 0xff) == 0x20 + vs * 4 + pe &&
                               (r(0x61c130 + loff) & (1u << kTxLane[i]));
            const bool src = ((tpg >> tx) & 0x1f) == tp && (lanes & (1u << i)) && bw == s.dpcd[0x100];
            const bool cr = tp && src && drive && vs >= s.want_vs[i];
            const bool eq = cr && (tp == 2 || tp == 3) && pe >= s.want_pe[i];
            st[i >> 1] = static_cast<uint8_t>(st[i >> 1] | (cr ? 1 : 0) << ((i & 1) * 4) | (eq ? 6 : 0) << ((i & 1) * 4));
            all_eq &= eq;
        }
        s.dpcd[0x202] = st[0], s.dpcd[0x203] = st[1];
        s.dpcd[0x204] = all_eq ? 1 : 0;
        for (uint32_t i = 0; i < 4; ++i) {
            const uint8_t adj = static_cast<uint8_t>(s.want_vs[i] | s.want_pe[i] << 2);
            uint8_t& a = s.dpcd[0x206 + (i >> 1)];
            a = static_cast<uint8_t>((a & ~(0xf << ((i & 1) * 4))) | adj << ((i & 1) * 4));
        }
        if (tp) s.eq_ok = all_eq;
    }

    void dp_write(uint32_t a, uint8_t v) {
        DpSink& s = dp;
        if (a >= sizeof(s.dpcd)) return;
        const uint8_t old = s.dpcd[a];
        s.dpcd[a] = v;
        if (a == 0x100 || a == 0x101) s.trained = false;
        if (a == 0x102) {
            if (v & 0xf) {
                s.trained = false;
                if (!(v & 0x20)) err("DP training pattern %u with scrambling", v & 0xf);
            } else if (old & 0xf) {
                s.trained = s.eq_ok && (s.dpcd[0x101] & 0x1f) == 4 && (r(0x61c110 + s.sor * 0x800) & 0x1f1f1f1f) == 0x10101010;
                if (s.trained) ++s.trainings;
                if (v & 0x20) err("DP pattern 0 left scrambling disabled");
            }
        }
        if (a >= 0x100 && a < 0x200) dp_status();
    }

    void aux_xfer(uint32_t ch) {
        const uint32_t base = 0xe4c0 + ch * 0x50;
        uint32_t& ctrl = r(base + 0x24);
        uint32_t& stat = r(base + 0x28);
        const uint32_t cmd = (ctrl >> 12) & 0xf, addr = r(base + 0x20);
        const bool addr_only = ctrl & 0x100;
        const uint32_t len = addr_only ? 0 : (ctrl & 0xf) + 1;
        ctrl &= ~0x00010000u;
        stat = 0;
        if (!aux_granted[ch]) err("AUX%u transfer without request", ch);
        const uint32_t pad = 0xe500 + ch * 0x50;
        if ((r(pad) & 0xc003) != 0x0002 || (r(pad + 0x0c) & 1)) err("AUX%u pad not in AUX mode", ch);
        if (chipset_gk110 && (r(base + 0x38) & 0x10000)) err("AUX%u transfer with the DPCD poller on", ch);
        if (!dp.present || ch != dp.aux) {
            stat = 0x100; // timeout
            return;
        }
        uint8_t data[16]{};
        for (uint32_t i = 0; i < 16; ++i) data[i] = static_cast<uint8_t>(r(base + (i & ~3u)) >> ((i & 3) * 8));
        uint8_t out[16]{};
        uint32_t got = 0, reply = 0;
        if (cmd & 8) {
            if (cmd & 1) {
                for (uint32_t i = 0; i < len; ++i) out[i] = addr + i < sizeof(dp.dpcd) ? dp.dpcd[addr + i] : 0;
                got = len;
            } else {
                for (uint32_t i = 0; i < len; ++i) dp_write(addr + i, data[i]);
            }
        } else if (addr == 0x50 || addr == 0x30) {
            if (cmd & 1) {
                if (addr != 0x50) reply = 1 << 2;
                for (uint32_t i = 0; i < len && !reply; ++i) {
                    const uint32_t k = dp.seg * 256 + dp.off++;
                    out[i] = k < dp.edid.size() ? dp.edid[k] : 0xff;
                }
                got = reply ? 0 : len;
            } else if (len) {
                if (addr == 0x30) dp.seg = data[0];
                else dp.off = data[0];
            }
            if (!(cmd & 4) && !addr_only) dp.seg = 0; // end of the I2C transaction (no MOT)
        } else {
            reply = 1 << 2; // I2C NACK
        }
        for (uint32_t i = 0; i < 16; i += 4)
            r(base + 0x10 + i) = out[i] | out[i + 1] << 8 | out[i + 2] << 16 | static_cast<uint32_t>(out[i + 3]) << 24;
        stat = 0x10000000 | reply << 16 | got;
    }

    bool chipset_gk110 = false;

    // ---- register file ----

    uint32_t rd(uint32_t reg) {
        if (reg == 0x9400) return static_cast<uint32_t>(t += 10000);
        if (reg == 0x9410) return static_cast<uint32_t>(t >> 32);
        if (reg >= 0x700000 && reg < 0x800000) return v32((uint64_t{r(0x1700)} << 16) + (reg - 0x700000));
        if (reg >= 0x300000 && reg < 0x400000) {
            const uint32_t o = reg - 0x300000;
            uint32_t v = 0;
            for (uint32_t i = 0; i < 4; ++i) v |= (o + i < rom.size() ? uint32_t{rom[o + i]} : 0u) << (i * 8);
            return v;
        }
        if (reg == 0x610088) return super_bits ? 0x00100000 : 0;
        if (reg == 0x6100ac) return super_bits | handover;
        if (reg == 0x610490) return core_stuck ? core_ctrl | 0x80000000 : core_ctrl & ~0x801e0000u;
        if (reg >= 0x610490 + 13 * 0x10 && reg < 0x610490 + 17 * 0x10 && !(reg & 0xf)) {
            const uint32_t v = curs_ctrl[(reg - 0x610490) / 0x10 - 13];
            return v & 1 ? (v & ~0x30000u) | 0x10000 : v & ~0x30000u;
        }
        if (reg == 0x640004) return get << 2;
        // OR power and DP link power requests complete at once
        const bool dac_pwr = reg >= 0x61a004 && reg < 0x61a004 + 4 * 0x800 && !((reg - 0x61a004) & 0x7ff);
        const bool sor_pwr = reg >= 0x61c004 && reg < 0x61c004 + 8 * 0x800 && !((reg - 0x61c004) & 0x7ff);
        const bool dp_pwr = reg >= 0x61c034 && reg < 0x61c034 + 8 * 0x800 && !((reg - 0x61c034) & 0x7ff);
        if (dac_pwr || sor_pwr || dp_pwr) return r(reg) & ~0x80000000u;
        if (reg >= 0x61c030 && reg < 0x61c030 + 8 * 0x800 && !((reg - 0x61c030) & 0x7ff)) return r(reg) & ~0x10000000u;
        if (reg >= 0x640000 + 13 * 0x1000 && reg < 0x640000 + 17 * 0x1000 && (reg & 0xfff) == 0x08) return 0x20;
        if (reg >= 0x00d014 && reg < 0x00d014 + 10 * 0x20 && !((reg - 0x00d014) & 0x1f)) {
            const uint32_t port = (reg - 0x00d014) / 0x20;
            auto it = buses.find(port);
            const bool scl = it == buses.end() ? true : it->second.scl, sda = it == buses.end() ? true : it->second.line();
            return (r(reg) & 0xf) | (scl ? 0x10u : 0u) | (sda ? 0x20u : 0u);
        }
        if (reg >= 0xe4c0 && reg < 0xe4c0 + 4 * 0x50 && (reg - 0xe4c0) % 0x50 == 0x24) {
            const uint32_t ch = (reg - 0xe4c0) / 0x50;
            return (r(reg) & ~0x03000000u) | (aux_granted[ch] ? 0x01000000u : 0u);
        }
        if (reg >= 0xe4c0 && reg < 0xe4c0 + 4 * 0x50 && (reg - 0xe4c0) % 0x50 == 0x28) {
            const uint32_t ch = (reg - 0xe4c0) / 0x50;
            return dp.present && ch == dp.aux ? r(reg) | 0x10000000 : r(reg) & ~0x10000000u;
        }
        auto it = regs.find(reg);
        return it == regs.end() ? 0 : it->second;
    }

    void wr(uint32_t reg, uint32_t v) {
        if (reg >= 0x700000 && reg < 0x800000) {
            w32v((uint64_t{r(0x1700)} << 16) + (reg - 0x700000), v);
            return;
        }
        if (reg >= kScratch && reg < kScratchEnd) scratch.push_back({reg, v});
        if (reg == 0x640000) {
            r(reg) = v;
            process(v >> 2);
            return;
        }
        if (reg == 0x6101d0) {
            if (v & 0x80000000) super_ack();
            return;
        }
        if (reg == 0x6100ac) {
            super_bits &= ~(v & 7);
            handover &= ~(v & 0x100);
            return;
        }
        if (reg == 0x6194e8) {
            r(reg) = v & 1 ? v | 2 : v & ~2u;
            return;
        }
        if (reg == 0x610490) {
            core_ctrl = v;
            return;
        }
        if (reg >= 0x610490 + 13 * 0x10 && reg < 0x610490 + 17 * 0x10 && !(reg & 0xf)) {
            curs_ctrl[(reg - 0x610490) / 0x10 - 13] = v;
            return;
        }
        if (reg >= 0x640000 + 13 * 0x1000 && reg < 0x640000 + 17 * 0x1000) {
            const uint32_t h = (reg - 0x640000) / 0x1000 - 13, m = reg & 0xfff;
            const std::string e = g_917a.check(m, v);
            if (!e.empty()) err("cursor: %s", e.c_str());
            if (!(curs_ctrl[h] & 1)) err("cursor %u PIO write while disabled", h);
            if (m == g_917a.mthd("SET_CURSOR_HOT_SPOT_POINTS_OUT", 0, 0)) curs_pos[h] = v;
            if (m == g_917a.mthd("UPDATE")) ++curs_updates;
            return;
        }
        if (reg >= 0x00d014 && reg < 0x00d014 + 10 * 0x20 && !((reg - 0x00d014) & 0x1f)) {
            r(reg) = v;
            if ((v & 0xc) != 0x4) err("I2C port register 0x%x mode 0x%x", reg, v);
            auto it = buses.find((reg - 0x00d014) / 0x20);
            if (it != buses.end()) it->second.set(v & 1, v & 2);
            return;
        }
        if (reg >= 0xe4c0 && reg < 0xe4c0 + 4 * 0x50 && (reg - 0xe4c0) % 0x50 == 0x24) {
            const uint32_t ch = (reg - 0xe4c0) / 0x50;
            r(reg) = v & ~0x03000000u;
            if ((v & 0x00300000) == 0x00100000) aux_granted[ch] = true;
            if (!(v & 0x00310000)) aux_granted[ch] = false;
            if (v & 0x00010000) aux_xfer(ch);
            return;
        }
        r(reg) = v;
    }
};

} // namespace

namespace fb::nv {
uint32_t sim_rd(uint32_t reg) { return g_sim->rd(reg); }
void sim_wr(uint32_t reg, uint32_t v) { g_sim->wr(reg, v); }
void sim_log(const char* msg, size_t len) {
    if (std::getenv("DISP_LOG")) std::fwrite(msg, 1, len, stderr);
}
} // namespace fb::nv

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

namespace i2c {
uint64_t g_us = 0;
uint64_t now_us() { return g_us; }
void udelay(uint32_t us) { g_us += us; }
} // namespace i2c

namespace {

constexpr ChipOps kOpsKepler = {
    .name = "gk104",
    .bar_flush = 0x070000,
    .pll_map = PllMap::kNone,
    .rom_disp_check = true,
    .i2c_pad = true,
    .pll_prog = pll_prog_gf100,
    .init_mmio = nullptr,
};

// One display, VBIOS state and driver instance; heads, DAC0 and SOR0-3 like a GK104 board.
struct Rig {
    Sim s;
    Gpu g;
    const ClassDb& db;
    explicit Rig(bool gk110) : db(gk110 ? g_927d : g_917d) {
        g_sim = &s;
        s.core = &db;
        s.chipset_gk110 = gk110;
        s.rom = make_rom(gk110 ? 0xf0 : 0xe4).d;
        s.r(0x612004) = 0x0f | 0x1 << 4 | 0xf << 8;
        s.r(0x022448) = 4;
        s.r(0x6194e8) = 3;
        for (uint32_t h = 0; h < 4; ++h) {
            s.r(0x612200 + h * 0x800) = 0xf;
            s.r(0x616104 + h * 0x800) = 0x1000 + h;
            s.r(0x616308 + h * 0x800) = 0x111;
        }
        s.r(0x612280) = 0x01010101;
        g.mmio = Mmio{};
        g.pramin = Pramin(g.mmio);
        g.ops = &kOpsKepler;
        g.bar1 = s.vram.data();
        g.bar1_size = kBar1Size;
        g.vram_size = kVramSize;
        g.chipset = gk110 ? 0xf0 : 0xe4;
        g.crystal = 27000;
        (void)g.cpu_heap.init(kBar1Size - kCpuPoolSize, kCpuPoolSize);
        (void)g.gpu_heap.init(kBar1Size, kVramSize - kBar1Size);
        g.scanout_vram = 0;
        FbDev& b = g.base;
        b.name = "nv-kepler";
        b.hw_present = true;
        b.width = 1024, b.height = 768, b.pitch = 4096, b.bpp = 32;
        b.pixels = reinterpret_cast<volatile uint32_t*>(s.vram.data());
        b.fb_bytes = 4096u * 768u;
        b.vram_bytes = kBar1Size - kCpuPoolSize;
    }
    ~Rig() {
        usr::destroy(g.disp_gf119);
        g.disp_gf119 = nullptr;
        g_sim = nullptr;
    }
    uint32_t hm(const char* n, uint32_t h) { return s.am(db.mthd(n, static_cast<int>(h))); }
    // VBIOS left `ctrl` on the OR control method and `t` on the head
    void lit(const char* ctrl, uint32_t idx, uint32_t v, uint32_t h, const ModeTiming& t) {
        auto set = [&](uint32_t m, uint32_t val) {
            s.arm[m] = s.asy[m] = val;
            s.r(0x640000 + m) = s.r(0x660000 + m) = val;
        };
        set(db.mthd(ctrl, static_cast<int>(idx)), v);
        const RefRaster r = ref_raster(t);
        const int hh = static_cast<int>(h);
        set(db.mthd("HEAD_SET_RASTER_SIZE", hh), r.h_active | r.v_active << 16);
        set(db.mthd("HEAD_SET_RASTER_SYNC_END", hh), r.h_synce | r.v_synce << 16);
        set(db.mthd("HEAD_SET_RASTER_BLANK_END", hh), r.h_blanke | r.v_blanke << 16);
        set(db.mthd("HEAD_SET_RASTER_BLANK_START", hh), r.h_blanks | r.v_blanks << 16);
        set(db.mthd("HEAD_SET_PIXEL_CLOCK_FREQUENCY", hh), t.clock * 1000u);
        set(db.mthd("HEAD_SET_CONTROL_OUTPUT_RESOURCE", hh),
            (t.flags & kModeNHSync ? 8u : 0u) | (t.flags & kModeNVSync ? 0x10u : 0u));
        // VBIOS programmed VPLL: P from the VCO maximum, M 1, fractional N
        const uint32_t p = std::min(2600000u / t.clock, 32u), tmp = t.clock * p, n = tmp / 27000;
        const int32_t fn = static_cast<int32_t>((tmp - n * 27000) * 8192 / 27000) - 4096;
        s.r(kVpll + h * 0x800 + 4) = p << 16 | n << 8 | 1;
        s.r(kVpll + h * 0x800 + 0x10) = (static_cast<uint32_t>(fn) & 0xffff) << 16;
    }
    void check_raster(uint32_t h, const ModeTiming& t, const char* what) {
        const RefRaster r = ref_raster(t);
        CHECK(hm("HEAD_SET_RASTER_SIZE", h) == (r.h_active | r.v_active << 16) &&
                  hm("HEAD_SET_RASTER_SYNC_END", h) == (r.h_synce | r.v_synce << 16) &&
                  hm("HEAD_SET_RASTER_BLANK_END", h) == (r.h_blanke | r.v_blanke << 16) &&
                  hm("HEAD_SET_RASTER_BLANK_START", h) == (r.h_blanks | r.v_blanks << 16) &&
                  hm("HEAD_SET_PIXEL_CLOCK_FREQUENCY", h) == t.clock * 1000u &&
                  hm("HEAD_SET_PIXEL_CLOCK_FREQUENCY_MAX", h) == t.clock * 1000u &&
                  hm("HEAD_SET_SIZE", h) == (t.hdisplay | static_cast<uint32_t>(t.vdisplay) << 16),
              "%s raster", what);
        const uint32_t res = hm("HEAD_SET_CONTROL_OUTPUT_RESOURCE", h);
        CHECK(((res >> 3) & 1) == ((t.flags & kModeNHSync) ? 1u : 0u) && ((res >> 4) & 1) == ((t.flags & kModeNVSync) ? 1u : 0u),
              "%s sync polarity 0x%x", what, res);
    }
    void no_errors(const char* what) {
        for (const auto& e : s.errors) CHECK(false, "%s sim: %s", what, e.c_str());
        s.errors.clear();
    }
    std::vector<std::pair<uint32_t, uint32_t>> take_scratch() {
        auto v = s.scratch;
        s.scratch.clear();
        return v;
    }
};

std::string status(Rig& x) {
    gpu::Vec<char> out;
    if (x.g.base.hw_status) x.g.base.hw_status(&x.g.base, out);
    return std::string(out.data() ? out.data() : "", out.size());
}

using Writes = std::vector<std::pair<uint32_t, uint32_t>>;
std::string fmt(const Writes& w) {
    std::string s;
    char b[32];
    for (const auto& [r, v] : w) std::snprintf(b, sizeof(b), " %05x=%02x", r, v), s += b;
    return s;
}

void hook_status(Rig& x) {
    FbDev& b = x.g.base;
    b.hw_status = [](FbDev* self, gpu::Vec<char>& out) {
        gf119_disp_scanout_status(*reinterpret_cast<Gpu*>(self), out, nullptr);
    };
}

// ---------------------------------------------------------------------------------------------------------------

void test_classdb() {
    const ClassDb& c = g_917d;
    CHECK(c.mthd("HEAD_SET_STORAGE", 1) == 0x46c + 0x300 && c.mthd("SOR_SET_CONTROL", 3) == 0x260 &&
              c.mthd("HEAD_SET_OFFSETS_CURSOR", 2, 1) == 0x484 + 0x600 + 4 && c.mthd("UPDATE") == 0x80,
          "917d indexed methods");
    CHECK(c.check(0x80, 0).empty() && !c.check(0x7c, 0).empty() && !c.check(0x46c, 6).empty() &&
              c.check(0x46c, 5).empty() && !c.check(0x470, 0x12 << 8).empty(),
          "917d field checks");
    CHECK(c.value("CORE_NOTIFIER_3_CAPABILITIES_4") == 4 && g_917a.mthd("SET_CURSOR_HOT_SPOT_POINTS_OUT", 0, 0) == 0x84,
          "notifier and cursor class");
    CHECK(g_927d.check(0x404, 5 << 6).empty() && g_927d.mthd("HEAD_SET_CONTROL_CURSOR", 3) == 0x480 + 0x900,
          "927d methods");
}

// GK104: VBIOS TMDS on SOR0 head 0, dual-link monitor, takeover, single-link mode, flips, cursor, push buffer wrap.
void test_tmds() {
    Rig x(false);
    Sim& s = x.s;
    s.buses[0].edid = make_edid(0xa1, kRb2560, &kCea1080, 28, 105);
    s.buses[1].edid = make_edid(0x0e, kDmt1280, nullptr, 14, 80);
    x.lit("SOR_SET_CONTROL", 0, 0x101, 0, kDmt1024);
    hook_status(x);
    Gpu& g = x.g;
    FbDev& b = g.base;
    const bool ok = gf119_disp_init(g, kDispGk104);
    CHECK(ok, "init: %s", gf119_disp_status(g));
    if (!ok) return;
    gf119_disp_hook(g);
    DispGf119& d = *g.disp_gf119;
    CHECK(!std::strcmp(gf119_disp_status(g), "ok") && b.hw_set_mode && b.hw_set_scanout && b.hw_cursor &&
              b.edid_data && b.edid_len == 128,
          "hooks");
    // bring-up registers
    CHECK(s.r(0x610494) == (static_cast<uint32_t>(d.push.vram >> 8) | 1) && s.r(0x610010) == (static_cast<uint32_t>(d.inst.vram >> 8) | 9),
          "push buffer 0x%08x instance 0x%08x", s.r(0x610494), s.r(0x610010));
    CHECK(d.inst.vram >= kBar1Size, "instance memory beyond BAR1 through PRAMIN");
    CHECK(!s.handover && !(s.r(0x6194e8) & 3) && s.r(0x6101b4) == 0x1000 && s.r(0x6101b4 + 0x1800) == 0x1003 &&
              (s.r(0x616308) & 0x111) == 0x010 && (s.r(0x61c004) & 0x80000001) == 0x80000001 && s.r(0x6100b0) == 0x307,
          "display init");
    CHECK(s.caps == 1 && (s.core_ctrl & 0x13) == 0x13 && (s.curs_ctrl[0] & 1), "core caps %u, cursor channel", s.caps);
    // takeover: EDID preferred 2560x1600 on both TMDS links
    CHECK(b.width == 2560 && b.height == 1600 && b.pitch == 10240, "mode %ux%u pitch %u", b.width, b.height, b.pitch);
    CHECK(x.hm("SOR_SET_CONTROL", 0) == (1 | 5 << 8), "dual TMDS on head 0: 0x%x", x.hm("SOR_SET_CONTROL", 0));
    x.check_raster(0, kRb2560, "2560x1600");
    CHECK(x.hm("HEAD_SET_STORAGE", 0) == (10240 >> 8 << 8 | 1u << 24) && x.hm("HEAD_SET_OFFSET", 0) == 0 &&
              x.hm("HEAD_SET_PARAMS", 0) == 0xcf << 8 && x.hm("HEAD_SET_CONTROL_OUTPUT_RESOURCE", 0) >> 6 == 0,
          "pitch scanout");
    CHECK(x.hm("HEAD_SET_CONTROL", 0) == 0x31ec6000 && x.hm("HEAD_SET_PROCAMP", 0) == 1024u << 8 &&
              x.hm("HEAD_SET_PIXEL_CLOCK_CONFIGURATION", 0) == 2u << 20,
          "head control 0x%08x", x.hm("HEAD_SET_CONTROL", 0));
    CHECK(std::abs(s.pll_khz(0) - 268500) < 2, "VPLL0 %.1f", s.pll_khz(0));
    Writes w = x.take_scratch();
    const Writes w_take = {{0x99010, 0x11}, {0x99014, 0x12}, {0x99020, 0x13}, {0x99028, 0x15}};
    CHECK(w == w_take, "takeover IED scripts:%s", fmt(w).c_str());
    CHECK(s.supers == 3, "supervisor stages %u", s.supers);
    x.no_errors("takeover");

    // single link 1280x1024 from the standard timing
    CHECK(b.hw_set_mode(&b, 1280, 1024, 32) && b.pitch == 5120, "set 1280x1024");
    CHECK(x.hm("SOR_SET_CONTROL", 0) == (1 | 1 << 8), "TMDS A: 0x%x", x.hm("SOR_SET_CONTROL", 0));
    x.check_raster(0, kDmt1280, "1280x1024");
    CHECK(std::abs(s.pll_khz(0) - 108000) < 2, "VPLL0 %.1f", s.pll_khz(0));
    w = x.take_scratch();
    const Writes w_1280 = {{0x99010, 0x11}, {0x99014, 0x12}, {0x99020, 0x13}, {0x99028, 0x15}};
    CHECK(w == w_1280, "1280x1024 IED scripts:%s", fmt(w).c_str());
    CHECK(!b.hw_set_mode(&b, 4096, 2160, 32) && b.width == 1280 && x.hm("HEAD_SET_SIZE", 0) == (1280 | 1024 << 16),
          "unsupported mode refused");
    CHECK(!b.hw_set_mode(&b, 1280, 1024, 16), "depth 16 refused");
    x.no_errors("1280x1024");

    // flips: pitch, block-linear, invalid ones
    const uint32_t up = s.updates;
    CHECK(b.hw_set_scanout(&b, 0x400000, true) && x.hm("HEAD_SET_OFFSET", 0) == 0x400000 >> 8, "pitch flip");
    CHECK(status(x) == " scanout=4194304:5120", "status '%s'", status(x).c_str());
    CHECK(gf119_disp_flip(g, 0x800000, 5120, true, 4, true) && x.hm("HEAD_SET_STORAGE", 0) == (80u << 8 | 4) &&
              x.hm("HEAD_SET_OFFSET", 0) == 0x800000 >> 8,
          "block-linear flip 0x%x", x.hm("HEAD_SET_STORAGE", 0));
    CHECK(status(x) == " scanout_blocklinear=8388608", "status '%s'", status(x).c_str());
    CHECK(!gf119_disp_flip(g, 0x800080, 5120, true, 4, true) && !gf119_disp_flip(g, 0x800000, 5120, true, 6, true) &&
              !gf119_disp_flip(g, 0x800000, 5100, true, 4, true) && !gf119_disp_flip(g, kVramSize - 0x1000, 5120, false, 0, true) &&
              !b.hw_set_scanout(&b, 0x1800000, true),
          "invalid flips refused");
    CHECK(s.updates == up + 2 && s.supers == 6, "flips need no supervisor: %u updates, %u stages", s.updates - up, s.supers);
    CHECK(b.hw_set_scanout(&b, 0x100000, false) && x.hm("HEAD_SET_STORAGE", 0) == (20u << 8 | 1u << 24),
          "back to pitch");
    x.no_errors("flips");

    // cursor
    std::vector<uint32_t> img(64 * 64);
    for (uint32_t i = 0; i < img.size(); ++i) img[i] = 0x80000000u | i;
    CHECK(b.hw_cursor_set(&b, img.data(), 3, 5) && b.hw_cursor_move(&b, 100, 50, true), "cursor on");
    const uint64_t co = uint64_t{x.hm("HEAD_SET_OFFSETS_CURSOR", 0)} << 8;
    CHECK(x.hm("HEAD_SET_CONTROL_CURSOR", 0) == 0x85000000 && s.v32(co) == img[0] && s.v32(co + 4095 * 4) == img[4095] &&
              s.curs_pos[0] == (97u | 45u << 16),
          "cursor state 0x%08x pos 0x%08x", x.hm("HEAD_SET_CONTROL_CURSOR", 0), s.curs_pos[0]);
    CHECK(b.hw_cursor_move(&b, 1, 2, true) && s.curs_pos[0] == (0xfffeu | 0xfffdu << 16), "cursor off the edge 0x%08x",
          s.curs_pos[0]);
    img[0] = 0x12345678;
    CHECK(b.hw_cursor_set(&b, img.data(), 0, 0) && (uint64_t{x.hm("HEAD_SET_OFFSETS_CURSOR", 0)} << 8) != co &&
              s.v32(uint64_t{x.hm("HEAD_SET_OFFSETS_CURSOR", 0)} << 8) == 0x12345678,
          "cursor image double buffered");
    CHECK(b.hw_cursor_move(&b, 10, 10, false) && !(x.hm("HEAD_SET_CONTROL_CURSOR", 0) >> 31) &&
              !x.hm("HEAD_SET_CONTEXT_DMAS_CURSOR", 0),
          "cursor hidden");
    CHECK(s.curs_updates >= 4, "cursor updates %u", s.curs_updates);
    x.no_errors("cursor");

    // push buffer wrap
    const uint32_t jumps = s.jumps;
    bool all = true;
    for (uint32_t i = 0; i < 700; ++i) all &= b.hw_set_scanout(&b, (i & 1) ? 0x200000 : 0x300000, false);
    CHECK(all && s.jumps > jumps && x.hm("HEAD_SET_OFFSET", 0) == 0x200000 >> 8, "wrap: %u jumps", s.jumps - jumps);
    CHECK(b.hw_set_scanout(&b, 0, true) && x.hm("HEAD_SET_OFFSET", 0) == 0, "vsync flip after wrap");
    x.no_errors("wrap");

    // PLL coefficients over the VBIOS limits
    for (uint32_t khz : {25175u, 65000u, 74250u, 108000u, 148500u, 162000u, 241500u, 297000u, 330000u}) {
        CHECK(pll_set(g, d.bios, kPllVpll0 + 2, khz), "pll_set %u", khz);
        const uint32_t c = s.r(kVpll + 2 * 0x800 + 4);
        const uint32_t n = (c >> 8) & 0xff, m = c & 0xff, p = (c >> 16) & 0x3f;
        CHECK(std::abs(s.pll_khz(2) - khz) < 2 && n >= 8 && m >= 1 && m <= 4 && p >= 1 && p <= 32 &&
                  s.pll_khz(2) * p <= 2600001.0,
              "VPLL2 %u kHz: %.1f (N %u M %u P %u)", khz, s.pll_khz(2), n, m, p);
    }
}

// GK104: VBIOS clone of TMDS (no EDID) and CRT on head 1; the TMDS output is kept, the DAC detached.
void test_clone_detach() {
    Rig x(false);
    Sim& s = x.s;
    s.buses[1].edid = make_edid(0x0e, kDmt1280, nullptr, 14, 80);
    x.lit("SOR_SET_CONTROL", 0, 0x102, 1, kDmt1024);
    x.lit("DAC_SET_CONTROL", 0, 0x002, 1, kDmt1024);
    const uint32_t vpll1 = s.r(kVpll + 0x800 + 4);
    Gpu& g = x.g;
    const bool ok = gf119_disp_init(g, kDispGk104);
    CHECK(ok, "init: %s", gf119_disp_status(g));
    if (!ok) return;
    gf119_disp_hook(g);
    CHECK(!g.base.edid_data && g.base.width == 1024, "boot mode kept without EDID");
    CHECK(x.hm("DAC_SET_CONTROL", 0) == 0 && x.hm("SOR_SET_CONTROL", 0) == (2 | 1 << 8), "DAC0 detached, SOR0 0x%x",
          x.hm("SOR_SET_CONTROL", 0));
    x.check_raster(1, kDmt1024, "1024x768");
    const Writes w = x.take_scratch();
    const Writes want = {{0x99110, 0x21}, {0x99114, 0x22}, {0x99824, 0x14}, {0x9982c, 0x16}};
    CHECK(w == want, "IED scripts:%s", fmt(w).c_str());
    CHECK(s.r(kVpll + 0x800 + 4) == vpll1, "unchanged pixel clock leaves VPLL1 alone");
    x.no_errors("clone");
}

// GK104: VBIOS CRT on DAC0 head 1, takeover with the monitor's preferred mode.
void test_crt() {
    Rig x(false);
    Sim& s = x.s;
    s.buses[1].edid = make_edid(0x0e, kDmt1280, nullptr, 14, 80);
    x.lit("DAC_SET_CONTROL", 0, 0x002, 1, kDmt1024);
    Gpu& g = x.g;
    const bool ok = gf119_disp_init(g, kDispGk104);
    CHECK(ok, "init: %s", gf119_disp_status(g));
    if (!ok) return;
    gf119_disp_hook(g);
    CHECK(g.base.width == 1280 && x.hm("DAC_SET_CONTROL", 0) == 2, "CRT 1280x1024 on head 1");
    x.check_raster(1, kDmt1280, "CRT");
    CHECK(std::abs(s.pll_khz(1) - 108000) < 2, "VPLL1 %.1f", s.pll_khz(1));
    const Writes w = x.take_scratch();
    const Writes want = {{0x99110, 0x21}, {0x99114, 0x22}, {0x99920, 0x23}, {0x99928, 0x25}};
    CHECK(w == want, "IED scripts:%s", fmt(w).c_str());
    x.no_errors("crt");
}

// GK110: VBIOS DP on SOR2 link B head 0, link training through AUX channel 1, supervisor DP parameters.
void test_dp() {
    Rig x(true);
    Sim& s = x.s;
    DpSink& k = s.dp;
    k.present = true;
    k.dpcd[0x000] = 0x12, k.dpcd[0x001] = 0x14, k.dpcd[0x002] = 0x84, k.dpcd[0x003] = 0x01;
    k.dpcd[0x600] = 2;
    k.edid = make_edid(0xa5, kCea1080, nullptr, 17, 83);
    x.lit("SOR_SET_CONTROL", 2, 0x901, 0, kDmt1024);
    hook_status(x);
    Gpu& g = x.g;
    const bool ok = gf119_disp_init(g, kDispGk110);
    CHECK(ok, "init: %s", gf119_disp_status(g));
    if (!ok) return;
    gf119_disp_hook(g);
    CHECK(g.base.width == 1920 && g.base.edid_data && x.hm("SOR_SET_CONTROL", 2) == (1 | 9 << 8), "DP B 1920x1080: 0x%x",
          x.hm("SOR_SET_CONTROL", 2));
    x.check_raster(0, kCea1080, "DP");
    CHECK(x.hm("HEAD_SET_CONTROL_OUTPUT_RESOURCE", 0) >> 6 == 5, "24 bpp to the SOR");
    CHECK(k.trained && k.trainings == 1 && k.dpcd[0x100] == 0x14 && k.dpcd[0x101] == 0x84 && (k.dpcd[0x600] & 7) == 1,
          "link 4 x HBR, enhanced framing, D0");
    const uint32_t soff = 0x1000, loff = soff + 0x80;
    CHECK((s.r(0x61c10c + loff) & 0x401f4000) == (0xfu << 16 | 0x4000) && (s.r(0x61c130 + loff) & 0xf) == 0xf &&
              s.r(0x61c118 + loff) == 0x12151916 && s.r(0x61c120 + loff) == 0x22252926 &&
              ((s.r(0x61c130 + loff) >> 8) & 0xff) == 0x32 && (s.r(0x61c110 + soff) & 0x1f1f1f1f) == 0x10101010,
          "source link: lanes 0x%08x drive 0x%08x pe 0x%08x", s.r(0x61c10c + loff), s.r(0x61c118 + loff),
          s.r(0x61c120 + loff));
    // blanking symbols and watermark (nv50_disp_super_2_2_dp, no active symbol on GF119)
    const RefRaster r = ref_raster(kCea1080);
    const int64_t link = 0x14 * 27000, khz = 148500;
    const int64_t hs = (int64_t{r.h_blanke} + r.h_active - r.h_blanks - 7) * link / khz - 3 - 12 / 4;
    const int64_t vs = (int64_t{r.v_blanks} - r.v_blanke - 25) * link / khz - (36 / 4 + 3) - 1;
    const int64_t ratio = (khz * 24 / 8 / 4) * 100000 / link;
    const int64_t wm = (100000 - ratio) * 64 * ratio / 100000 / 100000 + 6;
    CHECK((s.r(0x616620) & 0xffff) == static_cast<uint32_t>(hs) && (s.r(0x616624) & 0xffffff) == static_cast<uint32_t>(vs) &&
              (s.r(0x616610) & 0x0800003f) == (0x08000000u | static_cast<uint32_t>(wm)),
          "DP symbols h %u/%lld v %u/%lld watermark 0x%x/%lld", s.r(0x616620), static_cast<long long>(hs), s.r(0x616624),
          static_cast<long long>(vs), s.r(0x616610), static_cast<long long>(wm));
    // detach, DisableLT, training scripts (spread, BeforeLT, HBR, AfterLT), then OnInt2/OnInt3 on head 0
    const Writes w = x.take_scratch();
    const Writes want = {{0x9a210, 0x31}, {0x9a214, 0x32}, {0x9a390, 0xa4}, {0x9a388, 0xa2}, {0x9a380, 0xa0},
                         {0x9a394, 0xb4}, {0x9a384, 0xa1}, {0x99220, 0x33}, {0x99228, 0x35}};
    CHECK(w == want, "DP scripts:%s", fmt(w).c_str());
    CHECK(status(x) == " scanout=0:7680", "status '%s'", status(x).c_str());
    x.no_errors("dp");
    // modeset on a trained link: detach, retrain, attach
    CHECK(g.base.hw_set_mode(&g.base, 1920, 1080, 32) && k.trained && k.trainings == 2, "DP modeset again");
    x.no_errors("dp again");
    // sink that never reaches EQ: no attach, the previous state is restored or left detached
    for (uint8_t& v : k.want_pe) v = 3;
    CHECK(!g.base.hw_set_mode(&g.base, 1024, 768, 32), "untrainable link refused");
    for (const auto& e : s.errors) CHECK(false, "dp untrained sim: %s", e.c_str());
    s.errors.clear();
}

void test_failures() {
    {
        Rig x(false);
        x.s.rom.assign(x.s.rom.size(), 0);
        CHECK(!gf119_disp_init(x.g, kDispGk104) && !std::strcmp(gf119_disp_status(x.g), "ok gk104, boot fb: VBIOS shadow failed"),
              "no VBIOS: %s", gf119_disp_status(x.g));
        gf119_disp_hook(x.g);
        CHECK(!x.g.base.hw_set_mode && !x.s.core_ctrl && x.g.base.width == 1024, "display untouched");
    }
    {
        Rig x(false);
        x.s.core_stuck = true;
        x.lit("SOR_SET_CONTROL", 0, 0x101, 0, kDmt1024);
        CHECK(!gf119_disp_init(x.g, kDispGk104) &&
                  !std::strcmp(gf119_disp_status(x.g), "ok gk104, boot fb: core channel init failed"),
              "stuck core channel: %s", gf119_disp_status(x.g));
        CHECK(!(x.s.core_ctrl & 0x13), "core channel shut down 0x%x", x.s.core_ctrl);
        gf119_disp_hook(x.g);
        CHECK(!x.g.base.hw_set_mode, "no hooks");
    }
    {
        Rig x(false);
        CHECK(!gf119_disp_init(x.g, kDispGk104) && !std::strcmp(gf119_disp_status(x.g), "ok gk104, boot fb: no active VBIOS output"),
              "nothing lit: %s", gf119_disp_status(x.g));
    }
}

} // namespace

int main() {
    const std::string p917d = display_class_path("cl917d.h"), p927d = display_class_path("cl927d.h"),
                      p917a = display_class_path("cl917a.h");
    if (p917d.empty() || !g_917d.load(p917d, "NV917D_") || !g_927d.load(p927d, "NV927D_") || !g_917a.load(p917a, "NV917A_")) {
        std::fprintf(stderr, "disp_gf119_test: NVIDIA display class headers not found (set KEP_CLASS_DIR)\n");
        return 2;
    }
    test_classdb();
    test_tmds();
    test_clone_detach();
    test_crt();
    test_dp();
    test_failures();
    std::printf("disp_gf119_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
