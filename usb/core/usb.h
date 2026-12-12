// Unified USB core, HCD interface, descriptor, and hub definitions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"
#include "abi/pci.h"
#include "abi/ring.h"
#include "common/ring_client.h"

namespace usb {

// USB PCI Programming Interfaces (cls = 0x0C, sub = 0x03)
constexpr uint8_t kProgIfUhci = 0x00u;
constexpr uint8_t kProgIfOhci = 0x10u;
constexpr uint8_t kProgIfEhci = 0x20u;
constexpr uint8_t kProgIfXhci = 0x30u;

enum class UsbSpeed : uint8_t {
    kLow  = 0, // 1.5 Mbps (USB 1.0/1.1)
    kFull = 1, // 12 Mbps  (USB 1.1)
    kHigh = 2, // 480 Mbps (USB 2.0)
};

// Standard USB 2.0 8-byte SETUP packet (wire little-endian)
struct [[gnu::packed]] SetupPacket {
    uint8_t  bmRequestType;
    uint8_t  bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
};
static_assert(sizeof(SetupPacket) == 8);

// Standard USB requests & descriptor types
constexpr uint8_t kReqGetDescriptor   = 0x06u;
constexpr uint8_t kReqSetAddress      = 0x05u;
constexpr uint8_t kReqSetConfig       = 0x09u;
constexpr uint8_t kReqSetInterface    = 0x0Bu;
constexpr uint8_t kReqHidSetIdle      = 0x0Au;
constexpr uint8_t kReqHidSetProtocol  = 0x0Bu;

constexpr uint8_t kDescDevice         = 0x01u;
constexpr uint8_t kDescConfig         = 0x02u;
constexpr uint8_t kDescInterface      = 0x04u;
constexpr uint8_t kDescEndpoint       = 0x05u;
constexpr uint8_t kDescCsInterface    = 0x24u;

constexpr uint8_t kClassAudio         = 0x01u;
constexpr uint8_t kSubClassAudioStream = 0x02u;
constexpr uint8_t kClassHid           = 0x03u;
constexpr uint8_t kSubClassBoot       = 0x01u;
constexpr uint8_t kProtoKeyboard      = 0x01u;
constexpr uint8_t kProtoMouse         = 0x02u;

struct UsbAudioEndpoint {
    bool     present = false;
    uint8_t  dev_addr = 0;
    UsbSpeed speed = UsbSpeed::kFull;
    uint8_t  iface_num = 0;
    uint8_t  alt_setting = 0;
    uint8_t  ep_num = 0;
    uint16_t max_pkt = 192;
    uint32_t sample_rate = 48000u;
    uint8_t  channels = 2u;
    uint8_t  bits = 16u;
};

struct UsbHidEndpoint {
    bool     present = false;
    uint8_t  dev_addr = 0;
    UsbSpeed speed = UsbSpeed::kFull;
    uint8_t  iface_num = 0;
    uint8_t  ep_num = 0;
    uint16_t max_pkt = 8;
    uint8_t  interval = 10;
    uint8_t  toggle = 0;
    uint8_t  protocol = 0; // 1 = kbd, 2 = mouse
};

constexpr size_t kMaxUsbDevices = 8;

struct UsbDevice {
    bool     active = false;
    uint8_t  port = 0;
    uint8_t  addr = 0;
    UsbSpeed speed = UsbSpeed::kFull;
    uint16_t vendor = 0, product = 0;
    uint16_t ep0_max_pkt = 8;
    uint8_t  dev_class = 0;
    uint8_t  config_val = 0;
};

struct UsbMscEndpoint {
    bool     present = false;
    uint8_t  dev_addr = 0;
    UsbSpeed speed = UsbSpeed::kHigh;
    uint8_t  iface_num = 0;
    uint8_t  ep_in = 0;
    uint8_t  ep_out = 0;
    uint16_t max_pkt_in = 512;
    uint16_t max_pkt_out = 512;
    uint8_t  toggle_in = 0;
    uint8_t  toggle_out = 0;
};

struct UsbHcd {
    const char* name = "usb-hcd";
    uint8_t     num_ports = 0;

    bool    (*port_reset)(UsbHcd* hcd, uint8_t port, UsbSpeed* out_speed) = nullptr;
    int32_t (*control_xfer)(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint16_t max_pkt,
                            const SetupPacket& setup, void* data, uint16_t len) = nullptr;
    // Non-blocking / short-poll Interrupt-IN transfer:
    // returns >0 bytes received, 0 if NAK/no data yet, <0 on error.
    int32_t (*intr_in)(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint8_t ep_num,
                       uint16_t max_pkt, uint8_t* toggle, void* buf, uint16_t len) = nullptr;
    // Synchronous 1-frame Isochronous-OUT transfer (for USB Audio PCM streaming).
    int32_t (*isoc_out)(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint8_t ep_num,
                        uint16_t max_pkt, const void* buf, uint16_t len) = nullptr;
    // Synchronous Bulk-IN / Bulk-OUT transfer (for USB Mass Storage BOT).
    int32_t (*bulk_xfer)(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint8_t ep_num, bool is_in,
                         uint16_t max_pkt, uint8_t* toggle, void* buf, uint32_t len) = nullptr;
    bool    (*hub_child_attach)(UsbHcd* hcd, uint8_t hub_addr, uint8_t hub_port,
                                uint8_t hub_nports, UsbSpeed child_speed) = nullptr;
};

struct UsbBus {
    UsbHcd*          hcd = nullptr;
    UsbDevice        devs[kMaxUsbDevices]{};
    uint8_t          dev_count = 0;
    UsbHidEndpoint   kbd{};
    UsbHidEndpoint   mouse{};
    UsbAudioEndpoint audio{};
    UsbMscEndpoint   msc{};
};

inline void usb_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

inline void usb_delay(abi::IoRing& ring, uint32_t yields) {
    for (uint32_t i = 0; i < yields; ++i) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 200));
    }
}

// Shared USB core enumeration (assigns addresses, configures devices, binds HID boot kbd/mouse)
bool enumerate_bus(UsbHcd* hcd, abi::IoRing& ring, UsbBus* out_bus);

// Host Controller Drivers (usb/hcd/)
UsbHcd* probe_ohci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
UsbHcd* probe_uhci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
UsbHcd* probe_ehci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
UsbHcd* probe_xhci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);

} // namespace usb
