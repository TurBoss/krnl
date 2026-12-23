// Qualcomm Adreno 7xx GMU host firmware interface (HFI): shared memory queues and messages
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/qcom-adreno/hfi.h"

#include "abi/endian.h"

namespace fb::adreno::hfi {

uint32_t Queues::ld(uint32_t dword) const {
    return abi::le32_to_cpu(__atomic_load_n(reinterpret_cast<const uint32_t*>(base_) + dword, __ATOMIC_ACQUIRE));
}

void Queues::st(uint32_t dword, uint32_t v) {
    __atomic_store_n(reinterpret_cast<uint32_t*>(base_) + dword, abi::cpu_to_le32(v), __ATOMIC_RELEASE);
}

uint32_t Queues::qhdr(Queue q, QhdrField f) const { return ld(qhdr_dword(q, f)); }
void Queues::set_qhdr(Queue q, QhdrField f, uint32_t v) { st(qhdr_dword(q, f), v); }
uint32_t Queues::data(Queue q, uint32_t i) const { return ld(data_dword(q, i % kQueueDwords)); }
void Queues::set_data(Queue q, uint32_t i, uint32_t v) { st(data_dword(q, i % kQueueDwords), v); }

void Queues::init() {
    for (uint32_t i = 0; i < kBufferBytes / 4; ++i) st(i, 0);
    // a6xx_hfi_init(): version 0; Linux stores the table size in bytes although the field is described as dwords
    st(0, 0);
    st(1, (kTableDwords + kQueueCount * kQueueHeaderDwords) * 4);
    st(2, kTableDwords);
    st(3, kQueueHeaderDwords);
    st(4, kQueueCount);
    st(5, kQueueCount);
    for (uint32_t q = 0; q < kQueueCount; ++q) {
        const Queue id = static_cast<Queue>(q);
        set_qhdr(id, kQStatus, 1);
        set_qhdr(id, kQIova, iova_ + kQueueBytes * (1 + q));
        set_qhdr(id, kQType, (10u << 8) | q);
        set_qhdr(id, kQSize, kQueueDwords);
        set_qhdr(id, kQRxWatermark, 1);
        set_qhdr(id, kQTxWatermark, 1);
        set_qhdr(id, kQRxRequest, 1);
    }
}

void Queues::reset_indices() {
    for (uint32_t q = 0; q < kQueueCount; ++q) {
        set_qhdr(static_cast<Queue>(q), kQReadIndex, 0);
        set_qhdr(static_cast<Queue>(q), kQWriteIndex, 0);
    }
}

bool Queues::empty(Queue q) const { return qhdr(q, kQReadIndex) == qhdr(q, kQWriteIndex); }

bool Queues::write(Queue q, const uint32_t* msg, uint32_t dwords) {
    const uint32_t size = qhdr(q, kQSize);
    uint32_t wr = qhdr(q, kQWriteIndex);
    const uint32_t rd = qhdr(q, kQReadIndex);
    if (size != kQueueDwords || wr >= size || rd >= size) return false;
    // The padding to the next multiple of four dwords needs room as well
    const uint32_t padded = (dwords + 3u) & ~3u;
    const uint32_t space = (rd - wr - 1u) & (size - 1u);
    if (!dwords || padded > space) {
        set_qhdr(q, kQDropped, qhdr(q, kQDropped) + 1);
        return false;
    }
    for (uint32_t i = 0; i < dwords; ++i, wr = (wr + 1) % size) set_data(q, wr, msg[i]);
    for (; wr % 4; wr = (wr + 1) % size) set_data(q, wr, kPadCookie);
    set_qhdr(q, kQWriteIndex, wr);
    return true;
}

uint32_t Queues::read(Queue q, uint32_t* out, uint32_t cap) {
    const uint32_t size = qhdr(q, kQSize);
    uint32_t rd = qhdr(q, kQReadIndex);
    if (size != kQueueDwords || rd >= size) return 0;
    if (rd == qhdr(q, kQWriteIndex)) {
        set_qhdr(q, kQRxRequest, 1);
        return 0;
    }
    const uint32_t n = header_dwords(data(q, rd));
    if (n > cap) return n;
    if (!n) {
        // A zero sized header cannot be skipped reliably: drop what is queued
        set_qhdr(q, kQReadIndex, qhdr(q, kQWriteIndex));
        return 0;
    }
    for (uint32_t i = 0; i < n; ++i, rd = (rd + 1) % size) out[i] = data(q, rd);
    rd = ((rd + 3u) & ~3u) % size;
    set_qhdr(q, kQReadIndex, rd);
    return n;
}

void build_perf_table(uint32_t* out, const PerfLevel* gx, uint32_t gx_count, const PerfLevel* cx, uint32_t cx_count) {
    for (uint32_t i = 1; i < kPerfTableDwords; ++i) out[i] = 0;
    if (gx_count > kPerfGxLevels) gx_count = kPerfGxLevels;
    if (cx_count > kPerfCxLevels) cx_count = kPerfCxLevels;
    out[1] = gx_count;
    out[2] = cx_count;
    uint32_t* p = out + 3;
    for (uint32_t i = 0; i < kPerfGxLevels; ++i, p += 3) {
        if (i >= gx_count) continue;
        p[0] = gx[i].vote;
        p[1] = 0xffffffffu; // ACD level per vote: none, ACD goes in its own message
        p[2] = gx[i].freq_khz;
    }
    for (uint32_t i = 0; i < cx_count; ++i, p += 2) {
        p[0] = cx[i].vote;
        p[1] = cx[i].freq_khz;
    }
}

void build_bw_table(uint32_t* out, const BwTable& t) {
    uint32_t* p = out + 1;
    *p++ = t.levels;
    *p++ = t.cnoc_cmds;
    *p++ = t.ddr_cmds;
    *p++ = t.cnoc_wait;
    *p++ = t.ddr_wait;
    for (uint32_t i = 0; i < kBwCnocCmds; ++i) *p++ = t.cnoc_addr[i];
    for (uint32_t l = 0; l < kBwCnocLevels; ++l)
        for (uint32_t i = 0; i < kBwCnocCmds; ++i) *p++ = t.cnoc_data[l][i];
    for (uint32_t i = 0; i < kBwDdrCmds; ++i) *p++ = t.ddr_addr[i];
    for (uint32_t l = 0; l < kBwDdrLevels; ++l)
        for (uint32_t i = 0; i < kBwDdrCmds; ++i) *p++ = t.ddr_data[l][i];
}

void build_feature_ctrl(uint32_t* out, uint32_t feature, uint32_t enable, uint32_t data) {
    out[1] = feature;
    out[2] = enable;
    out[3] = data;
}

void build_gx_bw_perf_vote(uint32_t* out, uint32_t freq_index, uint32_t bw_index) {
    out[1] = 1; // blocking acknowledgement
    out[2] = freq_index;
    out[3] = bw_index;
}

} // namespace fb::adreno::hfi
