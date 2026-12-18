// IEEE 802.11 MAC frame, Information Element, RSN/WPA, LLC/SNAP, and EAPOL definitions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace net::wifi {

// Frame Control: Type (bits 3:2)
constexpr uint16_t kFcTypeMask     = 0x000Cu;
constexpr uint16_t kFcTypeMgmt     = 0x0000u;
constexpr uint16_t kFcTypeCtrl     = 0x0004u;
constexpr uint16_t kFcTypeData     = 0x0008u;

// Frame Control: Subtype (bits 7:4)
constexpr uint16_t kFcSubtypeMask  = 0x00F0u;
constexpr uint16_t kFcAssocReq     = 0x0000u;
constexpr uint16_t kFcAssocResp    = 0x0010u;
constexpr uint16_t kFcReassocReq   = 0x0020u;
constexpr uint16_t kFcReassocResp  = 0x0030u;
constexpr uint16_t kFcProbeReq     = 0x0040u;
constexpr uint16_t kFcProbeResp    = 0x0050u;
constexpr uint16_t kFcBeacon       = 0x0080u;
constexpr uint16_t kFcDisassoc     = 0x00A0u;
constexpr uint16_t kFcAuth         = 0x00B0u;
constexpr uint16_t kFcDeauth       = 0x00C0u;
constexpr uint16_t kFcData         = 0x0000u;
constexpr uint16_t kFcNullData     = 0x0040u;
constexpr uint16_t kFcQosData      = 0x0080u;
constexpr uint16_t kFcQosNull      = 0x00C0u;

// Frame Control: Flags (bits 15:8)
constexpr uint16_t kFcToDs         = 0x0100u;
constexpr uint16_t kFcFromDs       = 0x0200u;
constexpr uint16_t kFcMoreFrag     = 0x0400u;
constexpr uint16_t kFcRetry        = 0x0800u;
constexpr uint16_t kFcPwrMgmt      = 0x1000u;
constexpr uint16_t kFcMoreData     = 0x2000u;
constexpr uint16_t kFcProtected    = 0x4000u;
constexpr uint16_t kFcOrder        = 0x8000u;

// Capability Information bits
constexpr uint16_t kCapEss         = 0x0001u;
constexpr uint16_t kCapIbss        = 0x0002u;
constexpr uint16_t kCapPrivacy     = 0x0010u;
constexpr uint16_t kCapShortPre    = 0x0020u;
constexpr uint16_t kCapShortSlot   = 0x0400u;

// Authentication algorithms
constexpr uint16_t kAuthOpen       = 0;
constexpr uint16_t kAuthSharedKey  = 1;

// Information Element IDs
constexpr uint8_t kIeSsid          = 0;
constexpr uint8_t kIeSuppRates     = 1;
constexpr uint8_t kIeDsParamSet    = 3;
constexpr uint8_t kIeChallenge     = 16;
constexpr uint8_t kIeRsn           = 48;
constexpr uint8_t kIeExtSuppRates  = 50;
constexpr uint8_t kIeVendor        = 221;

// RSN / WPA cipher & AKM suite types
constexpr uint8_t kCipherUseGroup  = 0;
constexpr uint8_t kCipherWep40     = 1;
constexpr uint8_t kCipherTkip      = 2;
constexpr uint8_t kCipherCcmp      = 4;
constexpr uint8_t kCipherWep104    = 5;
constexpr uint8_t kAkm8021x        = 1;
constexpr uint8_t kAkmPsk          = 2;

// EtherTypes & LLC/SNAP
constexpr uint16_t kEtherTypeEapol = 0x888Eu;
constexpr uint8_t kLlcSnapHdr[6]   = {0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00};

// EAPOL-Key constants
constexpr uint8_t  kEapolTypeKey   = 3;
constexpr uint8_t  kKeyDescRsn     = 2;
constexpr uint8_t  kKeyDescWpa     = 254;
constexpr uint16_t kKeyInfoVerMask = 0x0007u;
constexpr uint16_t kKeyInfoVerHmacMd5  = 1; // WPA1 / TKIP (HMAC-MD5 MIC, RC4 key data)
constexpr uint16_t kKeyInfoVerHmacSha1 = 2; // WPA2 / CCMP (HMAC-SHA1-128 MIC, AES Key Wrap)
constexpr uint16_t kKeyInfoPairwise    = 1u << 3;
constexpr uint16_t kKeyInfoIdxMask     = 3u << 4;
constexpr uint16_t kKeyInfoInstall     = 1u << 6;
constexpr uint16_t kKeyInfoAck         = 1u << 7;
constexpr uint16_t kKeyInfoMic         = 1u << 8;
constexpr uint16_t kKeyInfoSecure      = 1u << 9;
constexpr uint16_t kKeyInfoError       = 1u << 10;
constexpr uint16_t kKeyInfoRequest     = 1u << 11;
constexpr uint16_t kKeyInfoEncKeyData  = 1u << 12;

// Frequency <-> Channel / Band helpers (supports 2.4 GHz, 5 GHz, and 6 GHz)
enum class WifiBand : uint8_t { kUnknown = 0, k2Ghz = 1, k5Ghz = 2, k6Ghz = 3 };

inline uint16_t channel_to_freq(uint8_t ch, WifiBand band = WifiBand::kUnknown) {
    if (band == WifiBand::k6Ghz) {
        if (ch == 2) return 5935;
        if (ch >= 1 && ch <= 233) return static_cast<uint16_t>(5950 + ch * 5);
        return 0;
    }
    if (band == WifiBand::k2Ghz || (band == WifiBand::kUnknown && ch <= 14)) {
        if (ch == 14) return 2484;
        if (ch >= 1 && ch <= 13) return static_cast<uint16_t>(2407 + ch * 5);
        return 0;
    }
    // 5 GHz
    if (ch >= 36 && ch <= 177) return static_cast<uint16_t>(5000 + ch * 5);
    return 0;
}

inline uint8_t freq_to_channel(uint16_t freq_mhz) {
    if (freq_mhz == 2484) return 14;
    if (freq_mhz >= 2412 && freq_mhz <= 2472) return static_cast<uint8_t>((freq_mhz - 2407) / 5);
    if (freq_mhz >= 5180 && freq_mhz <= 5885) return static_cast<uint8_t>((freq_mhz - 5000) / 5);
    if (freq_mhz == 5935) return 2;
    if (freq_mhz >= 5955 && freq_mhz <= 7115) return static_cast<uint8_t>((freq_mhz - 5950) / 5);
    return 0;
}

inline WifiBand freq_to_band(uint16_t freq_mhz) {
    if (freq_mhz >= 2400 && freq_mhz <= 2500) return WifiBand::k2Ghz;
    if (freq_mhz >= 5000 && freq_mhz <= 5900) return WifiBand::k5Ghz;
    if (freq_mhz >= 5925 && freq_mhz <= 7125) return WifiBand::k6Ghz;
    return WifiBand::kUnknown;
}

inline const char* band_name(WifiBand b) {
    switch (b) {
    case WifiBand::k2Ghz: return "2.4GHz";
    case WifiBand::k5Ghz: return "5GHz";
    case WifiBand::k6Ghz: return "6GHz";
    default: return "unknown";
    }
}

// Compute 802.11 header length (24, 26, 30, or 32 bytes) from Frame Control.
inline size_t ieee80211_hdr_len(uint16_t fc) {
    if ((fc & kFcTypeMask) == kFcTypeCtrl) return 16;
    size_t len = 24;
    if ((fc & (kFcToDs | kFcFromDs)) == (kFcToDs | kFcFromDs)) len += 6; // Addr4
    if ((fc & kFcTypeMask) == kFcTypeData && (fc & 0x0080u) != 0) len += 2; // QoS
    if ((fc & kFcOrder) != 0 && (fc & kFcTypeMask) == kFcTypeData) len += 4; // HT control
    return len;
}

} // namespace net::wifi
