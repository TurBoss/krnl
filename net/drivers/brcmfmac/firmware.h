// Broadcom Wi-Fi firmware and NVRAM files
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "common/read_all.h"

namespace net::brcm {

// Reads brcm/<name> from the firmware directories.
inline bool read_fw_file(abi::IoRing& ring, const char* name, usr::Vec<char>& out) {
    char path[160]{};
    auto try_prefix = [&](const char* prefix) {
        size_t n = 0;
        while (*prefix && n + 1u < sizeof(path)) path[n++] = *prefix++;
        const char* s = name;
        while (*s && n + 1u < sizeof(path)) path[n++] = *s++;
        path[n] = '\0';
        out.clear();
        if (!usr::read_all(ring, path, out) || out.size() < 2u) return false;
        out.pop(); // the NUL of read_all
        return true;
    };
    return try_prefix("/nfs/firmware/brcm/") || try_prefix("/lib/firmware/brcm/") || try_prefix("/ext2/lib/firmware/brcm/");
}

// Sanitize Broadcom NVRAM text: strip comments/blank lines, NUL-separate key=val,
// 4-byte NUL pad, and append 4-byte LE inverted-length token. Lines and default as in Linux brcmfmac/firmware.c:192,368.
inline bool sanitize_nvram(const usr::Vec<char>& raw, usr::Vec<uint8_t>& out) {
    out.clear();
    const auto starts = [&](size_t at, size_t end, const char* word) {
        for (; *word; ++word, ++at)
            if (at >= end || raw[at] != *word) return false;
        return true;
    };
    bool boardrev = false;
    const size_t n = raw.size();
    size_t i = 0;
    while (i < n) {
        size_t line_start = i;
        while (i < n && raw[i] != '\n' && raw[i] != '\r') ++i;
        size_t line_end = i;
        while (i < n && (raw[i] == '\n' || raw[i] == '\r')) ++i;

        while (line_start < line_end && (raw[line_start] == ' ' || raw[line_start] == '\t')) ++line_start;
        if (line_start >= line_end || raw[line_start] == '#') continue;

        for (size_t j = line_start; j < line_end; ++j) {
            if (raw[j] == '#') {
                line_end = j;
                break;
            }
        }
        while (line_end > line_start && (raw[line_end - 1] == ' ' || raw[line_end - 1] == '\t')) --line_end;
        if (line_end <= line_start) continue;

        bool has_eq = false;
        for (size_t j = line_start; j < line_end; ++j) {
            if (raw[j] == '=') { has_eq = true; break; }
        }
        if (!has_eq || starts(line_start, line_end, "RAW1")) continue;
        boardrev |= starts(line_start, line_end, "boardrev=");

        for (size_t j = line_start; j < line_end; ++j) {
            if (!out.push(static_cast<uint8_t>(raw[j]))) return false;
        }
        if (!out.push(0u)) return false;
    }
    if (out.empty()) return false;
    constexpr uint8_t kDefaultRev[] = "boardrev=0xff";
    if (!boardrev && !out.append(kDefaultRev, sizeof(kDefaultRev))) return false;
    if (!out.push(0u)) return false;
    while ((out.size() & 3u) != 0u) {
        if (!out.push(0u)) return false;
    }
    const uint32_t nv_words = static_cast<uint32_t>(out.size() / 4u);
    const uint32_t token = ((~nv_words & 0xFFFFu) << 16) | (nv_words & 0xFFFFu);
    uint8_t tok[4]{};
    abi::wr_le32(tok, token);
    for (uint32_t b = 0; b < 4u; ++b) {
        if (!out.push(tok[b])) return false;
    }
    return true;
}

// Sends a blob (clmload, txcapload) in pieces; `set(buf, len)` sets a variable from its name and value.
template <class Set> bool send_blob(const char* name, const uint8_t* blob, size_t len, Set set) {
    constexpr size_t kChunkMax = 1024u;
    const size_t nlen = usr::cstr_len(name) + 1u;
    usr::Vec<uint8_t> req;
    if (!len || !req.resize(nlen + 12u + kChunkMax)) return false;
    for (size_t pos = 0; pos < len;) {
        const size_t chunk = len - pos > kChunkMax ? kChunkMax : len - pos;
        // Linux brcmfmac/fwil_types.h:187: version 1, begin and end; the type is always that of a CLM blob
        const uint16_t flags = static_cast<uint16_t>(1u << 12 | (pos ? 0u : 2u) | (pos + chunk == len ? 4u : 0u));
        __builtin_memcpy(req.data(), name, nlen);
        abi::wr_le16(req.data() + nlen, flags);
        abi::wr_le16(req.data() + nlen + 2u, 2u);
        abi::wr_le32(req.data() + nlen + 4u, static_cast<uint32_t>(chunk));
        abi::wr_le32(req.data() + nlen + 8u, 0u);
        __builtin_memcpy(req.data() + nlen + 12u, blob + pos, chunk);
        if (!set(req.data(), nlen + 12u + chunk)) return false;
        pos += chunk;
    }
    return true;
}

} // namespace net::brcm
