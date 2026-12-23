// Intel Xe uncore: polling, logging, Gen12 forcewake domains and the pcode mailbox
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "xe.h"
#include "regs.h"
#include "xe_tables.h"

namespace fb::xe {

bool Device::wait(uint32_t reg, uint32_t mask, uint32_t val, uint32_t timeout_us) const {
    return wait_for([&] { return (rd(reg) & mask) == val; }, timeout_us);
}

namespace {

size_t put_hex(char* out, size_t p, uint64_t v) {
    out[p++] = '0';
    out[p++] = 'x';
    int sh = 60;
    while (sh > 0 && !((v >> sh) & 0xf)) sh -= 4;
    for (; sh >= 0; sh -= 4) out[p++] = "0123456789abcdef"[(v >> sh) & 0xf];
    return p;
}

// Set / ack registers per domain in kFw* bit order (intel_uncore.c:2195-2236).
struct FwRegs {
    uint32_t set, ack;
};
constexpr FwRegs kFwRegs[kFwDomains] = {
    {reg::kForcewakeRender, reg::kForcewakeAckRender},
    {reg::kForcewakeGt, reg::kForcewakeAckGt},
    {reg::kForcewakeVdbox0, reg::kForcewakeAckVdbox0},
    {reg::kForcewakeVdbox2, reg::kForcewakeAckVdbox2},
    {reg::kForcewakeVebox0, reg::kForcewakeAckVebox0},
    {reg::kForcewakeGt, reg::kForcewakeAckGtMtl},
};
static_assert(tables::kFwRender == kFwRender && tables::kFwGt == kFwGt && tables::kFwVebox0 == kFwVebox0);

// From 12.70 on the GT domain acks at 0xdfc, and the media domains belong to the media GT (xe_force_wake_init_gt()).
uint32_t fw_gsi(const Device& d, uint32_t dom) { return d.gmd() && dom >= 2 ? kMediaGsi : 0; }
uint32_t fw_set(const Device& d, uint32_t dom) { return kFwRegs[dom].set + fw_gsi(d, dom); }
uint32_t fw_ack(const Device& d, uint32_t dom) {
    return (dom == 1 && d.gmd() ? reg::kForcewakeAckGtMtl : kFwRegs[dom].ack) + fw_gsi(d, dom);
}

constexpr uint32_t masked_en(uint32_t b) { return b << 16 | b; }
constexpr uint32_t masked_dis(uint32_t b) { return b << 16; }

bool wait_ack(const Device& d, uint32_t dom, uint32_t bit, bool set) {
    return d.wait(fw_ack(d, dom), bit, set ? bit : 0, reg::kForcewakeAckTimeoutMs * 1000);
}

// fw_domain_wait_ack_with_fallback(): kick the ack state machine with the fallback bit (intel_uncore.c:212-251).
bool wait_ack_fallback(const Device& d, uint32_t dom, bool set) {
    if (wait_ack(d, dom, reg::kForcewakeKernel, set)) return true;
    for (uint32_t pass = 1; pass <= 10; ++pass) {
        (void)wait_ack(d, dom, reg::kForcewakeKernelFallback, false);
        d.wr(fw_set(d, dom), masked_en(reg::kForcewakeKernelFallback));
        d.delay_us(10 * pass);
        (void)wait_ack(d, dom, reg::kForcewakeKernelFallback, true);
        const bool ok = ((d.rd(fw_ack(d, dom)) & reg::kForcewakeKernel) != 0) == set;
        d.wr(fw_set(d, dom), masked_dis(reg::kForcewakeKernelFallback));
        if (ok) return true;
    }
    return wait_ack(d, dom, reg::kForcewakeKernel, set);
}

} // namespace

void Device::log(const char* a, uint64_t v, const char* b, uint64_t w) const {
    char m[160];
    size_t p = usr::append_str(m, 0, "[intel-xe] ");
    p = usr::append_str(m, p, a);
    if (v != ~0ull) p = put_hex(m, p, v);
    if (b) p = usr::append_str(m, p, b);
    if (w != ~0ull) p = put_hex(m, p, w);
    m[p++] = '\n';
    sys.log(m, p);
}

bool Device::fail(const char* why) {
    status = why;
    log(why);
    return false;
}

uint32_t fw_domains_for(uint32_t reg) {
    size_t lo = 0, hi = sizeof(tables::kFwRanges) / sizeof(tables::kFwRanges[0]);
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        const auto& r = tables::kFwRanges[mid];
        if (reg < r.start) hi = mid;
        else if (reg > r.end) lo = mid + 1;
        else return r.domains;
    }
    return 0;
}

// Domains of the DG1 engines RCS, BCS, VCS0, VCS2, VECS0 (i915_pci.c:666-668), reset without waiting for acks
// (WaRsClearFWBitsAtReset, fw_domain_reset() intel_uncore.c:138-151).
void fw_init(Device& d) {
    // From 12.70 on the primary GT has only RCS/BCS/CCS; media is a separate GT at 0x380000.
    d.fw_present = !d.gmd() ? (kFwRender | kFwGt | kFwVdbox0 | kFwVdbox2 | kFwVebox0) : kFwRender | kFwGt | (d.media ? kFwMediaGt : 0);
    if (d.vf) d.fw_present = 0; // Linux xe skips all forcewake register access on VFs
    if (d.igpu) d.fw_present = kFwRender | kFwGt;
    for (uint32_t i = 0; i < kFwDomains; ++i) {
        d.fw_count[i] = 0;
        if (d.fw_present & (1u << i)) d.wr(fw_set(d, i), masked_dis(0xefff));
    }
    if (!d.igpu || !fw_get(d, kFwGt)) return;
    // Fused-off media engines never acknowledge their domain (TGL vol 2c "Mirror of GT VEBOX and VDBOX Disable")
    const uint32_t fuse = d.rd(reg::kVdboxVeboxDisable);
    fw_put(d, kFwGt);
    const uint32_t media = (fuse & 1 ? 0 : kFwVdbox0) | (fuse & 4 ? 0 : kFwVdbox2) |
                           (fuse >> reg::kVeboxDisableShift & 1 ? 0 : kFwVebox0);
    for (uint32_t i = 0; i < kFwDomains; ++i)
        if (media & (1u << i)) d.wr(fw_set(d, i), masked_dis(0xefff));
    d.fw_present |= media;
}

// fw_domains_get_with_fallback(): request all domains, then wait for every ack (intel_uncore.c:332-352).
bool fw_get(Device& d, uint32_t domains) {
    if (d.vf) return true; // __domain_ctl/__domain_wait are no-ops for VFs
    uint32_t wake = 0;
    for (uint32_t i = 0; i < kFwDomains; ++i)
        if ((domains & d.fw_present & (1u << i)) && d.fw_count[i]++ == 0) wake |= 1u << i;
    for (uint32_t i = 0; i < kFwDomains; ++i)
        if (wake & (1u << i)) {
            (void)wait_ack_fallback(d, i, false);
            d.wr(fw_set(d, i), masked_en(reg::kForcewakeKernel));
        }
    bool ok = true;
    for (uint32_t i = 0; i < kFwDomains; ++i)
        if ((wake & (1u << i)) && !wait_ack_fallback(d, i, true)) ok = false;
    if (!ok) {
        fw_put(d, domains);
        return d.fail("forcewake: ack timeout");
    }
    return true;
}

void fw_put(Device& d, uint32_t domains) {
    if (d.vf) return;
    for (uint32_t i = 0; i < kFwDomains; ++i)
        if ((domains & d.fw_present & (1u << i)) && d.fw_count[i] && --d.fw_count[i] == 0)
            d.wr(fw_set(d, i), masked_dis(reg::kForcewakeKernel));
}

// __snb_pcode_rw(): the mailbox is outside every forcewake domain (intel_pcode.c:60-97).
bool pcode_rw(Device& d, uint32_t mbox, uint32_t& data0, uint32_t* data1, uint32_t timeout_ms) {
    if (d.rd(reg::kPcodeMailbox) & reg::kPcodeReady) return false;
    d.wr(reg::kPcodeData, data0);
    d.wr(reg::kPcodeData1, data1 ? *data1 : 0);
    d.wr(reg::kPcodeMailbox, reg::kPcodeReady | mbox);
    if (!d.wait(reg::kPcodeMailbox, reg::kPcodeReady, 0, timeout_ms * 1000)) return false;
    data0 = d.rd(reg::kPcodeData);
    if (data1) *data1 = d.rd(reg::kPcodeData1);
    return (d.rd(reg::kPcodeMailbox) & reg::kPcodeErrorMask) == reg::kPcodeSuccess;
}

// skl_pcode_request(): resend until (reply & mask) == value or timeout (intel_pcode.c:153-208).
bool pcode_request(Device& d, uint32_t mbox, uint32_t request, uint32_t reply_mask, uint32_t reply,
                   uint32_t timeout_ms) {
    return d.wait_for(
        [&] {
            uint32_t v = request;
            return pcode_rw(d, mbox, v, nullptr, 1) && (v & reply_mask) == reply;
        },
        timeout_ms * 1000);
}

// pcode_init_wait(): mailbox idle, then DG1_PCODE_STATUS reports uncore init complete (intel_pcode.c:211-225).
bool pcode_wait_init(Device& d, uint32_t timeout_ms) {
    if (!d.wait(reg::kPcodeMailbox, reg::kPcodeReady, 0, timeout_ms * 1000)) return false;
    return pcode_request(d, reg::kPcodeDg1Status, reg::kDg1UncoreGetInitStatus, reg::kDg1UncoreInitStatusComplete,
                         reg::kDg1UncoreInitStatusComplete, timeout_ms);
}

} // namespace fb::xe
