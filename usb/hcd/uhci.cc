// USB 1.1 UHCI host controller driver (control, queued bulk/interrupt/isochronous pipes)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/usb.h"

// Native UHCI 1.1 USB 1.1 Host Controller Driver (PCI cls=0C:03 prog_if=0x00, BAR4 I/O ports).
// Supports Intel PIIX3 / PIIX4 / ICH9 (QEMU piix3-usb-uhci, ich9-usb-uhci1).

namespace usb {

#if defined(__x86_64__) || defined(__i386__)
namespace {

constexpr uint16_t kUhciCmd     = 0x00;
constexpr uint16_t kUhciSts     = 0x02;
constexpr uint16_t kUhciIntr    = 0x04;
constexpr uint16_t kUhciFrNum   = 0x06;
constexpr uint16_t kUhciFrBase  = 0x08;
constexpr uint16_t kUhciSofMod  = 0x0C;
constexpr uint16_t kUhciPortSc1 = 0x10;

constexpr uint16_t kCmdRun = 1u << 0, kCmdSuspend = 1u << 3, kCmdResume = 1u << 4, kCmdConfig = 0x00C0; // 64 byte packets
constexpr uint16_t kStsResume = 1u << 2, kStsHalted = 1u << 5;
constexpr uint16_t kIntrTransfers = 0x000D, kIntrResume = 1u << 1; // errors, completion and short packets

constexpr uint8_t kPidSetup = 0x2Du;
constexpr uint8_t kPidIn    = 0x69u;
constexpr uint8_t kPidOut   = 0xE1u;

struct alignas(16) UhciTd {
    uint32_t link;
    uint32_t ctrl_sts;
    uint32_t token;
    uint32_t buffer;
};
static_assert(sizeof(UhciTd) == 16);

struct alignas(16) UhciQh {
    uint32_t head;
    uint32_t elem;
    uint32_t pad[2];
};
static_assert(sizeof(UhciQh) == 16);

constexpr size_t kUhciMaxCtrl = 4096;
constexpr size_t kUhciMaxTds = kUhciMaxCtrl / 8 + 2; // one per packet, setup and status

struct UhciDmaMem {
    uint32_t frame_list[1024];     // 4 KiB aligned
    UhciQh   qh;                   // control transfers: after the interrupt queues, before the bulk ones
    uint8_t  setup_buf[8];
    UhciTd   tds[kUhciMaxTds];
    uint8_t  data_buf[kUhciMaxCtrl];
};

constexpr uint32_t kPage = 4096;
constexpr uint32_t kTerminate = 1u, kQhSelect = 2u, kDepthFirst = 4u;
constexpr uint32_t kTdActive = 1u << 23, kTdIoc = 1u << 24, kTdIsoc = 1u << 25, kTdLow = 1u << 26, kTdSpd = 1u << 29;
constexpr uint32_t kTdErrors = 0x00760000u;

struct UhciDev {
    UsbHcd      base;
    uint16_t    io_base = 0;
    UhciDmaMem* dma = nullptr;
    uint32_t    dma_pa = 0;
    uint32_t    intr_first = 0; // link to the first interrupt queue, else to the control queue
    bool        resting = false; // in global suspend
    bool        ports = false;   // a resume was detected there
};

inline UhciDev* self(UsbHcd* h) { return reinterpret_cast<UhciDev*>(h); }

inline uint16_t inw(uint16_t port) {
    uint16_t v = 0;
    asm volatile("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
inline void outw(uint16_t port, uint16_t v) {
    asm volatile("outw %0, %1" : : "a"(v), "Nd"(port));
}
inline void outb(uint16_t port, uint8_t v) {
    asm volatile("outb %0, %1" : : "a"(v), "Nd"(port));
}
inline void outl(uint16_t port, uint32_t v) {
    asm volatile("outl %0, %1" : : "a"(v), "Nd"(port));
}

inline uint32_t dma_off(const UhciDev* d, const void* ptr) {
    return d->dma_pa + static_cast<uint32_t>(
        reinterpret_cast<uintptr_t>(ptr) - reinterpret_cast<uintptr_t>(d->dma));
}

inline void uhci_wait_frames(uint16_t io, uint32_t count) {
    uint16_t prev = inw(static_cast<uint16_t>(io + kUhciFrNum)) & 0x03FFu;
    uint32_t seen = 0;
    for (uint32_t spin = 0; spin < 500000u && seen < count; ++spin) {
        const uint16_t cur = inw(static_cast<uint16_t>(io + kUhciFrNum)) & 0x03FFu;
        if (cur != prev) { prev = cur; ++seen; }
    }
}

bool uhci_port_connected(UsbHcd* hcd, uint8_t port) {
    const auto* d = reinterpret_cast<const UhciDev*>(hcd);
    if (port >= hcd->num_ports) return false;
    const uint16_t st = inw(static_cast<uint16_t>(d->io_base + kUhciPortSc1 + port * 2u));
    return st != 0xFFFFu && (st & 1u) != 0u; // all ones: the controller is gone
}

bool uhci_port_changed(UsbHcd* hcd, uint8_t port) {
    const uint16_t psc = static_cast<uint16_t>(reinterpret_cast<const UhciDev*>(hcd)->io_base + kUhciPortSc1 + port * 2u);
    const uint16_t st = inw(psc);
    if (st == 0xFFFFu || !(st & 2u)) return false;
    outw(psc, static_cast<uint16_t>((st & ~0x000Au) | 2u)); // bits 1 and 3 are cleared by writing 1
    return true;
}

// Waits for bits of a register to go to `want`, a few milliseconds at most.
void uhci_wait(UhciDev* d, uint16_t reg, uint16_t bits, uint16_t want) {
    for (uint32_t t = 0; t < 5u && (inw(static_cast<uint16_t>(d->io_base + reg)) & bits) != want; ++t) usb_sleep_ms(*d->base.ring, 1u);
}

// A running controller reads the frame list every millisecond. In global suspend it still sees connections.
void uhci_rest(UsbHcd* hcd) {
    auto* d = self(hcd);
    if (d->resting) return;
    d->resting = true;
    const uint16_t io = d->io_base;
    outw(static_cast<uint16_t>(io + kUhciCmd), kCmdConfig);
    uhci_wait(d, kUhciSts, kStsHalted, kStsHalted);
    outw(static_cast<uint16_t>(io + kUhciSts), 0x003Fu);
    outw(static_cast<uint16_t>(io + kUhciIntr), hcd->irq_id ? kIntrResume : uint16_t{0});
    outw(static_cast<uint16_t>(io + kUhciCmd), kCmdConfig | kCmdSuspend);
}

void uhci_run(UhciDev* d) {
    const uint16_t io = d->io_base;
    if (d->resting) outw(static_cast<uint16_t>(io + kUhciCmd), kCmdConfig);
    if (d->resting) uhci_wait(d, kUhciCmd, kCmdSuspend | kCmdResume, 0u);
    d->resting = false;
    outw(static_cast<uint16_t>(io + kUhciSts), 0x003Fu);
    outw(static_cast<uint16_t>(io + kUhciIntr), d->base.irq_id ? kIntrTransfers : uint16_t{0});
    outw(static_cast<uint16_t>(io + kUhciCmd), kCmdConfig | kCmdRun);
}

bool uhci_ports_event(UsbHcd* hcd) {
    const bool any = self(hcd)->ports;
    self(hcd)->ports = false;
    return any;
}

bool uhci_port_reset(UsbHcd* hcd, uint8_t port, UsbSpeed* out_speed) {
    auto* d = reinterpret_cast<UhciDev*>(hcd);
    if (port >= d->base.num_ports) return false;
    const uint16_t psc = static_cast<uint16_t>(d->io_base + kUhciPortSc1 + port * 2u);

    if ((inw(psc) & 1u) == 0u) return false; // No device connected
    if (d->resting) uhci_run(d);

    // Assert Port Reset (bit 9) for ~10 ms
    outw(psc, 0x0200u);
    uhci_wait_frames(d->io_base, 12u);
    // Clear Port Reset
    outw(psc, inw(psc) & static_cast<uint16_t>(~0x0200u));
    uhci_wait_frames(d->io_base, 2u);

    // Enable port (bit 2) and clear status-change bits (CSC=bit1, PEC=bit3)
    for (uint32_t tries = 0; tries < 20u; ++tries) {
        outw(psc, 0x000Eu);
        uhci_wait_frames(d->io_base, 1u);
        const uint16_t st = inw(psc);
        if ((st & 1u) == 0u) return false;
        if ((st & 4u) != 0u) {
            if (out_speed) *out_speed = ((st & 0x0100u) != 0u) ? UsbSpeed::kLow : UsbSpeed::kFull;
            return true;
        }
    }
    return false;
}

inline uint32_t peek(const uint32_t& v) { return *const_cast<const volatile uint32_t*>(&v); }
inline void poke(uint32_t& v, uint32_t x) {
    usb_mb();
    *const_cast<volatile uint32_t*>(&v) = x;
    usb_mb();
}

inline uint32_t uhci_token(uint8_t pid, uint8_t addr, uint8_t ep, uint32_t toggle, uint16_t len) {
    const uint32_t ml = (len == 0u) ? 0x7FFu : static_cast<uint32_t>((len - 1u) & 0x7FFu);
    return static_cast<uint32_t>(pid) |
           ((static_cast<uint32_t>(addr) & 0x7Fu) << 8) |
           ((static_cast<uint32_t>(ep) & 0x0Fu) << 15) |
           ((toggle & 1u) << 19) |
           (ml << 21);
}

int32_t uhci_control_xfer(UsbHcd* hcd, uint8_t addr, UsbSpeed speed, uint16_t max_pkt,
                          const SetupPacket& setup, void* data, uint16_t len) {
    auto* d = reinterpret_cast<UhciDev*>(hcd);
    if (len > sizeof(d->dma->data_buf) || max_pkt == 0u) return -1;
    const bool dir_in = (setup.bmRequestType & 0x80u) != 0u;
    const size_t data_tds = (len > 0u) ? ((len + max_pkt - 1u) / max_pkt) : 0u;
    if (data_tds + 2u > kUhciMaxTds) return -1;

    const auto* sp = reinterpret_cast<const uint8_t*>(&setup);
    for (size_t i = 0; i < 8u; ++i) d->dma->setup_buf[i] = sp[i];
    if (!dir_in && data && len > 0u) {
        const auto* src = static_cast<const uint8_t*>(data);
        for (uint16_t i = 0; i < len; ++i) d->dma->data_buf[i] = src[i];
    }

    const uint32_t base_cs = (3u << 27) | (1u << 23) | ((speed == UsbSpeed::kLow) ? (1u << 26) : 0u);
    const uint32_t setup_pa = dma_off(d, d->dma->setup_buf);
    const uint32_t data_pa  = dma_off(d, d->dma->data_buf);
    size_t n = 0;

    // 1. SETUP TD
    d->dma->tds[n].link     = dma_off(d, &d->dma->tds[n + 1u]) | 4u; // depth-first
    d->dma->tds[n].ctrl_sts = base_cs;
    d->dma->tds[n].token    = uhci_token(kPidSetup, addr, 0u, 0u, 8u);
    d->dma->tds[n].buffer   = setup_pa;
    ++n;

    // 2. DATA TDs
    uint32_t tog = 1u;
    uint16_t rem = len, off = 0;
    while (rem > 0u) {
        const uint16_t chunk = (rem > max_pkt) ? max_pkt : rem;
        d->dma->tds[n].link     = dma_off(d, &d->dma->tds[n + 1u]) | 4u;
        d->dma->tds[n].ctrl_sts = base_cs | (dir_in ? (1u << 29) : 0u); // SPD on IN
        d->dma->tds[n].token    = uhci_token(dir_in ? kPidIn : kPidOut, addr, 0u, tog, chunk);
        d->dma->tds[n].buffer   = data_pa + off;
        tog ^= 1u;
        off = static_cast<uint16_t>(off + chunk);
        rem = static_cast<uint16_t>(rem - chunk);
        ++n;
    }

    // 3. STATUS TD
    const uint8_t st_pid = (len > 0u && dir_in) ? kPidOut : kPidIn;
    d->dma->tds[n].link     = 1u; // Terminate
    d->dma->tds[n].ctrl_sts = base_cs | kTdIoc;
    d->dma->tds[n].token    = uhci_token(st_pid, addr, 0u, 1u, 0u);
    d->dma->tds[n].buffer   = 0u;
    const size_t last_idx = n++;

    // Link into QH
    usb_mb();
    d->dma->qh.elem = dma_off(d, &d->dma->tds[0]);
    usb_mb();

    auto status = [&](size_t i) { return *reinterpret_cast<volatile uint32_t*>(&d->dma->tds[i].ctrl_sts); };
    bool ok = false;
    uint32_t got = 0;
    size_t i = 0;
    for (uint32_t t = 0; t < 4096u + 500u;) {
        const uint32_t cs = status(i);
        if (cs & kTdActive) {
            if (t++ < 4096u) usb_delay(*hcd->ring, 1u); else usb_sleep_ms(*hcd->ring, 10u);
            continue;
        }
        if (cs & kTdErrors) break;
        if (i == last_idx) {
            // The controller moves the queue on after it has written the status.
            for (uint32_t w = 0; w < 1000u && peek(d->dma->qh.elem) != kTerminate; ++w) usb_delay(*hcd->ring, 1u);
            ok = true;
            break;
        }
        const uint32_t bytes = (cs + 1u) & 0x7FFu, asked = ((d->dma->tds[i].token >> 21) + 1u) & 0x7FFu;
        if (i) got += bytes;
        if (bytes < asked) { // the queue stops at a short packet: go on with the status stage
            i = last_idx;
            poke(d->dma->qh.elem, dma_off(d, &d->dma->tds[i]));
        } else {
            ++i;
        }
    }

    d->dma->qh.elem = 1u; // Unlink
    usb_mb();

    if (!ok) {
        usb_sleep_ms(*hcd->ring, 2u); // the controller may still hold the packet
        return -1;
    }
    if (dir_in && data) __builtin_memcpy(data, d->dma->data_buf, got);
    return static_cast<int32_t>(got);
}

// Memory of a pipe: its queue head, then the packets of the running transfer (isochronous: one packet per slot).
inline UhciQh* qh_of(const UsbPipe* p) { return reinterpret_cast<UhciQh*>(p->hc_va); }
inline UhciTd* td_of(const UsbPipe* p, uint32_t i) { return reinterpret_cast<UhciTd*>(p->hc_va + sizeof(UhciQh)) + i; }
inline uint32_t td_pa(const UsbPipe* p, uint32_t i) { return static_cast<uint32_t>(p->hc_pa + sizeof(UhciQh) + i * sizeof(UhciTd)); }
inline uint32_t frame_now(const UhciDev* d) { return inw(static_cast<uint16_t>(d->io_base + kUhciFrNum)) & 0x03FFu; }
inline uint32_t packets(const UsbPipe* p, uint32_t len) { return len ? (len + p->max_pkt - 1u) / p->max_pkt : 1u; }

// Frame each isochronous packet is queued for, behind the descriptors
inline uint16_t& frame_of(const UsbPipe* p, uint32_t i) { return reinterpret_cast<uint16_t*>(td_of(p, p->slots))[i]; }

// Descriptor of an isochronous packet in a frame's list. Only pipes of this controller get there.
UhciTd* isoc_td(UhciDev* d, uint32_t pa) {
    for (UsbPipe* p = d->base.pipes; p; p = p->next) {
        const uint32_t off = (pa & ~0xFu) - td_pa(p, 0);
        if (p->is_isoc && p->hc_va && off < p->slots * sizeof(UhciTd)) return td_of(p, off / sizeof(UhciTd));
    }
    return nullptr;
}

// One packet per frame; after a pause the next frames that can still be reached.
void queue_isoc(UhciDev* d, UsbPipe* p, uint32_t n) {
    UsbXfer& x = p->slot(n);
    const uint32_t now = frame_now(d);
    if (p->done == n || ((p->hc_cycle - now) & 0x3FFu) - 2u >= p->slots + 2u) p->hc_cycle = (now + 2u) & 0x3FFu;
    x.hw = n & (p->slots - 1u);
    UhciTd* td = td_of(p, x.hw);
    uint32_t& frame = d->dma->frame_list[p->hc_cycle];
    td->link = peek(frame);
    td->ctrl_sts = kTdIsoc | kTdActive | kTdIoc;
    td->token = uhci_token(p->is_in ? kPidIn : kPidOut, p->dev_addr, p->ep_num, 0u, static_cast<uint16_t>(x.len));
    td->buffer = x.len ? static_cast<uint32_t>(p->data_pa(x.buf)) : 0u;
    frame_of(p, x.hw) = static_cast<uint16_t>(p->hc_cycle);
    poke(frame, td_pa(p, x.hw));
    p->hc_cycle = (p->hc_cycle + 1u) & 0x3FFu;
}

bool isoc_over(UhciDev* d, UsbPipe* p, UsbXfer& x, bool* ok) {
    const uint32_t cs = peek(td_of(p, x.hw)->ctrl_sts);
    const bool missed = (cs & kTdActive) != 0u;
    // A packet whose frame has passed unused is lost.
    if (missed && ((frame_now(d) - frame_of(p, x.hw)) & 0x3FFu) - 1u >= 512u) return false;
    *ok = !missed && !(cs & kTdErrors);
    x.len = *ok ? (cs + 1u) & 0x7FFu : 0u;
    return true;
}

void unlink_isoc(UhciDev* d, UsbPipe* p, uint32_t i) {
    uint32_t* at = &d->dma->frame_list[frame_of(p, i)];
    while (!(peek(*at) & kQhSelect) && peek(*at) != td_pa(p, i)) at = &isoc_td(d, *at)->link;
    if (peek(*at) == td_pa(p, i)) poke(*at, td_of(p, i)->link);
}

// The data toggle lies in each packet, and a short one changes it for all that follow: one transfer runs at a time.
void run_next(UsbPipe* p) {
    if (p->done == p->tail) return;
    const UsbXfer& x = p->slot(p->done);
    const uint32_t n = packets(p, x.len), pa = x.len ? static_cast<uint32_t>(p->data_pa(x.buf)) : 0u;
    poke(qh_of(p)->elem, kTerminate); // after a short packet it still points to a descriptor written here
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t off = i * p->max_pkt, left = x.len - off;
        UhciTd* td = td_of(p, i);
        td->link = i + 1u == n ? kTerminate : td_pa(p, i + 1u) | kDepthFirst;
        td->token = uhci_token(p->is_in ? kPidIn : kPidOut, p->dev_addr, p->ep_num, p->hc_cycle ^ (i & 1u),
                               static_cast<uint16_t>(left < p->max_pkt ? left : p->max_pkt));
        td->buffer = pa + off;
        poke(td->ctrl_sts, (3u << 27) | kTdActive | (p->is_in ? kTdSpd : 0u) | (p->speed == UsbSpeed::kLow ? kTdLow : 0u) |
                               (i + 1u == n ? kTdIoc : 0u));
    }
    poke(qh_of(p)->elem, td_pa(p, 0));
}

void link_pipe(UhciDev* d, UsbPipe* p) {
    UhciQh* q = qh_of(p);
    const uint32_t link = static_cast<uint32_t>(p->hc_pa) | kQhSelect;
    q->elem = kTerminate;
    p->hc_cycle = 0;
    if (p->is_isoc) return;
    if (p->is_intr) { // visited every eight frames
        uint32_t* const at = d->dma->frame_list;
        q->head = d->intr_first;
        for (uint32_t i = 0; i < 1024u; i += 8u) {
            uint32_t* slot = &at[i];
            while (!(peek(*slot) & kQhSelect)) slot = &isoc_td(d, *slot)->link; // isochronous packets come first
            poke(*slot, link);
        }
        d->intr_first = link;
    } else {
        q->head = d->dma->qh.head;
        poke(d->dma->qh.head, link);
    }
}

// Afterwards the controller holds no reference to the pipe.
void unlink_pipe(UhciDev* d, UsbPipe* p) {
    if (p->is_isoc) {
        while (p->done != p->tail) unlink_isoc(d, p, p->slot(p->done++).hw);
    } else {
        const uint32_t link = static_cast<uint32_t>(p->hc_pa) | kQhSelect, next = qh_of(p)->head;
        auto relink = [&](uint32_t& at) { if (peek(at) == link) poke(at, next); };
        for (UsbPipe* o = d->base.pipes; o; o = o->next) if (o != p && o->hc_va && !o->is_isoc) relink(qh_of(o)->head);
        relink(d->dma->qh.head);
        relink(d->intr_first);
        for (uint32_t i = 0; p->is_intr && i < 1024u; i += 8u) {
            uint32_t* slot = &d->dma->frame_list[i];
            while (!(peek(*slot) & kQhSelect)) slot = &isoc_td(d, *slot)->link;
            relink(*slot);
        }
        poke(qh_of(p)->elem, kTerminate);
    }
    usb_sleep_ms(*d->base.ring, 2u);
}

bool uhci_pipe_open(UsbHcd* hcd, UsbPipe* p) {
    if (!p->ep_num || p->ep_num > 15u || p->dev_addr > 127u || p->speed > UsbSpeed::kFull || !p->max_pkt || p->max_pkt > 1023u) return false;
    const uint32_t tds = p->is_isoc ? p->slots : packets(p, p->buf_size);
    p->hc_va = usb_dma_alloc(*hcd->ring, sizeof(UhciQh) + tds * sizeof(UhciTd) + (p->is_isoc ? 2u * p->slots : 0u), &p->hc_pa, hcd->dma_limit);
    if (!p->hc_va) return false;
    link_pipe(self(hcd), p);
    return true;
}

void uhci_pipe_queue(UsbHcd* hcd, UsbPipe* p, uint32_t n) {
    if (p->is_isoc) queue_isoc(self(hcd), p, n);
    else if (p->done == n) run_next(p);
}

void uhci_pipe_poll(UsbHcd* hcd, UsbPipe* p) {
    while (p->done != p->tail) {
        UsbXfer& x = p->slot(p->done);
        bool ok = true;
        if (p->is_isoc) {
            if (!isoc_over(self(hcd), p, x, &ok)) return;
            unlink_isoc(self(hcd), p, x.hw);
            x.state = ok ? XferState::kDone : XferState::kError;
            ++p->done;
            continue;
        }
        const uint32_t n = packets(p, x.len);
        uint32_t got = 0, i = 0;
        bool more = true; // the last packet was a full one
        for (; more && i < n; ++i) {
            const UhciTd* td = td_of(p, i);
            const uint32_t cs = peek(td->ctrl_sts);
            if (cs & kTdActive) return;
            ok = !(cs & kTdErrors);
            const uint32_t bytes = (cs + 1u) & 0x7FFu;
            got += bytes;
            more = ok && bytes == (((td->token >> 21) + 1u) & 0x7FFu);
        }
        // The controller moves the queue on after it has written the status.
        if (more && peek(qh_of(p)->elem) == td_pa(p, n - 1u)) return;
        p->hc_cycle ^= i & 1u;
        x.len = ok ? got : 0u;
        x.state = ok ? XferState::kDone : XferState::kError;
        ++p->done;
        if (!ok) return; // halted until it is reset
        run_next(p);
    }
}

bool uhci_pipe_reset(UsbHcd* hcd, UsbPipe* p) {
    unlink_pipe(self(hcd), p);
    link_pipe(self(hcd), p);
    return true;
}

void uhci_pipe_close(UsbHcd* hcd, UsbPipe* p) { unlink_pipe(self(hcd), p); }

bool uhci_irq_enable(UsbHcd* hcd, uint32_t irq) {
    if (!irq || usr::ring_call(*hcd->ring, usr::make_sqe(abi::OpCode::kIrqClaim, irq, 0, 0, 0, 217)) != 0) return false;
    hcd->irq_id = irq;
    const uint16_t io = self(hcd)->io_base;
    outw(static_cast<uint16_t>(io + kUhciSts), 0x003Fu);
    outw(static_cast<uint16_t>(io + kUhciIntr), kIntrTransfers);
    return true;
}

bool uhci_irq_ack(UsbHcd* hcd) {
    const uint16_t sts = static_cast<uint16_t>(self(hcd)->io_base + kUhciSts), raised = inw(sts) & 0x001Fu;
    outw(sts, raised);
    if ((raised & kStsResume) && self(hcd)->resting) { // some chips repeat it without end: once, then the ports are looked at
        outw(static_cast<uint16_t>(self(hcd)->io_base + kUhciIntr), 0u);
        self(hcd)->ports = true;
    }
    return (raised & 3u) != 0u;
}

void uhci_stop(UsbHcd* hcd) {
    auto* d = reinterpret_cast<UhciDev*>(hcd);
    outw(static_cast<uint16_t>(d->io_base + kUhciCmd), 0x0000u);
    usb_sleep_ms(*hcd->ring, 10u);
    outw(static_cast<uint16_t>(d->io_base + kUhciCmd), 0x0002u); // HCRESET
    usb_dma_free(reinterpret_cast<uintptr_t>(d->dma));
    usr::free(d);
}

} // namespace

UsbHcd* probe_uhci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    if (pinfo.prog_if != kProgIfUhci || abi::pci_bar_port(pinfo, 4) == 0) {
        return nullptr;
    }

    usr::init_heap(&ring);
    auto* dev = static_cast<UhciDev*>(usr::malloc(sizeof(UhciDev)));
    if (!dev) return nullptr;
    UhciDev& d = *dev;
    d = UhciDev{};
    d.base.ring = &ring;
    d.io_base = static_cast<uint16_t>(abi::pci_bar_port(pinfo, 4) & 0xFFFEu);

    // Contiguous DMA memory below 4 GiB for the frame list, QH, TDs and buffers
    uint64_t pa = 0;
    const uintptr_t va = usb_dma_alloc(ring, sizeof(UhciDmaMem), &pa, d.base.dma_limit);
    if (!va) {
        usr::free(&d);
        return nullptr;
    }

    d.dma    = reinterpret_cast<UhciDmaMem*>(va);
    d.dma_pa = static_cast<uint32_t>(pa);

    // Global Reset, then Host Controller Reset
    outw(static_cast<uint16_t>(d.io_base + kUhciCmd), 0x0004u); // GRESET
    usb_delay(ring, 4u);
    outw(static_cast<uint16_t>(d.io_base + kUhciCmd), 0x0000u);
    outw(static_cast<uint16_t>(d.io_base + kUhciCmd), 0x0002u); // HCRESET
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        if ((inw(static_cast<uint16_t>(d.io_base + kUhciCmd)) & 0x0002u) == 0u) break;
    }
    usr::pci_dma_on(ring, pinfo);

    // Initialize QH and point all 1024 Frame List entries to it
    d.dma->qh.head = 1u; // Terminate
    d.dma->qh.elem = 1u; // Terminate
    const uint32_t qh_ptr = dma_off(&d, &d.dma->qh) | kQhSelect;
    d.intr_first = qh_ptr;
    for (size_t i = 0; i < 1024u; ++i) d.dma->frame_list[i] = qh_ptr;
    usb_mb();

    outw(static_cast<uint16_t>(d.io_base + kUhciIntr),   0x0000u);
    outw(static_cast<uint16_t>(d.io_base + kUhciFrNum),  0x0000u);
    outl(static_cast<uint16_t>(d.io_base + kUhciFrBase), d.dma_pa);
    outb(static_cast<uint16_t>(d.io_base + kUhciSofMod), 64u);
    uhci_run(&d);

    d.base.name         = "uhci-usb";
    d.base.max_ctrl     = kUhciMaxCtrl;
    d.base.num_ports    = 2u;
    d.base.port_connected = uhci_port_connected;
    d.base.port_changed = uhci_port_changed;
    d.base.port_reset   = uhci_port_reset;
    d.base.ports_event  = uhci_ports_event;
    d.base.rest         = uhci_rest;
    d.base.control_xfer = uhci_control_xfer;
    d.base.max_buf      = kPage;
    d.base.pipe_open    = uhci_pipe_open;
    d.base.pipe_queue   = uhci_pipe_queue;
    d.base.pipe_poll    = uhci_pipe_poll;
    d.base.pipe_reset   = uhci_pipe_reset;
    d.base.pipe_close   = uhci_pipe_close;
    d.base.irq_enable   = uhci_irq_enable;
    d.base.irq_ack      = uhci_irq_ack;
    d.base.stop         = uhci_stop;
    return &d.base;
}
#else
UsbHcd* probe_uhci_pci(abi::IoRing& /*ring*/, const abi::PciDevInfo& /*pinfo*/) {
    return nullptr;
}
#endif

} // namespace usb
