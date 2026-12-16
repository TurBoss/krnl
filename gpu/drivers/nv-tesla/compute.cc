// NVIDIA Tesla COMPUTE engine (class 0x50c0 / 0x85c0): channel setup and dispatches of IR compute shaders
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Reference: Mesa nv50_compute.c (nv50_screen_compute_setup, nv50_launch_grid) and nv50_compute.xml.h.

#include "accel.h"

namespace fb::nvt {

namespace {

// nv50_compute.xml.h
enum : uint32_t {
    cDmaNotify = 0x0180, cDmaGlobal = 0x01a0, cDmaQuery = 0x01a4, cDmaLocal = 0x01b8, cDmaStack = 0x01bc,
    cDmaCodeCb = 0x01c0, cDmaTsc = 0x01c4, cDmaTic = 0x01c8, cDmaTexture = 0x01cc,
    cStackAddress = 0x0218, cStackSizeLog = 0x0220, cTscAddress = 0x022c, cCbAddr = 0x0238, cCbData = 0x023c,
    cTscFlush = 0x027c, cTicFlush = 0x0280, cUnk0290 = 0x0290, cLocalAddress = 0x0294, cLocalSizeLog = 0x029c,
    cUnk02a0 = 0x02a0, cCbDefAddress = 0x02a4, cBlockAlloc = 0x02b4, cLanes32 = 0x02b8, cRegAllocTemp = 0x02c0,
    cTicAddress = 0x02c4, cBlockdimLatch = 0x02f8, cLocalWarpsLog = 0x02fc, cLocalWarpsNoClamp = 0x0300,
    cStackWarpsLog = 0x0304, cStackWarpsNoClamp = 0x0308, cLaunch = 0x0368, cUserParamCount = 0x0374,
    cLinkedTsc = 0x0378, cCodeCbFlush = 0x0380, cUnk0384 = 0x0384, cGridId = 0x0388, cGridDim = 0x03a4,
    cSharedSize = 0x03a8, cBlockdimXy = 0x03ac, cBlockdimZ = 0x03b0, cStartId = 0x03b4, cRegMode = 0x03b8,
    cTexLimits = 0x03bc, cBindTsc = 0x03c0, cBindTic = 0x03c4, cSetProgramCb = 0x03c8, cGlobal = 0x0400,
};

} // namespace

uint16_t cp_class(uint32_t chipset) {
    // nv50_screen_compute_setup: NVA3_COMPUTE_CLASS on GT215/GT216/GT218, NV50_COMPUTE_CLASS elsewhere
    return chipset == 0xa3 || chipset == 0xa5 || chipset == 0xa8 ? 0x85c0 : 0x50c0;
}

// Channel state of the COMPUTE engine. TLS and stack are the 3D engine's areas, sized for 32 warps per MP
// (tls_bytes), so both engines allocate 32 warps (Mesa's 128 with NO_CLAMP would outgrow them).
bool cp_init(Device& d) {
    Accel& a = *d.accel;
    const uint64_t tls = a.tls.va(), stack = a.stack.va(), tic = a.txc.va(), tsc = tic + 0x10000;
    Pb pb(d, 160);
    if (!pb.ok()) return false;
    pb.mthd(kCp, mObject, kHandleCp);
    pb.mthd(kCp, cUnk02a0, 1);
    pb.mthd(kCp, cDmaNotify, kHandleVm);
    pb.mthd(kCp, cDmaStack, kHandleVm);
    pb.mthd(kCp, cStackAddress, hi(stack), lo(stack));
    pb.mthd(kCp, cStackSizeLog, 4);
    pb.mthd(kCp, cUnk0290, 1);
    pb.mthd(kCp, cLanes32, 1);
    pb.mthd(kCp, cRegMode, 2); // STRIPED
    pb.mthd(kCp, cUnk0384, 0x100);
    pb.mthd(kCp, cDmaGlobal, kHandleVm);
    for (uint32_t i = 0; i < kCpGlobals; ++i) pb.mthd(kCp, cGlobal + i * 0x20, 0, 0, 0, 0, 1); // LINEAR, unbound
    pb.mthd(kCp, cLocalWarpsLog, 5);
    pb.mthd(kCp, cLocalWarpsNoClamp, 0);
    pb.mthd(kCp, cStackWarpsLog, 5);
    pb.mthd(kCp, cStackWarpsNoClamp, 0);
    pb.mthd(kCp, cUserParamCount, 0);
    pb.mthd(kCp, cDmaTexture, kHandleVm);
    pb.mthd(kCp, cTexLimits, 0x54);
    pb.mthd(kCp, cLinkedTsc, 0);
    pb.mthd(kCp, cDmaTic, kHandleVm);
    pb.mthd(kCp, cTicAddress, hi(tic), lo(tic), kTexEntries - 1);
    pb.mthd(kCp, cDmaTsc, kHandleVm);
    pb.mthd(kCp, cTscAddress, hi(tsc), lo(tsc), kTexEntries - 1);
    pb.mthd(kCp, cDmaCodeCb, kHandleVm);
    pb.mthd(kCp, cDmaLocal, kHandleVm);
    pb.mthd(kCp, cLocalAddress, hi(tls), lo(tls), static_cast<uint32_t>(__builtin_ctz(a.tls_thread / 8)));
    pb.mthd(kCp, cDmaQuery, kHandleVm);
    return true;
}

// TLS growth moves the area for both engines (tls_reserve)
void cp_local(Pb& pb, const Accel& a) {
    pb.mthd(kCp, cLocalAddress, hi(a.tls.va()), lo(a.tls.va()), static_cast<uint32_t>(__builtin_ctz(a.tls_thread / 8)));
}

} // namespace fb::nvt
