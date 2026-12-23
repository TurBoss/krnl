// Host-test replacement for the intel-xe mmio.h: register, GSM, sleep and log access go to the DG1 simulator
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "abi/ring.h"
#include "common/ring_client.h"
#include <stddef.h>
#include <stdint.h>

namespace fb::xe {

uint32_t sim_rd(uint32_t reg);
void sim_wr(uint32_t reg, uint32_t v);
void sim_wr64(uint32_t off, uint64_t v);
void sim_sleep(uint32_t ms);
void sim_log(const char* msg, size_t len);
uint8_t* sim_dma_alloc(uint32_t pages, uint64_t* bus, uint32_t* handle);
void sim_dma_free(uint32_t handle);

class Mmio {
public:
    constexpr Mmio() = default;
    explicit Mmio(volatile uint8_t*) {}

    [[nodiscard]] uint32_t rd(uint32_t reg) const { return sim_rd(reg); }
    void wr(uint32_t reg, uint32_t v) const { sim_wr(reg, v); }
    void wr64(uint32_t off, uint64_t v) const { sim_wr64(off, v); }
    [[nodiscard]] uint64_t rd64(uint32_t off) const { return rd(off) | static_cast<uint64_t>(rd(off + 4)) << 32; }
};

class Sys {
public:
    void init(abi::IoRing*) {}
    void yield() const {}
    void still_working() const {}
    static inline bool stop = false;
    bool stopping() const { return stop; }
    static inline int32_t keep = -1; // what the driver asked for last
    int32_t dma_keep(uint32_t, bool k) const { return keep = k, 0; }
    static inline uint64_t us = 1;
    uint64_t now_us() const { return us += 30; }
    uint8_t* dma_alloc(uint32_t pages, uint64_t* bus, uint32_t* handle = nullptr) const { return sim_dma_alloc(pages, bus, handle); }
    void dma_free(uint32_t handle) const { sim_dma_free(handle); }
    static inline uint64_t ram = 8ull << 30;
    uint64_t ram_bytes() const { return ram; }
    void sleep_ms(uint32_t ms) const { us += uint64_t{ms ? ms : 1} * 1000, sim_sleep(ms ? ms : 1); }
    void log(const char* msg, size_t len) const { sim_log(msg, len); }
};

} // namespace fb::xe
