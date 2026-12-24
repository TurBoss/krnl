// Vivante GC front end command streams: state loads, draws, semaphores and the WAIT/LINK ring
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "common/hwio.h"
#include "drivers/vivante-gc/regs.h"

namespace fb::viv {

// Words for the FE in little-endian order into [w, w + cap); every command starts on a 64-bit word.
// full() reports a command that did not fit: nothing of it was written.
class Cmds {
public:
    Cmds() = default;
    Cmds(uint32_t* w, uint32_t cap, uint32_t gpu) : _w(w), _cap(cap & ~1u), _gpu(gpu) {}

    uint32_t words() const { return _n; }
    uint32_t gpu_at(uint32_t word) const { return _gpu + word * 4; }
    uint32_t gpu_end() const { return gpu_at(_n); }
    bool full() const { return _full; }
    uint32_t room() const { return _cap - _n; }
    uint32_t* at(uint32_t word) { return _w + word; }

    // count values from reg on (a single load takes up to 1024)
    void states(uint32_t reg, const uint32_t* v, uint32_t count) {
        while (count) {
            const uint32_t n = count > 1024 ? 1024 : count;
            if (!fits(1 + n)) return;
            put(op::load_state(reg, n));
            for (uint32_t i = 0; i < n; ++i) put(v[i]);
            pad();
            reg += 4 * n, v += n, count -= n;
        }
    }
    void state(uint32_t reg, uint32_t v) { states(reg, &v, 1); }
    void end() { cmd2(op::header(op::kEnd), 0); }
    void nop() { cmd2(op::header(op::kNop), 0); }
    void wait(uint32_t cycles) { cmd2(op::header(op::kWait) | (cycles & 0xffffu), 0); }
    // Jumps to addr, prefetching words64 64-bit words there
    void link(uint32_t words64, uint32_t addr) { cmd2(op::header(op::kLink) | (words64 & 0xffffu), addr); }
    // The FE waits until unit `to` signals the semaphore of `from` (Linux etnaviv_buffer.h CMD_SEM, CMD_STALL)
    void sem(uint32_t from, uint32_t to) { state(gl::kSemaphoreToken, sync::token(from, to)); }
    void stall(uint32_t from, uint32_t to) {
        if (!fits(4)) return;
        sem(from, to);
        cmd2(op::header(op::kStall), sync::token(from, to));
    }
    void event(uint32_t id, uint32_t from) { state(gl::kEvent, (id & 0x1fu) | from); }
    void draw(uint32_t prim, uint32_t start, uint32_t count) {
        if (!fits(4)) return;
        put(op::header(op::kDrawPrimitives)), put(prim), put(start), put(count);
    }
    void draw_indexed(uint32_t prim, uint32_t start, uint32_t count, uint32_t offset) {
        if (!fits(6)) return;
        put(op::header(op::kDrawIndexed)), put(prim), put(start), put(count), put(offset), put(0);
    }
    // HALTI2: instances and vertices of 24 bits; start is the first vertex, or the index bias of indexed draws
    // (L cmdstream.xml.h:248-275, Mesa etnaviv_emit.h:131-148)
    void draw_instanced(uint32_t prim, bool indexed, uint32_t instances, uint32_t count, uint32_t start) {
        if (!fits(4)) return;
        put(op::header(op::kDrawInstanced) | (indexed ? 0x100000u : 0u) | (prim & 0xfu) << 16 | (instances & 0xffffu));
        put((instances >> 16) << 24 | (count & 0xffffffu)), put(start), put(0);
    }
    // Rewrites the two words of a command already in the buffer, the second first (Linux etnaviv_buffer_replace_wait)
    static void patch(uint32_t* at, uint32_t head, uint32_t arg) {
        usr::dma_wmb();
        at[1] = abi::cpu_to_le32(arg);
        usr::dma_wmb();
        at[0] = abi::cpu_to_le32(head);
        usr::dma_wmb();
    }

private:
    bool fits(uint32_t words) {
        if (!_full && words + (words & 1u) <= _cap - _n) return true;
        return _full = true, false;
    }
    void put(uint32_t v) { _w[_n++] = abi::cpu_to_le32(v); }
    void pad() {
        if (_n & 1u) put(0);
    }
    void cmd2(uint32_t head, uint32_t arg) {
        if (fits(2)) put(head), put(arg);
    }

    uint32_t* _w = nullptr;
    uint32_t _cap = 0, _n = 0, _gpu = 0;
    bool _full = false;
};

// Words of the end of a submit in the ring: cache flush, TS flush, semaphore stall, event, WAIT, LINK (Linux
// etnaviv_buffer.c etnaviv_buffer_queue); the BLT engine needs its own stall
constexpr uint32_t ring_tail_words(bool blt) { return blt ? 28 : 14; }
// Words of the TLB flush before a submit whose pages changed: the state, a stall and the LINK to the submit
constexpr uint32_t kRingFlushWords = 8;

// TLB flush of a submit: none, version 1 (GL_FLUSH_MMU) or version 2 (MMUv2 configuration with the master table)
struct MmuFlush {
    uint32_t version = 0;
    uint32_t mtlb = 0;
};

// Loads the MMUv2 master table into the pipes the core has, before the MMU is on (Linux etnaviv_buffer_config_mmuv2)
inline void mmu2_config(Cmds& c, bool pipe3d, bool pipe2d, uint32_t mtlb, uint32_t safe) {
    for (uint32_t pipe = 0; pipe < 2; ++pipe) {
        if (!(pipe ? pipe2d : pipe3d)) continue;
        c.state(gl::kPipeSelect, pipe);
        c.state(mmu2::kConfiguration, mtlb | mmu2::kMode4K);
        c.state(mmu2::kSafeAddress, safe);
        c.stall(sync::kFe, sync::kPe);
    }
    c.end();
}

// Kernel ring: the FE loops on a WAIT and a LINK back to it. A submit puts its tail behind and turns the old WAIT
// into a LINK to the submit's commands. Tails wrap around, so the ring has to hold more of them than submits can be
// in flight (kRingTails): the FE has passed a tail before it is written again.
class Ring {
public:
    void init(uint32_t* cpu, uint32_t words, uint32_t gpu, uint32_t wait_cycles, bool blt) {
        _cpu = cpu, _words = words & ~1u, _gpu = gpu, _cycles = wait_cycles, _blt = blt, _head = 0, _wl = 0;
    }
    // Commands from the start of the ring: the idle loop; returns the prefetch for FE_COMMAND_CONTROL
    uint32_t start() {
        Cmds c(_cpu, _words, _gpu);
        c.wait(_cycles);
        c.link(2, _gpu);
        _wl = 0, _head = c.words();
        return 2;
    }
    uint32_t gpu() const { return _gpu; }
    uint32_t head() const { return _head; }
    uint32_t words() const { return _words; }
    // Queues commands at gpu, words64 long, whose last two words are free for the LINK back; event id signals the end.
    // pipe3d: flush the 3D caches, else the 2D engine's. False only for a ring smaller than bytes().
    bool queue(uint32_t* cmd_cpu, uint32_t cmd_gpu, uint32_t cmd_words, uint32_t event, bool pipe3d, MmuFlush flush = {}) {
        const uint32_t tail = ring_tail_words(_blt), need = tail + kRingFlushWords;
        uint32_t at = _head;
        if (at + need > _words) at = 0;
        if (_words < kRingTails * need || (at <= _wl && at + need > _wl)) return false;
        // Linux etnaviv_buffer_queue: the flush goes ahead of the submit, which it links to
        uint32_t entry = cmd_gpu, entry_words = cmd_words;
        if (flush.version) {
            Cmds f(_cpu + at, kRingFlushWords, _gpu + at * 4);
            if (flush.version == 1) {
                f.state(gl::kFlushMmu, gl::kFlushMmuAll);
            } else {
                f.state(mmu2::kConfiguration, mmu2::kModeMask | mmu2::kFlush | flush.mtlb);
                f.stall(sync::kFe, sync::kPe);
            }
            f.link((cmd_words + 1) / 2, cmd_gpu);
            if (f.full()) return false;
            entry = _gpu + at * 4, entry_words = f.words(), at += f.words();
        }
        Cmds t(_cpu + at, tail, _gpu + at * 4);
        if (pipe3d) {
            t.state(gl::kFlushCache, gl::kFlushDepth | gl::kFlushColor | gl::kFlushShaderL1);
            t.state(ts::kFlushCache, ts::kFlush);
        } else {
            t.state(gl::kFlushCache, gl::kFlushPe2d);
        }
        t.stall(sync::kFe, sync::kPe);
        if (_blt) {
            t.state(blt::kEnable, 1);
            t.stall(sync::kFe, sync::kBlt);
            t.state(blt::kEnable, 0);
        }
        t.event(event, gl::kEventFromPe);
        const uint32_t wl = at + t.words();
        t.wait(_cycles);
        t.link(2, _gpu + wl * 4);
        if (t.full()) return false;
        // The submit returns to the tail, the old WAIT jumps to the submit
        Cmds::patch(cmd_cpu + cmd_words - 2, op::header(op::kLink) | ((t.words() + 1) / 2), _gpu + at * 4);
        Cmds::patch(_cpu + _wl, op::header(op::kLink) | ((entry_words + 1) / 2), entry);
        _wl = wl, _head = at + t.words();
        return true;
    }
    static constexpr uint32_t kRingTails = 64;
    static constexpr uint32_t bytes(bool blt) { return kRingTails * (ring_tail_words(blt) + kRingFlushWords) * 4; }

    // GPU address of the WAIT the FE loops on when it is idle
    uint32_t wait_gpu() const { return _gpu + _wl * 4; }

private:
    uint32_t* _cpu = nullptr;
    uint32_t _words = 0, _gpu = 0, _cycles = 0, _head = 0, _wl = 0;
    bool _blt = false;
};

} // namespace fb::viv
