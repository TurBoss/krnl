// Host test: Kepler 3D, compute, inline-to-memory and 2D methods against NVIDIA's class headers, with inline uploads,
// constant buffer loads, report semaphores and QMD launches executed
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

namespace sim {

// cla097.h / cla197.h, cla0c0.h / cla1c0.h, cla040.h / cla140.h, cl902d.h and the QMD header of the compute class
inline void Gpu::load_gr_hdrs() {
    if (gr_hdrs) return;
    const bool b = cfg.chipset >= 0xf0;
    const bool ok = cls3d.load(class_path("3d", b ? "cla197.h" : "cla097.h")) &&
                    clscp.load(class_path("compute", b ? "cla1c0.h" : "cla0c0.h")) &&
                    clsi2m.load(class_path("inline-to-memory", b ? "cla140.h" : "cla040.h")) &&
                    cls2d.load(class_path("twod", "cl902d.h")) &&
                    qmd.load(class_path("compute", b ? "cla1c0qmd.h" : "cla0c0qmd.h"), b ? "NVA1C0_QMDV01_07_" : "NVA0C0_QMDV00_06_");
    if (!ok) {
        std::fprintf(stderr, "GR class headers not found (set KEP_CLASS_DIR)\n");
        std::exit(2);
    }
    gr_hdrs = true;
}

inline void Gpu::gr_method(uint32_t chid, uint64_t inst, uint32_t cls, std::map<uint32_t, uint32_t>& m, uint32_t mthd,
                           uint32_t data) {
    load_gr_hdrs();
    const uint32_t kind = cls & 0xff;
    const ClassHdr& h = cls == 0x902d ? cls2d : kind == 0x97 ? cls3d : kind == 0xc0 ? clscp : clsi2m;
    const ClassMethod* cm = h.find(mthd);
    if (!cm) return error(h.prefix + " has no method " + hex(mthd));
    if (data & ~cm->fields) error(cm->name + ": bits " + hex(data & ~cm->fields) + " outside its fields");
    ++mthd_count[cm->name];
    m[mthd] = data;
    const std::string n = h.bare(*cm);
    I2m& u = i2m[chid];
    if (n == "LOAD_INLINE_DATA") {
        if (!u.left) return error(cm->name + " without a launch");
        uint8_t b[4] = {uint8_t(data), uint8_t(data >> 8), uint8_t(data >> 16), uint8_t(data >> 24)};
        const uint32_t k = u.left < 4 ? u.left : 4;
        if (vwrite(inst, u.va, b, k, 0)) i2m_bytes += k;
        u.va += k, u.left -= k;
        return;
    }
    if (u.left) {
        error("inline-to-memory data short by " + std::to_string(u.left) + " bytes before " + cm->name);
        u.left = 0;
    }
    auto v = [&](const ClassHdr& c, const char* name) { return m[c.value(c.prefix + name)]; };
    if (n == "LAUNCH_DMA") {
        if (!(data & 1)) return error("inline-to-memory block-linear destination: not modelled");
        if (v(h, "LINE_COUNT") != 1) return error("inline-to-memory with more than one line: packing not modelled");
        u.va = uint64_t(v(h, "OFFSET_OUT_UPPER") & 0xff) << 32 | v(h, "OFFSET_OUT");
        u.left = v(h, "LINE_LENGTH_IN");
        if (!u.left) error("inline-to-memory launch without bytes");
        ++i2m_launches;
        return;
    }
    if (kind == 0x97 && n == "LOAD_CONSTANT_BUFFER") {
        const uint64_t va = uint64_t(v(h, "SET_CONSTANT_BUFFER_SELECTOR_B") & 0xff) << 32 | v(h, "SET_CONSTANT_BUFFER_SELECTOR_C");
        uint32_t& off = m[h.value(h.prefix + "LOAD_CONSTANT_BUFFER_OFFSET")];
        if (off + 4 > v(h, "SET_CONSTANT_BUFFER_SELECTOR_A")) error("constant buffer load past the selected size");
        const uint8_t b[4] = {uint8_t(data), uint8_t(data >> 8), uint8_t(data >> 16), uint8_t(data >> 24)};
        (void)vwrite(inst, va + off, b, 4, 0);
        off += 4;
        return;
    }
    if (kind == 0x97 && n == "SET_ZPASS_PIXEL_COUNT") return (void)(zpass = data & 1);
    if (kind == 0x97 && n == "CLEAR_REPORT_VALUE") return (void)(zpass_count = 0);
    if (kind == 0x97 && n == "END") {
        if (zpass) ++zpass_count;
        draws.push_back(m);
        return;
    }
    if (kind == 0x97 && n == "SET_REPORT_SEMAPHORE_D") {
        // RELEASE: the payload; REPORT_ONLY: payload, counter and time as nv-common/pipe_query.h reads them; the
        // counters other than ZPASS_PIXEL_CNT count draws in this model.
        const uint64_t va = uint64_t(v(h, "SET_REPORT_SEMAPHORE_A") & 0xff) << 32 | v(h, "SET_REPORT_SEMAPHORE_B");
        const uint32_t payload = v(h, "SET_REPORT_SEMAPHORE_C"), op = data & 3, report = data >> 23 & 0x1f;
        const bool one = data >> 28 & 1;
        uint32_t w[4] = {payload, 0, uint32_t(now), uint32_t(now >> 32)};
        if (op == 2) w[1] = report == 2 ? zpass_count : uint32_t(draws.size());
        else if (op != 0) return error("report semaphore operation " + hex(op));
        uint8_t b[16];
        for (int i = 0; i < 16; ++i) b[i] = uint8_t(w[i / 4] >> (i % 4 * 8));
        (void)vwrite(inst, va, b, one ? 4 : 16, 0);
        ++reports;
        return;
    }
    if (kind == 0xc0 && n == "SEND_SIGNALING_PCAS_B") {
        if ((data & 3) != 3) error("PCAS launch without INVALIDATE and SCHEDULE");
        const uint64_t va = uint64_t(v(h, "SEND_PCAS_A")) << 8;
        std::vector<uint8_t> raw(256);
        if (!vread(inst, va, raw.data(), 256, 0)) return;
        Grid gl{std::vector<uint32_t>(64), va, {}};
        for (uint32_t i = 0; i < 64; ++i)
            gl.qmd[i] = uint32_t(raw[i * 4]) | raw[i * 4 + 1] << 8 | raw[i * 4 + 2] << 16 | uint32_t(raw[i * 4 + 3]) << 24;
        for (uint32_t b : qmd.stray(gl.qmd)) error("QMD bit " + std::to_string(b) + " outside the fields of the header");
        // constant buffers as the launch reads them
        for (uint32_t i = 0; i < 8; ++i) {
            if (!qmd.get(gl.qmd, "CONSTANT_BUFFER_VALID(" + std::to_string(i) + ")")) continue;
            const std::string k = "(" + std::to_string(i) + ")";
            const uint64_t a = qmd.get(gl.qmd, "CONSTANT_BUFFER_ADDR_LOWER" + k) | qmd.get(gl.qmd, "CONSTANT_BUFFER_ADDR_UPPER" + k) << 32;
            const uint32_t size = uint32_t(qmd.get(gl.qmd, "CONSTANT_BUFFER_SIZE" + k));
            std::vector<uint8_t> cb(size);
            if (size && vread(inst, a, cb.data(), size, 0)) gl.cbs[i] = cb;
        }
        grids.push_back(std::move(gl));
        return;
    }
}

} // namespace sim
