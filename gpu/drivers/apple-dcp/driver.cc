// Apple Silicon Display Coprocessor (DCP / DCPext) AFK/EPIC & DP-AV KMS driver with boot-fb fallback
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/drm.h"
#include "abi/endian.h"
#include "abi/platform.h"
#include "common/fdt_prop.h"
#include "common/klog.h"
#include "common/pci_client.h"
#include "drivers/apple-dcp/dcp.h"
#include "drivers/common/mode.h"
#include "drivers/fb_drv.h"

namespace fb {
namespace {

using namespace apple_dcp;

constexpr uint32_t kAfkRingBytes = 64u * 1024u; // 64 KiB per TX/RX ring (allocated via kDmaAlloc)

struct DmaBuf {
    uint8_t* cpu = nullptr;
    uint64_t pa = 0u;
    uint32_t bytes = 0u;
};

struct AppleDcpDev {
    FbDev base{};
    abi::IoRing* ring = nullptr;
    rtkit::AscMailbox mbox{};
    DcpSession session{};
    DmaBuf tx_dma{};
    DmaBuf rx_dma{};
    uint64_t fb_pa = 0u;
    uint32_t current_off = 0u;
    uint8_t disp_ep = rtkit::kEpDisp0;
    bool is_external = false;
    bool initialized = false;
};

AppleDcpDev g_dcp{};

inline AppleDcpDev& dev_of(FbDev* self) {
    return *reinterpret_cast<AppleDcpDev*>(self);
}

void append_str(gpu::Vec<char>& out, const char* s) {
    while (s && *s) (void)out.push(*s++);
}

void append_u64(gpu::Vec<char>& out, uint64_t v) {
    char tmp[24];
    uint32_t n = 0u;
    do tmp[n++] = static_cast<char>('0' + (v % 10u)); while (v /= 10u);
    while (n) (void)out.push(tmp[--n]);
}

void append_hex64(gpu::Vec<char>& out, uint64_t v) {
    for (int i = 60; i >= 0; i -= 4) {
        (void)out.push("0123456789abcdef"[(v >> i) & 15u]);
    }
}

bool key_eq(const char* key, size_t len, const char* lit) {
    const size_t n = usr::cstr_len(lit);
    return len == n && __builtin_memcmp(key, lit, n) == 0;
}

bool dma_alloc_zero(abi::IoRing& ring, uint32_t bytes, DmaBuf& out) {
    uint64_t pa = 0u, va = 0u;
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, bytes, abi::kDmaWc, 180);
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    sqe.aux[1] = reinterpret_cast<uintptr_t>(&va);
    if (usr::ring_call(ring, sqe) != 0 || !pa || !va) return false;
    out.cpu = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va));
    out.pa = pa;
    out.bytes = bytes;
    __builtin_memset(out.cpu, 0, bytes);
    usr::io_mb();
    return true;
}

bool is_dcpext_dev(const abi::PlatformDevInfo& dev) {
    if (dev.kind == abi::kPlatformAppleDcpExt) return true;
    static constexpr const char* kExtCompats[] = {
        "apple,dcpext", "apple,t8122-dcpext", "apple,t8132-dcpext", "apple,t8142-dcpext",
    };
    return usr::dt_compat_matches(dev, kExtCompats);
}

bool is_m3_plus_compat(const abi::PlatformDevInfo& dev) {
    static constexpr const char* kM3Compats[] = {
        "apple,t8122-dcp",    "apple,t8132-dcp",    "apple,t8142-dcp",
        "apple,t8122-dcpext", "apple,t8132-dcpext", "apple,t8142-dcpext",
    };
    return usr::dt_compat_matches(dev, kM3Compats);
}

bool resolve_dcp_mailbox(abi::IoRing& ring, const abi::PlatformDevInfo& dev, rtkit::AscMailbox& mbox) {
    // Prefer the explicit Devicetree "mboxes" phandle target when present.
    uint32_t dcp_idx = abi::kDtNotPlatform;
    usr::for_each_platform_dev(ring, [&](uint32_t idx, const abi::PlatformDevInfo& info) {
        if (info.kind == dev.kind && info.mmio_phys == dev.mmio_phys) {
            dcp_idx = idx;
            return false;
        }
        return true;
    }, dev.kind);

    if (dcp_idx != abi::kDtNotPlatform) {
        abi::DtPhandleTarget target{};
        usr::Vec<uint32_t> cells;
        if (usr::dt_phandle(ring, dcp_idx, "mboxes", "#mbox-cells", 0u, target, cells) >= 0 &&
            target.dev_index != abi::kDtNotPlatform) {
            abi::PlatformDevInfo mdev{};
            abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&mdev), sizeof(mdev),
                                       abi::kDevMapPlatform, 181);
            q.aux[0] = target.dev_index;
            q.aux[1] = target.kind;
            if (usr::ring_call(ring, q) == 0 && mdev.mmio_va) {
                rtkit::MboxKind kind = rtkit::MboxKind::kAscV4;
                if (mdev.compat[0] != '\0') {
                    kind = rtkit::mbox_kind_from_compat(mdev.compat);
                } else if (is_m3_plus_compat(dev) &&
                           mdev.mmio_size >= rtkit::kM3MinMmioBytes && mdev.mmio_size < rtkit::kMinMmioBytes) {
                    kind = rtkit::MboxKind::kM3V2;
                }
                if (mdev.mmio_size >= rtkit::min_mmio_bytes(kind)) {
                    mbox.init(static_cast<uintptr_t>(mdev.mmio_va), mdev.mmio_size, kind);
                    return mbox.valid();
                }
            }
        }
    }

    // Fallback: DCP / DCPext platform node itself maps the ASC/M3 mailbox aperture.
    const rtkit::MboxKind fallback_kind =
        (is_m3_plus_compat(dev) && dev.mmio_size >= rtkit::kM3MinMmioBytes && dev.mmio_size < rtkit::kMinMmioBytes)
            ? rtkit::MboxKind::kM3V2
            : rtkit::MboxKind::kAscV4;
    if (dev.mmio_va && dev.mmio_size >= rtkit::min_mmio_bytes(fallback_kind)) {
        mbox.init(static_cast<uintptr_t>(dev.mmio_va), dev.mmio_size, fallback_kind);
        return mbox.valid();
    }
    return false;
}

void dcp_sync_edid(AppleDcpDev& d) {
    d.base.edid_data = d.session.edid_data();
    d.base.edid_len = d.session.edid_len();
    if (!d.session.has_edid()) return;

    fb::modes::EdidInfo ei{};
    if (!fb::modes::edid_parse(d.session.edid_data(), d.session.edid_len(), ei) || !ei.valid) return;
    for (const fb::modes::ModeTiming& t : ei.modes) {
        DisplayMode m{};
        m.width = t.hdisplay;
        m.height = t.vdisplay;
        m.refresh_hz = fb::modes::mode_refresh(t);
        m.clock_khz = t.clock;
        m.color_bits = 8u;
        m.preferred = t.preferred;
        d.session.add_mode(m);
    }
}

void dcpext_negotiate_dpav(AppleDcpDev& d) {
    if (!d.is_external || !d.session.active() || !d.mbox.valid()) return;

    // Open dcp-dp-av EPIC channel and request hotplug state, link parameters, EDID block 0, and mode list.
    const bool sent_open = d.session.open_dpav_service();
    const bool sent_hpd  = d.session.request_hotplug_status();
    const bool sent_link = d.session.request_link_status();
    const bool sent_edid = d.session.request_edid_block(0u);
    const bool sent_mode = d.session.request_modes();
    if (sent_open || sent_hpd || sent_link || sent_edid || sent_mode) {
        (void)d.mbox.send(d.disp_ep, rtkit::make_msg(afk::kMsgSend, 0u));
        if (d.session.has_endpoint(rtkit::kEpDpAv)) {
            (void)d.mbox.send(rtkit::kEpDpAv, rtkit::make_msg(afk::kMsgSend, 0u));
        }
    }

    uint8_t ep = 0u;
    uint64_t msg0 = 0u;
    for (uint32_t step = 0u; step < 12u; ++step) {
        if (!d.mbox.poll_recv(d.ring, ep, msg0, 5u)) break;
        if ((ep == d.disp_ep || ep == rtkit::kEpDpAv) && rtkit::msg_type(msg0) == afk::kMsgRecv) {
            while (d.session.process_rx_packet()) {}
        }
    }
    dcp_sync_edid(d);
}

// Perform bounded RTKit + AFK/EPIC handshake with DCP firmware.
// Returns true only when disp0-service reaches kActive; otherwise leaves session in kFallbackBootFb.
bool dcp_handshake(AppleDcpDev& d) {
    if (!d.mbox.valid() || !d.tx_dma.cpu || !d.rx_dma.cpu) {
        d.session.set_state(SessionState::kFallbackBootFb);
        return false;
    }

    if (!d.session.bind_rings(d.tx_dma.cpu, d.tx_dma.bytes, d.rx_dma.cpu, d.rx_dma.bytes, true)) {
        d.session.set_state(SessionState::kFallbackBootFb);
        return false;
    }

    d.session.set_state(SessionState::kRtkitHello);

    // Wait briefly for DCP firmware HELLO or probe with an AP wake-up message.
    uint8_t ep = 0u;
    uint64_t msg0 = 0u;
    bool got_hello = false;
    if (!d.mbox.poll_recv(d.ring, ep, msg0, 15u)) {
        // Nudge RTKit management endpoint in case DCP is already booted and idle.
        (void)d.mbox.send(rtkit::kEpMgmt, rtkit::make_pwr_state(rtkit::kMgmtIopPwrState, rtkit::kPwrOn));
        if (!d.mbox.poll_recv(d.ring, ep, msg0, 20u)) {
            d.session.set_state(SessionState::kFallbackBootFb);
            return false;
        }
    }

    // Step 1: RTKit management handshake (HELLO -> HELLO_ACK -> EPMAP -> START_EP).
    bool epmap_done = false;
    for (uint32_t step = 0u; step < 32u && !epmap_done; ++step) {
        if (step > 0u && !d.mbox.poll_recv(d.ring, ep, msg0, 10u)) break;
        if (ep != rtkit::kEpMgmt) continue;

        const uint8_t mtype = rtkit::msg_type(msg0);
        if (mtype == rtkit::kMgmtHello) {
            const uint16_t min_v = rtkit::hello_min_ver(msg0);
            const uint16_t max_v = rtkit::hello_max_ver(msg0);
            uint16_t chosen = rtkit::kMaxVersion;
            if (chosen > max_v) chosen = max_v;
            if (chosen < min_v) chosen = min_v;
            d.session.set_rtkit_version(chosen);
            (void)d.mbox.send(rtkit::kEpMgmt, rtkit::make_hello_ack(chosen, chosen));
            got_hello = true;
        } else if (mtype == rtkit::kMgmtEpMap) {
            const uint32_t base = rtkit::epmap_base(msg0);
            const uint32_t mask = rtkit::epmap_bitmap(msg0);
            const bool last = rtkit::epmap_is_last(msg0);
            d.session.record_epmap(base, mask);
            (void)d.mbox.send(rtkit::kEpMgmt, rtkit::make_epmap_ack(base, !last));
            if (last) epmap_done = true;
        } else if (mtype == rtkit::kMgmtIopPwrStateAck) {
            // Already awake without cold boot HELLO; consider RTKit active.
            got_hello = true;
            d.session.record_epmap(1u, 1u << (rtkit::kEpDisp0 - 32u));
            epmap_done = true;
        }
    }

    if (!got_hello && !epmap_done) {
        d.session.set_state(SessionState::kFallbackBootFb);
        return false;
    }

    d.session.set_state(SessionState::kRtkitReady);

    // Step 2: Start core DCP / DCPext AFK endpoints (system, dcpexpert, disp0/dispext, dptx-phy, dp-av).
    static constexpr uint8_t kDcpEps[] = {
        rtkit::kEpSystem, rtkit::kEpDcpExpert, rtkit::kEpDisp0,
        rtkit::kEpDptxPhy0, rtkit::kEpDptxPhy1, rtkit::kEpDptxPhy2, rtkit::kEpDptxPhy3, rtkit::kEpDptxPhy4,
        rtkit::kEpDpAv, rtkit::kEpDpAvAudio,
    };
    for (uint8_t dep : kDcpEps) {
        if (d.session.has_endpoint(dep) || dep == d.disp_ep) {
            (void)d.mbox.send(rtkit::kEpMgmt, rtkit::make_start_ep(dep, true));
        }
    }

    // Step 3: AFK ring setup on disp0 / dispext endpoint (0x23).
    d.session.set_state(SessionState::kAfkInit);
    (void)d.mbox.send(d.disp_ep, rtkit::make_msg(afk::kMsgInit, 0u));

    bool afk_started = false;
    for (uint32_t step = 0u; step < 32u && !afk_started; ++step) {
        if (!d.mbox.poll_recv(d.ring, ep, msg0, 10u)) break;
        if (ep != d.disp_ep) continue;

        const uint8_t mtype = rtkit::msg_type(msg0);
        if (mtype == afk::kMsgGetBuf) {
            // Reply with our dynamically allocated DMA ring buffer PA.
            (void)d.mbox.send(d.disp_ep, rtkit::make_msg(afk::kMsgGetBufAck, d.tx_dma.pa));
        } else if (mtype == afk::kMsgInitTx) {
            (void)d.mbox.send(d.disp_ep, rtkit::make_msg(afk::kMsgGetBufAck, d.tx_dma.pa));
        } else if (mtype == afk::kMsgInitRx) {
            (void)d.mbox.send(d.disp_ep, rtkit::make_msg(afk::kMsgGetBufAck, d.rx_dma.pa));
        } else if (mtype == afk::kMsgInitAck) {
            (void)d.mbox.send(d.disp_ep, rtkit::make_msg(afk::kMsgStart, 0u));
            afk_started = true;
        } else if (mtype == afk::kMsgRecv) {
            (void)d.session.process_rx_packet();
            if (d.session.state() == SessionState::kServiceOpen) afk_started = true;
        }
    }

    if (!afk_started) {
        d.session.set_state(SessionState::kFallbackBootFb);
        return false;
    }

    // Step 4: Open EPIC disp0-service / dispext-service and await acknowledgement.
    if (d.session.open_disp_service()) {
        (void)d.mbox.send(d.disp_ep, rtkit::make_msg(afk::kMsgSend, 0u));
        for (uint32_t step = 0u; step < 8u; ++step) {
            if (!d.mbox.poll_recv(d.ring, ep, msg0, 5u)) break;
            if (ep == d.disp_ep && rtkit::msg_type(msg0) == afk::kMsgRecv) {
                uint16_t rseq = 0u;
                uint32_t rstat = 1u;
                if (d.session.process_rx_packet(&rseq, &rstat) && rstat == 0u) {
                    d.session.set_state(SessionState::kActive);
                    if (d.is_external) dcpext_negotiate_dpav(d);
                    return true;
                }
            }
        }
    }

    // Handshake incomplete: fall back cleanly to bootloader simple-framebuffer scanout.
    d.session.set_state(SessionState::kFallbackBootFb);
    return false;
}

bool dcp_submit_swap(AppleDcpDev& d, uint64_t scanout_pa, uint32_t stride,
                     uint32_t width, uint32_t height, abi::Fmt2d fmt, bool vsync) {
    if (!d.session.active() || !d.mbox.valid()) return false;

    uint32_t swap_id = 0u;
    if (!d.session.swap_start(swap_id)) return false;

    LayerConfig layer{};
    layer.addr = scanout_pa;
    layer.stride = stride;
    layer.width = width;
    layer.height = height;
    layer.fmt = format_from_abi(fmt);
    layer.src = {0, 0, width, height};
    layer.dst = {0, 0, width, height};
    layer.layer_id = 0u;
    layer.opaque = true;

    if (!d.session.swap_set_layer(swap_id, layer)) return false;
    if (!d.session.swap_end(swap_id, vsync)) return false;

    // Ring AFK TX doorbell on disp0 / dispext endpoint.
    (void)d.mbox.send(d.disp_ep, rtkit::make_msg(afk::kMsgSend, swap_id));

    if (vsync) {
        uint8_t ep = 0u;
        uint64_t msg0 = 0u;
        if (d.mbox.poll_recv(d.ring, ep, msg0, 20u) &&
            ep == d.disp_ep && rtkit::msg_type(msg0) == afk::kMsgRecv) {
            (void)d.session.process_rx_packet();
        }
    }
    return true;
}

void dcp_poll_display(FbDev* self, uint64_t /*now_us*/) {
    if (!self) return;
    AppleDcpDev& d = dev_of(self);
    if (!d.is_external || !d.session.active() || !d.mbox.valid()) return;

    uint8_t ep = 0u;
    uint64_t msg0 = 0u;
    bool updated = false;
    for (uint32_t i = 0u; i < 8u && d.mbox.recv(ep, msg0); ++i) {
        if ((ep == d.disp_ep || ep == rtkit::kEpDpAv) && rtkit::msg_type(msg0) == afk::kMsgRecv) {
            while (d.session.process_rx_packet()) updated = true;
        }
    }
    if (updated) dcp_sync_edid(d);
}

bool dcp_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    if (!self) return false;
    AppleDcpDev& d = dev_of(self);
    if (static_cast<uint64_t>(vram_off) + self->fb_bytes > self->vram_bytes) return false;

    if (d.session.active() && d.fb_pa) {
        if (!dcp_submit_swap(d, d.fb_pa + vram_off, self->pitch, self->width, self->height, self->fmt, vsync)) {
            return false;
        }
        d.current_off = vram_off;
        return true;
    }

    // Boot-fb fallback: fixed scanout at offset 0 (nonzero offsets cause gpu-srv to copy to offset 0).
    return vram_off == 0u;
}

void dcp_get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    if (!self) return;
    AppleDcpDev& d = dev_of(self);
    for (uint32_t i = 0u; i < d.session.mode_count(); ++i) {
        const DisplayMode& m = d.session.mode(i);
        abi::DrmModeInfo info{};
        info.width = static_cast<uint16_t>(m.width);
        info.height = static_cast<uint16_t>(m.height);
        info.refresh_hz = static_cast<uint16_t>(m.refresh_hz ? m.refresh_hz : 60u);
        info.clock_khz = m.clock_khz;
        if (m.preferred) info.flags |= abi::kDrmModeFlagPreferred;
        if (m.width == self->width && m.height == self->height) info.flags |= abi::kDrmModeFlagCurrent;
        (void)out.push(info);
    }
    if (out.empty() && self->width && self->height) {
        abi::DrmModeInfo cur{};
        cur.width = static_cast<uint16_t>(self->width);
        cur.height = static_cast<uint16_t>(self->height);
        cur.refresh_hz = 60u;
        cur.flags = abi::kDrmModeFlagPreferred | abi::kDrmModeFlagCurrent;
        (void)out.push(cur);
    }
}

void dcp_status(FbDev* self, gpu::Vec<char>& out) {
    if (!self) return;
    const AppleDcpDev& d = dev_of(self);
    const ExternalConnector& conn = d.session.connector();
    append_str(out, " dcp_state=");
    append_str(out, state_name(d.session.state()));
    append_str(out, " dcp_type=");
    append_str(out, d.is_external ? "external" : "internal");
    if (d.mbox.valid()) {
        append_str(out, " mbox=");
        append_str(out, rtkit::mbox_kind_name(d.mbox.kind()));
    }
    append_str(out, " conn=");
    append_str(out, connector_name(conn.kind));
    append_str(out, " hpd=");
    append_str(out, hotplug_name(conn.hotplug));
    if (d.is_external) {
        if (conn.lane_count) {
            append_str(out, " dp_lanes=");
            append_u64(out, conn.lane_count);
        }
        if (conn.link_rate_khz) {
            append_str(out, " dp_rate_khz=");
            append_u64(out, conn.link_rate_khz);
        }
        append_str(out, " edid=");
        append_u64(out, d.session.edid_len());
        append_str(out, " hpd_events=");
        append_u64(out, conn.hotplug_events);
    }
    if (d.session.rtkit_version()) {
        append_str(out, " rtkit=v");
        append_u64(out, d.session.rtkit_version());
    }
    if (d.session.endpoint_bitmap()) {
        append_str(out, " eps=0x");
        append_hex64(out, d.session.endpoint_bitmap());
    }
    append_str(out, " swaps=");
    append_u64(out, d.session.swap_count());
    append_str(out, " brightness=");
    append_u64(out, d.session.brightness());
    append_str(out, " blank=");
    append_u64(out, d.session.blanked() ? 1u : 0u);
    append_str(out, " power=");
    append_u64(out, d.session.powered() ? 1u : 0u);
}

bool dcp_set(FbDev* self, const char* key, size_t len, uint32_t value) {
    if (!self || !key) return false;
    AppleDcpDev& d = dev_of(self);
    bool ok = false;
    if (key_eq(key, len, "brightness")) {
        ok = d.session.set_brightness(value);
    } else if (key_eq(key, len, "blank")) {
        ok = d.session.set_blank(value != 0u);
    } else if (key_eq(key, len, "power")) {
        ok = d.session.set_power(value != 0u);
    } else if (d.is_external && key_eq(key, len, "hpd_poll")) {
        if (d.session.active() && d.mbox.valid()) dcpext_negotiate_dpav(d);
        return true;
    } else {
        return false;
    }
    if (ok && d.session.active() && d.mbox.valid()) {
        (void)d.mbox.send(d.disp_ep, rtkit::make_msg(afk::kMsgSend, 0u));
    }
    return ok;
}

void dcp_stop(FbDev* self) {
    if (!self) return;
    AppleDcpDev& d = dev_of(self);
    if (d.session.active() && d.mbox.valid()) {
        (void)d.mbox.send(d.disp_ep, rtkit::make_msg(afk::kMsgShutdown, 0u));
        d.session.set_state(SessionState::kDisconnected);
    }
}

} // namespace

FbDev* probe_apple_dcp(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (dev.kind != abi::kPlatformAppleDcp && dev.kind != abi::kPlatformAppleDcpExt) return nullptr;

    const bool is_ext = is_dcpext_dev(dev);

    // Query boot-handed simple-framebuffer scanout so display output is always guaranteed.
    abi::FbBootInfo boot{};
    auto query_boot = [&](uint32_t len) {
        return usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                                  reinterpret_cast<uintptr_t>(&boot), len, 6, 182));
    };
    int32_t rc = query_boot(sizeof(boot));
    if (rc == abi::kErrInval) rc = query_boot(offsetof(abi::FbBootInfo, scanout_dma));
    if (rc == abi::kErrInval) rc = query_boot(offsetof(abi::FbBootInfo, fb_dma));
    if (rc != 0 || !boot.present || !boot.fb_va || !boot.width || !boot.height) {
        usr::KlogLine(ring).s(is_ext ? "[apple-dcpext] no boot framebuffer available"
                                     : "[apple-dcp] no boot framebuffer available");
        return nullptr;
    }

    g_dcp = AppleDcpDev{};
    g_dcp.ring = &ring;
    g_dcp.fb_pa = boot.fb_dma;
    g_dcp.is_external = is_ext;
    g_dcp.disp_ep = is_ext ? rtkit::kEpDispExt : rtkit::kEpDisp0;
    g_dcp.session.reset(is_ext);

    // Record boot mode as the initial preferred mode.
    DisplayMode boot_mode{};
    boot_mode.width = boot.width;
    boot_mode.height = boot.height;
    boot_mode.refresh_hz = 60u;
    boot_mode.color_bits = 8u;
    boot_mode.preferred = true;
    g_dcp.session.add_mode(boot_mode);

    // Resolve companion ASC v4 / M3 v2 mailbox and allocate AFK TX/RX DMA ring buffers dynamically.
    const bool have_mbox = resolve_dcp_mailbox(ring, dev, g_dcp.mbox);
    bool dcp_active = false;
    if (have_mbox &&
        dma_alloc_zero(ring, kAfkRingBytes, g_dcp.tx_dma) &&
        dma_alloc_zero(ring, kAfkRingBytes, g_dcp.rx_dma)) {
        dcp_active = dcp_handshake(g_dcp);
    } else {
        g_dcp.session.set_state(SessionState::kFallbackBootFb);
    }

    // If DCPext fell back to the active bootloader framebuffer, mark the external connector connected.
    if (is_ext && !dcp_active && g_dcp.session.hotplug_state() == HotplugState::kUnknown) {
        g_dcp.session.update_hotplug(true, ConnectorKind::kDisplayPort);
    }

    const uint32_t pitch = boot.pitch ? boot.pitch : (boot.width * (boot.bpp ? (boot.bpp / 8u) : 4u));
    const size_t fb_bytes = static_cast<size_t>((static_cast<uint64_t>(pitch) * boot.height + 4095u) & ~4095ULL);
    const size_t vram_bytes = boot.mapped_bytes >= fb_bytes ? boot.mapped_bytes : fb_bytes;

    FbDev& fb = g_dcp.base;
    fb = FbDev{};
    fb.name = is_ext ? "apple-dcpext" : "apple-dcp";
    fb.hw_present = true;
    fb.hw_info = is_ext
        ? (dcp_active ? "Apple DCPext (DP-AV/EPIC)" : "Apple DCPext (boot-fb fallback)")
        : (dcp_active ? "Apple DCP (AFK/EPIC)" : "Apple DCP (boot-fb fallback)");
    fb.width = boot.width;
    fb.height = boot.height;
    fb.pitch = pitch;
    if (!fb.set_depth(boot.bpp ? boot.bpp : 32u)) (void)fb.set_depth(32u);
    fb.depths = kDepth32;
    fb.pixels = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(boot.fb_va));
    fb.fb_bytes = fb_bytes;
    fb.fb_dma = boot.fb_dma;
    fb.vram_bus = boot.fb_dma;
    fb.vram_bytes = vram_bytes;
    fb.scanout_align = 16384u; // Apple Silicon 16 KiB page alignment
    fb.edid_data = g_dcp.session.edid_data();
    fb.edid_len = g_dcp.session.edid_len();
    fb.hw_set_scanout = dcp_set_scanout;
    fb.hw_get_modes = dcp_get_modes;
    if (is_ext && dcp_active) fb.hw_poll_display = dcp_poll_display;
    fb.hw_status = dcp_status;
    fb.hw_set = dcp_set;
    fb.hw_stop = dcp_stop;
    g_dcp.initialized = true;

    usr::KlogLine(ring).s(is_ext ? "[apple-dcpext] " : "[apple-dcp] ")
        .u(fb.width).s("x").u(fb.height).s("x").u(fb.bpp)
        .s(" state=").s(state_name(g_dcp.session.state()))
        .s(" mbox=").s(g_dcp.mbox.valid() ? rtkit::mbox_kind_name(g_dcp.mbox.kind()) : "none")
        .s(" hpd=").s(hotplug_name(g_dcp.session.hotplug_state()))
        .s(" pa=0x").x(static_cast<uint32_t>(boot.fb_dma >> 32)).x(static_cast<uint32_t>(boot.fb_dma));
    return &fb;
}

} // namespace fb
