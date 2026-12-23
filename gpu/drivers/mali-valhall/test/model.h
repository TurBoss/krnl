// Host model of a Mali CSF GPU: registers, MMU page walks, firmware interfaces and a subset of the CS instructions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "fake-kernel.h"
#include "drivers/mali-common/mmu.h"
#include "drivers/mali-valhall/cs.h"
#include "drivers/mali-valhall/csf.h"
#include "drivers/mali-valhall/regs.h"

#include <map>
#include <vector>

namespace model {

using namespace fb::valhall;
namespace mc = fb::mali_common;

// The interface layout this model's firmware publishes in the shared section
constexpr uint32_t kGroups = 4, kStreams = 8, kGroupStride = 0x100, kStreamStride = 0x0C, kCsRegs = 96, kScoreboards = 8;
constexpr uint32_t kGlbIn = 0x10000, kGlbOut = 0x11000, kCsgIn = 0x20000, kCsgOut = 0x30000, kCsIn = 0x40000,
                   kCsOut = 0x60000, kSharedBytes = 0x80000;
constexpr uint32_t kIfaceVersion = csf::version(1, 1, 0);
constexpr uint32_t kSuspendSize = 0x3000;
constexpr uint32_t kExceptionUnknownOp = 0x48, kExceptionTranslation = 0xC1; // values of this model only

struct As {
    uint64_t transtab = 0, memattr = 0, transcfg = 0, lockaddr = 0;
    uint64_t live_transtab = 0, live_memattr = 0, live_transcfg = 0;
    uint32_t fault_status = 0;
    uint64_t fault_addr = 0;
    uint32_t updates = 0, locks = 0, flushes = 0;
};

struct Stream {
    bool started = false;
    uint64_t regs[kCsRegs / 2]{}; // pairs
    uint32_t r32[kCsRegs]{};
    bool blocked = false;
    uint64_t executed = 0;
};

struct Gpu {
    std::map<uint32_t, uint32_t> regs;
    As as[8];
    bool mcu_running = false;
    uint64_t mcu_boot_at = 0; // fake time at which the MCU has booted, 0 = idle
    uint32_t boots = 0, resets = 0, doorbells = 0, cache_flushes = 0, pings = 0;
    Stream cs[kGroups][kStreams];
    std::vector<std::string> trace;
    uint64_t last_fault_va = 0; // kept over resets
    bool fail_boot = false;
    uint32_t shader_present = 0x50005, tiler_present = 1, l2_present = 1;

    Gpu() { power_on_defaults(); }

    void power_on_defaults() {
        regs.clear();
        regs[mc::kGpuId] = 0xA8670005u;
        regs[mc::kL2Features] = 0x07120206u;
        regs[mc::kCoreFeatures] = 0x2u;
        regs[mc::kTilerFeatures] = 0x809u;
        regs[mc::kMemFeatures] = 0x1u;
        regs[mc::kMmuFeatures] = 0x3030u; // 48 VA and PA bits: the host addresses stand for bus addresses
        regs[mc::kAsPresent] = 0xFFu;
        regs[kGpuCsfId] = 0x40A00000u;
        regs[kGpuThreadMaxThreads] = 1024;
        regs[kGpuThreadMaxWorkgroup] = 1024;
        regs[kGpuCoherencyFeatures] = 1u << kCoherencyAceLite;
        regs[mc::kShaderPresentLo] = shader_present;
        regs[mc::kTilerPresentLo] = tiler_present;
        regs[mc::kL2PresentLo] = l2_present;
        for (auto& a : as) a = As{};
        mcu_running = false, mcu_boot_at = 0;
        for (auto& g : cs)
            for (auto& s : g) s = Stream{};
    }

    // Memory through an address space: bus addresses are host addresses (fake kDmaAlloc maps them 1:1)
    uint8_t* walk(uint32_t asn, uint64_t va, bool write, bool exec = false) {
        const As& a = as[asn];
        if ((a.live_transcfg & 0xF) != mc::kTranscfgAarch64_4k || !a.live_transtab) return nullptr;
        uint64_t table = a.live_transtab & mc::kPteAddrMask;
        for (uint32_t level = 0; level < 4; ++level) {
            const uint32_t idx = (va >> (39 - 9 * level)) & 511u;
            const uint64_t e = reinterpret_cast<const uint64_t*>(table)[idx];
            if ((e & 3u) != 3u) return nullptr;
            if (level == 3) {
                if (!(e & mc::kPteAccess)) return nullptr;
                if (write && (e & mc::kPteReadOnly)) return nullptr;
                if (exec && (e & mc::kPteNoExec)) return nullptr;
                return reinterpret_cast<uint8_t*>((e & mc::kPteAddrMask) | (va & 4095u));
            }
            table = e & mc::kPteAddrMask;
        }
        return nullptr;
    }
    template <class T> bool rd(uint32_t asn, uint64_t va, T& v) {
        uint8_t* p = walk(asn, va, false);
        if (!p || ((va & 4095u) + sizeof(T) > 4096u)) return false;
        memcpy(&v, p, sizeof(T));
        return true;
    }
    template <class T> bool wr(uint32_t asn, uint64_t va, T v) {
        uint8_t* p = walk(asn, va, true);
        if (!p || ((va & 4095u) + sizeof(T) > 4096u)) return false;
        memcpy(p, &v, sizeof(T));
        return true;
    }
    uint32_t mcu_rd(uint32_t va) {
        uint32_t v = 0;
        if (!rd(0, va, v)) mmu_fault(0, va);
        return v;
    }
    void mcu_wr(uint32_t va, uint32_t v) {
        if (!wr(0, va, v)) mmu_fault(0, va);
    }
    uint64_t mcu_rd64(uint32_t va) { return mcu_rd(va) | uint64_t(mcu_rd(va + 4)) << 32; }
    void mcu_wr64(uint32_t va, uint64_t v) { mcu_wr(va, uint32_t(v)), mcu_wr(va + 4, uint32_t(v >> 32)); }

    void mmu_fault(uint32_t asn, uint64_t va) {
        as[asn].fault_status = kExceptionTranslation;
        as[asn].fault_addr = va;
        last_fault_va = va;
        regs[mc::kMmuIrqRawstat] |= 1u << asn;
        trace.push_back("fault AS" + std::to_string(asn));
    }

    void raise_job(uint32_t bits) { regs[mc::kJobIrqRawstat] |= bits; }

    uint32_t read(uint32_t off) {
        if ((off & 0xFFFFFFC0u) >= mc::kAsBase && off < mc::kAsBase + 8 * mc::kAsStride) {
            const uint32_t n = (off - mc::kAsBase) / mc::kAsStride, r = (off - mc::kAsBase) % mc::kAsStride;
            const As& a = as[n];
            switch (r) {
            case mc::kAsTranstabLo: return uint32_t(a.transtab);
            case mc::kAsTranstabHi: return uint32_t(a.transtab >> 32);
            case mc::kAsMemattrLo: return uint32_t(a.memattr);
            case mc::kAsMemattrHi: return uint32_t(a.memattr >> 32);
            case mc::kAsTranscfgLo: return uint32_t(a.transcfg);
            case mc::kAsTranscfgHi: return uint32_t(a.transcfg >> 32);
            case mc::kAsFaultStatus: return a.fault_status;
            case mc::kAsFaultAddrLo: return uint32_t(a.fault_addr);
            case mc::kAsFaultAddrLo + 4: return uint32_t(a.fault_addr >> 32);
            case mc::kAsStatus: return 0;
            default: return 0;
            }
        }
        if (off == kMcuStatus) return mcu_running ? kMcuStatusEnabled : kMcuStatusDisabled;
        if (off == kLatestFlushId) return cache_flushes;
        auto it = regs.find(off);
        return it == regs.end() ? 0 : it->second;
    }

    void write(uint32_t off, uint32_t v) {
        if (off >= 0x80000u) {
            if ((off & 0xFFFFu) == 0) doorbell((off - 0x80000u) >> 16);
            return;
        }
        if (off >= mc::kAsBase && off < mc::kAsBase + 8 * mc::kAsStride) {
            const uint32_t n = (off - mc::kAsBase) / mc::kAsStride, r = (off - mc::kAsBase) % mc::kAsStride;
            As& a = as[n];
            const auto lo = [](uint64_t& x, uint32_t w) { x = (x & ~0xFFFFFFFFull) | w; };
            const auto hi = [](uint64_t& x, uint32_t w) { x = (x & 0xFFFFFFFFull) | uint64_t(w) << 32; };
            switch (r) {
            case mc::kAsTranstabLo: lo(a.transtab, v); break;
            case mc::kAsTranstabHi: hi(a.transtab, v); break;
            case mc::kAsMemattrLo: lo(a.memattr, v); break;
            case mc::kAsMemattrHi: hi(a.memattr, v); break;
            case mc::kAsTranscfgLo: lo(a.transcfg, v); break;
            case mc::kAsTranscfgHi: hi(a.transcfg, v); break;
            case mc::kAsLockaddrLo: lo(a.lockaddr, v); break;
            case mc::kAsLockaddrLo + 4: hi(a.lockaddr, v); break;
            case mc::kAsCommand:
                if (v == mc::kAsCmdUpdate) {
                    a.live_transtab = a.transtab, a.live_memattr = a.memattr, a.live_transcfg = a.transcfg;
                    ++a.updates;
                } else if (v == mc::kAsCmdLock) {
                    ++a.locks;
                } else if (v == mc::kAsCmdFlushMem) {
                    ++a.flushes;
                }
                break;
            }
            return;
        }
        switch (off) {
        case mc::kGpuIrqClear: regs[mc::kGpuIrqRawstat] &= ~v; return;
        case mc::kJobIrqClear: regs[mc::kJobIrqRawstat] &= ~v; return;
        case mc::kMmuIrqClear: regs[mc::kMmuIrqRawstat] &= ~v; return;
        case mc::kGpuCommand:
            if (v == kGpuCmdSoftReset || v == kGpuCmdHardReset) {
                const auto keep_irq = regs[mc::kGpuIrqRawstat];
                power_on_defaults();
                ++resets;
                regs[mc::kGpuIrqRawstat] = keep_irq | mc::kGpuIrqResetCompleted;
            } else if ((v & 0xFFu) == 4u) {
                ++cache_flushes;
                regs[mc::kGpuIrqRawstat] |= mc::kGpuIrqCleanCachesDone;
            }
            trace.push_back("cmd " + std::to_string(v));
            return;
        case mc::kL2PwronLo:
            regs[mc::kL2ReadyLo] |= v;
            regs[mc::kGpuIrqRawstat] |= mc::kGpuIrqPowerChanged;
            return;
        case kMcuControl:
            if (v == kMcuControlAuto || v == kMcuControlEnable) {
                mcu_boot_at = fake::now_us + 2000; // the MCU takes a while
            } else if (v == kMcuControlDisable) {
                mcu_running = false, mcu_boot_at = 0;
            }
            regs[off] = v;
            return;
        }
        regs[off] = v;
    }

    // Called by the fake kernel whenever time passes
    void tick() {
        if (mcu_boot_at && fake::now_us >= mcu_boot_at) {
            mcu_boot_at = 0;
            boot();
        }
    }

    // The firmware publishes the interfaces in its shared section and reports through the global interrupt
    void boot() {
        if (fail_boot || !walk(0, csf::kSharedRegionStart, true)) return;
        const uint32_t s = csf::kSharedRegionStart;
        for (uint32_t off = 0; off < kSharedBytes; off += 4) mcu_wr(s + off, 0);
        mcu_wr(s + csf::glb::kVersion, kIfaceVersion);
        mcu_wr(s + csf::glb::kFeatures, 0);
        mcu_wr(s + csf::glb::kInputVa, s + kGlbIn);
        mcu_wr(s + csf::glb::kOutputVa, s + kGlbOut);
        mcu_wr(s + csf::glb::kGroupNum, kGroups);
        mcu_wr(s + csf::glb::kGroupStride, kGroupStride);
        for (uint32_t i = 0; i < kGroups; ++i) {
            const uint32_t c = s + csf::kGroupControlOffset + i * kGroupStride;
            mcu_wr(c + csf::csg::kFeatures, 0);
            mcu_wr(c + csf::csg::kInputVa, s + kCsgIn + i * 0x1000);
            mcu_wr(c + csf::csg::kOutputVa, s + kCsgOut + i * 0x1000);
            mcu_wr(c + csf::csg::kSuspendSize, kSuspendSize);
            mcu_wr(c + csf::csg::kStreamNum, kStreams);
            mcu_wr(c + csf::csg::kStreamStride, kStreamStride);
            for (uint32_t j = 0; j < kStreams; ++j) {
                const uint32_t sc = c + csf::kStreamControlOffset + j * kStreamStride;
                mcu_wr(sc + csf::csi::kFeatures, (kCsRegs - 1) | kScoreboards << 8 | csf::csi::kFeatCompute |
                                                     csf::csi::kFeatFragment | csf::csi::kFeatTiler);
                mcu_wr(sc + csf::csi::kInputVa, s + kCsIn + (i * kStreams + j) * 0x100);
                mcu_wr(sc + csf::csi::kOutputVa, s + kCsOut + (i * kStreams + j) * 0x100);
            }
        }
        mcu_running = true;
        ++boots;
        raise_job(kJobIrqGlobal);
    }

    uint32_t glb_in(uint32_t r) { return mcu_rd(csf::kSharedRegionStart + kGlbIn + r); }
    uint32_t glb_out_addr(uint32_t r) { return csf::kSharedRegionStart + kGlbOut + r; }
    uint32_t csg_in_addr(uint32_t i, uint32_t r) { return csf::kSharedRegionStart + kCsgIn + i * 0x1000 + r; }
    uint32_t csg_out_addr(uint32_t i, uint32_t r) { return csf::kSharedRegionStart + kCsgOut + i * 0x1000 + r; }
    uint32_t cs_in_addr(uint32_t i, uint32_t j, uint32_t r) { return csf::kSharedRegionStart + kCsIn + (i * kStreams + j) * 0x100 + r; }
    uint32_t cs_out_addr(uint32_t i, uint32_t j, uint32_t r) { return csf::kSharedRegionStart + kCsOut + (i * kStreams + j) * 0x100 + r; }

    void doorbell(uint32_t n) {
        ++doorbells;
        if (!mcu_running) return;
        if (n == kGlobalDoorbell) {
            global();
            return;
        }
        for (uint32_t i = 0; i < kGroups; ++i)
            for (uint32_t j = 0; j < kStreams; ++j)
                if (cs[i][j].started && ((mcu_rd(cs_in_addr(i, j, csf::csi::kConfig)) >> 8) & 0xFFu) == n) run(i, j);
    }

    void global() {
        const uint32_t req = glb_in(csf::glb::kReq), ack = mcu_rd(glb_out_addr(csf::glb::kAck));
        const uint32_t pending = (req ^ ack) & csf::glb::kReqMask;
        if (pending & csf::glb::kPing) ++pings;
        if (pending & csf::glb::kHalt) mcu_running = false;
        mcu_wr(glb_out_addr(csf::glb::kAck), (ack & ~csf::glb::kReqMask) | (req & csf::glb::kReqMask));
        const uint32_t dreq = glb_in(csf::glb::kDoorbellReq), dack = mcu_rd(glb_out_addr(csf::glb::kDoorbellAck));
        for (uint32_t m = dreq ^ dack; m; m &= m - 1) {
            const uint32_t i = uint32_t(__builtin_ctz(m));
            if (i < kGroups) group(i);
        }
        mcu_wr(glb_out_addr(csf::glb::kDoorbellAck), dreq);
        if (pending) raise_job(kJobIrqGlobal);
    }

    void group(uint32_t i) {
        const uint32_t req = mcu_rd(csg_in_addr(i, csf::csg::kReq)), ack = mcu_rd(csg_out_addr(i, csf::csg::kAck));
        const uint32_t pending = (req ^ ack) & csf::csg::kReqMask;
        if (pending) {
            mcu_wr(csg_out_addr(i, csf::csg::kAck), (ack & ~csf::csg::kReqMask) | (req & csf::csg::kReqMask));
            if ((req & csf::csg::kStateMask) == csf::csg::kStateTerminate)
                for (auto& s : cs[i]) s.started = false;
            raise_job(1u << i);
        }
        const uint32_t dreq = mcu_rd(csg_in_addr(i, csf::csg::kDoorbellReq)), dack = mcu_rd(csg_out_addr(i, csf::csg::kDoorbellAck));
        for (uint32_t m = dreq ^ dack; m; m &= m - 1) {
            const uint32_t j = uint32_t(__builtin_ctz(m));
            if (j < kStreams) stream_req(i, j);
        }
        mcu_wr(csg_out_addr(i, csf::csg::kDoorbellAck), dreq);
    }

    void stream_req(uint32_t i, uint32_t j) {
        const uint32_t req = mcu_rd(cs_in_addr(i, j, csf::csi::kReq)), ack = mcu_rd(cs_out_addr(i, j, csf::csi::kAck));
        const uint32_t mask = csf::csi::kStateMask | csf::csi::kIdleSyncWait | csf::csi::kIdleEmpty;
        mcu_wr(cs_out_addr(i, j, csf::csi::kAck), (ack & ~mask) | (req & mask));
        cs[i][j].started = (req & csf::csi::kStateMask) == csf::csi::kStateStart;
        if (cs[i][j].started) run(i, j);
    }

    // Stream fault: the stream stops, its group reports a fatal event
    void fatal(uint32_t i, uint32_t j, uint32_t type, uint64_t info) {
        Stream& s = cs[i][j];
        s.started = false;
        mcu_wr(cs_out_addr(i, j, csf::csi::kFatal), type);
        mcu_wr64(cs_out_addr(i, j, csf::csi::kFatalInfo), info);
        const uint32_t ack = mcu_rd(cs_out_addr(i, j, csf::csi::kAck));
        mcu_wr(cs_out_addr(i, j, csf::csi::kAck), ack ^ csf::csi::kFatalEvt);
        const uint32_t irq = mcu_rd(csg_out_addr(i, csf::csg::kCsIrqReq));
        mcu_wr(csg_out_addr(i, csf::csg::kCsIrqReq), irq ^ (1u << j));
        raise_job(1u << i);
        trace.push_back("fatal " + std::to_string(type));
    }

    uint32_t& reg32(Stream& s, uint32_t r) { return s.r32[r % kCsRegs]; }
    uint64_t reg64(Stream& s, uint32_t r) { return s.r32[r % kCsRegs] | uint64_t(s.r32[(r + 1) % kCsRegs]) << 32; }
    void set64(Stream& s, uint32_t r, uint64_t v) { s.r32[r % kCsRegs] = uint32_t(v), s.r32[(r + 1) % kCsRegs] = uint32_t(v >> 32); }

    // Instructions [va, va + bytes) of the GPU address space; false stops the stream
    bool exec(uint32_t i, uint32_t j, uint64_t va, uint64_t bytes, uint32_t depth) {
        Stream& s = cs[i][j];
        for (uint64_t off = 0; off < bytes; off += 8) {
            uint64_t w = 0;
            if (!rd(1, va + off, w)) return mmu_fault(1, va + off), fatal(i, j, kExceptionTranslation, va + off), false;
            if (!step(i, j, s, w, depth)) return false;
        }
        return true;
    }

    bool step(uint32_t i, uint32_t j, Stream& s, uint64_t w, uint32_t depth) {
        const uint32_t d = uint32_t(cs::get(w, 48, 8)), a = uint32_t(cs::get(w, 40, 8)), b = uint32_t(cs::get(w, 32, 8));
        ++s.executed;
        switch (cs::opcode(w)) {
        case cs::Op::kNop:
        case cs::Op::kWait:
        case cs::Op::kErrorBarrier:
        case cs::Op::kFlushCache2: return true;
        case cs::Op::kMove48: set64(s, d, cs::get(w, 0, 48)); return true;
        case cs::Op::kMove32: reg32(s, d) = uint32_t(w); return true;
        case cs::Op::kAddImm32: reg32(s, d) = reg32(s, a) + uint32_t(w); return true;
        case cs::Op::kAddImm64: set64(s, d, reg64(s, a) + uint64_t(int64_t(int32_t(uint32_t(w))))); return true;
        case cs::Op::kStoreMultiple:
        case cs::Op::kLoadMultiple: {
            const uint64_t base = reg64(s, a) + uint64_t(int64_t(int16_t(uint16_t(w))));
            const uint32_t mask = uint32_t(cs::get(w, 16, 16));
            for (uint32_t k = 0, n = 0; k < 16; ++k) {
                if (!(mask & (1u << k))) continue;
                const uint64_t at = base + 4u * n++;
                bool ok = cs::opcode(w) == cs::Op::kStoreMultiple ? wr(1, at, reg32(s, d + k)) : rd(1, at, reg32(s, d + k));
                if (!ok) return mmu_fault(1, at), fatal(i, j, kExceptionTranslation, at), false;
            }
            return true;
        }
        case cs::Op::kCall: {
            if (depth > 7) return fatal(i, j, kExceptionUnknownOp, w), false;
            return exec(i, j, reg64(s, a), reg32(s, b), depth + 1);
        }
        case cs::Op::kSyncAdd64:
        case cs::Op::kSyncSet64: {
            const uint64_t at = reg64(s, a);
            uint64_t v = 0;
            if (!rd(1, at, v)) return mmu_fault(1, at), fatal(i, j, kExceptionTranslation, at), false;
            v = cs::opcode(w) == cs::Op::kSyncAdd64 ? v + reg64(s, b) : reg64(s, b);
            (void)wr(1, at, v);
            const uint32_t ack = mcu_rd(csg_out_addr(i, csf::csg::kAck));
            mcu_wr(csg_out_addr(i, csf::csg::kAck), ack ^ csf::csg::kSyncUpdate);
            raise_job(1u << i);
            return true;
        }
        case cs::Op::kSyncWait64: {
            const uint64_t at = reg64(s, a);
            uint64_t v = 0;
            if (!rd(1, at, v)) return mmu_fault(1, at), fatal(i, j, kExceptionTranslation, at), false;
            const uint64_t ref = reg64(s, b);
            bool ok = false;
            switch (cs::Cond(cs::get(w, 28, 4))) {
            case cs::Cond::kGreater: ok = v > ref; break;
            case cs::Cond::kEqual: ok = v == ref; break;
            case cs::Cond::kGequal: ok = v >= ref; break;
            default: ok = v <= ref; break;
            }
            s.blocked = !ok;
            return ok;
        }
        default: return fatal(i, j, kExceptionUnknownOp, w), false;
        }
    }

    // Runs the ring of stream (i, j) from extract to insert
    void run(uint32_t i, uint32_t j) {
        Stream& s = cs[i][j];
        const uint64_t base = mcu_rd64(cs_in_addr(i, j, csf::csi::kRingbufBase));
        const uint32_t size = mcu_rd(cs_in_addr(i, j, csf::csi::kRingbufSize));
        const uint32_t in = uint32_t(mcu_rd64(cs_in_addr(i, j, csf::csi::kRingbufInput)));
        const uint32_t out = uint32_t(mcu_rd64(cs_in_addr(i, j, csf::csi::kRingbufOutput)));
        if (!size || (size & (size - 1))) return fatal(i, j, kExceptionUnknownOp, size);
        s.blocked = false;
        while (s.started && !s.blocked) {
            const uint64_t insert = mcu_rd64(in + csf::csi::kInsert), extract = mcu_rd64(out + csf::csi::kExtract);
            if (extract >= insert) break;
            uint64_t w = 0;
            if (!rd(1, base + (extract & (size - 1)), w))
                return mmu_fault(1, base + (extract & (size - 1))), fatal(i, j, kExceptionTranslation, extract);
            if (!step(i, j, s, w, 0)) {
                if (s.blocked) break;
                return;
            }
            mcu_wr64(out + csf::csi::kExtract, extract + 8);
        }
    }
};

inline Gpu* g_gpu = nullptr;

} // namespace model

uint32_t mali_host_rd(const volatile uint32_t*, uint32_t off) { return model::g_gpu->read(off); }
void mali_host_wr(volatile uint32_t*, uint32_t off, uint32_t v) { model::g_gpu->write(off, v); }
