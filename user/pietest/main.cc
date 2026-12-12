// Position-independent executable (PIE) relocation self-test
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <stdint.h>
#include <stddef.h>

#include "../common/ring_client.h"

namespace {

static uint32_t add_magic(uint32_t x) {
    return x + 2u;
}

using FnPtr = uint32_t (*)(uint32_t);

static const char kTag[] = "PIE_OK";
static const char* kPtrTable[2] = { kTag, kTag + 4 };
static FnPtr g_fn_ptr = &add_magic;

static void append_str(char* buf, size_t& pos, size_t cap, const char* s) {
    while (*s && pos + 1 < cap) {
        buf[pos++] = *s++;
    }
}

static void append_hex(char* buf, size_t& pos, size_t cap, uintptr_t v) {
    static const char kHex[] = "0123456789abcdef";
    append_str(buf, pos, cap, "0x");
    bool started = false;
    for (int shift = static_cast<int>(sizeof(uintptr_t) * 8 - 4); shift >= 0; shift -= 4) {
        const uint8_t d = static_cast<uint8_t>((v >> shift) & 0xFu);
        if (d != 0 || started || shift == 0) {
            started = true;
            if (pos + 1 < cap) buf[pos++] = kHex[d];
        }
    }
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    // Volatile reads prevent the compiler from constant-folding relocated pointers.
    volatile size_t idx = 0;
    const char* tag = kPtrTable[idx];
    FnPtr volatile fn = g_fn_ptr;
    const uint32_t val = fn(40u);

    const uintptr_t entry_addr = reinterpret_cast<uintptr_t>(&_start);
    const uintptr_t min_pie = (sizeof(uintptr_t) == 8)
        ? static_cast<uintptr_t>(0x0000001000040000ULL)
        : static_cast<uintptr_t>(0x10040000UL);

    const bool str_ok = (tag[0] == 'P' && tag[1] == 'I' && tag[2] == 'E' &&
                         tag[3] == '_' && tag[4] == 'O' && tag[5] == 'K');
    const bool fn_ok = (val == 42u);
    const bool addr_ok = (entry_addr >= min_pie);

    char out[96];
    size_t pos = 0;
    append_str(out, pos, sizeof(out), "pie entry=");
    append_hex(out, pos, sizeof(out), entry_addr);
    append_str(out, pos, sizeof(out), " tag=");
    append_str(out, pos, sizeof(out), str_ok ? tag : "BAD");
    append_str(out, pos, sizeof(out), fn_ok ? " fn=42\n" : " fn=BAD\n");

    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, 1,
                                       reinterpret_cast<uintptr_t>(out),
                                       static_cast<uint32_t>(pos), 0, 1));

    const uint32_t code = (str_ok && fn_ok && addr_ok) ? 0u : 1u;
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kExit, 0, 0, code, 0, 2));
    for (;;) {}
}
