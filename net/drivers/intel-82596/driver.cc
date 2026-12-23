// Intel 82596 Ethernet on the Samsung MAGIC Station II (i860)
// From René Rebe's Linux drivers/net/ethernet/i825xx/magicst2_82596.c.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "common/klog.h"
#include "drivers/nic.h"

// The 82596 (linear mode) is a bus master on DRAM with its 32-bit data bus on the low half of the 64-bit memory
// bus: chip address = physical address / 2, each chip word is the low word of a CPU doubleword. All chip
// structures live in one uncached window; frames use simplified descriptors with the whole frame in the data area.

namespace net {
namespace {

// registers: channel attention, PORT (low 16 bits, then high 16 bits), interrupt clear
constexpr uintptr_t kRegCa     = 0x00u;
constexpr uintptr_t kRegPort   = 0x10u;
constexpr uintptr_t kRegIrqClr = 0x18u;

constexpr uint32_t kPortReset  = 0u;
constexpr uint32_t kPortAltScp = 2u;

// chip space layout (chip byte offsets)
constexpr uint32_t kChipSize  = 0x8000u;
constexpr uint32_t kOffScp    = 0x0000u;
constexpr uint32_t kOffIscp   = 0x0010u;
constexpr uint32_t kOffScb    = 0x0020u;
constexpr uint32_t kOffCmd    = 0x0060u; // configure / IA setup
constexpr uint32_t kOffTx     = 0x0080u;
constexpr uint32_t kFrameSize = 0x0600u; // descriptor + 1520 data bytes
constexpr uint32_t kDataSize  = kFrameSize - 16u;
constexpr uint32_t kOffRx     = kOffTx + kFrameSize;
constexpr uint32_t kRxCount   = (kChipSize - kOffRx) / kFrameSize;

constexpr uint32_t kSysbusLinear = 0x005c0000u;

constexpr uint32_t kScbStatus = 0u;
constexpr uint32_t kScbCmd    = 2u;
constexpr uint32_t kScbCbl    = 4u;
constexpr uint32_t kScbRfa    = 8u;

constexpr uint16_t kStatCx    = 0x8000u;
constexpr uint16_t kStatCna   = 0x2000u;
constexpr uint16_t kStatRnr   = 0x1000u;
constexpr uint16_t kStatAck   = 0xf000u;
constexpr uint16_t kRusMask   = 0x00f0u;
constexpr uint16_t kRusReady  = 0x0040u;
constexpr uint16_t kCucStart  = 0x0100u;
constexpr uint16_t kRucStart  = 0x0010u;

// command blocks and receive frame descriptors
constexpr uint32_t kCbStatus = 0u;
constexpr uint32_t kCbCmd    = 2u;
constexpr uint32_t kCbLink   = 4u;
constexpr uint32_t kCbParam  = 8u;
constexpr uint32_t kCbTbd    = 8u;
constexpr uint32_t kCbCount  = 12u;
constexpr uint32_t kCbData   = 16u;

constexpr uint16_t kDone       = 0x8000u;
constexpr uint16_t kOk         = 0x2000u;
constexpr uint16_t kCmdEl      = 0x8000u;
constexpr uint16_t kCmdIa      = 1u;
constexpr uint16_t kCmdConfig  = 2u;
constexpr uint16_t kCmdTx      = 4u;
constexpr uint16_t kCountEof   = 0x8000u;
constexpr uint16_t kCountMask  = 0x3fffu;
constexpr uint32_t kChipNull   = 0xffffffffu;

// As lib82596, with byte 11 bit 5 clear: all multicast frames are received
constexpr uint8_t kConfig[14] = {
    0x8e, 0xc8, 0x80, 0x2e, 0x00, 0x60, 0x00, 0xf2, 0x00, 0x00, 0x40, 0xdf, 0x00, 0x7f,
};
constexpr uint32_t kCfgLoopbackByte = 3u;
constexpr uint8_t  kCfgIntLoopback  = 0x40u;
constexpr uint32_t kCfgPromiscByte  = 8u;
constexpr uint8_t  kCfgPromisc      = 0x01u;

constexpr uint32_t kEthHeader   = 14u;
constexpr uint32_t kEthMinFrame = 60u;
constexpr uint32_t kEthMaxFrame = 1514u;
constexpr uint16_t kTestType    = 0x9000u; // Ethernet loopback test
constexpr uint32_t kSpinShort   = 20000u;  // SCB command acceptance
constexpr uint32_t kSpinFrame   = 400000u; // one frame on the wire, with retries
constexpr uint32_t kWaitMs      = 100u;

struct NicIntel82596 {
    NicDev base{};
    uintptr_t regs = 0;
    uint8_t* shm = nullptr; // uncached CPU view, 2 * kChipSize bytes
    uint32_t chip_base = 0; // chip address of shm
    uint32_t rx_head = 0;
    uint8_t* rx_frame = nullptr;
    bool tx_busy = false;
    bool promisc = false;
    bool loopback = false;

    // chip word n lives in the low half of CPU doubleword n
    uint8_t* ptr(uint32_t off) const { return shm + ((off & ~3u) << 1) + (off & 3u); }
    void w32(uint32_t off, uint32_t v) const { *reinterpret_cast<volatile uint32_t*>(ptr(off)) = abi::cpu_to_le32(v); }
    uint32_t r32(uint32_t off) const { return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(ptr(off))); }
    void w16(uint32_t off, uint16_t v) const { *reinterpret_cast<volatile uint16_t*>(ptr(off)) = abi::cpu_to_le16(v); }
    uint16_t r16(uint32_t off) const { return abi::le16_to_cpu(*reinterpret_cast<const volatile uint16_t*>(ptr(off))); }
    uint32_t chip(uint32_t off) const { return chip_base + off; }
    void reg_w(uintptr_t reg, uint32_t v) const {
        *reinterpret_cast<volatile uint32_t*>(regs + reg) = abi::cpu_to_le32(v);
        nic_mb();
    }
};

uint32_t rfd_off(uint32_t n) { return kOffRx + n * kFrameSize; }

void put_data(const NicIntel82596& d, uint32_t off, const uint8_t* src, uint32_t len) {
    uint32_t i = 0;
    for (; i + 4u <= len; i += 4u) d.w32(off + i, abi::rd_le32(src + i));
    for (; i < len; ++i) *static_cast<volatile uint8_t*>(d.ptr(off + i)) = src[i];
}

void get_data(const NicIntel82596& d, uint8_t* dst, uint32_t off, uint32_t len) {
    uint32_t i = 0;
    for (; i + 4u <= len; i += 4u) abi::wr_le32(dst + i, d.r32(off + i));
    for (; i < len; ++i) dst[i] = *static_cast<const volatile uint8_t*>(d.ptr(off + i));
}

void zero_data(const NicIntel82596& d, uint32_t off, uint32_t len) {
    for (uint32_t i = 0; i < len; ++i) *static_cast<volatile uint8_t*>(d.ptr(off + i)) = 0;
}

// Polls a condition of the chip: busy at first, then in steps of a millisecond if the caller may sleep.
template <class Cond> bool wait_for(abi::IoRing* ring, uint32_t spins, Cond cond) {
    for (uint32_t i = 0; i < spins; ++i) {
        if (cond()) return true;
        nic_mb();
    }
    for (uint32_t ms = 0; ring && ms < kWaitMs; ++ms) {
        usr::sleep_ms(*ring, 1u);
        if (cond()) return true;
    }
    return cond();
}

void channel_attention(const NicIntel82596& d) {
    nic_mb();
    d.reg_w(kRegCa, 1u);
}

void port(const NicIntel82596& d, abi::IoRing& ring, uint32_t cmd) {
    d.reg_w(kRegPort, cmd & 0xffffu);
    usr::sleep_ms(ring, 2u);
    d.reg_w(kRegPort, cmd >> 16);
    usr::sleep_ms(ring, 2u);
}

// The SCB command field reads 0 once the chip has accepted a command.
bool wait_scb(const NicIntel82596& d) {
    return wait_for(nullptr, kSpinShort, [&] { return d.r16(kOffScb + kScbCmd) == 0u; });
}

bool scb_cmd(const NicIntel82596& d, uint16_t cmd) {
    const bool ok = wait_scb(d);
    d.w16(kOffScb + kScbCmd, cmd);
    channel_attention(d);
    return ok;
}

// Runs one action command at kOffCmd and waits for it to complete.
bool action(const NicIntel82596& d, abi::IoRing& ring, uint16_t cmd, const uint8_t* param, uint32_t len) {
    d.w16(kOffCmd + kCbStatus, 0u);
    d.w16(kOffCmd + kCbCmd, kCmdEl | cmd);
    d.w32(kOffCmd + kCbLink, kChipNull);
    put_data(d, kOffCmd + kCbParam, param, len);
    d.w32(kOffScb + kScbCbl, d.chip(kOffCmd));
    if (!scb_cmd(d, kCucStart)) return false;

    if (!wait_for(&ring, kSpinShort, [&] { return (d.r16(kOffCmd + kCbStatus) & kDone) != 0u; })) return false;
    // acknowledge CX/CNA only: FR/RNR stay for the receive path
    scb_cmd(d, d.r16(kOffScb + kScbStatus) & (kStatCx | kStatCna));
    return (d.r16(kOffCmd + kCbStatus) & kOk) != 0u;
}

bool configure(const NicIntel82596& d, abi::IoRing& ring) {
    uint8_t cfg[sizeof(kConfig)];
    __builtin_memcpy(cfg, kConfig, sizeof(cfg));
    if (d.loopback) cfg[kCfgLoopbackByte] |= kCfgIntLoopback;
    if (d.promisc) cfg[kCfgPromiscByte] |= kCfgPromisc;
    return action(d, ring, kCmdConfig, cfg, sizeof(cfg));
}

void init_rx(NicIntel82596& d) {
    for (uint32_t n = 0; n < kRxCount; ++n) {
        const uint32_t rfd = rfd_off(n);
        d.w16(rfd + kCbStatus, 0u);
        d.w16(rfd + kCbCmd, n == kRxCount - 1u ? kCmdEl : 0u);
        d.w32(rfd + kCbLink, d.chip(rfd_off((n + 1u) % kRxCount)));
        d.w32(rfd + kCbTbd, kChipNull);
        d.w16(rfd + kCbCount, 0u);
        d.w16(rfd + kCbCount + 2u, kDataSize);
    }
    d.rx_head = 0;
}

bool start_rx(const NicIntel82596& d) {
    d.w32(kOffScb + kScbRfa, d.chip(rfd_off(d.rx_head)));
    return scb_cmd(d, kRucStart);
}

bool rx_done(const NicIntel82596& d) { return (d.r16(rfd_off(d.rx_head) + kCbStatus) & kDone) != 0u; }

// The receive unit stops at the end of the list; it starts again at the head once that is free.
void resume_rx(const NicIntel82596& d) {
    if ((d.r16(kOffScb + kScbStatus) & kRusMask) != kRusReady && !rx_done(d)) start_rx(d);
}

const char* hw_init(NicIntel82596& d, abi::IoRing& ring) {
    port(d, ring, kPortReset);
    d.reg_w(kRegIrqClr, 0u);
    d.tx_busy = false;

    for (uint32_t i = 0; i < 2u * kChipSize; i += 8u) *reinterpret_cast<volatile uint64_t*>(d.shm + i) = 0u;
    d.w32(kOffScp, kSysbusLinear);
    d.w32(kOffScp + 8u, d.chip(kOffIscp));
    d.w32(kOffIscp, 1u); // busy
    d.w32(kOffIscp + 4u, d.chip(kOffScb));
    d.w32(kOffScb + kScbCbl, kChipNull);
    d.w32(kOffScb + kScbRfa, kChipNull);

    port(d, ring, d.chip(kOffScp) | kPortAltScp);
    channel_attention(d);
    if (!wait_for(&ring, kSpinShort, [&] { return (d.r32(kOffIscp) & 0xffu) == 0u; })) return "initialisation timeout";
    scb_cmd(d, d.r16(kOffScb + kScbStatus) & kStatAck);

    if (!configure(d, ring)) return "configure failed";
    if (!action(d, ring, kCmdIa, d.base.mac, sizeof(d.base.mac))) return "address setup failed";
    init_rx(d);
    return start_rx(d) ? nullptr : "receive start timeout";
}

void i596_tx_poll(NicDev* self) {
    auto* d = reinterpret_cast<NicIntel82596*>(self);
    if (d->tx_busy && (d->r16(kOffTx + kCbStatus) & kDone)) d->tx_busy = false;
}

void start_tx(NicIntel82596& d, const uint8_t* frame, uint32_t len) {
    const uint32_t send_len = len < kEthMinFrame ? kEthMinFrame : len;
    d.w16(kOffTx + kCbStatus, 0u);
    d.w16(kOffTx + kCbCmd, kCmdEl | kCmdTx);
    d.w32(kOffTx + kCbLink, kChipNull);
    d.w32(kOffTx + kCbTbd, kChipNull);
    d.w16(kOffTx + kCbCount, static_cast<uint16_t>(send_len | kCountEof));
    put_data(d, kOffTx + kCbData, frame, len);
    zero_data(d, kOffTx + kCbData + len, send_len - len);
    d.w32(kOffScb + kScbCbl, d.chip(kOffTx));
    d.tx_busy = true;
    scb_cmd(d, kCucStart);
}

void i596_tx_frame(NicDev* self, abi::IoRing& ring, const uint8_t* frame, size_t len) {
    auto* d = reinterpret_cast<NicIntel82596*>(self);
    if (!frame || len < kEthHeader || len > kEthMaxFrame) return;
    // one transmit block: the frame before this one has to leave it
    if (d->tx_busy && !wait_for(nullptr, kSpinFrame, [&] { i596_tx_poll(self); return !d->tx_busy; })) {
        const char* err = hw_init(*d, ring);
        usr::KlogLine(ring).s("intel-82596: transmit timeout, restart").s(err ? ": " : "").s(err ? err : "");
        if (err) return;
    }
    start_tx(*d, frame, static_cast<uint32_t>(len));
}

bool i596_rx_has_pending(const NicDev* self) { return rx_done(*reinterpret_cast<const NicIntel82596*>(self)); }

// The frame is copied out of the window, so its descriptor goes back to the chip at once, as the end of the list.
bool i596_rx_pop(NicDev* self, const volatile uint8_t** frame_out, uint32_t* len_out, uint32_t* token_out) {
    auto* d = reinterpret_cast<NicIntel82596*>(self);
    while (rx_done(*d)) {
        const uint32_t rfd = rfd_off(d->rx_head), prev = rfd_off((d->rx_head + kRxCount - 1u) % kRxCount);
        const uint16_t status = d->r16(rfd + kCbStatus);
        const uint32_t len = d->r16(rfd + kCbCount) & kCountMask;
        const bool good = (status & kOk) && len >= kEthHeader && len <= kDataSize;
        if (good) get_data(*d, d->rx_frame, rfd + kCbData, len);

        d->w16(rfd + kCbStatus, 0u);
        d->w16(rfd + kCbCount, 0u);
        d->w16(rfd + kCbCmd, kCmdEl);
        d->w16(prev + kCbCmd, 0u);
        const uint32_t token = d->rx_head;
        d->rx_head = (d->rx_head + 1u) % kRxCount;
        if (good) {
            *frame_out = d->rx_frame;
            *len_out = len;
            *token_out = token;
            return true;
        }
    }
    resume_rx(*d);
    return false;
}

void i596_rx_repost(NicDev* self, uint32_t /*token*/) {
    ++self->rx_reposted;
    resume_rx(*reinterpret_cast<const NicIntel82596*>(self));
}

// The board latches the interrupt: clear the latch first, so that a cause after the acknowledge sets it again.
void i596_ack_irq(NicDev* self) {
    auto* d = reinterpret_cast<NicIntel82596*>(self);
    d->reg_w(kRegIrqClr, 0u);
    wait_scb(*d);
    const uint16_t status = d->r16(kOffScb + kScbStatus);
    if (status & kStatAck) scb_cmd(*d, status & kStatAck);
    if (status & kStatRnr) ++self->rx_overflows;
    i596_tx_poll(self);
    resume_rx(*d);
}

// Configure runs on the command unit, which the frame in flight has to leave first.
int32_t i596_set_promisc(NicDev* self, abi::IoRing& ring, bool on) {
    auto* d = reinterpret_cast<NicIntel82596*>(self);
    if (d->tx_busy && !wait_for(&ring, kSpinFrame, [&] { i596_tx_poll(self); return !d->tx_busy; })) return abi::kErrBusy;
    d->promisc = on;
    return configure(*d, ring) ? abi::kErrOk : abi::kErrIo;
}

void i596_stop(NicDev* self, abi::IoRing& ring) {
    auto* d = reinterpret_cast<NicIntel82596*>(self);
    port(*d, ring, kPortReset);
    d->reg_w(kRegIrqClr, 0u);
    d->tx_busy = false;
    usr::free(d->rx_frame);
    d->rx_frame = nullptr;
}

// One frame to the own address through the internal loopback of the chip: command unit, receive unit and DMA.
const char* loopback_test(NicIntel82596& d, abi::IoRing& ring) {
    uint8_t frame[kEthMinFrame];
    for (uint32_t i = 0; i < 6u; ++i) frame[i] = frame[6u + i] = d.base.mac[i];
    frame[12] = static_cast<uint8_t>(kTestType >> 8);
    frame[13] = static_cast<uint8_t>(kTestType);
    for (uint32_t i = kEthHeader; i < sizeof(frame); ++i) frame[i] = static_cast<uint8_t>(i * 7u + 1u);

    start_tx(d, frame, sizeof(frame));
    if (!wait_for(&ring, kSpinShort, [&] { i596_tx_poll(&d.base); return !d.tx_busy; })) return "transmit timeout";
    if (!(d.r16(kOffTx + kCbStatus) & kOk)) return "transmit error";
    if (!wait_for(&ring, kSpinShort, [&] { return rx_done(d); })) return "no frame received";

    const volatile uint8_t* got = nullptr;
    uint32_t len = 0, token = 0;
    if (!i596_rx_pop(&d.base, &got, &len, &token)) return "receive error";
    i596_rx_repost(&d.base, token);
    if (len != sizeof(frame)) return "received length differs";
    for (uint32_t i = 0; i < len; ++i)
        if (got[i] != frame[i]) return "received data differs";
    return nullptr;
}

} // namespace

NicDev* probe_intel_82596(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (!dev.mmio_va || dev.mmio_size < kRegIrqClr + 4u) return nullptr;

    NicProbe<NicIntel82596> probe(ring);
    if (!probe.dev) return nullptr;
    NicIntel82596& d = *probe.dev;
    d.regs = static_cast<uintptr_t>(dev.mmio_va);

    const bool mac_ok = nic_mac_valid(dev.mac);
    if (mac_ok) __builtin_memcpy(d.base.mac, dev.mac, sizeof(d.base.mac));
    else nic_set_fallback_mac(d.base.mac, 0x96u);

    // Contiguous, and mapped uncached: the chip reads and writes it while the driver runs.
    uint64_t pa = 0;
    d.shm = reinterpret_cast<uint8_t*>(nic_dma_alloc(&d.base, ring, 2u * kChipSize, &pa, kDma32, true));
    d.rx_frame = static_cast<uint8_t*>(usr::malloc(kDataSize));
    if (!d.shm || !d.rx_frame) {
        usr::free(d.rx_frame);
        return nullptr;
    }
    d.chip_base = static_cast<uint32_t>(pa >> 1);

    d.loopback = true;
    const char* err = hw_init(d, ring);
    const char* test = err ? nullptr : loopback_test(d, ring);
    d.loopback = false;
    // a failed test may leave a command behind: start over
    if (!err) err = test ? hw_init(d, ring) : configure(d, ring) ? nullptr : "configure failed";
    if (err) {
        usr::KlogLine(ring).s("intel-82596: ").s(err).s(", SCB status ").x(d.r16(kOffScb + kScbStatus), 4);
        i596_stop(&d.base, ring);
        return nullptr;
    }
    if (dev.irq != 0u) (void)nic_claim_irq(&d.base, ring, dev.irq);

    d.base.name = "intel-82596";
    d.base.rx_ring_size = kRxCount;
    d.base.tx_frame = i596_tx_frame;
    d.base.tx_poll = i596_tx_poll;
    d.base.rx_has_pending = i596_rx_has_pending;
    d.base.rx_pop = i596_rx_pop;
    d.base.rx_repost = i596_rx_repost;
    d.base.ack_irq = i596_ack_irq;
    d.base.set_promisc = i596_set_promisc;
    d.base.stop = i596_stop;

    usr::KlogLine(ring).s("intel-82596: ").s(mac_ok ? "" : "invalid NVRAM address, ").s("loopback test ")
        .s(test ? "failed: " : "passed").s(test ? test : "");
    return probe.done();
}

} // namespace net
