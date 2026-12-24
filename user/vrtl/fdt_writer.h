// vrtl: writes a flattened device tree (Devicetree Specification, chapter 5)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <initializer_list>
#include <stdint.h>
#include <string>
#include <string_view>
#include <vector>

namespace vrtl {

class FdtWriter {
public:
    static uint32_t high(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
    static uint32_t low(uint64_t v) { return static_cast<uint32_t>(v); }
    // The name of a node with its address: name@at
    static std::string node(std::string_view name, uint64_t at) {
        static constexpr char kDigits[] = "0123456789abcdef";
        std::string digits;
        do digits.insert(digits.begin(), kDigits[at & 15]);
        while (at >>= 4);
        return std::string(name) + '@' + digits;
    }

    void begin(std::string_view name) {
        cell(kBeginNode);
        text(name);
    }
    void end() { cell(kEndNode); }

    void bytes(std::string_view name, const void* data, size_t bytes) {
        cell(kProperty);
        cell(static_cast<uint32_t>(bytes));
        cell(name_at(name));
        const uint8_t* p = static_cast<const uint8_t*>(data);
        _structure.insert(_structure.end(), p, p + bytes);
        align();
    }
    void property(std::string_view name) { bytes(name, nullptr, 0); }
    void property(std::string_view name, std::string_view value) {
        const std::string z(value);
        bytes(name, z.c_str(), z.size() + 1u);
    }
    void property(std::string_view name, std::initializer_list<uint32_t> cells) { property(name, cells.begin(), cells.size()); }
    void property(std::string_view name, const uint32_t* cells, size_t count) {
        std::vector<uint8_t> be;
        for (size_t i = 0; i < count; ++i)
            for (int shift = 24; shift >= 0; shift -= 8) be.push_back(static_cast<uint8_t>(cells[i] >> shift));
        bytes(name, be.data(), be.size());
    }

    // The whole blob; nothing of memory is reserved.
    std::vector<uint8_t> finish() {
        cell(kEnd);
        constexpr uint32_t kHeader = 40, kReserved = 16, kVersion = 17, kCompatible = 16;
        const uint32_t structure = kHeader + kReserved, strings = structure + static_cast<uint32_t>(_structure.size());
        std::vector<uint8_t> blob;
        auto put = [&blob](uint32_t v) {
            for (int shift = 24; shift >= 0; shift -= 8) blob.push_back(static_cast<uint8_t>(v >> shift));
        };
        for (const uint32_t v : {kMagic, strings + static_cast<uint32_t>(_strings.size()), structure, strings, kHeader, kVersion, kCompatible, 0u,
                                 static_cast<uint32_t>(_strings.size()), static_cast<uint32_t>(_structure.size())})
            put(v);
        blob.resize(structure);
        blob.insert(blob.end(), _structure.begin(), _structure.end());
        blob.insert(blob.end(), _strings.begin(), _strings.end());
        return blob;
    }

private:
    static constexpr uint32_t kMagic = 0xD00DFEED, kBeginNode = 1, kEndNode = 2, kProperty = 3, kEnd = 9;

    void cell(uint32_t v) {
        for (int shift = 24; shift >= 0; shift -= 8) _structure.push_back(static_cast<uint8_t>(v >> shift));
    }
    void align() { _structure.resize((_structure.size() + 3u) & ~size_t{3}); }
    void text(std::string_view s) {
        _structure.insert(_structure.end(), s.begin(), s.end());
        _structure.push_back(0);
        align();
    }
    uint32_t name_at(std::string_view name) {
        const std::string z = std::string(name) + '\0';
        const size_t at = _strings.find(z);
        if (at != std::string::npos && (at == 0 || _strings[at - 1] == '\0')) return static_cast<uint32_t>(at);
        _strings += z;
        return static_cast<uint32_t>(_strings.size() - z.size());
    }

    std::vector<uint8_t> _structure;
    std::string _strings;
};

} // namespace vrtl
