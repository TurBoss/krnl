// PS3 LV1 hypervisor calls: sc 1 with the call number in r11, arguments in r3-r10, status in r3, results r4-r10
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace ps3::lv1 {

// Call numbers [linux arch/powerpc/include/asm/lv1call.h:221-320]
enum Call : uint64_t {
    kWriteHtabEntry = 1,
    kConstructVirtualAddressSpace = 2,
    kSelectVirtualAddressSpace = 7,
    kPause = 9,
    kConfigureIrqStateBitmap = 11,
    kConnectIrqPlugExt = 12,
    kDisconnectIrqPlugExt = 17,
    kConstructEventReceivePort = 18,
    kDestructEventReceivePort = 19,
    kDestructVirtualAddressSpace = 10,
    kEndOfInterruptExt = 30,
    kDidUpdateInterruptMask = 31,
    kGetLogicalPpeId = 69,
    kGetLogicalPartitionId = 74,
    kReadRepositoryNode = 91,
    kReadHtabEntries = 95,
    kInsertHtabEntry = 158,
    kReadVirtualUart = 162,
    kWriteVirtualUart = 163,
    kSetVirtualUartParam = 164,
    kGetVirtualUartParam = 165,
    kConfigureVirtualUartIrq = 166,
    kGpuOpen = 210,
    kGpuClose = 211,
    kGpuDeviceMap = 212,
    kGpuDeviceUnmap = 213,
    kGpuMemoryAllocate = 214,
    kGpuMemoryFree = 216,
    kGpuContextAllocate = 217,
    kGpuContextFree = 218,
    kGpuContextIomap = 221,
    kGpuContextAttribute = 225,
    kGpuContextIntr = 227,
    kGpuAttribute = 228,
    kGetRtc = 232,
    kPanic = 255,
};

// Results of a call: status and up to seven values
struct Result {
    int64_t status;
    uint64_t v[7];
};

#if defined(__powerpc64__) && !defined(PS3_LV1_HOST_TEST)
inline Result call(uint64_t num, uint64_t a1 = 0, uint64_t a2 = 0, uint64_t a3 = 0, uint64_t a4 = 0, uint64_t a5 = 0,
                   uint64_t a6 = 0, uint64_t a7 = 0, uint64_t a8 = 0) {
    register uint64_t r3 asm("r3") = a1;
    register uint64_t r4 asm("r4") = a2;
    register uint64_t r5 asm("r5") = a3;
    register uint64_t r6 asm("r6") = a4;
    register uint64_t r7 asm("r7") = a5;
    register uint64_t r8 asm("r8") = a6;
    register uint64_t r9 asm("r9") = a7;
    register uint64_t r10 asm("r10") = a8;
    register uint64_t r11 asm("r11") = num;
    asm volatile("sc 1"
                 : "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7), "+r"(r8), "+r"(r9), "+r"(r10), "+r"(r11)
                 :
                 : "r0", "r12", "cr0", "cr1", "cr5", "cr6", "cr7", "ctr", "xer", "memory");
    // LV1 status is 32 bit [linux arch/powerpc/platforms/ps3/hvcall.S:14]
    return Result{static_cast<int32_t>(r3), {r4, r5, r6, r7, r8, r9, r10}};
}
#else
// Host tests install their own LV1
Result call(uint64_t num, uint64_t a1 = 0, uint64_t a2 = 0, uint64_t a3 = 0, uint64_t a4 = 0, uint64_t a5 = 0,
            uint64_t a6 = 0, uint64_t a7 = 0, uint64_t a8 = 0);
#endif

} // namespace ps3::lv1
