// vrtl: DOS: the chain of memory blocks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "dos.h"
#include "dos_data.h"

namespace vrtl {

void Dos::merge_free() {
    for (uint16_t at = kFirstBlock;;) {
        Mcb m = vm_.get<Mcb>(linear(at, 0));
        if (m.type == 'Z') return;
        const uint16_t next = static_cast<uint16_t>(at + m.size + 1u);
        const Mcb n = vm_.get<Mcb>(linear(next, 0));
        if (m.type != 'M' || (n.type != 'M' && n.type != 'Z')) return; // a program wrote over them
        if (m.owner || n.owner) {
            at = next;
            continue;
        }
        m.type = n.type, m.size = static_cast<uint16_t>(m.size + n.size + 1u);
        vm_.put(linear(at, 0), m);
    }
}

// Returns the segment, or 0 and the size of the largest free block.
uint16_t Dos::allocate(uint32_t paragraphs, uint16_t owner, uint16_t& largest) {
    merge_free();
    uint16_t best = 0;
    largest = 0;
    for (uint16_t at = kFirstBlock;;) {
        const Mcb m = vm_.get<Mcb>(linear(at, 0));
        if (m.type != 'M' && m.type != 'Z') return 0;
        if (!m.owner) {
            if (m.size > largest) largest = m.size;
            const uint16_t kept = best ? vm_.get<Mcb>(linear(best, 0)).size : 0;
            const uint8_t fit = strategy_ & 3u; // first, best, last
            if (m.size >= paragraphs && (!best || (fit == 1 && m.size < kept) || fit == 2)) best = at;
        }
        if (m.type == 'Z') break;
        at = static_cast<uint16_t>(at + m.size + 1u);
    }
    if (!best) return 0;
    Mcb m = vm_.get<Mcb>(linear(best, 0));
    if (m.size > paragraphs) {
        const uint16_t rest = static_cast<uint16_t>(m.size - paragraphs - 1u);
        if ((strategy_ & 3u) == 2) { // from the end
            vm_.put(linear(best, 0), Mcb{'M', 0, rest, {}, {}});
            best = static_cast<uint16_t>(best + rest + 1u);
        } else {
            vm_.put(linear(static_cast<uint16_t>(best + paragraphs + 1u), 0), Mcb{m.type, 0, rest, {}, {}});
            m.type = 'M';
        }
        m.size = static_cast<uint16_t>(paragraphs);
    }
    const uint16_t segment = static_cast<uint16_t>(best + 1u);
    m.owner = owner ? owner : segment;
    vm_.put(linear(best, 0), m);
    return segment;
}

uint16_t Dos::release(uint16_t segment) {
    Mcb m = vm_.get<Mcb>(linear(static_cast<uint16_t>(segment - 1u), 0));
    if (segment <= kFirstBlock || (m.type != 'M' && m.type != 'Z')) return kBadBlock;
    m.owner = 0;
    vm_.put(linear(static_cast<uint16_t>(segment - 1u), 0), m);
    return kOk;
}

uint16_t Dos::resize(uint16_t segment, uint32_t paragraphs, uint16_t& largest) {
    const uint16_t at = static_cast<uint16_t>(segment - 1u);
    Mcb m = vm_.get<Mcb>(linear(at, 0));
    if (segment <= kFirstBlock || (m.type != 'M' && m.type != 'Z')) return kBadBlock;
    merge_free();
    if (m.type == 'M') {
        const Mcb n = vm_.get<Mcb>(linear(static_cast<uint16_t>(segment + m.size), 0));
        if (!n.owner && paragraphs > m.size) m.type = n.type, m.size = static_cast<uint16_t>(m.size + n.size + 1u);
    }
    largest = m.size;
    const bool fits = paragraphs <= m.size;
    if (paragraphs < m.size && fits) {
        vm_.put(linear(static_cast<uint16_t>(segment + paragraphs), 0), Mcb{m.type, 0, static_cast<uint16_t>(m.size - paragraphs - 1u), {}, {}});
        m.type = 'M', m.size = static_cast<uint16_t>(paragraphs);
    }
    vm_.put(linear(at, 0), m); // DOS keeps all it found, also if that is too little
    return fits ? kOk : kNoMemory;
}

} // namespace vrtl
