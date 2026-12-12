// USB bus enumeration, descriptor parsing, and hub port management
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/usb.h"

namespace usb {
namespace {

inline SetupPacket make_setup(uint8_t bm, uint8_t req, uint16_t val, uint16_t idx, uint16_t len) {
    SetupPacket s{};
    s.bmRequestType = bm;
    s.bRequest      = req;
    s.wValue        = abi::cpu_to_le16(val);
    s.wIndex        = abi::cpu_to_le16(idx);
    s.wLength       = abi::cpu_to_le16(len);
    return s;
}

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

void enumerate_device(UsbHcd* hcd, abi::IoRing& ring, UsbBus* out_bus,
                      uint8_t port, UsbSpeed speed, uint8_t* next_addr, uint8_t depth) {
    if (out_bus->dev_count >= kMaxUsbDevices || *next_addr >= 127u) return;

    uint8_t cfg_buf[512]{};
    uint8_t dev_desc[18]{};
    const uint16_t init_mps = (speed == UsbSpeed::kHigh) ? 64u : 8u;

    // 1. Read first 8 bytes of Device Descriptor at address 0 to discover bMaxPacketSize0.
    const SetupPacket get_dev8 = make_setup(0x80u, kReqGetDescriptor, (kDescDevice << 8) | 0u, 0u, 8u);
    if (hcd->control_xfer(hcd, 0u, speed, init_mps, get_dev8, dev_desc, 8u) < 8) return;
    uint16_t mps0 = dev_desc[7];
    if (mps0 != 8u && mps0 != 16u && mps0 != 32u && mps0 != 64u) mps0 = init_mps;

    // 2. Assign unique USB address via SET_ADDRESS.
    const uint8_t addr = (*next_addr)++;
    const SetupPacket set_addr = make_setup(0x00u, kReqSetAddress, addr, 0u, 0u);
    if (hcd->control_xfer(hcd, 0u, speed, mps0, set_addr, nullptr, 0u) < 0) return;
    usb_delay(ring, 2u);

    // 3. Read full 18-byte Device Descriptor at new address.
    const SetupPacket get_dev18 = make_setup(0x80u, kReqGetDescriptor, (kDescDevice << 8) | 0u, 0u, 18u);
    if (hcd->control_xfer(hcd, addr, speed, mps0, get_dev18, dev_desc, 18u) < 18) return;

    UsbDevice& d = out_bus->devs[out_bus->dev_count++];
    d.active      = true;
    d.port        = port;
    d.addr        = addr;
    d.speed       = speed;
    d.ep0_max_pkt = mps0;
    d.dev_class   = dev_desc[4];
    d.vendor      = abi::rd_le16(dev_desc + 8);
    d.product     = abi::rd_le16(dev_desc + 10);

    // 4. Read 9-byte Configuration Descriptor header, then full configuration descriptor.
    const SetupPacket get_cfg9 = make_setup(0x80u, kReqGetDescriptor, (kDescConfig << 8) | 0u, 0u, 9u);
    if (hcd->control_xfer(hcd, addr, speed, mps0, get_cfg9, cfg_buf, 9u) < 9) return;
    uint16_t total_len = abi::rd_le16(cfg_buf + 2);
    if (total_len > sizeof(cfg_buf)) total_len = sizeof(cfg_buf);
    const uint8_t cfg_val = cfg_buf[5] ? cfg_buf[5] : 1u;
    d.config_val = cfg_val;

    const SetupPacket get_cfg_full = make_setup(0x80u, kReqGetDescriptor, (kDescConfig << 8) | 0u, 0u, total_len);
    if (hcd->control_xfer(hcd, addr, speed, mps0, get_cfg_full, cfg_buf, total_len) < 9) return;

    // 5. Select configuration via SET_CONFIGURATION.
    const SetupPacket set_cfg = make_setup(0x00u, kReqSetConfig, cfg_val, 0u, 0u);
    if (hcd->control_xfer(hcd, addr, speed, mps0, set_cfg, nullptr, 0u) < 0) return;

    const bool had_kbd = out_bus->kbd.present, had_mouse = out_bus->mouse.present;
    parse_config_descriptors(out_bus, d, cfg_buf, total_len);
    if (!had_kbd && out_bus->kbd.present) init_hid_boot_ep(hcd, d, out_bus->kbd);
    if (!had_mouse && out_bus->mouse.present) init_hid_boot_ep(hcd, d, out_bus->mouse);

    // 6. USB Hub (class 0x09): power & enumerate downstream ports (depth-limited to 2).
    if (d.dev_class == 0x09u && depth < 2u) {
        uint8_t hub_desc[8]{};
        const SetupPacket get_hub = make_setup(0xA0u, kReqGetDescriptor, 0x2900u, 0u, 8u);
        if (hcd->control_xfer(hcd, addr, speed, mps0, get_hub, hub_desc, 8u) >= 3) {
            const uint8_t n_ports = (hub_desc[2] <= 8u) ? hub_desc[2] : 8u;
            for (uint8_t hp = 1u; hp <= n_ports; ++hp) {
                const SetupPacket pwr = make_setup(0x23u, 0x03u, 8u, hp, 0u); // SET_FEATURE(PORT_POWER)
                (void)hcd->control_xfer(hcd, addr, speed, mps0, pwr, nullptr, 0u);
            }
            usb_delay(ring, 4u);
            for (uint8_t hp = 1u; hp <= n_ports && out_bus->dev_count < kMaxUsbDevices; ++hp) {
                uint8_t pst[4]{};
                const SetupPacket get_st = make_setup(0xA3u, 0x00u, 0u, hp, 4u); // GET_PORT_STATUS
                if (hcd->control_xfer(hcd, addr, speed, mps0, get_st, pst, 4u) < 4) continue;
                if ((abi::rd_le16(pst) & 1u) == 0u) continue; // Not connected

                const SetupPacket rst = make_setup(0x23u, 0x03u, 4u, hp, 0u); // SET_FEATURE(PORT_RESET)
                if (hcd->control_xfer(hcd, addr, speed, mps0, rst, nullptr, 0u) < 0) continue;
                usb_delay(ring, 4u);

                const SetupPacket clr_rst = make_setup(0x23u, 0x01u, 20u, hp, 0u); // CLEAR_FEATURE(C_PORT_RESET)
                (void)hcd->control_xfer(hcd, addr, speed, mps0, clr_rst, nullptr, 0u);
                if (hcd->control_xfer(hcd, addr, speed, mps0, get_st, pst, 4u) < 4) continue;
                const uint16_t st16 = abi::rd_le16(pst);
                if ((st16 & 3u) != 3u) continue; // Connected + Enabled
                const UsbSpeed child_spd = ((st16 & 0x0200u) != 0u) ? UsbSpeed::kLow
                                         : (((st16 & 0x0400u) != 0u) ? UsbSpeed::kHigh : UsbSpeed::kFull);
                if (hcd->hub_child_attach && !hcd->hub_child_attach(hcd, addr, hp, n_ports, child_spd)) {
                    continue;
                }
                enumerate_device(hcd, ring, out_bus, hp, child_spd, next_addr, static_cast<uint8_t>(depth + 1u));
            }
        }
    }
}

} // namespace

bool enumerate_bus(UsbHcd* hcd, abi::IoRing& ring, UsbBus* out_bus) {
    if (!hcd || !out_bus || !hcd->port_reset || !hcd->control_xfer) return false;
    *out_bus = UsbBus{};
    out_bus->hcd = hcd;

    uint8_t next_addr = 1u;
    for (uint8_t p = 0; p < hcd->num_ports && out_bus->dev_count < kMaxUsbDevices; ++p) {
        UsbSpeed speed = UsbSpeed::kFull;
        if (!hcd->port_reset(hcd, p, &speed)) continue;
        usb_delay(ring, 4u);
        enumerate_device(hcd, ring, out_bus, p, speed, &next_addr, 0u);
    }

    return out_bus->dev_count > 0u;
}

} // namespace usb
