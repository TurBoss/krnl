// Broadcom SDPCM: frames with flow control over SDIO function 2
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/brcmfmac/sdio_bus.h"

namespace net::brcm {
namespace {

using namespace usr;

constexpr uint32_t kFirstRead = 64u, kBlock = 512u; // Linux brcmfmac/sdio.c:298,54
constexpr uint32_t kReadBurst = 64u, kMaxErrors = 8u, kIdleUs = 100'000u, kSpinUs = 500u, kAskUs = 20'000u;

uint32_t round_up(uint32_t n) {
    const uint32_t to = n > kBlock ? kBlock : 4u;
    return (n + to - 1u) & ~(to - 1u);
}

} // namespace

SdpcmFrame* SdpcmBus::make_frame(SdpcmChannel channel, uint32_t len) {
    const uint32_t room = round_up(kHeaderBytes + len);
    auto* f = static_cast<SdpcmFrame*>(usr::malloc(sizeof(SdpcmFrame) + room));
    if (!f) return nullptr;
    *f = SdpcmFrame{nullptr, room, kHeaderBytes, len, channel, 0};
    __builtin_memset(f->bytes(), 0, room);
    return f;
}

// The first frame has number 255, which is the one credit there is before the chip has granted any (sdio.c:4473).
void SdpcmBus::restart() {
    rx.clear();
    tx_.clear();
    control_.clear();
    tx_seq_ = 0xFFu;
    tx_max_ = rx_seq_ = held_priorities_ = 0;
    errors_ = 0;
    held_ = wait_resend_ = control_waits_ = stopped_ = false;
    more_ = true;
    clock_held_ = true;
    used_us_ = clock_us(ring_);
}

uint32_t SdpcmBus::credits() const {
    const uint8_t n = static_cast<uint8_t>(tx_max_ - tx_seq_);
    return n & 0x80u ? 0u : n;
}

bool SdpcmBus::pending() {
    if (stopped_) return false;
    if (more_ && rx.size() < kQueueFrames) return true;
    const SdioHost* host = chip.card().host();
    return host->irq ? host->card_irq() : chip.card().irq_pending(1u << 1 | 1u << 2);
}

bool SdpcmBus::wake() {
    if (stopped_) return false;
    used_us_ = clock_us(ring_);
    if (!chip.clock(true)) return failed(), false;
    clock_held_ = true;
    return true;
}

void SdpcmBus::idle() {
    if (!clock_held_ || stopped_ || clock_us(ring_) - used_us_ < kIdleUs) return;
    if (chip.clock(false)) clock_held_ = false;
    else failed();
}

void SdpcmBus::failed() {
    if (++errors_ >= kMaxErrors) stopped_ = true;
}

void SdpcmBus::host_mail() {
    uint32_t mail = 0;
    if (!chip.sd_read(kSdToHostMailboxData, &mail) || !chip.sd_write(kSdToSbMailbox, kSbMailAck)) return failed();
    if (mail & kHostMailHalt) stopped_ = true;
    if (mail & kHostMailNakHandled) {
        wait_resend_ = false;
        more_ = true;
    }
    if (mail & kHostMailFlow) held_priorities_ = static_cast<uint8_t>(mail >> 24);
}

// brcmf_sdio_dpc, sdio.c:2587. False once there is nothing new.
bool SdpcmBus::read_status() {
    uint32_t st = 0;
    if (!chip.sd_read(kSdIntStatus, &st)) return failed(), false;
    errors_ = 0;
    st &= kHostIntMask;
    if (!st) return false;
    held_ = st & kIntFcState;
    if (!chip.sd_write(kSdIntStatus, st)) return failed(), false;
    if (st & kIntFcChange) { // the state may have changed again meanwhile
        uint32_t now = 0;
        if (!chip.sd_write(kSdIntStatus, kIntFcChange) || !chip.sd_read(kSdIntStatus, &now)) return failed(), false;
        held_ = now & (kIntFcState | kIntFcChange);
        st |= now & kHostIntMask;
    }
    if (st & kIntHostMail) host_mail();
    if (st & kIntFrame) more_ = true;
    return true;
}

void SdpcmBus::service() {
    if (!wake()) return;
    for (uint32_t round = 0; round < 8u && !stopped_; ++round) {
        const bool news = read_status();
        if (more_ && !wait_resend_ && !stopped_) more_ = read_frames();
        if (!news) break;
    }
    send_queue();
}

// True while there may be more.
bool SdpcmBus::read_frames() {
    for (uint32_t i = 0; i < kReadBurst; ++i) {
        if (rx.size() >= kQueueFrames && !control_waits_) return true;
        if (!read_frame()) return false;
    }
    return true;
}

// brcmf_sdio_rxfail and brcmf_sdio_rxskip, sdio.c:1106; `again`: the chip repeats the frame
bool SdpcmBus::bad_frame(bool abort, bool again) {
    ++rx_errors;
    SdioCard& card = chip.card();
    if (abort) {
        failed();
        (void)card.write8(0, sdio::kAbort, 2u);
    }
    (void)card.write8(1, kSbFrameCtrl, kReadTerminate);
    for (uint32_t i = 0; i < 0xFFFFu; ++i) {
        uint8_t low = 0, high = 0;
        if (!card.read8(1, kSbReadCountLow + 1u, &high) || !card.read8(1, kSbReadCountLow, &low)) {
            failed();
            break;
        }
        if (!low && !high) break;
    }
    if (again && chip.sd_write(kSdToSbMailbox, kSbMailNak)) wait_resend_ = true;
    return false;
}

bool SdpcmBus::read_frame() {
    uint8_t head[kFirstRead];
    if (!chip.read_frame(head, sizeof(head))) return bad_frame(true, true);
    const uint16_t len = abi::rd_le16(head), check = abi::rd_le16(head + 2u);
    if (!len && !check) return false;
    if (static_cast<uint16_t>(len ^ check) != 0xFFFFu || len < kHeaderBytes) return bad_frame(false, false);
    const uint8_t seq = head[4], start = head[7];
    const auto channel = static_cast<SdpcmChannel>(head[5] & 0xFu);
    if (start < kHeaderBytes || start > len || (len > kMaxData && channel != SdpcmChannel::kControl)) return bad_frame(false, false);
    if (seq != rx_seq_) ++rx_errors;
    rx_seq_ = static_cast<uint8_t>(seq + 1u);
    held_priorities_ = head[8];
    tx_max_ = static_cast<uint8_t>(head[9] - tx_seq_) > 0x40u ? static_cast<uint8_t>(tx_seq_ + 2u) : head[9];

    const uint32_t rest = len > kFirstRead ? round_up(len - kFirstRead) : 0u;
    auto* f = static_cast<SdpcmFrame*>(usr::malloc(sizeof(SdpcmFrame) + kFirstRead + rest));
    if (!f) return ++rx_dropped, bad_frame(false, false), true;
    *f = SdpcmFrame{nullptr, kFirstRead + rest, start, static_cast<uint32_t>(len - start), channel, 0};
    __builtin_memcpy(f->bytes(), head, kFirstRead);
    if (rest && !chip.read_frame(f->bytes() + kFirstRead, rest)) {
        usr::free(f);
        return bad_frame(true, true);
    }
    if (channel == SdpcmChannel::kControl) {
        control_.push(f);
    } else if (channel <= SdpcmChannel::kData && f->len && (rx.size() < 2u * kQueueFrames || channel == SdpcmChannel::kEvent)) {
        rx.push(f);
    } else {
        // an empty one only carries credits; superframes are turned off
        if (f->len) ++rx_dropped;
        usr::free(f);
    }
    return true;
}

bool SdpcmBus::write_frame(SdpcmFrame* f) {
    uint8_t* p = f->bytes();
    const auto len = static_cast<uint16_t>(kHeaderBytes + f->len);
    abi::wr_le16(p, len);
    abi::wr_le16(p + 2u, static_cast<uint16_t>(~len));
    p[4] = tx_seq_;
    p[5] = static_cast<uint8_t>(f->channel);
    p[6] = 0;
    p[7] = static_cast<uint8_t>(kHeaderBytes);
    abi::wr_le32(p + 8u, 0u);
    if (chip.write_frame(p, f->room)) {
        ++tx_seq_;
        return true;
    }
    // brcmf_sdio_txfail, sdio.c:2205
    ++tx_errors;
    failed();
    SdioCard& card = chip.card();
    (void)card.write8(0, sdio::kAbort, 2u);
    (void)card.write8(1, kSbFrameCtrl, kWriteTerminate);
    for (uint32_t i = 0; i < 3u; ++i) {
        uint8_t low = 0, high = 0;
        if (card.read8(1, kSbWriteCountLow + 1u, &high) && card.read8(1, kSbWriteCountLow, &low) && !low && !high) break;
    }
    return false;
}

void SdpcmBus::send_queue() {
    while (!stopped_ && !held_ && !control_waits_ && credits() && tx_.front()) {
        const uint8_t prio = tx_.front()->priority & 7u; // best effort goes above "none", brcmf_map_prio_to_prec
        if (held_priorities_ >> (prio == 0u || prio == 2u ? prio ^ 2u : prio) & 1u) return;
        SdpcmFrame* f = tx_.pop();
        (void)write_frame(f);
        usr::free(f);
    }
}

bool SdpcmBus::send_data(SdpcmFrame* f) {
    if (stopped_ || tx_.size() >= kQueueFrames) {
        usr::free(f);
        return false;
    }
    tx_.push(f);
    if (!wake()) return false;
    if (!credits()) service();
    else send_queue();
    return true;
}

template <class Done> bool SdpcmBus::wait(uint32_t ms, Done done) {
    const uint64_t start = clock_us(ring_);
    while (!done()) {
        if (stopped_) return false;
        const uint64_t used = clock_us(ring_) - start;
        if (used >= ms * 1000ull) return false;
        // now and then also without an interrupt, should one have been lost
        if (pending() || (used > kAskUs && chip.card().irq_pending(1u << 1 | 1u << 2))) service();
        else if (used > kSpinUs) sleep_ms(ring_, 1u);
    }
    return true;
}

bool SdpcmBus::send_control(SdpcmFrame* f, uint32_t ms) {
    control_waits_ = true;
    bool ok = wake() && wait(ms, [&] { return credits() != 0; });
    if (ok) {
        ok = false;
        for (uint32_t i = 0; i < 3u && !ok && !stopped_; ++i) ok = write_frame(f);
    }
    control_waits_ = ok;
    return ok;
}

SdpcmFrame* SdpcmBus::wait_control(uint32_t ms) {
    control_waits_ = true;
    (void)wait(ms, [&] { return control_.front() != nullptr; });
    control_waits_ = false;
    return control_.pop();
}

bool SdpcmBus::drain(uint32_t ms) {
    return wait(ms, [&] {
        if (tx_.front() && wake()) send_queue();
        return !tx_.front();
    });
}

} // namespace net::brcm
