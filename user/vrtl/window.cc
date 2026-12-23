// vrtl: the guest's screen in a window of the desktop, or without one in the middle of the display
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "window.h"

#include "libc/stdio.h"
#include "libc/string.h"
#include "machine.h"

namespace vrtl {

constexpr abi::Fmt2d kFormat = abi::Fmt2d::kXrgb8888;

Window::~Window() { close(); }

int32_t Window::request(abi::WmOp op, int32_t pass_fd) {
    abi::WmReq q{};
    q.op = static_cast<uint32_t>(op), q.win_id = window_;
    q.width = width_, q.height = height_, q.flags = abi::kWmFlagOpaque;
    for (size_t i = 0; i + 1u < sizeof(q.title) && title_[i]; ++i) q.title[i] = title_[i];
    abi::Sqe s = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(session_), reinterpret_cast<uintptr_t>(&q), sizeof(q), 0, 1);
    s.flags = abi::kSqeFlagWaitReply;
    if (pass_fd >= 0) s.flags |= abi::kSqeFlagPassFd, s.aux[2] = static_cast<uint32_t>(pass_fd);
    int32_t r;
    do r = usr::ring_call(ring_, s);
    while (r == abi::kErrAgain);
    return r;
}

void Window::connect() {
    if (session_ >= 0) return;
    do session_ = usr::p9_open(ring_, "/wm/session", abi::kOpenRead | abi::kOpenWrite);
    while (session_ == abi::kErrAgain);
}

bool Window::open(uint32_t width, uint32_t height) {
    auto close_fd = [this](int32_t fd) { usr::ring_call(ring_, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 1)); };
    close();
    connect();
    width_ = width, height_ = height;
    if (!(surface_ = drm_.create(kFormat, width, height))) return false;
    fresh_ = true;
    if (session_ < 0) { // no desktop
        drm_.begin(abi::GpuCmdOp::kFillRect);
        drm_.put(abi::kDrmHandleScanout, 0u, 0u, drm_.width, drm_.height, 0u);
        drm_.end();
        return drm_.submit() == 0;
    }
    const int32_t id = request(abi::WmOp::kCreateWindow), buffer = drm_.export_bo(surface_);
    if (id > 0) window_ = static_cast<uint32_t>(id);
    const bool ok = id > 0 && buffer >= 0 && request(abi::WmOp::kAttachBuffer, buffer) == 0;
    if (buffer >= 0) close_fd(buffer);
    return ok;
}

void Window::close() {
    if (window_) request(abi::WmOp::kDestroyWindow);
    if (session_ >= 0) usr::ring_call(ring_, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(session_), 0, 0, 0, 1));
    drm_.destroy(surface_);
    session_ = -1, window_ = surface_ = width_ = height_ = 0;
}

// A window has the usual size of the mode; without a desktop the picture fills the display as far as whole pixels do.
void Window::fit() {
    Picture& p = picture_;
    if (!drm_.width) return;
    while ((p.width * p.sx > drm_.width || p.height * p.sy > drm_.height) && (p.sx > 1 || p.sy > 1)) p.sx = (p.sx + 1u) / 2u, p.sy = (p.sy + 1u) / 2u;
    const uint32_t x = drm_.width / (p.width * p.sx), y = drm_.height / (p.height * p.sy), n = x < y ? x : y;
    if (session_ < 0 && n > 1) p.sx *= n, p.sy *= n;
}

// Uploads the rows that differ from the last frame.
bool Window::draw() {
    const Picture& p = picture_;
    if (fresh_ || shown_.size() != p.pixels.size()) shown_.assign(p.pixels.size(), ~0u);
    fresh_ = false;
    bool any = false;
    const size_t row_bytes = p.width * sizeof(uint32_t);
    auto same = [&](uint32_t y) { return !memcmp(&shown_[size_t{y} * p.width], &p.pixels[size_t{y} * p.width], row_bytes); };
    for (uint32_t y = 0; y < p.height; ++y) {
        if (same(y)) continue;
        uint32_t end = y + 1;
        while (end < p.height && !same(end)) ++end;
        const size_t from = size_t{y} * p.width, count = size_t{end - y} * p.width;
        memcpy(&shown_[from], &p.pixels[from], count * sizeof(uint32_t));
        const uint32_t* rows = &p.pixels[from];
        if (p.sx != 1 || p.sy != 1) {
            scaled_.resize(count * p.sx * p.sy);
            uint32_t* to = scaled_.data();
            for (uint32_t r = y; r < end; ++r) {
                const uint32_t* row = to;
                for (uint32_t x = 0; x < p.width; ++x)
                    for (uint32_t i = 0; i < p.sx; ++i) *to++ = p.pixels[size_t{r} * p.width + x];
                for (uint32_t i = 1; i < p.sy; ++i, to += width_) memcpy(to, row, width_ * sizeof(uint32_t));
            }
            rows = scaled_.data();
        }
        if (!drm_.write(surface_, kFormat, 0, y * p.sy, width_, (end - y) * p.sy, rows, width_ * 4u)) return false;
        any = true;
        y = end;
    }
    if (!any) return true;
    if (window_) return request(abi::WmOp::kCommit) == 0;
    const uint32_t w = width_ < drm_.width ? width_ : drm_.width, h = height_ < drm_.height ? height_ : drm_.height, x = (drm_.width - w) / 2u, y = (drm_.height - h) / 2u;
    drm_.begin(abi::GpuCmdOp::kBlit2d);
    drm_.put(abi::kDrmHandleScanout, surface_, x, y, 0u, 0u, w, h);
    drm_.end();
    drm_.begin(abi::GpuCmdOp::kPresent);
    drm_.put(abi::kDrmHandleScanout, x, y, w, h, 0u);
    drm_.end();
    return drm_.submit() == 0;
}

// Key codes up to 88 are those of scan code set 1; the others have a prefix there.
void Window::keys(Machine& machine) {
    constexpr struct { uint8_t code, scan; } kExtended[] = {{96, 0x1C}, {97, 0x1D}, {98, 0x35}, {100, 0x38}, {102, 0x47}, {103, 0x48}, {104, 0x49}, {105, 0x4B},
                                                            {106, 0x4D}, {107, 0x4F}, {108, 0x50}, {109, 0x51}, {110, 0x52}, {111, 0x53}};
    constexpr uint8_t kPrefix = 0xE0, kRelease = 0x80, kPlainKeys = 88;
    if (!window_) return;
    abi::WmEvent events[8];
    for (int32_t n = sizeof(events); n == sizeof(events);) {
        n = page_.read(session_, 0, true, sizeof(events));
        if (n <= 0) return;
        memcpy(events, page_.data(), static_cast<size_t>(n));
        for (size_t i = 0; i < static_cast<size_t>(n) / sizeof(events[0]); ++i) {
            const abi::WmEvent& e = events[i];
            if (e.type == static_cast<uint16_t>(abi::WmEvType::kClose)) machine.stop(Machine::Stop::kQuit);
            if (e.type != static_cast<uint16_t>(abi::WmEvType::kKey)) continue;
            const uint8_t up = e.b ? 0 : kRelease;
            if (e.a > 0 && e.a <= kPlainKeys) machine.ps2().key(static_cast<uint8_t>(e.a | up));
            for (const auto& k : kExtended)
                if (e.a == k.code) machine.ps2().key(kPrefix), machine.ps2().key(k.scan | up);
        }
    }
}

void Window::frame(Machine& machine, uint64_t now) {
    if (!shows(machine.vga())) {
        if (surface_) close();
        return;
    }
    if (!machine.vga().render(machine.vm(), now, picture_)) return;
    if (!drm_.open()) return fail();
    if (!surface_) connect();
    fit();
    const uint32_t width = picture_.width * picture_.sx, height = picture_.height * picture_.sy;
    if (((!surface_ || width != width_ || height != height_) && !open(width, height)) || !draw()) return fail();
    keys(machine);
}

void Window::fail() {
    close();
    failed_ = true;
    fputs("\r\nvrtl: cannot show the screen: is gpu-srv running?\r\n", stderr);
}

} // namespace vrtl
