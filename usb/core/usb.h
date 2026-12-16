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
#include "common/pci_client.h"
#include "common/vec.h"
#include "usr/usr.h"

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
    kSuper = 3, // 5 Gbps and up (USB 3.x)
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
constexpr uint8_t kReqClearFeature    = 0x01u;
constexpr uint8_t kReqGetDescriptor   = 0x06u;
constexpr uint8_t kReqSetAddress      = 0x05u;
constexpr uint8_t kReqSetConfig       = 0x09u;
constexpr uint8_t kReqSetInterface    = 0x0Bu;
constexpr uint8_t kReqHidSetIdle      = 0x0Au;
constexpr uint8_t kReqHidSetProtocol  = 0x0Bu;

constexpr uint8_t kDescDevice         = 0x01u;
constexpr uint8_t kDescConfig         = 0x02u;
constexpr uint8_t kDescString         = 0x03u;
constexpr uint8_t kDescInterface      = 0x04u;
constexpr uint8_t kDescEndpoint       = 0x05u;
constexpr uint8_t kDescHid            = 0x21u;
constexpr uint8_t kDescHidReport      = 0x22u;
constexpr uint8_t kDescCsInterface    = 0x24u;
constexpr uint8_t kDescHub            = 0x29u;
constexpr uint8_t kDescHubSuper       = 0x2Au;
constexpr uint8_t kDescSsCompanion    = 0x30u;

constexpr uint8_t kClassAudio         = 0x01u;
constexpr uint8_t kSubClassAudioStream = 0x02u;
constexpr uint8_t kClassHid           = 0x03u;
constexpr uint8_t kSubClassBoot       = 0x01u;
constexpr uint8_t kProtoKeyboard      = 0x01u;
constexpr uint8_t kProtoMouse         = 0x02u;
constexpr uint8_t kClassHub           = 0x09u;

// Communications Device Class 1.2 and the network functions built on it
constexpr uint8_t kClassComm          = 0x02u;
constexpr uint8_t kSubClassAcm        = 0x02u;
constexpr uint8_t kSubClassEcm        = 0x06u;
constexpr uint8_t kSubClassNcm        = 0x0Du;
constexpr uint8_t kClassWireless      = 0xE0u;
constexpr uint8_t kClassMisc          = 0xEFu;
constexpr uint8_t kClassCdcData       = 0x0Au;
constexpr uint8_t kCdcHeader          = 0x00u;
constexpr uint8_t kCdcUnion           = 0x06u;
constexpr uint8_t kCdcEthernet        = 0x0Fu;
constexpr uint8_t kCdcNcm             = 0x1Au;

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

// HID interface with its Interrupt-IN endpoint
struct UsbHidEndpoint {
    uint8_t  dev_addr = 0;
    UsbSpeed speed = UsbSpeed::kFull;
    uint16_t ep0_max_pkt = 8;
    uint8_t  iface_num = 0;
    uint8_t  ep_num = 0;
    uint16_t max_pkt = 8;
    uint8_t  interval = 10;
    uint8_t  toggle = 0;
    uint8_t  boot = 0;        // boot protocol: kProtoKeyboard, kProtoMouse or 0
    uint16_t report_desc = 0; // length of the report descriptor
};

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

// Network function models, the preferred one first.
enum class UsbNetKind : uint8_t { kNcm, kEcm, kRndis, kCount };
constexpr uint8_t net_kind_bit(UsbNetKind k) { return static_cast<uint8_t>(1u << static_cast<uint8_t>(k)); }

// Network function: communications interface plus the data interface setting with the bulk pipes
struct UsbNetFunction {
    bool     present = false;
    UsbNetKind kind = UsbNetKind::kEcm;
    uint8_t  dev_addr = 0;
    UsbSpeed speed = UsbSpeed::kHigh;
    uint16_t ep0_max_pkt = 64;
    uint8_t  ctrl_iface = 0, data_iface = 0, data_alt = 0;
    uint8_t  ncm_caps = 0;       // bmNetworkCapabilities
    uint8_t  mac_string = 0;     // iMACAddress, ECM and NCM only
    uint16_t max_segment = 1514; // wMaxSegmentSize
    uint8_t  ep_in = 0, ep_out = 0, ep_notify = 0;
    uint16_t max_pkt_in = 0, max_pkt_out = 0, max_pkt_notify = 0;
    uint8_t  burst_in = 0, burst_out = 0;
    uint8_t  notify_interval = 0;
};

constexpr uint32_t kNoBuf = ~0u;

enum class XferState : uint8_t { kPending, kDone, kError };

struct UsbXfer {
    uint32_t  buf;  // DMA buffer index, kNoBuf for a zero-length packet
    uint32_t  len;  // requested bytes, then the bytes transferred
    uint32_t  hw;   // controller bookkeeping
    XferState state;
};

// Open bulk or interrupt endpoint: up to `slots` queued transfers that complete in order, each using one of `bufs`
// DMA buffers of `buf_size` bytes.
struct UsbPipe {
    uint8_t    dev_addr = 0, ep_num = 0;
    UsbSpeed   speed = UsbSpeed::kHigh;
    bool       is_in = false, is_intr = false;
    bool       on_heap = false; // freed with the controller
    uint16_t   ep0_max_pkt = 64, max_pkt = 512;
    uint8_t    max_burst = 0, interval = 0;
    uint32_t   slots = 0, bufs = 0, buf_size = 0;
    uintptr_t  buf_va = 0;
    uint64_t   buf_pa = 0;
    UsbXfer*   xfer = nullptr;
    uint32_t   tail = 0, done = 0, head = 0; // free-running: queued, completed by the controller, returned to the caller
    uintptr_t  hc_va = 0;                    // controller ring memory
    uint64_t   hc_pa = 0;
    uint32_t   hc_enq = 0, hc_cycle = 1, hc_id = 0;
    UsbPipe*   next = nullptr;

    uint8_t* data(uint32_t buf) const { return reinterpret_cast<uint8_t*>(buf_va + static_cast<uintptr_t>(buf) * buf_size); }
    uint64_t data_pa(uint32_t buf) const { return buf_pa + static_cast<uint64_t>(buf) * buf_size; }
    UsbXfer& slot(uint32_t n) const { return xfer[n & (slots - 1u)]; }
};

struct UsbHcd {
    const char* name = "usb-hcd";
    uint8_t     num_ports = 0;
    uint16_t    max_ctrl = 512; // largest control data stage
    uint32_t    irq_id = 0;     // claimed interrupt line, 0 = polled
    abi::IoRing* ring = nullptr;
    UsbPipe*    pipes = nullptr;
    uint64_t    dma_limit = 0x100000000ull; // end of the memory the controller can address
    char        row[8]{};       // PCI address BB:SS.F
    uint32_t    claim_pid = 0;  // owner recorded by open_controller, 0 = not claimed here
    UsbDevice*  devs = nullptr;
    uint8_t     dev_count = 0;

    // Device attached to the root port, before any reset.
    bool    (*port_connected)(UsbHcd* hcd, uint8_t port) = nullptr;
    // Queued transfers; callers use usb_pipe_*() below.
    bool    (*pipe_open)(UsbHcd* hcd, UsbPipe* p) = nullptr;
    void    (*pipe_queue)(UsbHcd* hcd, UsbPipe* p, uint32_t n) = nullptr; // transfer number n
    void    (*pipe_poll)(UsbHcd* hcd, UsbPipe* p) = nullptr;
    bool    (*pipe_reset)(UsbHcd* hcd, UsbPipe* p) = nullptr;
    // Claims the line and turns completion interrupts on. A claimer has to service the line, so it is opt-in.
    bool    (*irq_enable)(UsbHcd* hcd, uint32_t irq) = nullptr;
    void    (*irq_ack)(UsbHcd* hcd) = nullptr;
    void    (*stop)(UsbHcd* hcd) = nullptr; // halts the controller and frees it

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
    UsbDevice*       devs = nullptr; // dev_count entries, owned by the controller
    uint8_t          dev_count = 0;
    usr::Vec<UsbHidEndpoint> hid{};
    UsbAudioEndpoint audio{};
    UsbMscEndpoint   msc{};
    UsbNetFunction   net{};
};

// Root ports with a device attached, one bit each (ports above 63 share bits).
inline uint64_t usb_connected_ports(UsbHcd* hcd) {
    uint64_t mask = 0;
    for (uint32_t p = 0; hcd->port_connected && p < hcd->num_ports; ++p) {
        if (hcd->port_connected(hcd, static_cast<uint8_t>(p))) mask |= 1ull << (p & 63u);
    }
    return mask;
}

inline void usb_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

inline void usb_delay(abi::IoRing& ring, uint32_t yields) {
    for (uint32_t i = 0; i < yields; ++i) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 200));
    }
}

inline void usb_sleep_ms(abi::IoRing& ring, uint32_t ms) {
    while (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, ms, 201)) == abi::kErrAgain) {}
}

inline SetupPacket make_setup(uint8_t bm, uint8_t req, uint16_t val, uint16_t idx, uint16_t len) {
    SetupPacket s{};
    s.bmRequestType = bm;
    s.bRequest      = req;
    s.wValue        = abi::cpu_to_le16(val);
    s.wIndex        = abi::cpu_to_le16(idx);
    s.wLength       = abi::cpu_to_le16(len);
    return s;
}

// Zeroed, physically contiguous DMA memory below `limit`; freed blocks are kept for the next allocation.
uintptr_t usb_dma_alloc(abi::IoRing& ring, uint32_t len, uint64_t* pa, uint64_t limit = ~0ull);
void      usb_dma_free(uintptr_t va);

// Opens a pipe whose endpoint fields, slots (power of two), bufs and buf_size are set by the caller. Buffers above 4 KiB
// are a power of two up to kMaxPipeBuf and lie at a multiple of their size.
constexpr uint32_t kMaxPipeBuf = 16384;
bool usb_pipe_open(UsbHcd* hcd, UsbPipe* p);
bool usb_pipe_submit(UsbHcd* hcd, UsbPipe* p, uint32_t buf, uint32_t len);
// Oldest completed transfer, or false if it is still running.
bool usb_pipe_next(UsbHcd* hcd, UsbPipe* p, UsbXfer* out);
// Clears an endpoint halt on both sides; all queued transfers are dropped.
bool usb_pipe_recover(UsbHcd* hcd, UsbPipe* p);
// Synchronous bulk transfer over a pipe, opened on first use (UsbHcd::bulk_xfer of controllers with pipes).
int32_t usb_bulk_xfer(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint8_t ep_num, bool is_in,
                      uint16_t max_pkt, uint8_t* toggle, void* buf, uint32_t len);

// Interrupt-IN report over a pipe that keeps one transfer queued (UsbHcd::intr_in); 0 = nothing new.
int32_t usb_intr_in(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint8_t ep_num,
                    uint16_t max_pkt, uint8_t* toggle, void* buf, uint16_t len);

// /dev/pci driver name of a controller while a service searches it for devices.
constexpr char kProbing[] = "usb-probe";

// Claims the controller for process `pid` (0 = already owned) and starts it. Other USB services wait while it is
// being probed and skip it once keep_controller() has named the service that uses it.
UsbHcd* open_controller(abi::IoRing& ring, const abi::PciDevInfo& pinfo, uint32_t pid);
void    keep_controller(UsbHcd* hcd, const char* owner);
// Stops the controller, releases its memory and the claim.
void    close_controller(UsbHcd* hcd);
// The claim alone, for drivers with their own controller code. `row` receives the PCI address.
bool    claim_controller(abi::IoRing& ring, const abi::PciDevInfo& pinfo, uint32_t pid, char row[8]);
void    unclaim_controller(abi::IoRing& ring, const char row[8]);

// Shared USB core enumeration (assigns addresses, configures devices, finds their functions). A device with a network
// function of the kinds `net_kinds` (net_kind_bit) is set to the configuration with the best one, others to their first.
bool enumerate_bus(UsbHcd* hcd, abi::IoRing& ring, UsbBus* out_bus, uint8_t net_kinds = 0);

// Host Controller Drivers (usb/hcd/)
UsbHcd* probe_ohci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
UsbHcd* probe_uhci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
UsbHcd* probe_ehci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
UsbHcd* probe_xhci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);

} // namespace usb
