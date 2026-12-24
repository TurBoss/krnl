// Apple AGX firmware structures as field schemas with their version conditions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Field order, kinds and conditions from Asahi Linux drivers/gpu/drm/asahi/fw/*.rs (cited per structure); names
// follow those files. U64, U32 and GpuPointer are packed (align 1), AtomicU64 aligned (A64), F32/i32/enums as U32.
// "tail" fields: zeroed bytes up to the larger command size of m1n1's cmdqueue.py.

#pragma once

#include "drivers/apple-agx/fwlayout.h"

namespace fb::apple_agx::fw {

namespace c {
inline constexpr Cond V13 = v_ge(V::k13_0b4), V12 = v_lt(V::k13_0b4);
inline constexpr Cond V13_2 = v_ge(V::k13_2), V13_3 = v_ge(V::k13_3), V13_5 = v_ge(V::k13_5);
inline constexpr Cond G14 = g_ge(G::k14), G13 = g_lt(G::k14), G14X = g_ge(G::k14x), NoG14X = g_lt(G::k14x);
inline constexpr Cond G14Only = g_eq(G::k14);
} // namespace c

// job.rs:19
#define AGX_JobMeta(X)                                                                                      \
    X(unk_0, U16, 1, kAll) X(unk_2, U8, 1, kAll) X(no_preemption, U8, 1, kAll) X(stamp, P64, 1, kAll)      \
    X(fw_stamp, P64, 1, kAll) X(stamp_value, U32, 1, kAll) X(stamp_slot, U32, 1, kAll)                     \
    X(evctl_index, U32, 1, kAll) X(flush_stamps, U32, 1, kAll) X(uuid, U32, 1, kAll) X(event_seq, U32, 1, kAll)
AGX_FW_STRUCT(JobMeta, AGX_JobMeta)

// job.rs:35
#define AGX_EncoderParams(X)                                                                                \
    X(unk_8, U32, 1, kAll) X(sync_grow, U32, 1, kAll) X(unk_10, U32, 1, kAll) X(encoder_id, U32, 1, kAll)  \
    X(unk_18, U32, 1, kAll) X(unk_mask, U32, 1, kAll) X(sampler_array, P64, 1, kAll)                       \
    X(sampler_count, U32, 1, kAll) X(sampler_max, U32, 1, kAll)
AGX_FW_STRUCT(EncoderParams, AGX_EncoderParams)

// job.rs:49, 57
#define AGX_JobTimestamps(X) X(start, A64, 1, kAll) X(end, A64, 1, kAll)
AGX_FW_STRUCT(JobTimestamps, AGX_JobTimestamps)
#define AGX_RenderTimestamps(X) X(vtx, AGX_SUB(JobTimestamps), 1, kAll) X(frag, AGX_SUB(JobTimestamps), 1, kAll)
AGX_FW_STRUCT(RenderTimestamps, AGX_RenderTimestamps)

// job.rs:65, 82
#define AGX_Register(X) X(number, U32, 1, kAll) X(value, P64, 1, kAll)
AGX_FW_STRUCT(Register, AGX_Register)
#define AGX_RegisterArray(X)                                                                                \
    X(registers, AGX_SUB(Register), 128, kAll) X(pad, U8, 0x100, kAll) X(addr, P64, 1, kAll)               \
    X(count, U16, 1, kAll) X(length, U16, 1, kAll) X(unk_pad, U32, 1, kAll)
AGX_FW_STRUCT(RegisterArray, AGX_RegisterArray)

// job.rs:120
#define AGX_TimestampPointers(X) X(start_addr, P64, 1, kAll) X(end_addr, P64, 1, kAll)
AGX_FW_STRUCT(TimestampPointers, AGX_TimestampPointers)

// event.rs:17, 24
#define AGX_LinkedListHead(X) X(prev, P64, 1, kAll) X(next, P64, 1, kAll)
AGX_FW_STRUCT(LinkedListHead, AGX_LinkedListHead)
#define AGX_NotifierList(X) X(list_head, AGX_SUB(LinkedListHead), 1, kAll) X(unkptr_10, P64, 1, kAll)
AGX_FW_STRUCT(NotifierList, AGX_NotifierList)

// event.rs:33
#define AGX_NotifierState(X)                                                                                \
    X(unk_14, U32, 1, kAll) X(unk_18, P64, 1, kAll) X(unk_20, U32, 1, kAll) X(vm_slot, U32, 1, kAll)       \
    X(has_vtx, U32, 1, kAll) X(pstamp_vtx, P64, 4, kAll) X(has_frag, U32, 1, kAll)                         \
    X(pstamp_frag, P64, 4, kAll) X(has_comp, U32, 1, kAll) X(pstamp_comp, P64, 4, kAll)                    \
    X(unk_98_g14_0, U8, 0x14, c::G14 & c::V12) X(in_list, U32, 1, kAll)                                   \
    X(list_head, AGX_SUB(LinkedListHead), 1, kAll) X(unk_a8_g14_0, U8, 4, c::G14 & c::V12)                \
    X(unk_buf, U8, 8, c::V13)
AGX_FW_STRUCT(NotifierState, AGX_NotifierState)

// event.rs:68, 83
#define AGX_Threshold(X) X(value, A64, 1, kAll)
AGX_FW_STRUCT(Threshold, AGX_Threshold)
#define AGX_Notifier(X)                                                                                     \
    X(threshold, P64, 1, kAll) X(generation, U32, 1, kAll) X(cur_count, U32, 1, kAll)                      \
    X(unk_10, U32, 1, kAll) X(state, AGX_SUB(NotifierState), 1, kAll)
AGX_FW_STRUCT(Notifier, AGX_Notifier)

// workqueue.rs:33
#define AGX_Barrier(X)                                                                                      \
    X(tag, U32, 1, kAll) X(wait_stamp, P64, 1, kAll) X(wait_value, U32, 1, kAll) X(wait_slot, U32, 1, kAll) \
    X(stamp_self, U32, 1, kAll) X(uuid, U32, 1, kAll) X(external_barrier, U32, 1, kAll)                    \
    X(internal_barrier_type, U32, 1, kAll) X(padding, U8, 0x1c, kAll)
AGX_FW_STRUCT(Barrier, AGX_Barrier)

// workqueue.rs:48
#define AGX_GpuContextData(X)                                                                               \
    X(unk_0, U8, 1, kAll) X(unk_1, U8, 1, kAll) X(unk_2, U8, 2, kAll) X(unk_4, U8, 1, kAll)                \
    X(unk_5, U8, 1, kAll) X(unk_6, U8, 0x18, kAll) X(unk_1e, U8, 1, kAll) X(unk_1f, U8, 1, kAll)           \
    X(unk_20, U8, 3, kAll) X(unk_23, U8, 1, kAll) X(unk_24, U8, 0x1c, kAll)
AGX_FW_STRUCT(GpuContextData, AGX_GpuContextData)

// workqueue.rs:82
#define AGX_RingState(X)                                                                                    \
    X(gpu_doneptr, U32, 1, kAll) X(pad0, U8, 0xc, kAll) X(unk_10, U32, 1, kAll) X(pad1, U8, 0xc, kAll)     \
    X(unk_20, U32, 1, kAll) X(pad2, U8, 0xc, kAll) X(gpu_rptr, U32, 1, kAll) X(pad3, U8, 0xc, kAll)        \
    X(cpu_wptr, U32, 1, kAll) X(pad4, U8, 0xc, kAll) X(rb_size, U32, 1, kAll) X(pad5, U8, 0xc, kAll)       \
    X(cpu_freeptr, U32, 1, kAll) X(pad6, U8, 0xc, kAll)
AGX_FW_STRUCT(RingState, AGX_RingState)

// workqueue.rs:105
#define AGX_Priority(X)                                                                                     \
    X(p0, U32, 1, kAll) X(p1, U32, 1, kAll) X(p2, P64, 1, kAll) X(p3, U32, 1, kAll) X(p4, U32, 1, kAll)    \
    X(p5, U32, 1, kAll)
AGX_FW_STRUCT(Priority, AGX_Priority)

// workqueue.rs:130
#define AGX_QueueInfo(X)                                                                                    \
    X(state, P64, 1, kAll) X(ring, P64, 1, kAll) X(notifier_list, P64, 1, kAll) X(gpu_buf, P64, 1, kAll)   \
    X(gpu_rptr1, U32, 1, kAll) X(gpu_rptr2, U32, 1, kAll) X(gpu_rptr3, U32, 1, kAll)                       \
    X(event_id, U32, 1, kAll) X(priority, AGX_SUB(Priority), 1, kAll) X(unk_4c, U32, 1, kAll)              \
    X(uuid, U32, 1, kAll) X(unk_54, U32, 1, kAll) X(unk_58, P64, 1, kAll) X(busy, U32, 1, kAll)            \
    X(pad, U8, 0x20, kAll) X(unk_84_0, U32, 1, c::V13_2 & c::NoG14X) X(unk_84_state, U32, 1, kAll)        \
    X(error_count, U32, 1, kAll) X(unk_8c, U32, 1, kAll) X(unk_90, U32, 1, kAll) X(unk_94, U32, 1, kAll)   \
    X(pending, U32, 1, kAll) X(unk_9c, U32, 1, kAll) X(gpu_context, P64, 1, kAll) X(unk_a8, P64, 1, kAll)  \
    X(unk_b0, U32, 1, c::V13_2 & c::NoG14X)
AGX_FW_STRUCT(QueueInfo, AGX_QueueInfo)

// channels.rs:15, 26
#define AGX_ChannelState(X)                                                                                 \
    X(read_ptr, U32, 1, kAll) X(pad0, U8, 0x1c, kAll) X(write_ptr, U32, 1, kAll) X(pad1, U8, 0xc, kAll)
AGX_FW_STRUCT(ChannelState, AGX_ChannelState)
#define AGX_FwCtlChannelState(X)                                                                            \
    X(read_ptr, U32, 1, kAll) X(pad0, U8, 0xc, kAll) X(write_ptr, U32, 1, kAll) X(pad1, U8, 0xc, kAll)
AGX_FW_STRUCT(FwCtlChannelState, AGX_FwCtlChannelState)

// channels.rs:128
#define AGX_RunWorkQueueMsg(X)                                                                              \
    X(pipe_type, U32, 1, kAll) X(work_queue, P64, 1, kAll) X(wptr, U32, 1, kAll) X(event_slot, U32, 1, kAll) \
    X(is_new, U8, 1, kAll) X(pad_g14, U8, 0x2b, c::V13_2 & c::G14Only)                                    \
    X(pad, U8, 0x1b, ~(c::V13_2 & c::G14Only))
AGX_FW_STRUCT(RunWorkQueueMsg, AGX_RunWorkQueueMsg)

// channels.rs:162: a u32 tag and DEVICECONTROL_SZ payload bytes; GrowTVBAck and DestroyContext payloads
#define AGX_DeviceControlMsg(X)                                                                             \
    X(tag, U32, 1, kAll) X(payload_g14, U8, 0x3c, c::V13_2 & c::G14Only)                                  \
    X(payload, U8, 0x2c, ~(c::V13_2 & c::G14Only))
AGX_FW_STRUCT(DeviceControlMsg, AGX_DeviceControlMsg)
#define AGX_DcGrowTvbAck(X)                                                                                 \
    X(tag, U32, 1, kAll) X(unk_4, U32, 1, kAll) X(buffer_slot, U32, 1, kAll) X(vm_slot, U32, 1, kAll)      \
    X(counter, U32, 1, kAll) X(subpipe, U32, 1, kAll) X(halt_count, P64, 1, kAll)
AGX_FW_STRUCT(DcGrowTvbAck, AGX_DcGrowTvbAck)
#define AGX_DcDestroyContext(X)                                                                             \
    X(tag, U32, 1, kAll) X(unk_4, U32, 1, kAll) X(ctx_23, U8, 1, kAll) X(pad0, U8, 3, ~c::V13_3)           \
    X(unk_c, U8, 4, kAll) X(unk_10, U8, 4, kAll) X(ctx_0, U8, 1, kAll) X(ctx_1, U8, 1, kAll)               \
    X(ctx_4, U8, 1, kAll) X(pad1, U8, 1, ~c::V13_3) X(unk_18, U32, 1, ~c::V13_3)                           \
    X(gpu_context, P64, 1, kAll)
AGX_FW_STRUCT(DcDestroyContext, AGX_DcDestroyContext)

// channels.rs:178 (RecoverChannel; gpu.rs:1446-1529)
#define AGX_DcRecoverChannel(X)                                                                             \
    X(tag, U32, 1, kAll) X(pipe_type, U32, 1, kAll) X(work_queue, P64, 1, kAll) X(event_value, U32, 1, kAll)
AGX_FW_STRUCT(DcRecoverChannel, AGX_DcRecoverChannel)

// channels.rs:237
#define AGX_FwCtlMsg(X)                                                                                     \
    X(addr, P64, 1, kAll) X(unk_8, U32, 1, kAll) X(slot, U32, 1, kAll) X(page_count, U16, 1, kAll)         \
    X(unk_12, U16, 1, kAll)
AGX_FW_STRUCT(FwCtlMsg, AGX_FwCtlMsg)

// channels.rs:261: EVENT_SZ = 0x34 after the tag; Flag, Timeout, GrowTVB and ChannelError payloads
#define AGX_EventMsg(X)                                                                                     \
    X(tag, U32, 1, kAll) X(w, U32, 13, kAll)
AGX_FW_STRUCT(EventMsg, AGX_EventMsg)
#define AGX_FwLogMsg(X)                                                                                     \
    X(msg_type, U32, 1, kAll) X(pad0, U32, 1, kAll) X(msg_index, P64, 1, kAll) X(pad1, U8, 0x28, kAll)
AGX_FW_STRUCT(FwLogMsg, AGX_FwLogMsg)
#define AGX_FwLogPayloadMsg(X)                                                                              \
    X(msg_type, U32, 1, kAll) X(seq_no, U32, 1, kAll) X(timestamp, P64, 1, kAll) X(msg, U8, 0xc8, kAll)
AGX_FW_STRUCT(FwLogPayloadMsg, AGX_FwLogPayloadMsg)
#define AGX_KTraceMsg(X)                                                                                    \
    X(msg_type, U32, 1, kAll) X(timestamp, P64, 1, kAll) X(args, P64, 4, kAll) X(code, U8, 1, kAll)        \
    X(channel, U8, 1, kAll) X(pad, U8, 1, kAll) X(thread, U8, 1, kAll) X(unk_flag, P64, 1, kAll)
AGX_FW_STRUCT(KTraceMsg, AGX_KTraceMsg)
// channels.rs:350: STATS_SZ after the tag
#define AGX_StatsMsg(X) X(tag, U32, 1, kAll) X(payload12, U8, 0x2c, c::V12) X(payload, U8, 0x3c, c::V13)
AGX_FW_STRUCT(StatsMsg, AGX_StatsMsg)

// initdata.rs:20, 28
#define AGX_ChannelRing(X) X(state, P64, 1, kAll) X(ring, P64, 1, kAll)
AGX_FW_STRUCT(ChannelRing, AGX_ChannelRing)
#define AGX_PipeChannels(X)                                                                                 \
    X(vtx, AGX_SUB(ChannelRing), 1, kAll) X(frag, AGX_SUB(ChannelRing), 1, kAll)                           \
    X(comp, AGX_SUB(ChannelRing), 1, kAll)
AGX_FW_STRUCT(PipeChannels, AGX_PipeChannels)

// initdata.rs:38, 57
#define AGX_FwStatusFlags(X)                                                                                \
    X(halt_count, A64, 1, kAll) X(pad0, U8, 8, kAll) X(halted, U32, 1, kAll) X(pad1, U8, 0xc, kAll)        \
    X(resume, U32, 1, kAll) X(pad2, U8, 0xc, kAll) X(unk_40, U32, 1, kAll) X(pad3, U8, 0xc, kAll)          \
    X(unk_ctr, U32, 1, kAll) X(pad4, U8, 0xc, kAll) X(unk_60, U32, 1, kAll) X(pad5, U8, 0xc, kAll)         \
    X(unk_70, U32, 1, kAll) X(pad6, U8, 0xc, kAll)
AGX_FW_STRUCT(FwStatusFlags, AGX_FwStatusFlags)
#define AGX_FwStatus(X) X(fwctl_channel, AGX_SUB(ChannelRing), 1, kAll) X(flags, AGX_SUB(FwStatusFlags), 1, kAll)
AGX_FW_STRUCT(FwStatus, AGX_FwStatus)

// initdata.rs:64-115
#define AGX_HwDataShared1(X)                                                                                \
    X(table, U32, 16, kAll) X(unk_44, U8, 0x60, kAll) X(unk_a4, U32, 1, kAll) X(unk_a8, U32, 1, kAll)
AGX_FW_STRUCT(HwDataShared1, AGX_HwDataShared1)
#define AGX_HwDataShared2Curve(X)                                                                           \
    X(unk_0, U32, 1, kAll) X(unk_4, U32, 1, kAll) X(t1, U16, 16, kAll) X(t2, U16, 16, kAll)                \
    X(t3, U32, 8 * 16, kAll)
AGX_FW_STRUCT(HwDataShared2Curve, AGX_HwDataShared2Curve)
#define AGX_HwDataShared2G14(X)                                                                             \
    X(unk_0, U32, 5, kAll) X(unk_14, U32, 1, kAll) X(unk_18, U32, 8, kAll)                                 \
    X(curve1, AGX_SUB(HwDataShared2Curve), 1, kAll) X(curve2, AGX_SUB(HwDataShared2Curve), 1, kAll)
AGX_FW_STRUCT(HwDataShared2G14, AGX_HwDataShared2G14)
#define AGX_HwDataShared2(X)                                                                                \
    X(table, U32, 10, kAll) X(unk_28, U8, 0x10, kAll) X(g14, AGX_SUB(HwDataShared2G14), 1, kAll)           \
    X(unk_500, U32, 1, kAll) X(unk_504, U32, 1, kAll) X(unk_508, U32, 1, kAll) X(unk_50c, U32, 1, kAll)
AGX_FW_STRUCT(HwDataShared2, AGX_HwDataShared2)
#define AGX_HwDataShared3(X)                                                                                \
    X(unk_0, U32, 1, kAll) X(unk_4, U32, 1, kAll) X(unk_8, U32, 1, kAll) X(table, U32, 16, kAll) X(unk_4c, U32, 1, kAll)
AGX_FW_STRUCT(HwDataShared3, AGX_HwDataShared3)

// initdata.rs:597: io_mappings has IO_MAPPING_COUNT entries by version
#define AGX_IOMapping(X)                                                                                    \
    X(phys_addr, P64, 1, kAll) X(virt_addr, P64, 1, kAll) X(total_size, U32, 1, kAll)                      \
    X(element_size, U32, 1, kAll) X(readwrite, P64, 1, kAll)
AGX_FW_STRUCT(IOMapping, AGX_IOMapping)
// initdata.rs:643, up to and including io_mappings (the rest comes with m1n1's hw-cal-b blob)
#define AGX_HwDataB(X)                                                                                      \
    X(unk_0, P64, 1, c::V12) X(unk_8, P64, 1, kAll) X(unk_10, P64, 1, c::V12) X(unk_18, P64, 1, kAll)      \
    X(unk_20, P64, 1, kAll) X(unk_28, P64, 1, kAll) X(unk_30, P64, 1, kAll)                                \
    X(timestamp_area_base, P64, 1, kAll) X(pad_40, U8, 0x20, kAll) X(yuv_matrices12, U16, 0xf * 12, c::V12) \
    X(yuv_matrices, U16, 0x3f * 12, c::V13) X(pad_1c8, U8, 8, kAll)                                       \
    X(io_mappings12, AGX_SUB(IOMapping), 0x14, c::V12)                                                     \
    X(io_mappings13, AGX_SUB(IOMapping), 0x17, c::V13 & ~c::V13_3)                                        \
    X(io_mappings13_3, AGX_SUB(IOMapping), 0x18, c::V13_3 & ~c::V13_5)                                    \
    X(io_mappings, AGX_SUB(IOMapping), 0x19, c::V13_5)
AGX_FW_STRUCT(HwDataB, AGX_HwDataB)

// initdata.rs:843-905
#define AGX_GpuGlobalStatsVtx(X) X(total_cmds, U32, 1, kAll) X(stats, U8, 0x3000, kAll)
AGX_FW_STRUCT(GpuGlobalStatsVtx, AGX_GpuGlobalStatsVtx)
#define AGX_GpuStatsFrag(X)                                                                                 \
    X(unk1_0, U8, 0x910, c::G14X) X(unk1, U8, 0x100, kAll) X(cur_stamp_id, U32, 1, kAll)                   \
    X(unk2, U8, 0x14, kAll) X(unk_id, U32, 1, kAll) X(unk3, U8, 0x1000, kAll)
AGX_FW_STRUCT(GpuStatsFrag, AGX_GpuStatsFrag)
#define AGX_GpuGlobalStatsFrag(X)                                                                           \
    X(total_cmds, U32, 1, kAll) X(unk_4, U32, 1, kAll) X(stats, AGX_SUB(GpuStatsFrag), 1, kAll)
AGX_FW_STRUCT(GpuGlobalStatsFrag, AGX_GpuGlobalStatsFrag)
#define AGX_GpuStatsComp(X) X(opaque, U8, 0x3000, kAll)
AGX_FW_STRUCT(GpuStatsComp, AGX_GpuStatsComp)
#define AGX_GpuStatsVtx(X) X(opaque, U8, 0x3000, kAll)
AGX_FW_STRUCT(GpuStatsVtx, AGX_GpuStatsVtx)

// initdata.rs:907
#define AGX_RuntimeScratch(X)                                                                               \
    X(unk_280, U8, 0x6800, kAll) X(unk_6a80, U32, 1, kAll) X(gpu_idle, U32, 1, kAll)                       \
    X(unkpad_6a88, U8, 0x14, kAll) X(counters, U32, 25, kAll) X(pad_6b00, U8, 0x38, kAll)                  \
    X(pad_6b00_extra, U8, 0x4800, c::G14X) X(unk_6b38, U32, 1, kAll) X(pad_6b3c, U8, 0x84, kAll)
AGX_FW_STRUCT(RuntimeScratch, AGX_RuntimeScratch)

// initdata.rs:950
#define AGX_RuntimePointers(X)                                                                              \
    X(pipes, AGX_SUB(PipeChannels), 4, kAll) X(device_control, AGX_SUB(ChannelRing), 1, kAll)              \
    X(event, AGX_SUB(ChannelRing), 1, kAll) X(fw_log, AGX_SUB(ChannelRing), 1, kAll)                       \
    X(ktrace, AGX_SUB(ChannelRing), 1, kAll) X(stats, AGX_SUB(ChannelRing), 1, kAll)                       \
    X(pad0, U8, 0x50, kAll) X(unk_160, P64, 1, kAll) X(unk_168, P64, 1, kAll) X(stats_vtx, P64, 1, kAll)   \
    X(stats_frag, P64, 1, kAll) X(stats_comp, P64, 1, kAll) X(hwdata_a, P64, 1, kAll)                      \
    X(unkptr_190, P64, 1, kAll) X(unkptr_198, P64, 1, kAll) X(hwdata_b, P64, 1, kAll)                      \
    X(hwdata_b_2, P64, 1, kAll) X(fwlog_buf, P64, 1, kAll) X(unkptr_1b8, P64, 1, kAll)                     \
    X(unkptr_1c0, P64, 1, c::NoG14X) X(unkptr_1c8, P64, 1, c::NoG14X) X(unk_1d0, U32, 1, kAll)            \
    X(unk_1d4, U32, 1, kAll) X(unk_1d8, U8, 0x3c, kAll) X(buffer_mgr_ctl_gpu_addr, P64, 1, kAll)           \
    X(buffer_mgr_ctl_fw_addr, P64, 1, kAll) X(pad1, U8, 0x5c, kAll)                                        \
    X(gpu_scratch, AGX_SUB(RuntimeScratch), 1, kAll)
AGX_FW_STRUCT(RuntimePointers, AGX_RuntimePointers)

// initdata.rs:992-1020
#define AGX_PendingStamp(X) X(info, U32, 1, kAll) X(wait_value, U32, 1, kAll)
AGX_FW_STRUCT(PendingStamp, AGX_PendingStamp)
#define AGX_FwFaultInfo(X)                                                                                  \
    X(unk_0, U32, 1, kAll) X(unk_4, U32, 1, kAll) X(queue_uuid, U32, 1, kAll) X(unk_c, U32, 1, kAll)       \
    X(unk_10, U32, 1, kAll) X(unk_14, U32, 1, kAll)
AGX_FW_STRUCT(FwFaultInfo, AGX_FwFaultInfo)
#define AGX_PowerZoneGlobal(X) X(target, U32, 1, kAll) X(target_off, U32, 1, kAll) X(filter_tc, U32, 1, kAll)
AGX_FW_STRUCT(PowerZoneGlobal, AGX_PowerZoneGlobal)

// initdata.rs:1022 (filled by m1n1 in the globals blob; the driver reads pending_stamps and fault_info)
#define AGX_Globals(X)                                                                                      \
    X(ktrace_enable, U32, 1, kAll) X(unk_4, U8, 0x20, kAll) X(unk_24_0, U32, 1, c::V13_2)                  \
    X(unk_24, U32, 1, kAll) X(debug, U32, 1, c::V13) X(unk_28_4, U32, 1, c::V13_3) X(unk_28, U32, 1, kAll) \
    X(unk_2c_0, U32, 1, c::V13) X(unk_2c, U32, 1, kAll) X(unk_30, U32, 1, kAll) X(unk_34, U32, 1, kAll)    \
    X(unk_38, U8, 0x1c, kAll) X(unk_54, U16, 1, kAll) X(unk_56, U16, 1, kAll) X(unk_58, U16, 1, kAll)      \
    X(unk_5a, U8, 4, kAll) X(unk_5e, U8, 4, kAll) X(unk_62, U8, 4, kAll) X(unk_66_0, U8, 0xc, c::V13)      \
    X(unk_66, U8, 4, kAll) X(unk_6a, U8, 0x16, kAll) X(unk_80, U8, 0xf80, kAll)                            \
    X(unk_1000, U8, 0x7000, kAll) X(unk_8000, U8, 0x900, kAll) X(unk_8900_pad, U8, 0x484c, c::G14X)        \
    X(unk_8900_pad2, U8, 0x54, c::V13_3) X(unk_8900, U32, 1, kAll) X(pending_submissions, U32, 1, kAll)    \
    X(max_power, U32, 1, kAll) X(max_pstate_scaled, U32, 1, kAll) X(max_pstate_scaled_2, U32, 1, kAll)     \
    X(unk_8914, U32, 1, kAll) X(unk_8918, U32, 1, kAll) X(max_pstate_scaled_3, U32, 1, kAll)               \
    X(unk_8920, U32, 1, kAll) X(power_zone_count, U32, 1, kAll) X(avg_power_filter_tc_periods, U32, 1, kAll) \
    X(avg_power_ki_dt, U32, 1, kAll) X(avg_power_kp, U32, 1, kAll) X(avg_power_min_duty_cycle, U32, 1, kAll) \
    X(avg_power_target_filter_tc, U32, 1, kAll) X(power_zones, AGX_SUB(PowerZoneGlobal), 5, kAll)          \
    X(unk_8978, U8, 0x44, kAll) X(unk_89bc_0, U8, 0x3c, c::V13) X(unk_89bc, U32, 1, kAll)                  \
    X(fast_die0_release_temp, U32, 1, kAll) X(unk_89c4, U32, 1, kAll) X(fast_die0_prop_tgt_delta, U32, 1, kAll) \
    X(fast_die0_kp, U32, 1, kAll) X(fast_die0_ki_dt, U32, 1, kAll) X(unk_89d4, U8, 0xc, kAll)              \
    X(unk_89e0, U32, 1, kAll) X(max_power_2, U32, 1, kAll) X(ppm_kp, U32, 1, kAll) X(ppm_ki_dt, U32, 1, kAll) \
    X(unk_89f0, U32, 1, kAll) X(unk_89f4_0, U8, 8, c::V13) X(unk_89f4_8, U32, 1, c::V13)                   \
    X(unk_89f4_c, U8, 0x50, c::V13) X(unk_89f4_5c, U8, 0xc, c::V13_3) X(unk_89f4, U32, 1, kAll)            \
    X(hws1, AGX_SUB(HwDataShared1), 1, kAll) X(hws2, AGX_SUB(HwDataShared2), 1, kAll)                      \
    X(idle_off_standby_timer, U32, 1, c::V13) X(unk_hws2_4, U32, 8, c::V13) X(unk_hws2_24, U32, 1, c::V13) \
    X(unk_hws2_28, U32, 1, kAll) X(hws3, AGX_SUB(HwDataShared3), 1, kAll) X(unk_9004, U8, 8, kAll)         \
    X(unk_900c, U32, 1, kAll) X(unk_9010_0, U32, 1, c::V13) X(unk_9010_4, U8, 0x14, c::V13)                \
    X(unk_9010, U8, 0x2c, kAll) X(unk_903c, U32, 1, kAll) X(unk_9040, U8, 0xc0, kAll)                      \
    X(unk_9100, U8, 0x6f00, kAll) X(unk_10000, U8, 0xe50, kAll) X(unk_10e50, U32, 1, kAll)                 \
    X(unk_10e54, U8, 0x2c, kAll)                                                                           \
    X(unk_x_pad, U8, 4, (c::G14X & ~c::V13_3) | (c::NoG14X & c::V13_3))                                    \
    X(fault_control, U32, 1, kAll) X(do_init, U32, 1, kAll) X(unk_10e88, U8, 0x188, kAll)                  \
    X(idle_ts, P64, 1, kAll) X(idle_unk, P64, 1, kAll) X(progress_check_interval_3d, U32, 1, kAll)         \
    X(progress_check_interval_ta, U32, 1, kAll) X(progress_check_interval_cl, U32, 1, kAll)                \
    X(unk_1102c_0, U32, 5, c::V13) X(unk_1102c, U32, 1, kAll) X(idle_off_delay_ms, U32, 1, kAll)           \
    X(fender_idle_off_delay_ms, U32, 1, kAll) X(fw_early_wake_timeout_ms, U32, 1, kAll)                    \
    X(ps_pad_0a, U8, 8, v_eq(V::k13_3)) X(pending_stamps, AGX_SUB(PendingStamp), 0x100, kAll)              \
    X(ps_pad_0, U8, 8, ~v_eq(V::k13_3)) X(unkpad_ps, U8, 0x78, kAll) X(unk_117bc, U32, 1, kAll)            \
    X(fault_info, AGX_SUB(FwFaultInfo), 1, kAll) X(counter, U32, 1, kAll) X(unk_118dc, U32, 1, kAll)       \
    X(unk_118e0_0, U8, 0x9c, c::V13) X(unk_118e0_9c, U8, 0x580, c::G14X)                                  \
    X(unk_118e0_9c_x, U8, 8, c::V13_3) X(cl_context_switch_timeout_ms, U32, 1, kAll)                       \
    X(cl_kill_timeout_ms, U32, 1, c::V13) X(cdm_context_store_latency_threshold, U32, 1, kAll)             \
    X(unk_118e8, U32, 1, kAll) X(unk_118ec, U8, 0x400, kAll) X(unk_11cec, U8, 0x54, kAll)                  \
    X(unk_11d40, U8, 0x19c, c::V13) X(unk_11edc, U32, 1, c::V13) X(unk_11ee0, U8, 0x1c, c::V13)            \
    X(unk_11efc, U32, 1, c::V13) X(unk_11f00, U8, 0x280, c::V13_3)
AGX_FW_STRUCT(Globals, AGX_Globals)

// initdata.rs:1234 (packed)
#define AGX_UatLevelInfo(X)                                                                                 \
    X(unk_3, U8, 1, kAll) X(unk_1, U8, 1, kAll) X(unk_2, U8, 1, kAll) X(index_shift, U8, 1, kAll)          \
    X(num_entries, U16, 1, kAll) X(unk_4, U16, 1, kAll) X(unk_8, P64, 1, kAll) X(unk_10, P64, 1, kAll)     \
    X(index_mask, P64, 1, kAll)
AGX_FW_STRUCT(UatLevelInfo, AGX_UatLevelInfo)

// initdata.rs:1249
#define AGX_InitData(X)                                                                                     \
    X(ver_info, U16, 4, c::V13) X(unk_buf, P64, 1, kAll) X(unk_8, U32, 1, kAll) X(unk_c, U32, 1, kAll)     \
    X(runtime_pointers, P64, 1, kAll) X(globals, P64, 1, kAll) X(fw_status, P64, 1, kAll)                  \
    X(uat_page_size, U16, 1, kAll) X(uat_page_bits, U8, 1, kAll) X(uat_num_levels, U8, 1, kAll)            \
    X(uat_level_info, AGX_SUB(UatLevelInfo), 3, kAll) X(pad0, U8, 0x14, kAll)                              \
    X(host_mapped_fw_allocations, U32, 1, kAll) X(unk_ac, U32, 1, kAll) X(unk_b0, U32, 1, kAll)            \
    X(unk_b4, U32, 1, kAll) X(unk_b8, U32, 1, kAll)
AGX_FW_STRUCT(InitData, AGX_InitData)

// buffer.rs:19-48
#define AGX_BlockControl(X) X(total, U32, 1, kAll) X(wptr, U32, 1, kAll) X(unk, U32, 1, kAll) X(pad, U8, 0x34, kAll)
AGX_FW_STRUCT(BlockControl, AGX_BlockControl)
#define AGX_BmCounter(X) X(count, U32, 1, kAll) X(pad, U8, 0x3c, kAll)
AGX_FW_STRUCT(BmCounter, AGX_BmCounter)
#define AGX_BmStats(X)                                                                                      \
    X(max_pages, U32, 1, kAll) X(max_b, U32, 1, kAll) X(overflow_count, U32, 1, kAll) X(gpu_c, U32, 1, kAll) \
    X(pad0, U8, 0x10, kAll) X(reset, U32, 1, kAll) X(pad1, U8, 0x1c, kAll)
AGX_FW_STRUCT(BmStats, AGX_BmStats)

// buffer.rs:50
#define AGX_BmInfo(X)                                                                                       \
    X(gpu_counter, U32, 1, kAll) X(unk_4, U32, 1, kAll) X(last_id, U32, 1, kAll) X(cur_id, U32, 1, kAll)   \
    X(unk_10, U32, 1, kAll) X(gpu_counter2, U32, 1, kAll) X(unk_18, U32, 1, kAll)                          \
    X(unk_1c, U32, 1, c::V12 | c::G14X) X(page_list, P64, 1, kAll) X(page_list_size, U32, 1, kAll)         \
    X(page_count, U32, 1, kAll) X(max_blocks, U32, 1, kAll) X(block_count, U32, 1, kAll)                   \
    X(unk_38, U32, 1, kAll) X(block_list, P64, 1, kAll) X(block_ctl, P64, 1, kAll) X(last_page, U32, 1, kAll) \
    X(gpu_page_ptr1, U32, 1, kAll) X(gpu_page_ptr2, U32, 1, kAll) X(unk_58, U32, 1, kAll)                  \
    X(block_size, U32, 1, kAll) X(unk_60, P64, 1, kAll) X(counter, P64, 1, kAll) X(unk_70, U32, 1, kAll)   \
    X(unk_74, U32, 1, kAll) X(unk_78, U32, 1, kAll) X(unk_7c, U32, 1, kAll) X(unk_80, U32, 1, kAll)        \
    X(max_pages, U32, 1, kAll) X(max_pages_nomemless, U32, 1, kAll) X(unk_8c, U32, 1, kAll)                \
    X(unk_90, U8, 0x30, kAll)
AGX_FW_STRUCT(BmInfo, AGX_BmInfo)

// buffer.rs:91
#define AGX_Scene(X)                                                                                        \
    X(control_word, P64, 1, c::G14X) X(control_word2, P64, 1, c::G14X) X(pass_page_count, U32, 1, kAll)    \
    X(unk_4, U32, 1, kAll) X(unk_8, P64, 1, kAll) X(unk_10, P64, 1, kAll) X(user_buffer, P64, 1, kAll)     \
    X(unk_20, U32, 1, kAll) X(unk_28, P64, 1, c::V13_3) X(stats, P64, 1, kAll)                             \
    X(total_page_count, U32, 1, kAll) X(unk_30, P64, 1, c::NoG14X) X(unk_38, P64, 1, c::NoG14X)
AGX_FW_STRUCT(Scene, AGX_Scene)

// buffer.rs:115
#define AGX_InitBuffer(X)                                                                                   \
    X(tag, U32, 1, kAll) X(vm_slot, U32, 1, kAll) X(buffer_slot, U32, 1, kAll) X(unk_c, U32, 1, kAll)      \
    X(block_count, U32, 1, kAll) X(buffer, P64, 1, kAll) X(stamp_value, U32, 1, kAll)
AGX_FW_STRUCT(InitBuffer, AGX_InitBuffer)

// microseq.rs:47, 57
#define AGX_Attachment(X) X(address, P64, 1, kAll) X(size, U32, 1, kAll) X(unk_c, U16, 1, kAll) X(unk_e, U16, 1, kAll)
AGX_FW_STRUCT(Attachment, AGX_Attachment)
#define AGX_Attachments(X) X(list, AGX_SUB(Attachment), 16, kAll) X(count, U32, 1, kAll)
AGX_FW_STRUCT(Attachments, AGX_Attachments)

// microseq.rs:128-150: single-word operations
#define AGX_OpHeader(X) X(header, U32, 1, kAll)
AGX_FW_STRUCT(OpHeader, AGX_OpHeader)

// microseq.rs:153
#define AGX_Timestamp(X)                                                                                    \
    X(header, U32, 1, kAll) X(command_time, P64, 1, kAll) X(ts_pointers, P64, 1, kAll)                     \
    X(update_ts, P64, 1, kAll) X(work_queue, P64, 1, kAll) X(user_ts_pointers, P64, 1, kAll)               \
    X(unk_ts, P64, 1, c::V13) X(uuid, U32, 1, kAll) X(unk_30_padding, U32, 1, kAll)
AGX_FW_STRUCT(Timestamp, AGX_Timestamp)

// microseq.rs:175
#define AGX_StartVertex(X)                                                                                  \
    X(header, U32, 1, kAll) X(tiling_params, P64, 1, kAll) X(job_params1, P64, 1, kAll)                    \
    X(registers, P64, 1, c::G14X) X(buffer, P64, 1, kAll) X(scene, P64, 1, kAll) X(stats, P64, 1, kAll)    \
    X(work_queue, P64, 1, kAll) X(vm_slot, U32, 1, kAll) X(unk_38, U32, 1, kAll)                           \
    X(event_generation, U32, 1, kAll) X(buffer_slot, U32, 1, kAll) X(unk_44, U32, 1, kAll)                 \
    X(event_seq, P64, 1, kAll) X(unk_50, U32, 1, kAll) X(unk_pointer, P64, 1, kAll)                        \
    X(unk_job_buf, P64, 1, kAll) X(unk_64, U32, 1, kAll) X(unk_68, U32, 1, kAll) X(uuid, U32, 1, kAll)     \
    X(attachments, AGX_SUB(Attachments), 1, kAll) X(padding, U32, 1, kAll) X(counter, P64, 1, c::V13)      \
    X(notifier_buf, P64, 1, c::V13) X(unk_178, U32, 1, kAll)
AGX_FW_STRUCT(StartVertex, AGX_StartVertex)

// microseq.rs:215
#define AGX_FinalizeVertex(X)                                                                               \
    X(header, U32, 1, kAll) X(scene, P64, 1, kAll) X(buffer, P64, 1, kAll) X(stats, P64, 1, kAll)          \
    X(work_queue, P64, 1, kAll) X(vm_slot, U32, 1, kAll) X(unk_28, U32, 1, kAll) X(unk_pointer, P64, 1, kAll) \
    X(unk_34, U32, 1, kAll) X(uuid, U32, 1, kAll) X(fw_stamp, P64, 1, kAll) X(stamp_value, U32, 1, kAll)   \
    X(unk_48, P64, 1, kAll) X(unk_50, U32, 1, kAll) X(unk_54, U32, 1, kAll) X(unk_58, P64, 1, kAll)        \
    X(unk_60, U32, 1, kAll) X(unk_64, U32, 1, kAll) X(unk_68, U32, 1, kAll)                                \
    X(unk_68_g14, P64, 1, c::G14 & c::V12) X(restart_branch_offset, U32, 1, kAll)                          \
    X(has_attachments, U32, 1, kAll) X(unk_74, U8, 0x10, c::V13)
AGX_FW_STRUCT(FinalizeVertex, AGX_FinalizeVertex)

// microseq.rs:252
#define AGX_StartFragment(X)                                                                                \
    X(header, U32, 1, kAll) X(job_params2, P64, 1, kAll) X(job_params1, P64, 1, kAll)                      \
    X(registers, P64, 1, c::G14X) X(scene, P64, 1, kAll) X(stats, P64, 1, kAll) X(busy_flag, P64, 1, kAll) \
    X(tvb_overflow_count, P64, 1, kAll) X(unk_pointer, P64, 1, kAll) X(work_queue, P64, 1, kAll)           \
    X(work_item, P64, 1, kAll) X(vm_slot, U32, 1, kAll) X(unk_50, U32, 1, kAll)                            \
    X(event_generation, U32, 1, kAll) X(buffer_slot, U32, 1, kAll) X(sync_grow, U32, 1, kAll)              \
    X(event_seq, P64, 1, kAll) X(unk_68, U32, 1, kAll) X(unk_758_flag, P64, 1, kAll)                       \
    X(unk_job_buf, P64, 1, kAll) X(unk_7c_0, P64, 1, c::V13_3) X(unk_7c, U32, 1, kAll)                     \
    X(unk_80, U32, 1, kAll) X(unk_84, U32, 1, kAll) X(uuid, U32, 1, kAll)                                  \
    X(attachments, AGX_SUB(Attachments), 1, kAll) X(padding, U32, 1, kAll) X(counter, P64, 1, c::V13)      \
    X(notifier_buf, P64, 1, c::V13)
AGX_FW_STRUCT(StartFragment, AGX_StartFragment)

// microseq.rs:296
#define AGX_FinalizeFragment(X)                                                                             \
    X(header, U32, 1, kAll) X(uuid, U32, 1, kAll) X(unk_8, U32, 1, kAll) X(fw_stamp, P64, 1, kAll)         \
    X(stamp_value, U32, 1, kAll) X(unk_18, U32, 1, kAll) X(scene, P64, 1, kAll) X(buffer, P64, 1, kAll)    \
    X(unk_2c, P64, 1, kAll) X(stats, P64, 1, kAll) X(unk_pointer, P64, 1, kAll) X(busy_flag, P64, 1, kAll) \
    X(work_queue, P64, 1, kAll) X(work_item, P64, 1, kAll) X(vm_slot, U32, 1, kAll) X(unk_60, U32, 1, kAll) \
    X(unk_758_flag, P64, 1, kAll) X(unk_6c_0, P64, 1, c::V13_3) X(unk_6c, P64, 1, kAll)                    \
    X(unk_74, P64, 1, kAll) X(unk_7c, P64, 1, kAll) X(unk_84, P64, 1, kAll) X(unk_8c, P64, 1, kAll)        \
    X(unk_8c_g14, P64, 1, c::G14Only & c::V12) X(restart_branch_offset, U32, 1, kAll)                      \
    X(has_attachments, U32, 1, kAll) X(unk_9c, U8, 0x10, c::V13)
AGX_FW_STRUCT(FinalizeFragment, AGX_FinalizeFragment)

// microseq.rs:338
#define AGX_StartCompute(X)                                                                                 \
    X(header, U32, 1, kAll) X(unk_pointer, P64, 1, kAll) X(job_params1, P64, 1, kAll)                      \
    X(registers, P64, 1, c::G14X) X(stats, P64, 1, kAll) X(work_queue, P64, 1, kAll) X(vm_slot, U32, 1, kAll) \
    X(unk_28, U32, 1, kAll) X(event_generation, U32, 1, kAll) X(event_seq, P64, 1, kAll)                   \
    X(unk_38, U32, 1, kAll) X(job_params2, P64, 1, kAll) X(unk_44, U32, 1, kAll) X(uuid, U32, 1, kAll)     \
    X(attachments, AGX_SUB(Attachments), 1, kAll) X(padding, U32, 1, kAll) X(unk_flag, P64, 1, c::V13)     \
    X(counter, P64, 1, c::V13) X(notifier_buf, P64, 1, c::V13)
AGX_FW_STRUCT(StartCompute, AGX_StartCompute)

// microseq.rs:373
#define AGX_FinalizeCompute(X)                                                                              \
    X(header, U32, 1, kAll) X(stats, P64, 1, kAll) X(work_queue, P64, 1, kAll) X(vm_slot, U32, 1, kAll)    \
    X(unk_18, U32, 1, c::V12) X(job_params2, P64, 1, kAll) X(unk_24, U32, 1, kAll) X(uuid, U32, 1, kAll)   \
    X(fw_stamp, P64, 1, kAll) X(stamp_value, U32, 1, kAll) X(unk_38, U32, 1, kAll) X(unk_3c, U32, 1, kAll) \
    X(unk_40, U32, 1, kAll) X(unk_44, U32, 1, kAll) X(unk_48, U32, 1, kAll) X(unk_4c, U32, 1, kAll)        \
    X(unk_50, U32, 1, kAll) X(unk_54, U32, 1, kAll) X(unk_58, U32, 1, kAll)                                \
    X(unk_5c_g14, P64, 1, c::G14Only & c::V12) X(restart_branch_offset, U32, 1, kAll)                      \
    X(has_attachments, U32, 1, kAll) X(unk_64, U8, 0xd, c::V13) X(unk_flag, P64, 1, c::V13)                \
    X(unk_79, U8, 7, c::V13)
AGX_FW_STRUCT(FinalizeCompute, AGX_FinalizeCompute)

// vertex.rs:24
#define AGX_TilingParameters(X)                                                                             \
    X(rgn_size, U32, 1, kAll) X(unk_4, U32, 1, kAll) X(ppp_ctrl, U32, 1, kAll) X(x_max, U16, 1, kAll)      \
    X(y_max, U16, 1, kAll) X(te_screen, U32, 1, kAll) X(te_mtile1, U32, 1, kAll) X(te_mtile2, U32, 1, kAll) \
    X(tiles_per_mtile, U32, 1, kAll) X(tpc_stride, U32, 1, kAll) X(unk_24, U32, 1, kAll)                   \
    X(unk_28, U32, 1, kAll) X(helper_cfg, U32, 1, kAll) X(pad, U8, 0x70, kAll)
AGX_FW_STRUCT(TilingParameters, AGX_TilingParameters)

// vertex.rs:44
#define AGX_VtxJobParameters1(X)                                                                            \
    X(unk_0, P64, 1, kAll) X(unk_8, U32, 1, kAll) X(unk_c, U32, 1, kAll) X(tvb_tilemap, P64, 1, kAll)      \
    X(tvb_cluster_tilemaps, P64, 1, c::G13) X(tpc, P64, 1, kAll) X(tvb_heapmeta, P64, 1, kAll)             \
    X(iogpu_unk_54, P64, 1, kAll) X(iogpu_unk_56, P64, 1, kAll) X(tvb_cluster_meta1, P64, 1, c::G13)       \
    X(utile_config, U32, 1, kAll) X(unk_4c, U32, 1, kAll) X(ppp_multisamplectl, P64, 1, kAll)              \
    X(tvb_layermeta, P64, 1, kAll) X(tvb_cluster_layermeta, P64, 1, c::G13) X(core_mask, U32, 2, c::G13)   \
    X(preempt_buf1, P64, 1, kAll) X(preempt_buf2, P64, 1, kAll) X(unk_80, P64, 1, kAll)                    \
    X(preempt_buf3, P64, 1, kAll) X(vdm_ctrl_stream_base, P64, 1, kAll) X(tvb_cluster_meta2, P64, 1, c::G13) \
    X(tvb_cluster_meta3, P64, 1, c::G13) X(tiling_control, U32, 1, c::G13) X(unk_ac, U32, 1, c::G13)       \
    X(unk_b0, P64, 6, kAll) X(usc_exec_base_ta, P64, 1, kAll) X(tvb_cluster_meta4, P64, 1, c::G13)         \
    X(unk_f0, P64, 1, c::G13) X(unk_f8, P64, 1, kAll) X(helper_program, U32, 1, kAll)                      \
    X(unk_104, U32, 1, kAll) X(helper_arg, P64, 1, kAll) X(unk_110, P64, 1, kAll) X(unk_118, U32, 1, kAll) \
    X(pad_g14, U8, 8 * 9 + 0x268, c::G14) X(pad, U8, 0x268, c::G13)
AGX_FW_STRUCT(VtxJobParameters1, AGX_VtxJobParameters1)

// vertex.rs:98
#define AGX_VtxJobParameters2(X)                                                                            \
    X(unk_480, U32, 4, kAll) X(unk_498, P64, 1, kAll) X(unk_4a0, U32, 1, kAll) X(preempt_buf1, P64, 1, kAll) \
    X(unk_4ac, U32, 1, kAll) X(unk_4b0, P64, 1, kAll) X(unk_4b8, U32, 1, kAll) X(unk_4bc, P64, 1, kAll)    \
    X(unk_4c4_padding, U8, 0x48, kAll) X(unk_50c, U32, 1, kAll) X(unk_510, P64, 1, kAll)                   \
    X(unk_518, P64, 1, kAll) X(unk_520, P64, 1, kAll)
AGX_FW_STRUCT(VtxJobParameters2, AGX_VtxJobParameters2)

// vertex.rs:117
#define AGX_RunVertex(X)                                                                                    \
    X(tag, U32, 1, kAll) X(counter, P64, 1, c::V13) X(vm_slot, U32, 1, kAll) X(unk_8, U32, 1, kAll)        \
    X(notifier, P64, 1, kAll) X(buffer_slot, U32, 1, kAll) X(unk_1c, U32, 1, kAll) X(buffer, P64, 1, kAll) \
    X(scene, P64, 1, kAll) X(unk_buffer_buf, P64, 1, kAll) X(unk_34, U32, 1, kAll)                         \
    X(job_params1, AGX_SUB(VtxJobParameters1), 1, c::NoG14X)                                               \
    X(tiling_params, AGX_SUB(TilingParameters), 1, c::NoG14X)                                              \
    X(registers, AGX_SUB(RegisterArray), 1, c::G14X) X(tpc, P64, 1, kAll) X(tpc_size, P64, 1, kAll)        \
    X(microsequence, P64, 1, kAll) X(microsequence_size, U32, 1, kAll) X(fragment_stamp_slot, U32, 1, kAll) \
    X(fragment_stamp_value, U32, 1, kAll) X(unk_pointee, U32, 1, kAll) X(unk_pad, U32, 1, kAll)            \
    X(job_params2, AGX_SUB(VtxJobParameters2), 1, kAll) X(encoder_params, AGX_SUB(EncoderParams), 1, kAll) \
    X(unk_55c, U32, 1, kAll) X(unk_560, U32, 1, kAll) X(sync_grow, U32, 1, kAll) X(unk_568, U32, 1, kAll)  \
    X(uses_scratch, U32, 1, kAll) X(meta, AGX_SUB(JobMeta), 1, kAll) X(unk_after_meta, U32, 1, kAll)       \
    X(unk_buf_0, P64, 1, kAll) X(unk_buf_8, P64, 1, kAll) X(unk_buf_10, P64, 1, kAll)                      \
    X(command_time, P64, 1, kAll) X(timestamp_pointers, AGX_SUB(TimestampPointers), 1, kAll)               \
    X(user_timestamp_pointers, AGX_SUB(TimestampPointers), 1, kAll) X(client_sequence, U8, 1, kAll)        \
    X(pad_5d5, U8, 3, kAll) X(unk_5d8, U32, 1, kAll) X(unk_5dc, U8, 1, kAll) X(unk_ts, P64, 1, c::V13)     \
    X(unk_5dd_8, U8, 0x1b, c::V13) X(tail, U8, 8, c::V13) X(tail13_3, U8, 0xc, c::V13_3)
AGX_FW_STRUCT(RunVertex, AGX_RunVertex)

// fragment.rs:24-72
#define AGX_BackgroundProgram(X) X(rsrc_spec, P64, 1, kAll) X(address, P64, 1, kAll)
AGX_FW_STRUCT(BackgroundProgram, AGX_BackgroundProgram)
#define AGX_EotProgram(X)                                                                                   \
    X(unk_0, P64, 1, kAll) X(unk_8, U32, 1, kAll) X(rsrc_spec, U32, 1, kAll) X(unk_10, U32, 1, kAll)       \
    X(address, U32, 1, kAll) X(unk_18, U32, 1, kAll) X(unk_1c_padding, U32, 1, kAll)
AGX_FW_STRUCT(EotProgram, AGX_EotProgram)
#define AGX_ArrayAddr(X) X(ptr, P64, 1, kAll) X(unk_padding, P64, 1, kAll)
AGX_FW_STRUCT(ArrayAddr, AGX_ArrayAddr)
#define AGX_AuxFBInfo(X)                                                                                    \
    X(isp_ctl, U32, 1, kAll) X(unk2, U32, 1, kAll) X(width, U32, 1, kAll) X(height, U32, 1, kAll)          \
    X(unk3, P64, 1, c::V13)
AGX_FW_STRUCT(AuxFBInfo, AGX_AuxFBInfo)

// fragment.rs:74
#define AGX_FragJobParameters1(X)                                                                           \
    X(utile_config, U32, 1, kAll) X(unk_4, U32, 1, kAll) X(bg, AGX_SUB(BackgroundProgram), 1, kAll)        \
    X(ppp_multisamplectl, P64, 1, kAll) X(isp_scissor_base, P64, 1, kAll) X(isp_dbias_base, P64, 1, kAll)  \
    X(aux_fb_info, AGX_SUB(AuxFBInfo), 1, kAll) X(isp_zls_pixels, P64, 1, kAll)                            \
    X(isp_oclqry_base, P64, 1, kAll) X(zls_ctrl, P64, 1, kAll) X(unk_58_g14_0, P64, 1, c::G14)             \
    X(unk_58_g14_8, P64, 1, c::G14) X(z_load, P64, 1, kAll) X(z_store, P64, 1, kAll) X(s_load, P64, 1, kAll) \
    X(s_store, P64, 1, kAll) X(unk_68_g14_0, U8, 0x20, c::G14) X(z_load_stride, P64, 1, kAll)              \
    X(z_store_stride, P64, 1, kAll) X(s_load_stride, P64, 1, kAll) X(s_store_stride, P64, 1, kAll)         \
    X(z_load_comp, P64, 1, kAll) X(z_load_comp_stride, P64, 1, kAll) X(z_store_comp, P64, 1, kAll)         \
    X(z_store_comp_stride, P64, 1, kAll) X(s_load_comp, P64, 1, kAll) X(s_load_comp_stride, P64, 1, kAll)  \
    X(s_store_comp, P64, 1, kAll) X(s_store_comp_stride, P64, 1, kAll) X(tvb_tilemap, P64, 1, kAll)        \
    X(tvb_layermeta, P64, 1, kAll) X(mtile_stride_dwords, P64, 1, kAll) X(tvb_heapmeta, P64, 1, kAll)      \
    X(tile_config, P64, 1, kAll) X(aux_fb, P64, 1, kAll) X(unk_108, P64, 6, kAll)                          \
    X(usc_exec_base_isp, P64, 1, kAll) X(unk_140, P64, 1, kAll) X(helper_program, U32, 1, kAll)            \
    X(unk_14c, U32, 1, kAll) X(helper_arg, P64, 1, kAll) X(unk_158, P64, 1, kAll) X(unk_160, P64, 1, kAll) \
    X(pad_g13, U8, 0x1d8, c::G13) X(pad_g14, U8, 0x1a8, c::G14) X(pad1, U8, 8, c::V12)
AGX_FW_STRUCT(FragJobParameters1, AGX_FragJobParameters1)

// fragment.rs:136
#define AGX_FragJobParameters2(X)                                                                           \
    X(eot_rsrc_spec, U32, 1, kAll) X(eot_usc, U32, 1, kAll) X(unk_8, U32, 1, kAll) X(unk_c, U32, 1, kAll)  \
    X(isp_merge_upper_x, U32, 1, kAll) X(isp_merge_upper_y, U32, 1, kAll) X(unk_18, P64, 1, kAll)          \
    X(utiles_per_mtile_y, U16, 1, kAll) X(utiles_per_mtile_x, U16, 1, kAll) X(unk_24, U32, 1, kAll)        \
    X(tile_counts, U32, 1, kAll) X(tib_blocks, U32, 1, kAll) X(isp_bgobjdepth, U32, 1, kAll)               \
    X(isp_bgobjvals, U32, 1, kAll) X(unk_38, U32, 1, kAll) X(unk_3c, U32, 1, kAll)                         \
    X(helper_cfg, U32, 1, kAll) X(pad, U8, 0xac, kAll)
AGX_FW_STRUCT(FragJobParameters2, AGX_FragJobParameters2)

// fragment.rs:160
#define AGX_FragJobParameters3(X)                                                                           \
    X(isp_dbias_base, AGX_SUB(ArrayAddr), 1, kAll) X(isp_scissor_base, AGX_SUB(ArrayAddr), 1, kAll)        \
    X(isp_oclqry_base, P64, 1, kAll) X(unk_118, P64, 1, kAll) X(unk_120, P64, 0x25, kAll)                  \
    X(unk_partial_bg, AGX_SUB(BackgroundProgram), 1, kAll) X(unk_258, P64, 1, kAll) X(unk_260, P64, 1, kAll) \
    X(unk_268, P64, 1, kAll) X(unk_270, P64, 1, kAll) X(partial_bg, AGX_SUB(BackgroundProgram), 1, kAll)   \
    X(zls_ctrl, P64, 1, kAll) X(unk_290, P64, 1, kAll) X(z_load, P64, 1, kAll)                             \
    X(z_partial_stride, P64, 1, kAll) X(z_partial_comp_stride, P64, 1, kAll) X(z_store, P64, 1, kAll)      \
    X(z_partial, P64, 1, kAll) X(z_partial_comp, P64, 1, kAll) X(s_load, P64, 1, kAll)                     \
    X(s_partial_stride, P64, 1, kAll) X(s_partial_comp_stride, P64, 1, kAll) X(s_store, P64, 1, kAll)      \
    X(s_partial, P64, 1, kAll) X(s_partial_comp, P64, 1, kAll) X(unk_2f8, P64, 2, kAll)                    \
    X(tib_blocks, U32, 1, kAll) X(unk_30c, U32, 1, kAll) X(aux_fb_info, AGX_SUB(AuxFBInfo), 1, kAll)       \
    X(tile_config, P64, 1, kAll) X(unk_328_padding, U8, 8, kAll)                                           \
    X(unk_partial_eot, AGX_SUB(EotProgram), 1, kAll) X(partial_eot, AGX_SUB(EotProgram), 1, kAll)          \
    X(isp_bgobjdepth, U32, 1, kAll) X(isp_bgobjvals, U32, 1, kAll) X(sample_size, U32, 1, kAll)            \
    X(unk_37c, U32, 1, kAll) X(unk_380, P64, 1, kAll) X(unk_388, P64, 1, kAll) X(unk_390_0, P64, 1, c::V13) \
    X(isp_zls_pixels, P64, 1, kAll)
AGX_FW_STRUCT(FragJobParameters3, AGX_FragJobParameters3)

// fragment.rs:210
#define AGX_RunFragment(X)                                                                                  \
    X(tag, U32, 1, kAll) X(counter, P64, 1, c::V13) X(vm_slot, U32, 1, kAll) X(unk_8, U32, 1, kAll)        \
    X(microsequence, P64, 1, kAll) X(microsequence_size, U32, 1, kAll) X(notifier, P64, 1, kAll)           \
    X(buffer, P64, 1, kAll) X(scene, P64, 1, kAll) X(unk_buffer_buf, P64, 1, kAll) X(tvb_tilemap, P64, 1, kAll) \
    X(ppp_multisamplectl, P64, 1, kAll) X(samples, U32, 1, kAll) X(tiles_per_mtile_y, U16, 1, kAll)        \
    X(tiles_per_mtile_x, U16, 1, kAll) X(unk_50, P64, 1, kAll) X(unk_58, P64, 1, kAll)                     \
    X(isp_merge_upper_x, U32, 1, kAll) X(isp_merge_upper_y, U32, 1, kAll) X(unk_68, P64, 1, kAll)          \
    X(tile_count, P64, 1, kAll) X(job_params1, AGX_SUB(FragJobParameters1), 1, c::NoG14X)                 \
    X(job_params2, AGX_SUB(FragJobParameters2), 1, c::NoG14X) X(registers, AGX_SUB(RegisterArray), 1, c::G14X) \
    X(job_params3, AGX_SUB(FragJobParameters3), 1, kAll) X(unk_758_flag, U32, 1, kAll)                     \
    X(unk_75c_flag, U32, 1, kAll) X(unk_buf, U8, 0x110, kAll) X(busy_flag, U32, 1, kAll)                   \
    X(tvb_overflow_count, U32, 1, kAll) X(unk_878, U32, 1, kAll)                                           \
    X(encoder_params, AGX_SUB(EncoderParams), 1, kAll) X(process_empty_tiles, U32, 1, kAll)                \
    X(no_clear_pipeline_textures, U32, 1, kAll) X(msaa_zs, U32, 1, kAll) X(unk_pointee, U32, 1, kAll)      \
    X(unk_v13_3, U32, 1, c::V13_3) X(meta, AGX_SUB(JobMeta), 1, kAll) X(unk_after_meta, U32, 1, kAll)      \
    X(unk_buf_0, P64, 1, kAll) X(unk_buf_8, P64, 1, kAll) X(unk_buf_10, P64, 1, kAll)                      \
    X(command_time, P64, 1, kAll) X(timestamp_pointers, AGX_SUB(TimestampPointers), 1, kAll)               \
    X(user_timestamp_pointers, AGX_SUB(TimestampPointers), 1, kAll) X(client_sequence, U8, 1, kAll)        \
    X(pad_925, U8, 3, kAll) X(unk_928, U32, 1, kAll) X(unk_92c, U8, 1, kAll) X(unk_ts, P64, 1, c::V13)     \
    X(unk_92d_8, U8, 0x1b, c::V13) X(tail, U8, 8, c::V13)
AGX_FW_STRUCT(RunFragment, AGX_RunFragment)

// compute.rs:22
#define AGX_CompJobParameters1(X)                                                                           \
    X(preempt_buf1, P64, 1, kAll) X(cdm_ctrl_stream_base, P64, 1, kAll) X(preempt_buf2, P64, 1, kAll)      \
    X(preempt_buf3, P64, 1, kAll) X(preempt_buf4, P64, 1, kAll) X(preempt_buf5, P64, 1, kAll)              \
    X(usc_exec_base_cp, P64, 1, kAll) X(unk_38, P64, 1, kAll) X(helper_program, U32, 1, kAll)              \
    X(unk_44, U32, 1, kAll) X(helper_arg, P64, 1, kAll) X(helper_cfg, U32, 1, kAll) X(unk_54, U32, 1, kAll) \
    X(unk_58, U32, 1, kAll) X(unk_5c, U32, 1, kAll) X(iogpu_unk_40, U32, 1, kAll) X(pad, U8, 0xfc, kAll)
AGX_FW_STRUCT(CompJobParameters1, AGX_CompJobParameters1)

// compute.rs:45
#define AGX_CompJobParameters2(X)                                                                           \
    X(unk_0_0, U32, 1, c::V13) X(unk_0, U8, 0x24, kAll) X(preempt_buf1, P64, 1, kAll)                      \
    X(cdm_ctrl_stream_end, P64, 1, kAll) X(unk_34, U8, 0x20, kAll) X(unk_g14x, U32, 1, kAll)               \
    X(unk_58, U32, 1, kAll) X(unk_5c, U32, 1, c::V12)
AGX_FW_STRUCT(CompJobParameters2, AGX_CompJobParameters2)

// compute.rs:61
#define AGX_RunCompute(X)                                                                                   \
    X(tag, U32, 1, kAll) X(counter, P64, 1, c::V13) X(unk_4, U32, 1, kAll) X(vm_slot, U32, 1, kAll)        \
    X(notifier, P64, 1, kAll) X(unk_pointee, U32, 1, kAll) X(pad0, U8, 0x50, c::NoG14X)                    \
    X(job_params1, AGX_SUB(CompJobParameters1), 1, c::NoG14X)                                              \
    X(registers, AGX_SUB(RegisterArray), 1, c::G14X) X(pad1, U8, 0x20, kAll) X(microsequence, P64, 1, kAll) \
    X(microsequence_size, U32, 1, kAll) X(job_params2, AGX_SUB(CompJobParameters2), 1, kAll)               \
    X(encoder_params, AGX_SUB(EncoderParams), 1, kAll) X(meta, AGX_SUB(JobMeta), 1, kAll)                  \
    X(command_time, P64, 1, kAll) X(timestamp_pointers, AGX_SUB(TimestampPointers), 1, kAll)               \
    X(user_timestamp_pointers, AGX_SUB(TimestampPointers), 1, kAll) X(client_sequence, U8, 1, kAll)        \
    X(pad_2d1, U8, 3, kAll) X(unk_2d4, U32, 1, kAll) X(unk_2d8, U8, 1, kAll)                               \
    X(context_store_req, P64, 1, c::V13) X(context_store_compl, P64, 1, c::V13) X(unk_2e9, U8, 0x14, c::V13) \
    X(unk_flag, U8, 4, c::V13) X(unk_pad, U8, 0x10, c::V13) X(tail, U8, 4, c::V13)
AGX_FW_STRUCT(RunCompute, AGX_RunCompute)

// Command tags (workqueue.rs:16), microsequence opcodes (microseq.rs:21-35), pipe types (channels.rs:118)
enum CommandType : uint32_t { kRunVertex = 0, kRunFragment = 1, kRunCompute = 3, kBarrier = 4, kInitBuffer = 6 };
enum OpCode : uint32_t {
    kOpWaitForIdle = 0x01, kOpWaitForIdle2 = 0x02, kOpRetireStamp = 0x18, kOpTimestamp = 0x19,
    kOpStartVertex = 0x22, kOpFinalizeVertex = 0x23, kOpStartFragment = 0x24, kOpFinalizeFragment = 0x25,
    kOpStartCompute = 0x29, kOpFinalizeCompute = 0x2a,
};
enum PipeType : uint32_t { kPipeVertex = 0, kPipeFragment = 1, kPipeCompute = 2 };
// WaitForIdle pipe bits (microseq.rs:37)
constexpr uint32_t kIdleVertex = 1u << 0, kIdleFragment = 1u << 8, kIdleCompute = 1u << 15;
constexpr uint32_t kRetireStampHeader = kOpRetireStamp | 0x40000000u;
constexpr uint32_t wait_for_idle_header(uint32_t pipe) { return kOpWaitForIdle | (pipe << 8); }

// Device control message tags (channels.rs:162: Unk0d exists from 13.3 on and moves the later ones)
inline uint32_t dc_tag_grow_tvb_ack(Ver v) { return v.v >= V::k13_3 ? 0x0e : 0x0d; }
inline uint32_t dc_tag_destroy_context(Ver v) { return v.v >= V::k13_3 ? 0x18 : 0x17; }
inline uint32_t dc_tag_initialize(Ver v) { return v.v >= V::k13_3 ? 0x1a : 0x19; }
inline uint32_t dc_tag_recover_channel(Ver v) { return v.v >= V::k13_3 ? 0x0f : 0x0e; }
// Event message tags (channels.rs:261)
enum EventTag : uint32_t { kEvFault = 0, kEvFlag = 1, kEvTimeout = 4, kEvGrowTvb = 7, kEvChannelError = 8 };

} // namespace fb::apple_agx::fw
