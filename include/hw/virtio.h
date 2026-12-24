// VirtIO queues, PCI registers and requests, for drivers and device models
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw {

// Device status
inline constexpr uint8_t kVirtioStatusAck = 1, kVirtioStatusDriver = 2, kVirtioStatusDriverOk = 4, kVirtioStatusFeaturesOk = 8;

// Split virtqueue
inline constexpr uint16_t kVringDescFNext = 1, kVringDescFWrite = 2, kVringDescFIndirect = 4;
inline constexpr uint16_t kVringAvailNoInterrupt = 1, kVringUsedNoNotify = 1;

// Whether an index that went from old to now has passed the event index of the other side
inline constexpr bool vring_need_event(uint16_t event, uint16_t now, uint16_t old) { return static_cast<uint16_t>(now - event - 1u) < static_cast<uint16_t>(now - old); }

struct [[gnu::packed]] VirtqDesc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

struct [[gnu::packed]] VirtqUsedElem {
    uint32_t id;
    uint32_t len;
};

// Available and used ring: flags and index, 16 bits each, then the entries
inline constexpr uint32_t kVringIdx = 2, kVringEntries = 4;
// Legacy devices take one page number; the used ring begins at the next page behind the available one.
inline constexpr uint32_t kVringPage = 4096;

// Legacy PCI registers in BAR 0, without MSI-X
inline constexpr uint32_t kVirtioLegacyDevFeatures = 0x00, kVirtioLegacyDrvFeatures = 0x04, kVirtioLegacyQueuePfn = 0x08, kVirtioLegacyQueueSize = 0x0C, kVirtioLegacyQueueSel = 0x0E,
                          kVirtioLegacyNotify = 0x10, kVirtioLegacyStatus = 0x12, kVirtioLegacyIsr = 0x13, kVirtioLegacyConfig = 0x14;
inline constexpr uint8_t kVirtioIsrQueue = 1, kVirtioIsrConfig = 2;

// With MSI-X enabled, the vectors of configuration changes and of the selected queue come before the configuration.
inline constexpr uint32_t kVirtioLegacyConfigVector = 0x14, kVirtioLegacyQueueVector = 0x16, kVirtioLegacyMsixConfig = 0x18;

// VirtIO 1.0 finds its registers by vendor capabilities: length, type, BAR, and offset and length in it.
struct [[gnu::packed]] VirtioPciCap {
    uint8_t id, next, bytes, type;
    uint8_t bar, shm_id;
    uint16_t reserved;
    uint32_t offset, length;
};
enum VirtioPciCapType : uint8_t { kVirtioCapCommon = 1, kVirtioCapNotify = 2, kVirtioCapIsr = 3, kVirtioCapDevice = 4, kVirtioCapPci = 5, kVirtioCapShm = 8 };

// Common configuration
inline constexpr uint32_t kVirtioCommonDevFeatureSel = 0x00, kVirtioCommonDevFeature = 0x04, kVirtioCommonDrvFeatureSel = 0x08, kVirtioCommonDrvFeature = 0x0C, kVirtioCommonMsix = 0x10,
                          kVirtioCommonQueues = 0x12, kVirtioCommonStatus = 0x14, kVirtioCommonGeneration = 0x15, kVirtioCommonQueueSel = 0x16, kVirtioCommonQueueSize = 0x18,
                          kVirtioCommonQueueMsix = 0x1A, kVirtioCommonQueueEnable = 0x1C, kVirtioCommonQueueNotify = 0x1E, kVirtioCommonQueueDesc = 0x20, kVirtioCommonQueueAvail = 0x28,
                          kVirtioCommonQueueUsed = 0x30, kVirtioCommonBytes = 0x38;
inline constexpr uint16_t kVirtioNoVector = 0xFFFF;

inline constexpr uint16_t kVirtioPciVendor = 0x1AF4, kVirtioPciNet = 0x1000, kVirtioPciBlk = 0x1001, kVirtioPciBalloon = 0x1002, kVirtioPciRng = 0x1005, kVirtioPci9p = 0x1009; // with legacy registers
inline constexpr uint16_t kVirtioPciModern = 0x1040; // and the type
inline constexpr uint16_t kVirtioIdNet = 1, kVirtioIdBlk = 2, kVirtioIdRng = 4, kVirtioIdBalloon = 5, kVirtioId9p = 9, kVirtioIdGpu = 16, kVirtioIdInput = 18, kVirtioIdVsock = 19, kVirtioIdSound = 25, kVirtioIdFs = 26;

// Features of all devices
inline constexpr uint64_t kVirtioFIndirect = 1ull << 28, kVirtioFEventIdx = 1ull << 29, kVirtioFVersion1 = 1ull << 32;

// Block device
inline constexpr uint32_t kVirtioBlkFSegMax = 1u << 2, kVirtioBlkFReadOnly = 1u << 5, kVirtioBlkFFlush = 1u << 9, kVirtioBlkFMultiQueue = 1u << 12, kVirtioBlkFDiscard = 1u << 13,
                          kVirtioBlkFWriteZeroes = 1u << 14;
inline constexpr uint32_t kVirtioBlkTIn = 0, kVirtioBlkTOut = 1, kVirtioBlkTFlush = 4, kVirtioBlkTGetId = 8, kVirtioBlkTDiscard = 11, kVirtioBlkTWriteZeroes = 13;
inline constexpr uint8_t kVirtioBlkOk = 0, kVirtioBlkIoError = 1, kVirtioBlkUnsupported = 2;
inline constexpr uint32_t kVirtioBlkSector = 512, kVirtioBlkIdBytes = 20;

struct VirtioBlkReqHdr {
    uint32_t type;
    uint32_t reserved;
    uint64_t sector;
};

// The data of kVirtioBlkTDiscard and kVirtioBlkTWriteZeroes: one or more of these
struct VirtioBlkRange {
    uint64_t sector;
    uint32_t sectors;
    uint32_t flags; // 1: writing zeroes may unmap
};

struct [[gnu::packed]] VirtioBlkConfig {
    uint64_t capacity; // sectors
    uint32_t size_max;
    uint32_t seg_max;
    uint16_t cylinders;
    uint8_t heads, sectors;
    uint32_t block_size;
    uint8_t physical_exponent, alignment_offset;
    uint16_t min_io_size;
    uint32_t opt_io_size;
    uint8_t writeback, reserved0;
    uint16_t num_queues;
    uint32_t max_discard_sectors, max_discard_seg, discard_alignment;
    uint32_t max_zeroes_sectors, max_zeroes_seg;
    uint8_t zeroes_may_unmap, reserved1[3];
};
static_assert(sizeof(VirtioBlkConfig) == 60);

// Balloon: queue 0 has the numbers of 4 KiB frames that the guest gives up, 1 of those it takes back, and with reporting only
// 2 its free memory, as buffers to write to
inline constexpr uint32_t kVirtioBalloonFDeflateOnOom = 1u << 2, kVirtioBalloonFReporting = 1u << 5;
inline constexpr uint32_t kVirtioBalloonShift = 12;
struct VirtioBalloonConfig {
    uint32_t pages, actual; // that the host wants, and that the guest has given up
    uint32_t free_page_hint, poison;
};

// 9P: the configuration is the length of the tag in 16 bits, and the tag
inline constexpr uint32_t kVirtio9pFMountTag = 1u << 0;

// File system by FUSE messages: queue 0 is for requests that must not wait, such as FORGET, the others for all else
inline constexpr uint32_t kVirtioFsTagBytes = 36;
struct [[gnu::packed]] VirtioFsConfig {
    char tag[kVirtioFsTagBytes]; // padded with zeroes
    uint32_t request_queues;
};

// Sockets between guest and host: queue 0 is for packets to the guest, 1 for those from it, 2 for events
struct [[gnu::packed]] VirtioVsockHdr {
    uint64_t src_cid, dst_cid;
    uint32_t src_port, dst_port, len;
    uint16_t type, op;
    uint32_t flags, buf_alloc, fwd_cnt; // the sender's buffer, and how many bytes have left it
};
inline constexpr uint64_t kVirtioVsockHostCid = 2;
inline constexpr uint16_t kVirtioVsockStream = 1;
enum VirtioVsockOp : uint16_t {
    kVirtioVsockRequest = 1,
    kVirtioVsockResponse = 2,
    kVirtioVsockReset = 3,
    kVirtioVsockShutdown = 4,
    kVirtioVsockData = 5,
    kVirtioVsockCreditUpdate = 6,
    kVirtioVsockCreditRequest = 7,
};
inline constexpr uint32_t kVirtioVsockNoReceive = 1, kVirtioVsockNoSend = 2; // flags of kVirtioVsockShutdown

// Network device: queue 0 receives, 1 sends, and so on for each pair; the control queue is behind all of them, with one pair the third
inline constexpr uint32_t kVirtioNetFCsum = 1u << 0, kVirtioNetFGuestCsum = 1u << 1, kVirtioNetFMac = 1u << 5, kVirtioNetFGuestTso4 = 1u << 7, kVirtioNetFHostTso4 = 1u << 11,
                          kVirtioNetFHostTso6 = 1u << 12, kVirtioNetFMergeable = 1u << 15, kVirtioNetFStatus = 1u << 16, kVirtioNetFCtrlVq = 1u << 17, kVirtioNetFCtrlRx = 1u << 18,
                          kVirtioNetFMultiQueue = 1u << 22;
inline constexpr uint8_t kVirtioNetHdrNeedsCsum = 1, kVirtioNetHdrDataValid = 2;
inline constexpr uint8_t kVirtioNetGsoTcp4 = 1;
inline constexpr uint16_t kVirtioNetLinkUp = 1;
// Control requests: class, command, data, and a byte for the answer
inline constexpr uint8_t kVirtioNetCtrlMq = 4, kVirtioNetCtrlMqPairs = 0, kVirtioNetCtrlOk = 0, kVirtioNetCtrlError = 1;

struct [[gnu::packed]] VirtioNetHdr {
    uint8_t flags;
    uint8_t gso_type;
    uint16_t hdr_len;
    uint16_t gso_size;
    uint16_t csum_start;
    uint16_t csum_offset;
}; // and 16 bits of buffers with mergeable buffers or VirtIO 1.0

struct [[gnu::packed]] VirtioNetConfig {
    uint8_t mac[6];
    uint16_t status;
    uint16_t max_pairs;
};

// Sound: queue 0 has requests, 1 events, 2 samples to play and 3 to record
inline constexpr uint16_t kVirtioSoundControl = 0, kVirtioSoundEvents = 1, kVirtioSoundTx = 2, kVirtioSoundRx = 3, kVirtioSoundQueues = 4;
struct VirtioSoundConfig {
    uint32_t jacks, streams, channel_maps;
};
enum VirtioSoundCode : uint32_t {
    kVirtioSoundPcmInfo = 0x0100,
    kVirtioSoundPcmSetParams = 0x0101,
    kVirtioSoundPcmPrepare = 0x0102,
    kVirtioSoundPcmRelease = 0x0103,
    kVirtioSoundPcmStart = 0x0104,
    kVirtioSoundPcmStop = 0x0105,
    kVirtioSoundOk = 0x8000,
    kVirtioSoundBadMessage = 0x8001,
    kVirtioSoundUnsupported = 0x8002,
    kVirtioSoundIoError = 0x8003,
};
struct VirtioSoundQuery { // of information; the answer is a code and `count` structures
    uint32_t code, first, count, size;
};
struct [[gnu::packed]] VirtioSoundPcmInfo {
    uint32_t function; // of HDA
    uint32_t features;
    uint64_t formats, rates; // bits by the numbers below
    uint8_t direction, min_channels, max_channels, reserved[5];
};
static_assert(sizeof(VirtioSoundPcmInfo) == 32);
inline constexpr uint8_t kVirtioSoundOutput = 0, kVirtioSoundInput = 1;
struct VirtioSoundPcmRequest { // all but the first two
    uint32_t code, stream;
};
struct VirtioSoundPcmParams {
    VirtioSoundPcmRequest request;
    uint32_t buffer_bytes, period_bytes, features;
    uint8_t channels, format, rate, reserved;
};
static_assert(sizeof(VirtioSoundPcmParams) == 24);
// Samples: the number of the stream in 32 bits, the data and this
struct VirtioSoundPcmStatus {
    uint32_t status, latency_bytes;
};
inline constexpr uint8_t kVirtioSoundU8 = 4, kVirtioSoundS16 = 5, kVirtioSoundS24Packed = 11, kVirtioSoundS32 = 17;
inline constexpr uint32_t kVirtioSoundRates[] = {5512, 8000, 11025, 16000, 22050, 32000, 44100, 48000, 64000, 88200, 96000, 176400, 192000, 384000};

// Input: queue 0 has events for the driver, 1 those of the driver (LEDs)
inline constexpr uint16_t kVirtioInputEvents = 0, kVirtioInputStatus = 1, kVirtioInputQueues = 2;
enum VirtioInputSelect : uint8_t { // what the driver asks for by `select`, and `subsel` of some
    kVirtioInputNone = 0,
    kVirtioInputName = 1,
    kVirtioInputSerial = 2,
    kVirtioInputIds = 3,
    kVirtioInputProperties = 0x10,
    kVirtioInputEventBits = 0x11, // of the event type `subsel`: a bit for each code
    kVirtioInputAbsInfo = 0x12,
};
struct VirtioInputIds {
    uint16_t bus, vendor, product, version;
};
struct VirtioInputConfig {
    uint8_t select, subsel, size, reserved[5]; // size: of the answer
    uint8_t data[128];
};
struct VirtioInputEvent { // as Linux has them
    uint16_t type, code;
    uint32_t value;
};
inline constexpr uint16_t kInputSyn = 0, kInputKey = 1, kInputRel = 2; // types
inline constexpr uint16_t kInputRelX = 0, kInputRelY = 1, kInputButtonLeft = 0x110, kInputButtonRight = 0x111, kInputButtonMiddle = 0x112;
inline constexpr uint16_t kInputBusVirtual = 6;

} // namespace hw
