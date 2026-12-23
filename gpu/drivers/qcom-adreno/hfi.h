// Qualcomm Adreno 7xx GMU host firmware interface (HFI): shared memory queues and messages
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

// Layout and protocol as Linux drives the a7xx GMU (drm/msm adreno/a6xx_hfi.c, a6xx_hfi.h): a queue table header
// and three queue headers in the first 4 KiB, then a 4 KiB ring of dwords per queue.
namespace fb::adreno::hfi {

constexpr uint32_t kQueueCount = 3;
constexpr uint32_t kQueueBytes = 4096;
constexpr uint32_t kQueueDwords = kQueueBytes / 4;
constexpr uint32_t kBufferBytes = kQueueBytes * (1 + kQueueCount);
constexpr uint32_t kTableDwords = 6;
constexpr uint32_t kQueueHeaderDwords = 12;
enum Queue : uint32_t { kCommand = 0, kResponse = 1, kDebug = 2 };

// Queue header dword indices
enum QhdrField : uint32_t {
    kQStatus, kQIova, kQType, kQSize, kQMsgSize, kQDropped, kQRxWatermark, kQTxWatermark, kQRxRequest, kQTxRequest,
    kQReadIndex, kQWriteIndex,
};

constexpr uint32_t kPadCookie = 0xfafafafau;

// Message IDs (host to GMU) and replies
enum Msg : uint32_t {
    kH2fInit = 0,
    kH2fFwVersion = 1,
    kH2fBwTable = 3,
    kH2fPerfTable = 4,
    kH2fTest = 5,
    kH2fAcd = 7,
    kH2fStart = 10,
    kH2fFeatureCtrl = 11,
    kH2fCoreFwStart = 14,
    kH2fTable = 15,
    kH2fGxBwPerfVote = 30,
    kH2fPrepareSlumber = 33,
    kF2hError = 100,
    kF2hAck = 126,
};
enum MsgType : uint32_t { kTypeCmd = 0, kTypeAck = 1 };
enum Feature : uint32_t { kFeatureIfpc = 9, kFeatureAcd = 12 };

constexpr uint32_t header(uint32_t id, uint32_t dwords, uint32_t seq, uint32_t type = kTypeCmd) {
    return ((seq & 0xfffu) << 20) | ((type & 0xfu) << 16) | ((dwords & 0xffu) << 8) | (id & 0xffu);
}
constexpr uint32_t header_id(uint32_t h) { return h & 0xffu; }
constexpr uint32_t header_dwords(uint32_t h) { return (h >> 8) & 0xffu; }
constexpr uint32_t header_seq(uint32_t h) { return (h >> 20) & 0xfffu; }

// Response: header, header of the acknowledged command, error code, payload
constexpr uint32_t kResponsePayload = 16;
constexpr uint32_t kResponseDwords = 3 + kResponsePayload;

// Fixed message sizes in dwords, including the header
constexpr uint32_t kPerfGxLevels = 16, kPerfCxLevels = 4;
constexpr uint32_t kPerfTableDwords = 3 + kPerfGxLevels * 3 + kPerfCxLevels * 2;
constexpr uint32_t kBwCnocCmds = 6, kBwCnocLevels = 2, kBwDdrCmds = 8, kBwDdrLevels = 16;
constexpr uint32_t kBwTableDwords = 6 + kBwCnocCmds + kBwCnocCmds * kBwCnocLevels + kBwDdrCmds + kBwDdrCmds * kBwDdrLevels;
constexpr uint32_t kFeatureCtrlDwords = 4;
constexpr uint32_t kGxBwPerfVoteDwords = 4;
constexpr uint32_t kPrepSlumberDwords = 3;
constexpr uint32_t kAcdTableDwords = 5 + kPerfGxLevels * 2;

// The HFI buffer as shared with the GMU. All words are little endian.
class Queues {
public:
    Queues() = default;
    Queues(uint8_t* cpu, uint32_t iova) : base_(cpu), iova_(iova) {}
    void init();
    void reset_indices();
    // Appends one message; false when it does not fit (the GMU's dropped counter is raised like Linux does)
    bool write(Queue q, const uint32_t* msg, uint32_t dwords);
    // Pops one message into out; 0 when empty, > cap when the header claims more than cap dwords (nothing popped)
    uint32_t read(Queue q, uint32_t* out, uint32_t cap);
    bool empty(Queue q) const;
    uint32_t qhdr(Queue q, QhdrField f) const;
    void set_qhdr(Queue q, QhdrField f, uint32_t v);
    uint32_t data(Queue q, uint32_t i) const;
    void set_data(Queue q, uint32_t i, uint32_t v);
    uint8_t* cpu() const { return base_; }
    uint32_t iova() const { return iova_; }

private:
    uint32_t ld(uint32_t dword) const;
    void st(uint32_t dword, uint32_t v);
    static uint32_t qhdr_dword(Queue q, QhdrField f) { return kTableDwords + q * kQueueHeaderDwords + f; }
    static uint32_t data_dword(Queue q, uint32_t i) { return (kQueueBytes / 4) * (1 + q) + i; }

    uint8_t* base_ = nullptr;
    uint32_t iova_ = 0;
};

struct PerfLevel {
    uint32_t vote = 0;
    uint32_t freq_khz = 0;
};

struct BwTable {
    uint32_t levels = 0;
    uint32_t cnoc_cmds = 0, ddr_cmds = 0;
    uint32_t cnoc_wait = 0, ddr_wait = 0;
    uint32_t cnoc_addr[kBwCnocCmds]{};
    uint32_t cnoc_data[kBwCnocLevels][kBwCnocCmds]{};
    uint32_t ddr_addr[kBwDdrCmds]{};
    uint32_t ddr_data[kBwDdrLevels][kBwDdrCmds]{};
};

// Message bodies after the header dword (out[0] is left for the header)
void build_perf_table(uint32_t* out, const PerfLevel* gx, uint32_t gx_count, const PerfLevel* cx, uint32_t cx_count);
void build_bw_table(uint32_t* out, const BwTable& t);
void build_feature_ctrl(uint32_t* out, uint32_t feature, uint32_t enable, uint32_t data);
void build_gx_bw_perf_vote(uint32_t* out, uint32_t freq_index, uint32_t bw_index);

} // namespace fb::adreno::hfi
