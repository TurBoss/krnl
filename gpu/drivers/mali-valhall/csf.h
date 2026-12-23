// Arm Mali CSF firmware: image format and the global, group (CSG) and stream (CS) interfaces with their request/ack protocol
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"
#include "common/vec.h"

namespace fb::valhall::csf {

// Image header and entries (panthor_fw.c: panthor_fw_binary_hdr, panthor_fw_load_entry)
constexpr uint32_t kImageMagic = 0xC3F13A6Eu;
constexpr uint32_t kImageHeaderBytes = 20;
constexpr uint32_t kEntryInterface = 0, kEntryConfig = 1, kEntryFutfTest = 2, kEntryTraceBuffer = 3,
                   kEntryTimelineMetadata = 4, kEntryBuildInfo = 6;
constexpr uint32_t kEntryOptional = 1u << 31;

// Interface entry flags
constexpr uint32_t kSecRead = 1u << 0, kSecWrite = 1u << 1, kSecExec = 1u << 2;
constexpr uint32_t kSecCacheMask = 3u << 3, kSecCacheCached = 1u << 3;
constexpr uint32_t kSecProtected = 1u << 5, kSecShared = 1u << 30, kSecZero = 1u << 31;
constexpr uint32_t kSecKnown = kSecRead | kSecWrite | kSecExec | kSecCacheMask | kSecProtected | kSecShared | kSecZero;

// The shared section with the interfaces starts the region of MCU addresses for host memory (panthor_fw.c).
constexpr uint32_t kSharedRegionStart = 0x04000000u, kSharedRegionBytes = 0x04000000u;

struct Section {
    uint32_t flags = 0;
    uint32_t va = 0, va_end = 0;     // MCU addresses, page aligned
    uint32_t data = 0, data_end = 0; // initial contents in the image
    uint32_t name = 0, name_len = 0; // within the image
    uint32_t bytes() const { return va_end - va; }
};

struct Image {
    uint8_t major = 0, minor = 0;
    uint32_t version_hash = 0;
    usr::Vec<Section> sections;
    int32_t shared = -1;              // index of the section at kSharedRegionStart
    uint32_t build_info = 0, build_info_len = 0; // "git_sha: ..." text, if any
};

enum class ImageError : uint8_t { kNone, kShort, kMagic, kVersion, kTruncated, kEntry, kSection, kFlags, kNoShared, kMemory };

// Parses and checks an image of the given size; page is the MCU page size (4096).
inline ImageError parse_image(const uint8_t* p, size_t n, Image& out, uint32_t page = 4096u) {
    out = Image{};
    if (n < kImageHeaderBytes) return ImageError::kShort;
    if (abi::rd_le32(p) != kImageMagic) return ImageError::kMagic;
    out.minor = p[4], out.major = p[5];
    out.version_hash = abi::rd_le32(p + 8);
    if (out.major != 0) return ImageError::kVersion;
    const uint32_t size = abi::rd_le32(p + 16);
    if (size > n || size < kImageHeaderBytes) return ImageError::kTruncated;
    for (size_t off = kImageHeaderBytes; off < size;) {
        if (size - off < 4) return ImageError::kEntry;
        const uint32_t ehdr = abi::rd_le32(p + off), type = ehdr & 0xFFu, ebytes = (ehdr >> 8) & 0xFFu;
        if ((off & 3u) || (ebytes & 3u) || ebytes < 4 || ebytes > size - off) return ImageError::kEntry;
        const uint8_t* e = p + off + 4;
        const uint32_t elen = ebytes - 4;
        off += ebytes;
        if (type == kEntryInterface) {
            if (elen < 20) return ImageError::kSection;
            Section s;
            s.flags = abi::rd_le32(e), s.va = abi::rd_le32(e + 4), s.va_end = abi::rd_le32(e + 8);
            s.data = abi::rd_le32(e + 12), s.data_end = abi::rd_le32(e + 16);
            s.name = uint32_t(e + 20 - p), s.name_len = elen - 20;
            if (s.data_end < s.data || s.va_end < s.va || s.data_end > n || (s.va | s.va_end) % page ||
                s.data_end - s.data > s.va_end - s.va)
                return ImageError::kSection;
            if (s.flags & ~kSecKnown) return ImageError::kFlags;
            if (s.flags & kSecProtected) continue; // protected mode is not used
            if (s.va == kSharedRegionStart && !(s.flags & kSecShared)) return ImageError::kSection;
            if (s.va == s.va_end) continue;
            if (s.va == kSharedRegionStart) out.shared = int32_t(out.sections.size());
            if (!out.sections.push(s)) return ImageError::kMemory;
        } else if (type == kEntryBuildInfo) {
            if (elen < 8) return ImageError::kEntry;
            const uint32_t start = abi::rd_le32(e), len = abi::rd_le32(e + 4);
            if (start <= n && len <= n - start) out.build_info = start, out.build_info_len = len;
        } else if (type > kEntryTimelineMetadata && !(ehdr & kEntryOptional)) {
            return ImageError::kEntry;
        }
    }
    return out.shared < 0 ? ImageError::kNoShared : ImageError::kNone;
}

constexpr uint32_t version(uint32_t major, uint32_t minor, uint32_t patch) { return major << 24 | minor << 16 | patch; }
constexpr uint32_t version_major(uint32_t v) { return v >> 24; }

// Offsets of the interface blocks in the shared section (panthor_fw.h, panthor_fw.c)
constexpr uint32_t kGroupControlOffset = 0x1000u;
constexpr uint32_t kStreamControlOffset = 0x40u;
constexpr uint32_t kMinGroups = 3, kMaxGroups = 31, kMinStreams = 8, kMaxStreams = 32;

// Global control (read only) and its input (host) and output (firmware) pages
namespace glb {
constexpr uint32_t kVersion = 0x00, kFeatures = 0x04, kInputVa = 0x08, kOutputVa = 0x0C;
constexpr uint32_t kGroupNum = 0x10, kGroupStride = 0x14, kPerfcntSize = 0x18, kInstrFeatures = 0x1C;
constexpr uint32_t kControlBytes = 0x20;
// input
constexpr uint32_t kReq = 0x00, kAckIrqMask = 0x04, kDoorbellReq = 0x08, kProgressTimer = 0x10,
                   kPoweroffTimer = 0x14, kCoreEnMask = 0x18, kIdleTimer = 0x80;
constexpr uint32_t kInputBytes = 0x84;
// output
constexpr uint32_t kAck = 0x00, kDoorbellAck = 0x08, kHaltStatus = 0x10;
constexpr uint32_t kOutputBytes = 0x1C;
// REQ bits
constexpr uint32_t kHalt = 1u << 0, kCfgProgressTimer = 1u << 1, kCfgAllocEn = 1u << 2, kCfgPoweroffTimer = 1u << 3,
                   kCounterEn = 1u << 7, kPing = 1u << 8, kIdleEn = 1u << 10;
constexpr uint32_t kStateShift = 12, kStateMask = 7u << 12;
constexpr uint32_t kStateActive = 0, kStateHalt = 1;
constexpr uint32_t kIdle = 1u << 26;
constexpr uint32_t kReqMask = 0x7FFu;      // bits 10:0 are requests
constexpr uint32_t kEvtMask = 0x7Fu << 20; // bits 26:20 are events
constexpr uint32_t kTimerSourceGpuCounter = 1u << 31;
} // namespace glb

namespace csg {
constexpr uint32_t kFeatures = 0x00, kInputVa = 0x04, kOutputVa = 0x08, kSuspendSize = 0x0C,
                   kProtmSuspendSize = 0x10, kStreamNum = 0x14, kStreamStride = 0x18;
constexpr uint32_t kControlBytes = 0x1C;
constexpr uint32_t kReq = 0x00, kAckIrqMask = 0x04, kDoorbellReq = 0x08, kCsIrqAck = 0x0C, kAllowCompute = 0x20,
                   kAllowFragment = 0x28, kAllowOther = 0x30, kEndpointReq = 0x34, kEndpointReq2 = 0x38,
                   kSuspendBuf = 0x40, kProtmSuspendBuf = 0x48, kConfig = 0x50;
constexpr uint32_t kInputBytes = 0x58;
constexpr uint32_t kAck = 0x00, kDoorbellAck = 0x08, kCsIrqReq = 0x0C, kStatusState = 0x18;
constexpr uint32_t kOutputBytes = 0x20;
constexpr uint32_t kStateMask = 7u, kStateTerminate = 0, kStateStart = 1, kStateSuspend = 2, kStateResume = 3;
constexpr uint32_t kEndpointConfig = 1u << 4, kStatusUpdate = 1u << 5;
constexpr uint32_t kSyncUpdate = 1u << 28, kIdle = 1u << 29, kProgressTimerEvent = 1u << 31;
constexpr uint32_t kReqMask = kStateMask | kEndpointConfig | kStatusUpdate;
constexpr uint32_t kEvtMask = kSyncUpdate | kIdle | kProgressTimerEvent;
// ENDPOINT_REQ: cores of each kind and the priority
constexpr uint64_t endpoint_req(uint32_t compute, uint32_t fragment, uint32_t tiler, uint32_t priority) {
    return (compute & 0xFFu) | (fragment & 0xFFu) << 8 | (tiler & 0xFu) << 16 | uint64_t(priority & 0xFu) << 28;
}
} // namespace csg

namespace csi {
constexpr uint32_t kFeatures = 0x00, kInputVa = 0x04, kOutputVa = 0x08;
constexpr uint32_t kControlBytes = 0x0C;
constexpr uint32_t features_work_regs(uint32_t f) { return (f & 0xFFu) + 1u; }
constexpr uint32_t features_scoreboards(uint32_t f) { return (f >> 8) & 0xFFu; }
constexpr uint32_t kFeatCompute = 1u << 16, kFeatFragment = 1u << 17, kFeatTiler = 1u << 18;
constexpr uint32_t kReq = 0x00, kConfig = 0x04, kAckIrqMask = 0x0C, kRingbufBase = 0x10, kRingbufSize = 0x18,
                   kHeapStart = 0x20, kHeapEnd = 0x28, kRingbufInput = 0x30, kRingbufOutput = 0x38;
constexpr uint32_t kInputBytes = 0x58;
constexpr uint32_t kAck = 0x00, kStatusCmdPtr = 0x40, kStatusWait = 0x48, kStatusBlockedReason = 0x60,
                   kFault = 0x80, kFatal = 0x84, kFaultInfo = 0x88, kFatalInfo = 0x90;
constexpr uint32_t kOutputBytes = 0xD8;
constexpr uint32_t kStateMask = 7u, kStateStop = 0, kStateStart = 1;
constexpr uint32_t kExtractEvent = 1u << 4, kIdleSyncWait = 1u << 8, kIdleProtmPending = 1u << 9,
                   kIdleEmpty = 1u << 10, kIdleResourceReq = 1u << 11;
constexpr uint32_t kTilerOom = 1u << 26, kProtmPending = 1u << 27, kFatalEvt = 1u << 30, kFaultEvt = 1u << 31;
constexpr uint32_t kEvtMask = kTilerOom | kProtmPending | kFatalEvt | kFaultEvt;
constexpr uint32_t config(uint32_t priority, uint32_t doorbell) { return (priority & 0xFu) | (doorbell & 0xFFu) << 8; }
constexpr uint32_t exception_type(uint32_t v) { return v & 0xFFu; }
constexpr uint32_t exception_data(uint32_t v) { return v >> 8; }
// Ring buffer pointers, in a page of the MCU address space
constexpr uint32_t kInsert = 0x00, kExtractIn = 0x08; // input
constexpr uint32_t kExtract = 0x00, kActive = 0x08;   // output
} // namespace csi

// One interface block in memory that the MCU shares: little-endian words
struct Block {
    volatile uint8_t* at = nullptr;

    uint32_t rd(uint32_t off) const { return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(at + off)); }
    void wr(uint32_t off, uint32_t v) const { *reinterpret_cast<volatile uint32_t*>(at + off) = abi::cpu_to_le32(v); }
    uint64_t rd64(uint32_t off) const { return rd(off) | uint64_t(rd(off + 4)) << 32; }
    void wr64(uint32_t off, uint64_t v) const {
        wr(off, uint32_t(v));
        wr(off + 4, uint32_t(v >> 32));
    }
    explicit operator bool() const { return at != nullptr; }
};

// Requests are bits of an input word that differ from the same bits of the output word; the firmware acknowledges by
// copying them. toggle() starts a request on each bit of mask, update() sets fields that take values.
inline void toggle(const Block& in, uint32_t in_off, const Block& out, uint32_t out_off, uint32_t mask) {
    in.wr(in_off, ((out.rd(out_off) ^ mask) & mask) | (in.rd(in_off) & ~mask));
}
inline void update(const Block& in, uint32_t off, uint32_t value, uint32_t mask) {
    in.wr(off, (in.rd(off) & ~mask) | (value & mask));
}
inline bool acked(const Block& in, uint32_t in_off, const Block& out, uint32_t out_off, uint32_t mask) {
    return ((in.rd(in_off) ^ out.rd(out_off)) & mask) == 0;
}

} // namespace fb::valhall::csf
