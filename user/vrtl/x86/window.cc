// vrtl: pictures in a window of the desktop, or without one in the middle of the display
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "window.h"

#include "libc/stdio.h"
#include "libc/string.h"

namespace vrtl {

constexpr abi::Fmt2d kFormat = abi::Fmt2d::kXrgb8888;

bool Window::possible(abi::IoRing& ring) {
    usr::Drm2d drm(ring);
    return drm.open();
}

int32_t Window::request(abi::WmOp op, int32_t pass_fd) {
    abi::WmReq q{};
    q.op = static_cast<uint32_t>(op), q.win_id = _window;
    q.width = _width, q.height = _height, q.flags = abi::kWmFlagOpaque;
    for (size_t i = 0; i + 1u < sizeof(q.title) && _title[i]; ++i) q.title[i] = _title[i];
    abi::Sqe s = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(_session), reinterpret_cast<uintptr_t>(&q), sizeof(q), 0, 1);
    s.flags = abi::kSqeFlagWaitReply;
    if (pass_fd >= 0) s.flags |= abi::kSqeFlagPassFd, s.aux[2] = static_cast<uint32_t>(pass_fd);
    int32_t r;
    do r = usr::ring_call(_ring, s);
    while (r == abi::kErrAgain);
    return r;
}

void Window::connect() {
    if (_session >= 0) return;
    do _session = usr::p9_open(_ring, "/wm/session", abi::kOpenRead | abi::kOpenWrite);
    while (_session == abi::kErrAgain);
}

bool Window::open(uint32_t width, uint32_t height) {
    auto close_fd = [this](int32_t fd) { usr::ring_call(_ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 1)); };
    hide();
    connect();
    _width = width, _height = height;
    if (!(_surface = _drm.create(kFormat, width, height))) return false;
    _fresh = true;
    if (_session < 0) { // no desktop
        _drm.begin(abi::GpuCmdOp::kFillRect);
        _drm.put(abi::kDrmHandleScanout, 0u, 0u, _drm.width, _drm.height, 0u);
        _drm.end();
        return _drm.submit() == 0;
    }
    const int32_t id = request(abi::WmOp::kCreateWindow), buffer = _drm.export_bo(_surface);
    if (id > 0) _window = static_cast<uint32_t>(id);
    const bool ok = id > 0 && buffer >= 0 && request(abi::WmOp::kAttachBuffer, buffer) == 0;
    if (buffer >= 0) close_fd(buffer);
    return ok;
}

void Window::hide() {
    if (_window) request(abi::WmOp::kDestroyWindow);
    if (_session >= 0) usr::ring_call(_ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(_session), 0, 0, 0, 1));
    _drm.destroy(_surface);
    _session = -1, _window = _surface = _width = _height = 0;
}

// A window has the usual size of the mode; without a desktop the picture fills the display as far as whole pixels do.
void Window::fit(Picture& p) const {
    if (!_drm.width || !p.width || !p.height || !p.sx || !p.sy) return;
    while ((p.width * p.sx > _drm.width || p.height * p.sy > _drm.height) && (p.sx > 1 || p.sy > 1)) p.sx = (p.sx + 1u) / 2u, p.sy = (p.sy + 1u) / 2u;
    const uint32_t x = _drm.width / (p.width * p.sx), y = _drm.height / (p.height * p.sy), n = x < y ? x : y;
    if (_session < 0 && n > 1) p.sx *= n, p.sy *= n;
}

// Uploads the rows that differ from the last frame.
bool Window::draw(const Picture& p) {
    if (_fresh || _shown.size() != p.pixels.size()) _shown.assign(p.pixels.size(), ~0u);
    _fresh = false;
    bool any = false;
    const size_t row_bytes = p.width * sizeof(uint32_t);
    auto same = [&](uint32_t y) { return !memcmp(&_shown[size_t{y} * p.width], &p.pixels[size_t{y} * p.width], row_bytes); };
    for (uint32_t y = 0; y < p.height; ++y) {
        if (same(y)) continue;
        uint32_t end = y + 1;
        while (end < p.height && !same(end)) ++end;
        const size_t from = size_t{y} * p.width, count = size_t{end - y} * p.width;
        memcpy(&_shown[from], &p.pixels[from], count * sizeof(uint32_t));
        const uint32_t* rows = &p.pixels[from];
        if (p.sx != 1 || p.sy != 1) {
            _scaled.resize(count * p.sx * p.sy);
            uint32_t* to = _scaled.data();
            for (uint32_t r = y; r < end; ++r) {
                const uint32_t* row = to;
                for (uint32_t x = 0; x < p.width; ++x)
                    for (uint32_t i = 0; i < p.sx; ++i) *to++ = p.pixels[size_t{r} * p.width + x];
                for (uint32_t i = 1; i < p.sy; ++i, to += _width) memcpy(to, row, _width * sizeof(uint32_t));
            }
            rows = _scaled.data();
        }
        if (!_drm.write(_surface, kFormat, 0, y * p.sy, _width, (end - y) * p.sy, rows, _width * 4u)) return false;
        any = true;
        y = end;
    }
    if (!any) return true;
    if (_window) return request(abi::WmOp::kCommit) == 0;
    const uint32_t w = _width < _drm.width ? _width : _drm.width, h = _height < _drm.height ? _height : _drm.height, x = (_drm.width - w) / 2u, y = (_drm.height - h) / 2u;
    _drm.begin(abi::GpuCmdOp::kBlit2d);
    _drm.put(abi::kDrmHandleScanout, _surface, x, y, 0u, 0u, w, h);
    _drm.end();
    _drm.begin(abi::GpuCmdOp::kPresent);
    _drm.put(abi::kDrmHandleScanout, x, y, w, h, 0u);
    _drm.end();
    return _drm.submit() == 0;
}

bool Window::show(Picture& p) {
    if (_failed || !_drm.open()) return fail();
    if (!_surface) connect();
    fit(p);
    const uint32_t width = p.width * p.sx, height = p.height * p.sy;
    if (!width || !height) return true;
    return (((_surface && width == _width && height == _height) || open(width, height)) && draw(p)) || fail();
}

bool Window::fail() {
    hide();
    if (!_failed) fputs("\r\nvrtl: cannot show the screen: is gpu-srv running?\r\n", stderr);
    _failed = true;
    return false;
}

} // namespace vrtl
