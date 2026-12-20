// SCSI MMC-3 / MMC-5 optical disc writing protocol (CD-R/RW, DVD±R/RW, DVD-RAM, BD-R/RE)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "scsi/scsi.h"

namespace blk::scsi::mmc {

// MMC-3 / MMC-5 current profile codes (GET CONFIGURATION 0x46)
constexpr uint16_t kProfCdRom      = 0x0008u;
constexpr uint16_t kProfCdR        = 0x0009u;
constexpr uint16_t kProfCdRw       = 0x000Au;
constexpr uint16_t kProfDvdRom     = 0x0010u;
constexpr uint16_t kProfDvdR       = 0x0011u;
constexpr uint16_t kProfDvdRam     = 0x0012u;
constexpr uint16_t kProfDvdRwRo    = 0x0013u;
constexpr uint16_t kProfDvdRwSeq   = 0x0014u;
constexpr uint16_t kProfDvdRDlSeq  = 0x0015u;
constexpr uint16_t kProfDvdRDlJump = 0x0016u;
constexpr uint16_t kProfDvdPlusRw  = 0x001Au;
constexpr uint16_t kProfDvdPlusR   = 0x001Bu;
constexpr uint16_t kProfDvdPlusRDl = 0x002Bu;
constexpr uint16_t kProfBdRom      = 0x0040u;
constexpr uint16_t kProfBdRSrm     = 0x0041u;
constexpr uint16_t kProfBdRRrm     = 0x0042u;
constexpr uint16_t kProfBdRe       = 0x0043u;

inline const char* profile_name(uint16_t p) {
    switch (p) {
    case kProfCdRom:      return "CD-ROM";
    case kProfCdR:        return "CD-R";
    case kProfCdRw:       return "CD-RW";
    case kProfDvdRom:     return "DVD-ROM";
    case kProfDvdR:       return "DVD-R";
    case kProfDvdRam:     return "DVD-RAM";
    case kProfDvdRwRo:    return "DVD-RW-RO";
    case kProfDvdRwSeq:   return "DVD-RW";
    case kProfDvdRDlSeq:  return "DVD-R-DL";
    case kProfDvdRDlJump: return "DVD-R-DL";
    case kProfDvdPlusRw:  return "DVD+RW";
    case kProfDvdPlusR:   return "DVD+R";
    case kProfDvdPlusRDl: return "DVD+R-DL";
    case kProfBdRom:      return "BD-ROM";
    case kProfBdRSrm:     return "BD-R";
    case kProfBdRRrm:     return "BD-R-RRM";
    case kProfBdRe:       return "BD-RE";
    default:              return "OPTICAL";
    }
}

inline bool profile_is_writable(uint16_t p) {
    switch (p) {
    case kProfCdR:
    case kProfCdRw:
    case kProfDvdR:
    case kProfDvdRam:
    case kProfDvdRwRo:
    case kProfDvdRwSeq:
    case kProfDvdRDlSeq:
    case kProfDvdRDlJump:
    case kProfDvdPlusRw:
    case kProfDvdPlusR:
    case kProfDvdPlusRDl:
    case kProfBdRSrm:
    case kProfBdRRrm:
    case kProfBdRe:
        return true;
    default:
        return false;
    }
}

inline bool profile_needs_mode_page05(uint16_t p) {
    return p == kProfCdR || p == kProfCdRw || p == kProfDvdR ||
           p == kProfDvdRwSeq || p == kProfDvdRDlSeq;
}

inline bool profile_is_dvd_plus(uint16_t p) {
    return p == kProfDvdPlusR || p == kProfDvdPlusRw || p == kProfDvdPlusRDl;
}

struct DiscInfo {
    uint16_t profile = 0;
    uint8_t  disc_status = 0; // 0 = empty, 1 = incomplete, 2 = complete, 3 = other
    uint8_t  last_session = 0;
    uint8_t  last_track = 0;
    bool     erasable = false;
    bool     writable = false;
    bool     nwa_valid = false;
    uint32_t nwa = 0;
    uint32_t free_blocks = 0;
};

inline const char* status_name(uint8_t s) {
    switch (s) {
    case 0: return "empty";
    case 1: return "incomplete";
    case 2: return "complete";
    default: return "other";
    }
}

// Query MMC-3 profile, disc state, erasable flag, NWA, and free blocks.
template <class ExecFn>
inline void probe_disc(ExecFn&& exec, DiscInfo& out) {
    out = DiscInfo{};

    // 1. GET CONFIGURATION (0x46): 8-byte header has Current Profile at bytes [6..7].
    uint8_t cfg[32]{};
    uint8_t cdb_cfg[10]{};
    cdb_cfg[0] = kScsiOpGetConfig;
    cdb_cfg[1] = 0x02u; // RT = 2 (current feature header)
    cdb_cfg[8] = sizeof(cfg);
    if (exec(cdb_cfg, 10u, ScsiDir::kIn, cfg, sizeof(cfg))) {
        out.profile = abi::rd_be16(cfg + 6u);
        out.writable = profile_is_writable(out.profile);
    }

    // 2. READ DISC INFORMATION (0x51): disc status, erasable flag, last track.
    uint8_t di[34]{};
    uint8_t cdb_di[10]{};
    cdb_di[0] = kScsiOpReadDiscInfo;
    cdb_di[8] = sizeof(di);
    if (exec(cdb_di, 10u, ScsiDir::kIn, di, sizeof(di))) {
        out.disc_status  = di[2] & 0x03u;
        out.erasable     = (di[2] & 0x10u) != 0u;
        out.last_session = di[4];
        out.last_track   = di[6];
        if (out.disc_status == 0u || out.disc_status == 1u || out.erasable) {
            if (profile_is_writable(out.profile) || out.profile == 0u) out.writable = true;
        }
    }

    // 3. READ TRACK INFORMATION (0x52) for invisible/last track (0xFF) to get NWA & free blocks.
    uint8_t ti[36]{};
    uint8_t cdb_ti[10]{};
    cdb_ti[0] = kScsiOpReadTrackInfo;
    cdb_ti[1] = 0x01u; // Address/Number type = logical track number
    cdb_ti[5] = 0xFFu; // Invisible / incomplete track
    cdb_ti[8] = sizeof(ti);
    if (exec(cdb_ti, 10u, ScsiDir::kIn, ti, sizeof(ti))) {
        out.nwa_valid   = (ti[7] & 0x01u) != 0u;
        out.nwa         = abi::rd_be32(ti + 12u);
        out.free_blocks = abi::rd_be32(ti + 16u);
    }
}

// Configure optical writer for sequential 2048-byte Mode 1 burning (OPC + Mode Page 0x05).
template <class ExecFn>
inline bool prepare_write(ExecFn&& exec, const DiscInfo& info, bool sao) {
    // 1. SEND OPC INFORMATION (0x54, DoOpc=1) — optional, some drives/emulators don't require it.
    uint8_t cdb_opc[10]{};
    cdb_opc[0] = kScsiOpSendOpcInfo;
    cdb_opc[1] = 0x01u; // DoOpc = 1
    (void)exec(cdb_opc, 10u, ScsiDir::kNone, nullptr, 0u);

    // 2. MODE SELECT(10) Page 0x05 (Write Parameters) for CD-R/RW and DVD-R/RW Sequential.
    if (profile_needs_mode_page05(info.profile)) {
        // 8-byte Mode Parameter Header(10) + 52-byte Write Parameters Mode Page (0x05, len 0x32).
        uint8_t page[60]{};
        page[8]  = 0x05u; // Page Code 0x05 (Write Parameters)
        page[9]  = 0x32u; // Page Length = 50 bytes
        page[10] = static_cast<uint8_t>(0x40u | (sao ? 0x02u : 0x01u)); // BUFE (Burn-Free) | TAO(1)/SAO(2)
        page[11] = 0x04u; // Track Mode = Data track (4), Copy=0, Multi-session=0
        page[12] = 0x08u; // Data Block Type = Mode 1 (2048 bytes/sector)
        page[16] = 0x00u; // Session Format = CD-DA / CD-ROM
        // Packet size = 16 sectors (32 KiB) for DVD-R/RW compatibility.
        page[18] = 0x00u;
        page[19] = 0x00u;
        page[20] = 0x00u;
        page[21] = 0x10u;

        uint8_t cdb_ms[10]{};
        cdb_ms[0] = kScsiOpModeSelect10;
        cdb_ms[1] = 0x10u; // PF = 1 (SCSI-2/MMC page format)
        cdb_ms[8] = sizeof(page);
        if (!exec(cdb_ms, 10u, ScsiDir::kOut, page, sizeof(page))) return false;
    }
    return true;
}

// Flush drive write buffer and close track + session (finalize disc).
template <class ExecFn>
inline bool finalize_disc(ExecFn&& exec, const DiscInfo& info) {
    // 1. SYNCHRONIZE CACHE (10)
    uint8_t cdb_sync[10]{};
    cdb_sync[0] = kScsiOpSyncCache10;
    if (!exec(cdb_sync, 10u, ScsiDir::kNone, nullptr, 0u)) return false;

    // 2. CLOSE TRACK (0x5B, func=0x01, track=0xFF)
    if (profile_needs_mode_page05(info.profile) || info.profile == kProfDvdPlusR || info.profile == kProfDvdPlusRDl) {
        uint8_t cdb_ct[10]{};
        cdb_ct[0] = kScsiOpCloseTrackSess;
        cdb_ct[2] = 0x01u; // Close Track
        cdb_ct[5] = 0xFFu; // Invisible / last track
        (void)exec(cdb_ct, 10u, ScsiDir::kNone, nullptr, 0u);
    }

    // 3. CLOSE SESSION / FINALIZE DISC (0x5B)
    uint8_t cdb_cs[10]{};
    cdb_cs[0] = kScsiOpCloseTrackSess;
    cdb_cs[2] = profile_is_dvd_plus(info.profile) ? 0x05u : 0x02u; // Finalize DVD+R/RW (5) or Close Session (2)
    return exec(cdb_cs, 10u, ScsiDir::kNone, nullptr, 0u);
}

// Blank CD-RW or DVD-RW media (fast = minimal blank 0x01, full = entire disc 0x00).
template <class ExecFn>
inline bool blank_disc(ExecFn&& exec, bool full) {
    uint8_t cdb[12]{};
    cdb[0] = kScsiOpBlank;
    cdb[1] = full ? 0x00u : 0x01u; // Blanking Type: 0=full, 1=minimal (PMA+lead-in+pre-gap)
    return exec(cdb, 12u, ScsiDir::kNone, nullptr, 0u);
}

// Eject or load optical drive tray via START STOP UNIT (0x1B).
template <class ExecFn>
inline bool set_tray(ExecFn&& exec, bool eject) {
    uint8_t cdb[6]{};
    cdb[0] = kScsiOpStartStopUnit;
    cdb[4] = eject ? 0x02u : 0x03u; // LoEj=1, Start=0 (eject) or Start=1 (load)
    return exec(cdb, 6u, ScsiDir::kNone, nullptr, 0u);
}

// Raw CD-DA audio frame size (44.1 kHz, 16-bit stereo, 588 frames = 2352 bytes/sector).
constexpr uint32_t kCddaFrameBytes = 2352u;
constexpr size_t   kMaxTocTracks   = 99u;

struct TocTrack {
    uint8_t  number = 0;
    bool     is_audio = false;
    uint32_t start_lba = 0;
    uint32_t length = 0; // sectors
};

struct Toc {
    uint32_t count = 0;
    uint32_t leadout_lba = 0;
    TocTrack tracks[kMaxTocTracks]{};
};

// Read CD Table of Contents (READ TOC 0x43, Format 0 = LBA addressing).
template <class ExecFn>
inline bool read_toc(ExecFn&& exec, Toc& out) {
    out = Toc{};
    uint8_t buf[4u + (kMaxTocTracks + 1u) * 8u]{};
    uint8_t cdb[10]{};
    cdb[0] = kScsiOpReadToc;
    cdb[1] = 0x00u; // LBA format (MSF=0)
    cdb[2] = 0x00u; // Format 0: TOC
    cdb[6] = 0x01u; // Starting track 1
    abi::wr_be16(cdb + 7u, static_cast<uint16_t>(sizeof(buf)));
    if (!exec(cdb, 10u, ScsiDir::kIn, buf, static_cast<uint32_t>(sizeof(buf)))) return false;

    const uint16_t data_len = abi::rd_be16(buf);
    if (data_len < 2u) return false;
    const size_t total = static_cast<size_t>(data_len) + 2u;
    const size_t limit = total < sizeof(buf) ? total : sizeof(buf);
    for (size_t off = 4u; off + 8u <= limit; off += 8u) {
        const uint8_t adr_ctrl = buf[off + 1u];
        const uint8_t trk_no   = buf[off + 2u];
        const uint32_t lba     = abi::rd_be32(buf + off + 4u);
        if (trk_no == 0xAAu) {
            out.leadout_lba = lba;
            break;
        }
        if (out.count < kMaxTocTracks) {
            TocTrack& t = out.tracks[out.count++];
            t.number    = trk_no;
            t.is_audio  = (adr_ctrl & 0x04u) == 0u; // Control bit 2: 0 = audio, 1 = data
            t.start_lba = lba;
        }
    }
    for (uint32_t i = 0; i < out.count; ++i) {
        const uint32_t next_lba = (i + 1u < out.count) ? out.tracks[i + 1u].start_lba : out.leadout_lba;
        out.tracks[i].length = (next_lba > out.tracks[i].start_lba) ? (next_lba - out.tracks[i].start_lba) : 0u;
    }
    return out.count > 0u;
}

// Query MMC Mode Page 0x2A (CD/DVD Capabilities & Mechanical Status) for Accurate Stream (byte 5, bit 1).
template <class ExecFn>
inline bool read_accurate_stream(ExecFn&& exec) {
    uint8_t buf[32]{};
    uint8_t cdb[10]{};
    cdb[0] = kScsiOpModeSense10;
    cdb[1] = 0x08u; // DBD (disable block descriptors)
    cdb[2] = 0x2Au; // Page 0x2A: CD/DVD Capabilities & Mechanical Status
    abi::wr_be16(cdb + 7u, static_cast<uint16_t>(sizeof(buf)));
    if (!exec(cdb, 10u, ScsiDir::kIn, buf, static_cast<uint32_t>(sizeof(buf)))) return false;
    const size_t off = 8u + static_cast<size_t>(abi::rd_be16(buf + 6u));
    if (off + 6u >= sizeof(buf) || (buf[off] & 0x3Fu) != 0x2Au) return false;
    return (buf[off + 5u] & 0x02u) != 0u;
}

// Read `count` raw 2352-byte CD-DA audio sectors starting at `lba` via READ CD (0xBE).
template <class ExecFn>
inline bool read_cdda(ExecFn&& exec, uint32_t lba, uint32_t count, void* out_buf) {
    if (!out_buf || count == 0u || count > 26u) return false;
    uint8_t cdb[12]{};
    cdb[0] = kScsiOpReadCd;
    cdb[1] = 0x04u; // Expected Sector Type = CD-DA (1 << 2)
    abi::wr_be32(cdb + 2u, lba);
    cdb[6] = static_cast<uint8_t>((count >> 16) & 0xFFu);
    cdb[7] = static_cast<uint8_t>((count >> 8) & 0xFFu);
    cdb[8] = static_cast<uint8_t>(count & 0xFFu);
    cdb[9] = 0x10u; // Main Channel Selection: User Data (2352 bytes for CD-DA)
    return exec(cdb, 12u, ScsiDir::kIn, out_buf, count * kCddaFrameBytes);
}

} // namespace blk::scsi::mmc
