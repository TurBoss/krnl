// vrtl: the VirtIO GPU without 3D: the guest's pictures in a window, with its keyboard and mouse
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "virtio_gpu.h"

#include "machine.h"

namespace vrtl {

using namespace hw;

VirtioGpu::VirtioGpu(Vm& vm, const char* title) : VirtioDevice(vm, {kVirtioPciVendor, kVirtioPciModern + kVirtioIdGpu, kVirtioIdGpu, 0x03, 0x80, 1}, 0, kVgpuQueues), _window(_ring, title) {
    usr::ring_init(_ring);
}

// running() is false: the thread takes nothing more.
void VirtioGpu::reset() {
    Guard guard(_mutex);
    _resources.clear();
    _scanout = 0, _cursor = {}, _dirty = true;
}

bool VirtioGpu::take(uint32_t i, Chain& chain) {
    Guard guard(queue(i).mutex);
    return running() && queue(i).pop(_vm, chain);
}

void VirtioGpu::give(uint32_t i, const Chain& chain, size_t written) {
    Guard guard(queue(i).mutex);
    queue(i).push(_vm, chain, written);
    interrupt(i);
}

void VirtioGpu::work() {
    for (;;) {
        const uint32_t seen = _work.count();
        bool shown = false;
        {
            Guard guard(_mutex);
            for (Chain chain; take(kVgpuControlQueue, chain);) {
                VgpuCtrlHdr request{}, header{};
                size_t written = sizeof(header);
                header.type = chain.get(0, request) ? control(chain, chain, written) : uint32_t{kVgpuRespErrUnspec};
                if (request.flags & kVgpuFlagFence) header.flags = kVgpuFlagFence, header.fence_id = request.fence_id, header.ctx_id = request.ctx_id;
                give(kVgpuControlQueue, chain, chain.put(0, header) ? written : 0);
            }
            for (Chain chain; take(kVgpuCursorQueue, chain);) cursor(chain), give(kVgpuCursorQueue, chain, 0);
            const uint64_t now = now_ns();
            if (now >= _next_frame) {
                if (_dirty) show();
                events();
                _next_frame = now + kFrameNs;
            }
            shown = _window.shown();
            for (const uint32_t i : {uint32_t{kVgpuControlQueue}, uint32_t{kVgpuCursorQueue}}) {
                Guard queue_guard(queue(i).mutex);
                if (running() && queue(i).ask(_vm, true)) _work.signal();
            }
        }
        _work.wait(seen, shown || _dirty ? kFrameNs : kNever);
    }
}

// --- Requests ---

VirtioGpu::Resource* VirtioGpu::resource(uint32_t id) {
    const auto found = _resources.find(id);
    return found == _resources.end() ? nullptr : &found->second;
}

uint32_t VirtioGpu::control(const Chain& chain, Chain& answer, size_t& written) {
    VgpuCtrlHdr h{};
    (void)chain.get(0, h);
    switch (h.type) {
    case kVgpuCmdGetDisplayInfo: {
        VgpuRespDisplayInfo info{};
        info.pmodes[0] = {{0, 0, kWidth, kHeight}, 1, 0};
        written = sizeof(info);
        return answer.put(0, info) ? uint32_t{kVgpuRespOkDisplayInfo} : uint32_t{kVgpuRespErrUnspec};
    }
    case kVgpuCmdResourceCreate2d: {
        VgpuResourceCreate2d c{};
        return chain.get(0, c) ? create(c) : uint32_t{kVgpuRespErrUnspec};
    }
    case kVgpuCmdResourceUnref: {
        VgpuResourceUnref u{};
        if (!chain.get(0, u) || !_resources.erase(u.resource_id)) return kVgpuRespErrResource;
        if (_scanout == u.resource_id) _scanout = 0, _dirty = true;
        return kVgpuRespOkNoData;
    }
    case kVgpuCmdSetScanout: {
        VgpuSetScanout s{};
        return chain.get(0, s) ? set_scanout(s) : uint32_t{kVgpuRespErrUnspec};
    }
    case kVgpuCmdResourceFlush: {
        VgpuResourceFlush f{};
        if (!chain.get(0, f) || !resource(f.resource_id)) return kVgpuRespErrResource;
        if (f.resource_id == _scanout) _dirty = true;
        return kVgpuRespOkNoData;
    }
    case kVgpuCmdTransferToHost2d: {
        VgpuTransferToHost2d t{};
        return chain.get(0, t) ? transfer(t) : uint32_t{kVgpuRespErrUnspec};
    }
    case kVgpuCmdResourceAttachBack: return attach(chain);
    case kVgpuCmdResourceDetachBack: {
        VgpuResourceUnref d{};
        Resource* const r = chain.get(0, d) ? resource(d.resource_id) : nullptr;
        if (!r) return kVgpuRespErrResource;
        r->backing.clear();
        return kVgpuRespOkNoData;
    }
    default: return kVgpuRespErrUnspec;
    }
}

uint32_t VirtioGpu::create(const VgpuResourceCreate2d& c) {
    switch (c.format) {
    case kVgpuFmtB8G8R8A8Unorm2d: case kVgpuFmtB8G8R8X8Unorm2d: case kVgpuFmtA8R8G8B8Unorm2d: case kVgpuFmtX8R8G8B8Unorm2d:
    case kVgpuFmtR8G8B8A8Unorm2d: case kVgpuFmtX8B8G8R8Unorm2d: case kVgpuFmtA8B8G8R8Unorm2d: case kVgpuFmtR8G8B8X8Unorm2d: break;
    default: return kVgpuRespErrParameter;
    }
    if (!c.resource_id || resource(c.resource_id)) return kVgpuRespErrResource;
    if (!c.width || !c.height || c.width > kMaxSide || c.height > kMaxSide) return kVgpuRespErrParameter;
    Resource& r = _resources[c.resource_id];
    r.format = c.format, r.width = c.width, r.height = c.height;
    r.pixels.assign(size_t{c.width} * c.height, 0);
    return kVgpuRespOkNoData;
}

uint32_t VirtioGpu::attach(const Chain& chain) {
    constexpr uint32_t kMostEntries = 16384;
    VgpuResourceAttachBacking a{};
    const size_t head = offsetof(VgpuResourceAttachBacking, entry);
    if (chain.read(0, &a, head) != head) return kVgpuRespErrUnspec;
    Resource* const r = resource(a.resource_id);
    if (!r) return kVgpuRespErrResource;
    if (a.nr_entries > kMostEntries) return kVgpuRespErrParameter;
    r->backing.resize(a.nr_entries);
    const size_t bytes = size_t{a.nr_entries} * sizeof(VgpuMemEntry);
    if (chain.read(head, r->backing.data(), bytes) == bytes) return kVgpuRespOkNoData;
    r->backing.clear();
    return kVgpuRespErrUnspec;
}

bool VirtioGpu::read_backing(const Resource& r, uint64_t at, void* to, size_t n) {
    uint8_t* out = static_cast<uint8_t*>(to);
    for (const VgpuMemEntry& e : r.backing) {
        if (at >= e.length) {
            at -= e.length;
            continue;
        }
        const size_t part = e.length - at < n ? static_cast<size_t>(e.length - at) : n;
        const uint8_t* const from = _vm.at(e.addr + at, part);
        if (!from) return false;
        memcpy(out, from, part);
        out += part, n -= part, at = 0;
        if (!n) return true;
    }
    return n == 0;
}

// The bytes of a pixel as the guest has them, to 0xAARRGGBB
static uint32_t to_argb(uint32_t v, uint32_t format) {
    switch (format) {
    case kVgpuFmtB8G8R8A8Unorm2d: return v;
    case kVgpuFmtB8G8R8X8Unorm2d: return v | 0xFF000000u;
    case kVgpuFmtA8R8G8B8Unorm2d: return __builtin_bswap32(v);
    case kVgpuFmtX8R8G8B8Unorm2d: return __builtin_bswap32(v) | 0xFF000000u;
    case kVgpuFmtR8G8B8A8Unorm2d: return (v & 0xFF00FF00u) | (v >> 16 & 0xFFu) | (v & 0xFFu) << 16;
    case kVgpuFmtR8G8B8X8Unorm2d: return (v & 0x0000FF00u) | (v >> 16 & 0xFFu) | (v & 0xFFu) << 16 | 0xFF000000u;
    case kVgpuFmtA8B8G8R8Unorm2d: return v >> 8 | v << 24;
    default: return v >> 8 | 0xFF000000u; // X8B8G8R8
    }
}

uint32_t VirtioGpu::transfer(const VgpuTransferToHost2d& t) {
    Resource* const r = resource(t.resource_id);
    if (!r) return kVgpuRespErrResource;
    if (t.r.x > r->width || t.r.width > r->width - t.r.x || t.r.y > r->height || t.r.height > r->height - t.r.y) return kVgpuRespErrParameter;
    for (uint32_t y = 0; y < t.r.height; ++y) {
        uint32_t* const row = &r->pixels[size_t{t.r.y + y} * r->width + t.r.x];
        if (!read_backing(*r, t.offset + uint64_t{y} * r->width * 4u, row, size_t{t.r.width} * 4u)) return kVgpuRespErrUnspec;
        for (uint32_t x = 0; x < t.r.width; ++x) row[x] = to_argb(row[x], r->format);
    }
    return kVgpuRespOkNoData;
}

uint32_t VirtioGpu::set_scanout(const VgpuSetScanout& s) {
    if (s.scanout_id) return kVgpuRespErrScanout;
    _dirty = true;
    if (!s.resource_id) return _scanout = 0, kVgpuRespOkNoData;
    const Resource* const r = resource(s.resource_id);
    if (!r) return kVgpuRespErrResource;
    if (!s.r.width || !s.r.height || s.r.x > r->width || s.r.width > r->width - s.r.x || s.r.y > r->height || s.r.height > r->height - s.r.y) return kVgpuRespErrParameter;
    _scanout = s.resource_id, _view = s.r;
    return kVgpuRespOkNoData;
}

void VirtioGpu::cursor(const Chain& chain) {
    VgpuUpdateCursor c{};
    if (!chain.get(0, c) || c.pos.scanout_id) return;
    _cursor.x = c.pos.x, _cursor.y = c.pos.y, _dirty = true;
    if (c.hdr.type != kVgpuCmdUpdateCursor) return;
    const Resource* const r = resource(c.resource_id);
    _cursor.shown = r && r->width == kVgpuCursorSize && r->height == kVgpuCursorSize;
    if (_cursor.shown) _cursor.pixels = r->pixels, _cursor.hot_x = c.hot_x, _cursor.hot_y = c.hot_y;
}

// --- The window ---

void VirtioGpu::show() {
    _dirty = false;
    const Resource* const r = resource(_scanout);
    if (!r) {
        if (_window.shown()) _window.hide();
        return;
    }
    Picture& p = _picture;
    p.width = _view.width, p.height = _view.height, p.sx = p.sy = 1;
    p.pixels.resize(size_t{p.width} * p.height);
    for (uint32_t y = 0; y < p.height; ++y) {
        const uint32_t* const from = &r->pixels[size_t{_view.y + y} * r->width + _view.x];
        uint32_t* const to = &p.pixels[size_t{y} * p.width];
        for (uint32_t x = 0; x < p.width; ++x) to[x] = from[x] & 0xFFFFFFu;
    }
    for (uint32_t y = 0; _cursor.shown && y < kVgpuCursorSize; ++y) {
        for (uint32_t x = 0; x < kVgpuCursorSize; ++x) {
            const uint32_t at_x = _cursor.x - _cursor.hot_x + x, at_y = _cursor.y - _cursor.hot_y + y; // wrap to large values off the picture
            if (at_x >= p.width || at_y >= p.height) continue;
            const uint32_t c = _cursor.pixels[size_t{y} * kVgpuCursorSize + x], alpha = c >> 24;
            uint32_t& to = p.pixels[size_t{at_y} * p.width + at_x];
            uint32_t mixed = 0;
            for (uint32_t shift = 0; shift < 24; shift += 8) mixed |= (((c >> shift & 0xFFu) * alpha + (to >> shift & 0xFFu) * (255u - alpha)) / 255u) << shift;
            to = mixed;
        }
    }
    (void)_window.show(p);
}

void VirtioGpu::events() {
    _window.events([this](const abi::WmEvent& e) {
        switch (static_cast<abi::WmEvType>(e.type)) {
        case abi::WmEvType::kClose:
            if (_machine) _machine->stop(Machine::Stop::kQuit);
            break;
        case abi::WmEvType::kKey:
            if (_input && e.a > 0) _input->send(kInputKey, static_cast<uint16_t>(e.a), e.b ? 1 : 0);
            break;
        case abi::WmEvType::kPointerMove: {
            const int32_t now[2] = {e.a, e.b};
            for (uint16_t axis = 0; axis < 2 && _input; ++axis)
                if (_pointer[axis] >= 0 && now[axis] != _pointer[axis]) _input->send(kInputRel, axis == 0 ? kInputRelX : kInputRelY, static_cast<uint32_t>(now[axis] - _pointer[axis]));
            _pointer[0] = now[0], _pointer[1] = now[1];
            break;
        }
        case abi::WmEvType::kPointerBtn:
            if (_input && e.a >= 0 && e.a < 3) _input->send(kInputKey, static_cast<uint16_t>(kInputButtonLeft + e.a), e.b ? 1 : 0);
            break;
        default: break;
        }
    });
}

} // namespace vrtl
