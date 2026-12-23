// Host unit test for HID Precision Touchpad (PTP) descriptor parsing, Feature reports, and gestures
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

// Provide freestanding usr::malloc/free/realloc backed by libc for host testing.
namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void  free(void* p) { std::free(p); }
void* realloc(void* p, size_t n) { return std::realloc(p, n); }
} // namespace usr

#define KRNL_USR_MEM_HOST_STUB 1

#include "core/hid_input.h"

namespace {

// Real-world Microsoft Precision Touchpad HID Report Descriptor:
// - Report ID 1: Legacy Mouse collection (fallback until PTP mode enabled)
// - Report ID 2: Precision Touchpad (0x0D/0x05), 3 parallel Finger collections
//   with Confidence (0x47), Tip (0x42), Contact ID (0x51), X (0..3200, 100.0 mm),
//   Y (0..2000, 62.5 mm), Scan Time (0x56), Contact Count (0x54), Clickpad Button (0x09/0x01)
// - Report ID 3 (Feature): Digitizer Configuration (0x0D/0x0E) -> Input Mode (0x52) + Latency Mode (0x60)
// - Report ID 4 (Feature): Selective Reporting (0x0D/0x55) -> Surface Switch (0x57) + Button Switch (0x58)
const uint8_t kPtpDesc[] = {
    // --- Mouse fallback collection (Report ID 1) ---
    0x05, 0x01,       // Usage Page (Generic Desktop)
    0x09, 0x02,       // Usage (Mouse)
    0xA1, 0x01,       // Collection (Application)
    0x85, 0x01,       //   Report ID (1)
    0x09, 0x01,       //   Usage (Pointer)
    0xA1, 0x00,       //   Collection (Physical)
    0x05, 0x09,       //     Usage Page (Button)
    0x19, 0x01, 0x29, 0x03,
    0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x03, 0x81, 0x02,
    0x75, 0x05, 0x95, 0x01, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31,
    0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x02, 0x81, 0x06,
    0xC0,
    0xC0,

    // --- Precision Touchpad collection (Report ID 2) ---
    0x05, 0x0D,       // Usage Page (Digitizer)
    0x09, 0x05,       // Usage (Touch Pad)
    0xA1, 0x01,       // Collection (Application)
    0x85, 0x02,       //   Report ID (2)

    // Finger slot 0
    0x09, 0x22,       //   Usage (Finger)
    0xA1, 0x02,       //   Collection (Logical)
    0x09, 0x47,       //     Usage (Confidence)
    0x09, 0x42,       //     Usage (Tip Switch)
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02,
    0x09, 0x51,       //     Usage (Contact Identifier)
    0x75, 0x06, 0x95, 0x01, 0x25, 0x3F, 0x81, 0x02,
    0x05, 0x01,       //     Usage Page (Generic Desktop)
    0x09, 0x30,       //     Usage (X)
    0x15, 0x00, 0x26, 0x80, 0x0C, // Logical Min 0, Max 3200
    0x35, 0x00, 0x46, 0xE8, 0x03, // Physical Min 0, Max 1000
    0x55, 0x0E, 0x65, 0x11,       // Unit Exp -2, Unit cm -> 10.00 cm = 100.0 mm
    0x75, 0x10, 0x95, 0x01, 0x81, 0x02,
    0x09, 0x31,       //     Usage (Y)
    0x26, 0xD0, 0x07, // Logical Max 2000
    0x46, 0x71, 0x02, // Physical Max 625 -> 6.25 cm = 62.5 mm
    0x81, 0x02,
    0xC0,

    // Finger slot 1
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02,
    0x09, 0x47, 0x09, 0x42,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02,
    0x09, 0x51, 0x75, 0x06, 0x95, 0x01, 0x25, 0x3F, 0x81, 0x02,
    0x05, 0x01, 0x09, 0x30, 0x26, 0x80, 0x0C, 0x46, 0xE8, 0x03, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02,
    0x09, 0x31, 0x26, 0xD0, 0x07, 0x46, 0x71, 0x02, 0x81, 0x02,
    0xC0,

    // Finger slot 2
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02,
    0x09, 0x47, 0x09, 0x42,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02,
    0x09, 0x51, 0x75, 0x06, 0x95, 0x01, 0x25, 0x3F, 0x81, 0x02,
    0x05, 0x01, 0x09, 0x30, 0x26, 0x80, 0x0C, 0x46, 0xE8, 0x03, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02,
    0x09, 0x31, 0x26, 0xD0, 0x07, 0x46, 0x71, 0x02, 0x81, 0x02,
    0xC0,

    // Scan Time (16-bit), Contact Count (8-bit), Clickpad Button (1-bit + 7-bit pad)
    0x05, 0x0D,
    0x55, 0x00, 0x65, 0x00,
    0x09, 0x56, 0x15, 0x00, 0x27, 0xFF, 0xFF, 0x00, 0x00, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02,
    0x09, 0x54, 0x25, 0x0A, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
    0x05, 0x09, 0x09, 0x01, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02,
    0x75, 0x07, 0x95, 0x01, 0x81, 0x03,

    // Feature Report ID 4: Selective Reporting (Surface Switch + Button Switch)
    0x85, 0x04,
    0x05, 0x0D, 0x09, 0x55, 0xA1, 0x02,
    0x09, 0x57, 0x09, 0x58,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0xB1, 0x02,
    0x75, 0x06, 0x95, 0x01, 0xB1, 0x03,
    0xC0,
    0xC0,

    // --- Digitizer Configuration collection (Feature Report ID 3) ---
    0x05, 0x0D,
    0x09, 0x0E,       // Usage (Configuration)
    0xA1, 0x01,       // Collection (Application)
    0x85, 0x03,       //   Report ID (3)
    0x09, 0x22,       //   Usage (Finger)
    0xA1, 0x02,       //   Collection (Logical)
    0x09, 0x52,       //     Usage (Input Mode)
    0x15, 0x00, 0x25, 0x0A, 0x75, 0x08, 0x95, 0x01, 0xB1, 0x02,
    0x09, 0x60,       //     Usage (Latency Mode)
    0x25, 0x01, 0x75, 0x08, 0x95, 0x01, 0xB1, 0x02,
    0xC0,
    0xC0,
};

struct Slot {
    bool     conf = false;
    bool     tip = false;
    uint8_t  id = 0;
    uint16_t x = 0;
    uint16_t y = 0;
};

void build_ptp_report(uint8_t out[20], const Slot s[3], uint16_t scan_time, uint8_t count, bool btn) {
    std::memset(out, 0, 20);
    out[0] = 2; // Report ID 2
    for (int i = 0; i < 3; ++i) {
        const size_t o = 1u + static_cast<size_t>(i) * 5u;
        out[o] = static_cast<uint8_t>((s[i].conf ? 1u : 0u) | (s[i].tip ? 2u : 0u) | ((s[i].id & 0x3Fu) << 2));
        out[o + 1] = static_cast<uint8_t>(s[i].x & 0xFFu);
        out[o + 2] = static_cast<uint8_t>(s[i].x >> 8);
        out[o + 3] = static_cast<uint8_t>(s[i].y & 0xFFu);
        out[o + 4] = static_cast<uint8_t>(s[i].y >> 8);
    }
    out[16] = static_cast<uint8_t>(scan_time & 0xFFu);
    out[17] = static_cast<uint8_t>(scan_time >> 8);
    out[18] = count;
    out[19] = btn ? 1u : 0u;
}

struct SinkBuf {
    std::vector<abi::InputEvent> evs;
    static void push_mouse(void* ctx, const abi::InputEvent& ev) {
        static_cast<SinkBuf*>(ctx)->evs.push_back(ev);
    }
    static void push_kbd(void*, const abi::InputEvent&) {}
    void clear() { evs.clear(); }
};

int g_fail = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { std::fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); ++g_fail; } \
} while (0)

} // namespace

int main() {
    hid::Input inp;
    CHECK(inp.init(kPtpDesc, sizeof(kPtpDesc)), "init PTP descriptor");
    CHECK(inp.touchpad(), "touchpad() true");
    CHECK(inp.pointer(), "pointer() true");
    CHECK(inp.map().report_bytes(2) == 20u, "PTP report length == 20 bytes");

    // 1. Verify Feature reports for Input Mode = 3 and Selective Reporting = (1, 1).
    uint8_t rid = 0;
    uint8_t feat[16]{};
    size_t flen = 0;
    CHECK(inp.ptp_mode_report(&rid, feat, sizeof(feat), &flen), "ptp_mode_report()");
    CHECK(rid == 3 && flen == 2 && feat[0] == 3 && feat[1] == 0, "mode report ID=3, InputMode=3, Latency=0");
    CHECK(inp.ptp_selective_report(&rid, feat, sizeof(feat), &flen), "ptp_selective_report()");
    CHECK(rid == 4 && flen == 1 && feat[0] == 0x03u, "selective report ID=4, Surface=1, Button=1");
    inp.set_touchpad_active(true);

    SinkBuf sb;
    hid::EventSink sink{SinkBuf::push_kbd, SinkBuf::push_mouse, &sb};

    // 2. Fallback Mouse report (ID 1) must be suppressed once PTP mode is active.
    const uint8_t mouse_rep[4] = {1, 0x01, 10, 5};
    inp.report(mouse_rep, sizeof(mouse_rep), sink);
    CHECK(sb.evs.empty(), "fallback mouse report suppressed in PTP mode");

    // 3. 1-finger move: 320 logical X = 10.0 mm, 160 logical Y = 5.0 mm.
    uint8_t rep[20];
    Slot s[3]{};
    s[0] = {true, true, 1, 1000, 1000};
    build_ptp_report(rep, s, 100, 1, false);
    inp.report(rep, sizeof(rep), sink);
    s[0] = {true, true, 1, 1320, 1160};
    build_ptp_report(rep, s, 200, 1, false);
    inp.report(rep, sizeof(rep), sink);
    int32_t sum_dx = 0, sum_dy = 0;
    for (const auto& e : sb.evs) {
        if (e.type == static_cast<uint16_t>(abi::InputEvType::kRel) && e.code == 0) sum_dx += e.value;
        if (e.type == static_cast<uint16_t>(abi::InputEvType::kRel) && e.code == 1) sum_dy += e.value;
    }
    CHECK(sum_dx > 10 && sum_dy > 5, "1-finger move emits positive relative X/Y");
    // Lift finger (after big travel -> must NOT trigger tap-to-click).
    sb.clear();
    s[0] = {};
    build_ptp_report(rep, s, 300, 0, false);
    inp.report(rep, sizeof(rep), sink);
    CHECK(sb.evs.empty(), "no tap click after large drag");

    // 4. Palm rejection (Confidence == 0): must emit zero motion and zero click.
    sb.clear();
    s[0] = {false, true, 2, 500, 500};
    build_ptp_report(rep, s, 1000, 1, false);
    inp.report(rep, sizeof(rep), sink);
    s[0] = {false, true, 2, 900, 900};
    build_ptp_report(rep, s, 1100, 1, false);
    inp.report(rep, sizeof(rep), sink);
    s[0] = {};
    build_ptp_report(rep, s, 1200, 0, false);
    inp.report(rep, sizeof(rep), sink);
    CHECK(sb.evs.empty(), "palm contact (confidence=0) rejected");

    // 5. 1-finger tap -> Left click (btn 0 down+up).
    sb.clear();
    s[0] = {true, true, 3, 1500, 1000};
    build_ptp_report(rep, s, 2000, 1, false);
    inp.report(rep, sizeof(rep), sink);
    s[0] = {};
    build_ptp_report(rep, s, 2600, 0, false); // 60 ms later
    inp.report(rep, sizeof(rep), sink);
    CHECK(sb.evs.size() == 2 &&
          sb.evs[0].type == static_cast<uint16_t>(abi::InputEvType::kBtn) && sb.evs[0].code == 0 && sb.evs[0].value == 1 &&
          sb.evs[1].type == static_cast<uint16_t>(abi::InputEvType::kBtn) && sb.evs[1].code == 0 && sb.evs[1].value == 0,
          "1-finger tap -> left click");

    // 6. 2-finger tap -> Right click (btn 1 down+up).
    sb.clear();
    s[0] = {true, true, 4, 1400, 1000};
    s[1] = {true, true, 5, 1800, 1000};
    build_ptp_report(rep, s, 3000, 2, false);
    inp.report(rep, sizeof(rep), sink);
    s[0] = {}; s[1] = {};
    build_ptp_report(rep, s, 3500, 0, false);
    inp.report(rep, sizeof(rep), sink);
    CHECK(sb.evs.size() == 2 && sb.evs[0].code == 1 && sb.evs[0].value == 1 && sb.evs[1].code == 1 && sb.evs[1].value == 0,
          "2-finger tap -> right click");

    // 7. 3-finger tap -> Middle click (btn 2 down+up).
    sb.clear();
    s[0] = {true, true, 6, 1200, 1000};
    s[1] = {true, true, 7, 1600, 1000};
    s[2] = {true, true, 8, 2000, 1000};
    build_ptp_report(rep, s, 4000, 3, false);
    inp.report(rep, sizeof(rep), sink);
    s[0] = {}; s[1] = {}; s[2] = {};
    build_ptp_report(rep, s, 4400, 0, false);
    inp.report(rep, sizeof(rep), sink);
    CHECK(sb.evs.size() == 2 && sb.evs[0].code == 2 && sb.evs[0].value == 1 && sb.evs[1].code == 2 && sb.evs[1].value == 0,
          "3-finger tap -> middle click");

    // 8. 2-finger vertical scroll down -> negative wheel (code 2, value < 0), no pointer X/Y.
    sb.clear();
    s[0] = {true, true, 9, 1400, 600};
    s[1] = {true, true, 10, 1800, 600};
    build_ptp_report(rep, s, 5000, 2, false);
    inp.report(rep, sizeof(rep), sink);
    for (int step = 1; step <= 4; ++step) {
        s[0].y = static_cast<uint16_t>(600 + step * 100);
        s[1].y = static_cast<uint16_t>(600 + step * 100);
        build_ptp_report(rep, s, static_cast<uint16_t>(5000 + step * 100), 2, false);
        inp.report(rep, sizeof(rep), sink);
    }
    int32_t wheel_sum = 0;
    bool any_xy = false;
    for (const auto& e : sb.evs) {
        if (e.type == static_cast<uint16_t>(abi::InputEvType::kRel) && e.code == 2) wheel_sum += e.value;
        if (e.type == static_cast<uint16_t>(abi::InputEvType::kRel) && (e.code == 0 || e.code == 1)) any_xy = true;
    }
    CHECK(wheel_sum < 0 && !any_xy, "2-finger scroll down -> negative wheel, no XY");
    // Lift 1 finger then remaining finger -> no cursor jump.
    sb.clear();
    s[1] = {};
    build_ptp_report(rep, s, 5600, 1, false);
    inp.report(rep, sizeof(rep), sink);
    s[0] = {};
    build_ptp_report(rep, s, 5700, 0, false);
    inp.report(rep, sizeof(rep), sink);
    CHECK(sb.evs.empty(), "no jump or spurious tap after 2-finger scroll");

    // 9. Physical clickpad bottom-right corner press -> Right click (btn 1).
    sb.clear();
    s[0] = {true, true, 11, 2900, 1850}; // right 25% (>2400) & bottom 20% (>1600)
    build_ptp_report(rep, s, 6000, 1, true);
    inp.report(rep, sizeof(rep), sink);
    build_ptp_report(rep, s, 6500, 1, false);
    inp.report(rep, sizeof(rep), sink);
    s[0] = {};
    build_ptp_report(rep, s, 6600, 0, false);
    inp.report(rep, sizeof(rep), sink);
    CHECK(sb.evs.size() == 2 && sb.evs[0].code == 1 && sb.evs[0].value == 1 && sb.evs[1].code == 1 && sb.evs[1].value == 0,
          "bottom-right clickpad zone -> right click");

    // 10. Click-and-drag with resting thumb + moving second finger.
    sb.clear();
    s[0] = {true, true, 12, 1000, 1850}; // resting thumb pressing clickpad left
    s[1] = {true, true, 13, 1500, 800};  // moving finger
    build_ptp_report(rep, s, 7000, 1, true); // press with 1 finger -> left button
    inp.report(rep, sizeof(rep), sink);
    build_ptp_report(rep, s, 7100, 2, true); // add second finger
    inp.report(rep, sizeof(rep), sink);
    s[1].x = 1820; s[1].y = 960;
    build_ptp_report(rep, s, 7200, 2, true); // move second finger while thumb holds button
    inp.report(rep, sizeof(rep), sink);
    build_ptp_report(rep, s, 7300, 2, false); // release button
    inp.report(rep, sizeof(rep), sink);
    bool got_btn0_down = false, got_btn0_up = false, got_drag_rel = false;
    for (const auto& e : sb.evs) {
        if (e.type == static_cast<uint16_t>(abi::InputEvType::kBtn) && e.code == 0 && e.value == 1) got_btn0_down = true;
        if (e.type == static_cast<uint16_t>(abi::InputEvType::kBtn) && e.code == 0 && e.value == 0) got_btn0_up = true;
        if (e.type == static_cast<uint16_t>(abi::InputEvType::kRel) && e.code == 0 && e.value > 0) got_drag_rel = true;
    }
    CHECK(got_btn0_down && got_drag_rel && got_btn0_up, "click-and-drag with resting thumb");

    if (g_fail == 0) {
        std::printf("ALL 10 HID Precision Touchpad tests PASSED!\n");
        return 0;
    }
    std::fprintf(stderr, "%d test(s) FAILED\n", g_fail);
    return 1;
}
