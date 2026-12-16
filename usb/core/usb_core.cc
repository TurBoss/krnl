// USB bus enumeration, descriptor parsing, and hub port management
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/usb.h"

namespace usb {
namespace {

struct DmaBlock {
    uintptr_t va;
    uint64_t  pa;
    uint32_t  len;
    bool      used;
    DmaBlock* next;
};
DmaBlock* g_dma = nullptr;

#if defined(__x86_64__) || defined(__aarch64__) || defined(__riscv) || defined(__powerpc64__)
constexpr uintptr_t kDmaWindow = static_cast<uintptr_t>(0x0000001008000000ULL);
#elif defined(__mips64)
constexpr uintptr_t kDmaWindow = static_cast<uintptr_t>(0x00000010002A0000ULL);
#elif defined(__i386__)
constexpr uintptr_t kDmaWindow = 0x18000000u;
#else
constexpr uintptr_t kDmaWindow = 0x102A0000u; // 4 MiB user window
#endif
constexpr uintptr_t kDmaStep = 0x2000u; // multiple of every page size

void parse_config_descriptors(UsbBus* bus, const UsbDevice& dev, const uint8_t* cfg, uint16_t total_len) {
    uint16_t off = 0;
    uint8_t cur_iface = 0, cur_alt = 0, cur_cls = 0, cur_sub = 0, cur_proto = 0;
    uint8_t aud_ch = 2u, aud_bits = 16u;
    uint32_t aud_rate = 48000u;
    while (off + 2u <= total_len) {
        const uint8_t bLen  = cfg[off];
        const uint8_t bType = cfg[off + 1u];
        if (bLen < 2u || off + bLen > total_len) break;

        if (bType == kDescInterface && bLen >= 9u) {
            cur_iface = cfg[off + 2u];
            cur_alt   = cfg[off + 3u];
            cur_cls   = cfg[off + 5u];
            cur_sub   = cfg[off + 6u];
            cur_proto = cfg[off + 7u];
            aud_ch = 2u; aud_bits = 16u; aud_rate = 48000u;
        } else if (bType == kDescCsInterface && cur_cls == kClassAudio && cur_sub == kSubClassAudioStream && bLen >= 11u) {
            // UAC1 Format Type I descriptor (subtype 2, format type 1)
            if (cfg[off + 2u] == 0x02u && cfg[off + 3u] == 0x01u) {
                aud_ch   = cfg[off + 4u] ? cfg[off + 4u] : 2u;
                aud_bits = cfg[off + 6u] ? cfg[off + 6u] : 16u;
                const uint32_t r = static_cast<uint32_t>(cfg[off + 8u]) |
                                   (static_cast<uint32_t>(cfg[off + 9u]) << 8) |
                                   (static_cast<uint32_t>(cfg[off + 10u]) << 16);
                if (r >= 8000u && r <= 96000u) aud_rate = r;
            }
        } else if (bType == kDescEndpoint && bLen >= 7u) {
            const uint8_t ep_addr = cfg[off + 2u];
            const uint8_t ep_attr = cfg[off + 3u];
            const uint16_t max_p  = abi::rd_le16(cfg + off + 4u) & 0x07FFu;
            const uint8_t interval = cfg[off + 6u];
            const bool is_in   = (ep_addr & 0x80u) != 0u;
            const uint8_t xtype = ep_attr & 0x03u;
            if (is_in && xtype == 0x03u && cur_cls == kClassHid && cur_sub == kSubClassBoot) {
                UsbHidEndpoint ep{};
                ep.present   = true;
                ep.dev_addr  = dev.addr;
                ep.speed     = dev.speed;
                ep.iface_num = cur_iface;
                ep.ep_num    = ep_addr & 0x0Fu;
                ep.max_pkt   = (max_p > 0u && max_p <= 64u) ? max_p : 8u;
                ep.interval  = interval ? interval : 10u;
                ep.toggle    = 0u;
                ep.protocol  = cur_proto;
                if (cur_proto == kProtoKeyboard && !bus->kbd.present) {
                    bus->kbd = ep;
                } else if (cur_proto == kProtoMouse && !bus->mouse.present) {
                    bus->mouse = ep;
                }
            } else if (!is_in && xtype == 0x01u && cur_cls == kClassAudio &&
                       cur_sub == kSubClassAudioStream && cur_alt != 0u && !bus->audio.present) {
                UsbAudioEndpoint aep{};
                aep.present     = true;
                aep.dev_addr    = dev.addr;
                aep.speed       = dev.speed;
                aep.iface_num   = cur_iface;
                aep.alt_setting = cur_alt;
                aep.ep_num      = ep_addr & 0x0Fu;
                aep.max_pkt     = (max_p > 0u && max_p <= 512u) ? max_p : 192u;
                aep.sample_rate = aud_rate;
                aep.channels    = aud_ch;
                aep.bits        = aud_bits;
                bus->audio      = aep;
            } else if (xtype == 0x02u && cur_cls == 0x08u && cur_sub == 0x06u && cur_proto == 0x50u) {
                // USB Mass Storage Class (0x08), SCSI Transparent (0x06), Bulk-Only Transport (0x50)
                if (!bus->msc.present || bus->msc.dev_addr == dev.addr) {
                    bus->msc.dev_addr = dev.addr;
                    bus->msc.speed = dev.speed;
                    bus->msc.iface_num = cur_iface;
                    const uint16_t mps = (max_p > 0u && max_p <= 1024u) ? max_p : 512u;
                    if (is_in && bus->msc.ep_in == 0u) {
                        bus->msc.ep_in = ep_addr & 0x0Fu;
                        bus->msc.max_pkt_in = mps;
                    } else if (!is_in && bus->msc.ep_out == 0u) {
                        bus->msc.ep_out = ep_addr & 0x0Fu;
                        bus->msc.max_pkt_out = mps;
                    }
                    if (bus->msc.ep_in != 0u && bus->msc.ep_out != 0u) bus->msc.present = true;
                }
            }
        }
        off = static_cast<uint16_t>(off + bLen);
    }
}

void init_hid_boot_ep(UsbHcd* hcd, const UsbDevice& dev, const UsbHidEndpoint& ep) {
    // SET_PROTOCOL(0 = Boot Protocol)
    const SetupPacket set_proto = make_setup(0x21u, kReqHidSetProtocol, 0u, ep.iface_num, 0u);
    (void)hcd->control_xfer(hcd, dev.addr, dev.speed, dev.ep0_max_pkt, set_proto, nullptr, 0u);
    // SET_IDLE(0 = indefinite, report only on change)
    const SetupPacket set_idle = make_setup(0x21u, kReqHidSetIdle, 0u, ep.iface_num, 0u);
    (void)hcd->control_xfer(hcd, dev.addr, dev.speed, dev.ep0_max_pkt, set_idle, nullptr, 0u);
}

bool is_net_interface(UsbNetKind kind, const uint8_t* d) {
    const uint8_t cls = d[5], sub = d[6], proto = d[7];
    if (kind == UsbNetKind::kNcm) return cls == kClassComm && sub == kSubClassNcm;
    if (kind == UsbNetKind::kEcm) return cls == kClassComm && sub == kSubClassEcm;
    // RNDIS has no class code of its own: vendor specific ACM, "RF" wireless controller, ActiveSync and Ethernet.
    return (cls == kClassComm && sub == kSubClassAcm && proto == 0xFFu) || (cls == kClassWireless && sub == 1u && proto == 3u) ||
           (cls == kClassMisc && ((sub == 1u && proto == 1u) || (sub == 4u && proto == 1u)));
}

// Finds the communications interface of a network function and the data setting with both bulk pipes.
bool parse_net_kind(UsbNetKind kind, const UsbDevice& dev, const uint8_t* cfg, uint16_t len, UsbNetFunction* out) {
    UsbNetFunction f{};
    bool in_comm = false, have_comm = false, have_union = false, have_eth = false;
    auto complete = [&] { return have_comm && (kind == UsbNetKind::kRndis || (have_union && have_eth)); };
    auto walk = [&](auto&& visit) {
        for (uint32_t off = 0; off + 2u <= len && cfg[off] >= 2u && off + cfg[off] <= len; off += cfg[off]) {
            if (!visit(cfg + off, cfg[off])) return;
        }
    };
    walk([&](const uint8_t* d, uint8_t n) {
        if (d[1] == kDescInterface && n >= 9u) {
            if (complete()) return false;
            in_comm = is_net_interface(kind, d);
            if (in_comm) {
                f = UsbNetFunction{};
                f.ctrl_iface = d[2];
                f.data_iface = static_cast<uint8_t>(d[2] + 1u); // RNDIS devices may leave the union descriptor out
                have_comm = true;
                have_union = have_eth = false;
            }
        } else if (in_comm && d[1] == kDescCsInterface && n >= 5u && d[2] == kCdcUnion) {
            f.data_iface = d[4];
            have_union = true;
        } else if (in_comm && d[1] == kDescCsInterface && n >= 13u && d[2] == kCdcEthernet) {
            f.mac_string = d[3];
            f.max_segment = abi::rd_le16(d + 8);
            have_eth = true;
        } else if (in_comm && d[1] == kDescCsInterface && n >= 6u && d[2] == kCdcNcm) {
            f.ncm_caps = d[5];
        } else if (in_comm && d[1] == kDescEndpoint && n >= 7u && (d[2] & 0x80u) && (d[3] & 3u) == 3u) {
            f.ep_notify = d[2] & 0x0Fu;
            f.max_pkt_notify = abi::rd_le16(d + 4) & 0x7FFu;
            f.notify_interval = d[6];
        }
        return true;
    });
    if (!complete()) return false;

    bool in_data = false;
    uint8_t* burst = nullptr;
    walk([&](const uint8_t* d, uint8_t n) {
        if (d[1] == kDescInterface && n >= 9u) {
            if (f.ep_in && f.ep_out) return false;
            in_data = d[2] == f.data_iface && d[5] == kClassCdcData;
            if (in_data) {
                f.data_alt = d[3];
                f.ep_in = f.ep_out = 0;
            }
            burst = nullptr;
        } else if (in_data && d[1] == kDescEndpoint && n >= 7u) {
            burst = nullptr;
            if ((d[3] & 3u) != 2u) return true;
            const bool is_in = (d[2] & 0x80u) != 0u;
            (is_in ? f.ep_in : f.ep_out) = d[2] & 0x0Fu;
            (is_in ? f.max_pkt_in : f.max_pkt_out) = abi::rd_le16(d + 4) & 0x7FFu;
            burst = is_in ? &f.burst_in : &f.burst_out;
        } else if (burst && d[1] == kDescSsCompanion && n >= 6u) {
            *burst = d[2];
        }
        return true;
    });
    if (!f.ep_in || !f.ep_out || !f.max_pkt_in || !f.max_pkt_out) return false;
    f.present     = true;
    f.kind        = kind;
    f.dev_addr    = dev.addr;
    f.speed       = dev.speed;
    f.ep0_max_pkt = dev.ep0_max_pkt;
    *out = f;
    return true;
}

// Best network function of a configuration among the wanted kinds.
bool parse_net(uint8_t kinds, const UsbDevice& dev, const uint8_t* cfg, uint16_t len, UsbNetFunction* out) {
    for (uint8_t k = 0; k < static_cast<uint8_t>(UsbNetKind::kCount); ++k) {
        const auto kind = static_cast<UsbNetKind>(k);
        if ((kinds & net_kind_bit(kind)) && parse_net_kind(kind, dev, cfg, len, out)) return true;
    }
    return false;
}

struct Enumerator {
    UsbHcd*      hcd;
    abi::IoRing& ring;
    UsbBus*      bus;
    uint8_t      net_kinds;
    uint8_t      next_addr = 1;

    int32_t ctrl(const UsbDevice& d, const SetupPacket& s, void* data, uint16_t len) {
        return hcd->control_xfer(hcd, d.addr, d.speed, d.ep0_max_pkt, s, data, len);
    }
    UsbDevice* add_device(const UsbDevice& d);
    uint8_t*   read_config(const UsbDevice& d, uint8_t index, uint16_t* len);
    bool       device(uint8_t port, UsbSpeed speed, uint8_t depth);
    void       hub(const UsbDevice& d, uint8_t depth);
};

UsbDevice* Enumerator::add_device(const UsbDevice& d) {
    auto* n = static_cast<UsbDevice*>(usr::realloc(hcd->devs, (bus->dev_count + 1u) * sizeof(UsbDevice)));
    if (!n) return nullptr;
    hcd->devs = bus->devs = n;
    hcd->dev_count = static_cast<uint8_t>(bus->dev_count + 1u);
    n[bus->dev_count] = d;
    return &n[bus->dev_count++];
}

// Whole configuration descriptor `index`; the caller frees it.
uint8_t* Enumerator::read_config(const UsbDevice& d, uint8_t index, uint16_t* len) {
    uint8_t hdr[9]{};
    const uint16_t value = static_cast<uint16_t>((kDescConfig << 8) | index);
    if (ctrl(d, make_setup(0x80u, kReqGetDescriptor, value, 0u, 9u), hdr, 9u) < 9) return nullptr;
    uint16_t total = abi::rd_le16(hdr + 2);
    if (total > hcd->max_ctrl) total = hcd->max_ctrl;
    if (total < 9u) return nullptr;
    auto* cfg = static_cast<uint8_t*>(usr::malloc(total));
    if (!cfg) return nullptr;
    const int32_t n = ctrl(d, make_setup(0x80u, kReqGetDescriptor, value, 0u, total), cfg, total);
    if (n < 9) {
        usr::free(cfg);
        return nullptr;
    }
    *len = static_cast<uint16_t>(n);
    return cfg;
}

// Powers, resets and enumerates the ports of a USB 2.0 or 3.x hub.
void Enumerator::hub(const UsbDevice& d, uint8_t depth) {
    const bool ss = d.speed == UsbSpeed::kSuper;
    uint8_t desc[16]{};
    const uint16_t want = ss ? 12u : 8u;
    if (ctrl(d, make_setup(0xA0u, kReqGetDescriptor, static_cast<uint16_t>((ss ? kDescHubSuper : kDescHub) << 8), 0u, want),
             desc, want) < 6) return;
    if (ss) (void)ctrl(d, make_setup(0x20u, 0x0Cu, depth, 0u, 0u), nullptr, 0u); // SET_HUB_DEPTH
    const uint8_t ports = desc[2];
    for (uint32_t p = 1; p <= ports; ++p) {
        (void)ctrl(d, make_setup(0x23u, 0x03u, 8u, static_cast<uint16_t>(p), 0u), nullptr, 0u); // PORT_POWER
    }
    usb_sleep_ms(ring, desc[5] * 2u + 100u); // power good, then connection debounce
    for (uint32_t p = 1; p <= ports; ++p) {
        const uint16_t port = static_cast<uint16_t>(p);
        uint8_t st[4]{};
        const SetupPacket get = make_setup(0xA3u, 0x00u, 0u, port, 4u);
        if (ctrl(d, get, st, 4u) < 4 || !(st[0] & 1u)) continue;
        if (ctrl(d, make_setup(0x23u, 0x03u, 4u, port, 0u), nullptr, 0u) < 0) continue; // PORT_RESET
        bool ready = false;
        for (uint32_t t = 0; t < 50u && !ready; ++t) {
            usb_sleep_ms(ring, 10u);
            if (ctrl(d, get, st, 4u) < 4) break;
            ready = (st[0] & 0x13u) == 0x03u; // connected, enabled, reset finished
        }
        (void)ctrl(d, make_setup(0x23u, 0x01u, 20u, port, 0u), nullptr, 0u); // C_PORT_RESET
        (void)ctrl(d, make_setup(0x23u, 0x01u, 16u, port, 0u), nullptr, 0u); // C_PORT_CONNECTION
        if (!ready) continue;
        const uint16_t bits = abi::rd_le16(st);
        const UsbSpeed speed = ss ? UsbSpeed::kSuper
                             : (bits & 0x0200u) ? UsbSpeed::kLow : (bits & 0x0400u) ? UsbSpeed::kHigh : UsbSpeed::kFull;
        usb_sleep_ms(ring, 10u);
        if (hcd->hub_child_attach && !hcd->hub_child_attach(hcd, d.addr, static_cast<uint8_t>(p), ports, speed)) continue;
        (void)device(static_cast<uint8_t>(p), speed, static_cast<uint8_t>(depth + 1u));
    }
}

bool Enumerator::device(uint8_t port, UsbSpeed speed, uint8_t depth) {
    if (next_addr >= 127u) return false;
    uint8_t desc[18]{};
    UsbDevice d{};
    d.active      = true;
    d.port        = port;
    d.speed       = speed;
    d.ep0_max_pkt = speed == UsbSpeed::kSuper ? 512u : speed == UsbSpeed::kHigh ? 64u : 8u;

    // 1. The first 8 bytes of the device descriptor at address 0 hold bMaxPacketSize0.
    const uint16_t dev_value = kDescDevice << 8;
    if (ctrl(d, make_setup(0x80u, kReqGetDescriptor, dev_value, 0u, 8u), desc, 8u) < 8) return false;
    const uint8_t mps0 = desc[7];
    if (speed != UsbSpeed::kSuper && (mps0 == 8u || mps0 == 16u || mps0 == 32u || mps0 == 64u)) d.ep0_max_pkt = mps0;

    // 2. Unique address, then the full descriptor.
    const uint8_t addr = next_addr++;
    if (ctrl(d, make_setup(0x00u, kReqSetAddress, addr, 0u, 0u), nullptr, 0u) < 0) return false;
    d.addr = addr;
    usb_sleep_ms(ring, 2u);
    if (ctrl(d, make_setup(0x80u, kReqGetDescriptor, dev_value, 0u, 18u), desc, 18u) < 18) return false;
    d.dev_class = desc[4];
    d.vendor    = abi::rd_le16(desc + 8);
    d.product   = abi::rd_le16(desc + 10);

    // 3. Configuration with the best wanted network function, else the first one.
    uint16_t len = 0;
    uint8_t* cfg = nullptr;
    UsbNetFunction net{};
    const uint8_t configs = desc[17];
    for (uint8_t i = 0; net_kinds && i < configs; ++i) {
        uint16_t n = 0;
        UsbNetFunction f{};
        uint8_t* c = read_config(d, i, &n);
        if (c && parse_net(net_kinds, d, c, n, &f) && (!net.present || f.kind < net.kind)) {
            net = f;
            len = n;
            uint8_t* old = cfg;
            cfg = c;
            c = old;
        }
        usr::free(c);
    }
    if (!cfg) cfg = read_config(d, 0u, &len);
    if (!cfg) return false;
    d.config_val = cfg[5];
    const bool ok = ctrl(d, make_setup(0x00u, kReqSetConfig, d.config_val, 0u, 0u), nullptr, 0u) >= 0 && add_device(d);
    if (ok) {
        const bool had_kbd = bus->kbd.present, had_mouse = bus->mouse.present;
        parse_config_descriptors(bus, d, cfg, len);
        if (!bus->net.present) bus->net = net;
        if (!had_kbd && bus->kbd.present) init_hid_boot_ep(hcd, d, bus->kbd);
        if (!had_mouse && bus->mouse.present) init_hid_boot_ep(hcd, d, bus->mouse);
    }
    usr::free(cfg);
    if (ok && d.dev_class == kClassHub && depth < 5u) hub(d, depth);
    return ok;
}

// Waits until no root port has changed its connection state for 100 ms.
void settle_ports(UsbHcd* hcd, abi::IoRing& ring) {
    if (!hcd->port_connected) return;
    uint32_t stable = 0;
    uint64_t last = 0;
    for (uint32_t t = 0; t < 50u && stable < 5u; ++t) {
        usb_sleep_ms(ring, 20u);
        const uint64_t now = usb_connected_ports(hcd);
        stable = now == last ? stable + 1u : 0u;
        last = now;
    }
}

void write_row(char row[8], const abi::PciDevInfo& p) {
    constexpr char kHex[] = "0123456789abcdef";
    row[0] = kHex[p.bus >> 4];
    row[1] = kHex[p.bus & 15u];
    row[2] = ':';
    row[3] = kHex[p.slot >> 4];
    row[4] = kHex[p.slot & 15u];
    row[5] = '.';
    row[6] = static_cast<char>('0' + p.func);
    row[7] = '\0';
}

// True while another USB service has the controller claimed only for probing.
bool being_probed(abi::IoRing& ring, const char row[8]) {
    const int32_t fd = usr::p9_open(ring, "/dev/pci", abi::kOpenRead);
    if (fd < 0) return false;
    constexpr size_t kCap = 16384u;
    auto* buf = static_cast<char*>(usr::malloc(kCap));
    const int32_t n = buf ? usr::p9_read(ring, fd, buf, kCap - 1u) : 0;
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 202));
    bool found = false;
    for (int32_t i = 0; i < n && !found;) {
        int32_t e = i;
        while (e < n && buf[e] != '\n') ++e;
        bool match = e - i > 7;
        for (int32_t k = 0; match && k < 7; ++k) match = buf[i + k] == row[k];
        if (match) found = usr::pci_driver_is(buf + i, static_cast<size_t>(e - i), kProbing);
        i = e + 1;
    }
    usr::free(buf);
    return found;
}

UsbPipe* find_pipe(UsbHcd* hcd, uint8_t addr, uint8_t ep, bool is_in) {
    for (UsbPipe* p = hcd->pipes; p; p = p->next) {
        if (p->dev_addr == addr && p->ep_num == ep && p->is_in == is_in) return p;
    }
    return nullptr;
}

// Single-buffer pipe behind the synchronous calls, opened on first use.
UsbPipe* sync_pipe(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint8_t ep, bool is_in, bool is_intr, uint16_t max_pkt,
                   uint32_t buf_size) {
    if (UsbPipe* p = find_pipe(hcd, addr, ep, is_in)) return p;
    auto* p = static_cast<UsbPipe*>(usr::malloc(sizeof(UsbPipe)));
    if (!p) return nullptr;
    *p = UsbPipe{};
    p->on_heap  = true;
    p->dev_addr = addr;
    p->ep_num   = ep;
    p->speed    = speed;
    p->is_in    = is_in;
    p->is_intr  = is_intr;
    p->max_pkt  = max_pkt;
    for (const UsbDevice* d = hcd->devs; d && d < hcd->devs + hcd->dev_count; ++d) {
        if (d->addr == addr) p->ep0_max_pkt = d->ep0_max_pkt;
    }
    p->slots = 2;
    p->bufs = 1;
    p->buf_size = buf_size;
    if (usb_pipe_open(hcd, p)) return p;
    usr::free(p);
    return nullptr;
}

} // namespace

uintptr_t usb_dma_alloc(abi::IoRing& ring, uint32_t len, uint64_t* pa, uint64_t limit) {
    usr::init_heap(&ring);
    len = (len + static_cast<uint32_t>(kDmaStep) - 1u) & ~(static_cast<uint32_t>(kDmaStep) - 1u);
    for (DmaBlock* b = g_dma; b; b = b->next) {
        if (b->used || b->len < len || b->pa + b->len > limit) continue;
        __builtin_memset(reinterpret_cast<void*>(b->va), 0, b->len);
        b->used = true;
        *pa = b->pa;
        return b->va;
    }
    auto* b = static_cast<DmaBlock*>(usr::malloc(sizeof(DmaBlock)));
    if (!b) return 0;
    static uintptr_t next_va = kDmaWindow;
    uint64_t got = 0;
    for (;;) {
        abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, next_va, len, 0, 203);
        sqe.aux[0] = reinterpret_cast<uintptr_t>(&got);
        const int32_t rc = usr::ring_call(ring, sqe);
        if (rc == abi::kErrOk) break;
        if (rc != abi::kErrExists) {
            usr::free(b);
            return 0;
        }
        next_va += kDmaStep;
    }
    *b = DmaBlock{next_va, got, len, got + len <= limit, g_dma};
    g_dma = b;
    next_va += len;
    if (!b->used) return 0; // out of the controller's reach; kept for one without the limit
    *pa = got;
    return b->va;
}

void usb_dma_free(uintptr_t va) {
    for (DmaBlock* b = g_dma; b; b = b->next) {
        if (va >= b->va && va - b->va < b->len) b->used = false; // aligned buffers may start inside their block
    }
}

bool usb_pipe_open(UsbHcd* hcd, UsbPipe* p) {
    if (!hcd->pipe_open || !p->slots || (p->slots & (p->slots - 1u)) || !p->bufs || !p->buf_size || p->buf_size > kMaxPipeBuf ||
        (p->buf_size & (p->buf_size - 1u))) return false;
    p->tail = p->done = p->head = 0;
    p->xfer = static_cast<UsbXfer*>(usr::malloc(p->slots * sizeof(UsbXfer)));
    const uint32_t align = p->buf_size > 4096u ? p->buf_size : 0u;
    p->buf_va = usb_dma_alloc(*hcd->ring, p->bufs * p->buf_size + align, &p->buf_pa, hcd->dma_limit);
    if (p->buf_va && align) {
        const uint32_t skip = static_cast<uint32_t>(-p->buf_pa) & (align - 1u);
        p->buf_va += skip;
        p->buf_pa += skip;
    }
    if (!p->xfer || !p->buf_va || !hcd->pipe_open(hcd, p)) {
        usr::free(p->xfer);
        usb_dma_free(p->buf_va);
        p->xfer = nullptr;
        p->buf_va = 0;
        return false;
    }
    p->next = hcd->pipes;
    hcd->pipes = p;
    return true;
}

bool usb_pipe_submit(UsbHcd* hcd, UsbPipe* p, uint32_t buf, uint32_t len) {
    if (p->tail - p->head >= p->slots || (buf != kNoBuf && (buf >= p->bufs || len > p->buf_size))) return false;
    p->slot(p->tail) = UsbXfer{buf, buf == kNoBuf ? 0u : len, 0u, XferState::kPending};
    hcd->pipe_queue(hcd, p, p->tail++);
    return true;
}

bool usb_pipe_next(UsbHcd* hcd, UsbPipe* p, UsbXfer* out) {
    if (p->head == p->done) hcd->pipe_poll(hcd, p);
    if (p->head == p->done) return false;
    *out = p->slot(p->head++);
    return true;
}

bool usb_pipe_recover(UsbHcd* hcd, UsbPipe* p) {
    if (!hcd->pipe_reset(hcd, p)) return false;
    p->tail = p->done = p->head = 0;
    const uint16_t ep = static_cast<uint16_t>(p->ep_num | (p->is_in ? 0x80u : 0u));
    return hcd->control_xfer(hcd, p->dev_addr, p->speed, p->ep0_max_pkt,
                             make_setup(0x02u, kReqClearFeature, 0u, ep, 0u), nullptr, 0u) >= 0;
}

int32_t usb_bulk_xfer(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint8_t ep_num, bool is_in,
                      uint16_t max_pkt, uint8_t* /*toggle*/, void* buf, uint32_t len) {
    if (len && !buf) return -1;
    UsbPipe* p = sync_pipe(hcd, addr, speed, ep_num, is_in, false, max_pkt, 4096u);
    if (!p) return -1;
    auto* bytes = static_cast<uint8_t*>(buf);
    uint32_t done = 0;
    while (done < len) {
        const uint32_t chunk = len - done < p->buf_size ? len - done : p->buf_size;
        if (!is_in) __builtin_memcpy(p->data(0), bytes + done, chunk);
        UsbXfer x{};
        bool got = usb_pipe_submit(hcd, p, 0, chunk) && usb_pipe_next(hcd, p, &x);
        // Yield while a fast device answers, then sleep; a drive may take seconds to spin up.
        for (uint32_t t = 0; !got && t < 4096u + 500u; ++t) {
            if (t < 4096u) usb_delay(*hcd->ring, 1u); else usb_sleep_ms(*hcd->ring, 10u);
            got = usb_pipe_next(hcd, p, &x);
        }
        if (!got || x.state != XferState::kDone) {
            (void)usb_pipe_recover(hcd, p);
            return -1;
        }
        if (is_in) __builtin_memcpy(bytes + done, p->data(0), x.len);
        done += x.len;
        if (x.len < chunk) break;
    }
    return static_cast<int32_t>(done);
}

int32_t usb_intr_in(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint8_t ep_num,
                    uint16_t max_pkt, uint8_t* /*toggle*/, void* buf, uint16_t len) {
    if (!buf || !max_pkt || max_pkt > 1024u) return -1;
    UsbPipe* p = sync_pipe(hcd, addr, speed, ep_num, true, true, max_pkt, 1024u);
    if (!p) return -1;
    if (p->tail == p->head) (void)usb_pipe_submit(hcd, p, 0, max_pkt);
    UsbXfer x{};
    if (!usb_pipe_next(hcd, p, &x)) return 0;
    if (x.state != XferState::kDone) {
        (void)usb_pipe_recover(hcd, p);
        return -1;
    }
    const uint32_t n = x.len < len ? x.len : len;
    __builtin_memcpy(buf, p->data(0), n);
    (void)usb_pipe_submit(hcd, p, 0, max_pkt);
    return static_cast<int32_t>(n);
}

bool claim_controller(abi::IoRing& ring, const abi::PciDevInfo& pinfo, uint32_t pid, char row[8]) {
    usr::init_heap(&ring);
    write_row(row, pinfo);
    if (!pid) return true;
    for (uint32_t t = 0; t < 500u; ++t) {
        if (usr::pci_bind(ring, row, kProbing, pid) >= 0) return true;
        if (!being_probed(ring, row)) break;
        usb_sleep_ms(ring, 20u);
    }
    // The last holder may have let go between the two checks.
    return usr::pci_bind(ring, row, kProbing, pid) >= 0;
}

UsbHcd* open_controller(abi::IoRing& ring, const abi::PciDevInfo& pinfo, uint32_t pid) {
    char row[8];
    if (!claim_controller(ring, pinfo, pid, row)) return nullptr;
    UsbHcd* hcd = pinfo.prog_if == kProgIfXhci ? probe_xhci_pci(ring, pinfo)
                : pinfo.prog_if == kProgIfEhci ? probe_ehci_pci(ring, pinfo)
                : pinfo.prog_if == kProgIfOhci ? probe_ohci_pci(ring, pinfo)
                : pinfo.prog_if == kProgIfUhci ? probe_uhci_pci(ring, pinfo) : nullptr;
    if (!hcd) {
        if (pid) (void)usr::pci_unbind(ring, row);
        return nullptr;
    }
    for (size_t i = 0; i < sizeof(row); ++i) hcd->row[i] = row[i];
    hcd->claim_pid = pid;
    return hcd;
}

void keep_controller(UsbHcd* hcd, const char* owner) {
    if (hcd->claim_pid) (void)usr::pci_bind(*hcd->ring, hcd->row, owner, hcd->claim_pid);
}

void close_controller(UsbHcd* hcd) {
    if (!hcd) return;
    abi::IoRing& ring = *hcd->ring;
    UsbPipe* pipes = hcd->pipes;
    UsbDevice* devs = hcd->devs;
    const uint32_t pid = hcd->claim_pid;
    char row[8];
    for (size_t i = 0; i < sizeof(row); ++i) row[i] = hcd->row[i];
    hcd->stop(hcd);
    for (UsbPipe* p = pipes; p;) {
        UsbPipe* next = p->next;
        usb_dma_free(p->buf_va);
        usb_dma_free(p->hc_va);
        usr::free(p->xfer);
        if (p->on_heap) usr::free(p); else *p = UsbPipe{};
        p = next;
    }
    usr::free(devs);
    if (pid) (void)usr::pci_unbind(ring, row);
}

bool enumerate_bus(UsbHcd* hcd, abi::IoRing& ring, UsbBus* out_bus, uint8_t net_kinds) {
    if (!hcd || !out_bus || !hcd->port_reset || !hcd->control_xfer) return false;
    *out_bus = UsbBus{};
    out_bus->hcd = hcd;

    settle_ports(hcd, ring);
    Enumerator e{hcd, ring, out_bus, net_kinds};
    for (uint32_t p = 0; p < hcd->num_ports; ++p) {
        for (uint32_t tries = 0; tries < 3u; ++tries) {
            UsbSpeed speed = UsbSpeed::kFull;
            if (!hcd->port_reset(hcd, static_cast<uint8_t>(p), &speed)) {
                if (hcd->port_connected && hcd->port_connected(hcd, static_cast<uint8_t>(p))) continue;
                break;
            }
            usb_sleep_ms(ring, 10u); // reset recovery
            if (e.device(static_cast<uint8_t>(p), speed, 0u)) break;
        }
    }
    return out_bus->dev_count > 0u;
}

} // namespace usb
