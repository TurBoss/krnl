// Broadcom SDPCM: frames with flow control over SDIO function 2
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/brcmfmac/sdio_chip.h"

namespace net::brcm {

enum class SdpcmChannel : uint8_t { kControl = 0, kEvent = 1, kData = 2, kGlom = 3 };

// One allocation: this header and `room` bytes, in which the frame can start later.
struct SdpcmFrame {
    SdpcmFrame* next;
    uint32_t room, start, len;
    SdpcmChannel channel;
    uint8_t priority;

    uint8_t* bytes() { return reinterpret_cast<uint8_t*>(this + 1); }
    uint8_t* data() { return bytes() + start; }
};

class SdpcmQueue {
public:
    SdpcmQueue() = default;
    SdpcmQueue(const SdpcmQueue&) = delete;
    SdpcmQueue& operator=(const SdpcmQueue&) = delete;
    ~SdpcmQueue() { clear(); }

    void push(SdpcmFrame* f) {
        f->next = nullptr;
        *(tail_ ? &tail_->next : &head_) = f;
        tail_ = f;
        ++size_;
    }
    SdpcmFrame* pop() {
        SdpcmFrame* f = head_;
        if (!f) return nullptr;
        head_ = f->next;
        if (!head_) tail_ = nullptr;
        --size_;
        return f;
    }
    void clear() { while (SdpcmFrame* f = pop()) usr::free(f); }
    SdpcmFrame* front() const { return head_; }
    uint32_t size() const { return size_; }

private:
    SdpcmFrame *head_ = nullptr, *tail_ = nullptr;
    uint32_t size_ = 0;
};

class SdpcmBus {
public:
    static constexpr uint32_t kHeaderBytes = 12u, kMaxData = 2048u;
    static constexpr uint32_t kQueueFrames = 256u; // of data, in each direction

    explicit SdpcmBus(abi::IoRing& ring) : chip(ring), ring_(ring) {}

    // Before the first frame of a firmware that has just started
    void restart();
    bool pending();
    // Reads what the chip has, then sends what it takes.
    void service();
    // Gives the clock of the chip back after a while without work.
    void idle();
    bool stopped() const { return stopped_; }
    bool clock_held() const { return clock_held_; }

    // A frame to fill in; its header is written when it is sent. Free with usr::free.
    static SdpcmFrame* make_frame(SdpcmChannel channel, uint32_t len);
    bool send_data(SdpcmFrame* f); // takes the frame
    bool send_control(SdpcmFrame* f, uint32_t ms); // keeps it
    SdpcmFrame* wait_control(uint32_t ms);
    bool drain(uint32_t ms); // sends all data
    uint32_t unsent() const { return tx_.size(); }

    SdioChip chip;
    SdpcmQueue rx; // events and data

    uint32_t rx_errors = 0, tx_errors = 0, rx_dropped = 0;

private:
    bool wake();
    void failed();
    bool read_status();
    void host_mail();
    bool read_frames();
    bool read_frame();
    bool bad_frame(bool abort, bool again);
    bool write_frame(SdpcmFrame* f);
    void send_queue();
    uint32_t credits() const;
    template <class Done> bool wait(uint32_t ms, Done done);

    abi::IoRing& ring_;
    SdpcmQueue tx_, control_;
    uint64_t used_us_ = 0;
    uint32_t errors_ = 0;
    uint8_t tx_seq_ = 0xFFu, tx_max_ = 0, rx_seq_ = 0;
    uint8_t held_priorities_ = 0;
    bool held_ = false, wait_resend_ = false, more_ = false, control_waits_ = false;
    bool clock_held_ = false, stopped_ = false;
};

} // namespace net::brcm
