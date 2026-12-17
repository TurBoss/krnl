// Shared ATI/AMD PM4 Command Processor packet builders (R600 / R700 / Evergreen / GCN / RDNA)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb {

// --- PM4 Type-3 Opcodes ---
constexpr uint32_t kPm4Nop             = 0x10u;
constexpr uint32_t kPm4SetBase         = 0x11u;
constexpr uint32_t kPm4IndexType       = 0x2Au;
constexpr uint32_t kPm4DrawIndexAuto   = 0x2Du;
constexpr uint32_t kPm4DrawIndexImmd   = 0x2Eu;
constexpr uint32_t kPm4NumInstances    = 0x2Fu;
constexpr uint32_t kPm4WaitRegMem      = 0x3Cu;
constexpr uint32_t kPm4MemWrite        = 0x3Du;
constexpr uint32_t kPm4CpDma           = 0x41u; // SI CP DMA
constexpr uint32_t kPm4SurfaceSync     = 0x43u;
constexpr uint32_t kPm4EventWrite      = 0x46u;
constexpr uint32_t kPm4EventWriteEop   = 0x47u;
constexpr uint32_t kPm4DmaData         = 0x50u; // CIK / VI CP DMA
constexpr uint32_t kPm4AcquireMem      = 0x58u; // CIK / VI cache sync
constexpr uint32_t kPm4SetConfigReg    = 0x68u;
constexpr uint32_t kPm4SetContextReg   = 0x69u;
constexpr uint32_t kPm4SetAluConst     = 0x6Au;
constexpr uint32_t kPm4SetBoolConst    = 0x6Bu;
constexpr uint32_t kPm4SetLoopConst    = 0x6Cu;
constexpr uint32_t kPm4SetResource     = 0x6Du;
constexpr uint32_t kPm4SetSampler      = 0x6Eu;
constexpr uint32_t kPm4SetCtlConst     = 0x6Fu;
constexpr uint32_t kPm4SetShReg        = 0x76u; // GCN SH register space (0x0B000)
constexpr uint32_t kPm4SetUconfigReg   = 0x79u; // CIK / VI UCONFIG register space (0x30000)

// --- R600 / R700 / GCN Register Space Base Offsets ---
constexpr uint32_t kPm4ConfigRegBase   = 0x08000u;
constexpr uint32_t kPm4ShRegBase       = 0x0B000u;
constexpr uint32_t kPm4ContextRegBase  = 0x28000u;
constexpr uint32_t kPm4AluConstBase    = 0x30000u;
constexpr uint32_t kPm4UconfigRegBase  = 0x30000u;
constexpr uint32_t kPm4ResourceBase    = 0x38000u;
constexpr uint32_t kPm4SamplerBase     = 0x3C000u;
constexpr uint32_t kPm4CtlConstBase    = 0x3CFF0u;

// --- Raw PM4 Packet Header Encoders ---
// Type-0: write `count` consecutive registers starting at `reg_byte_off`.
inline constexpr uint32_t pm4_type0(uint32_t reg_byte_off, uint32_t count) {
    return (0u << 30) | (((count - 1u) & 0x3FFFu) << 16) | ((reg_byte_off >> 2) & 0xFFFFu);
}

// Type-2: single-dword NOP filler packet.
inline constexpr uint32_t pm4_type2() {
    return 0x80000000u;
}

// Type-3: command packet with `opcode` and `count` payload dwords (excluding header).
inline constexpr uint32_t pm4_type3(uint32_t opcode, uint32_t count) {
    return (3u << 30) | (((count - 1u) & 0x3FFFu) << 16) | ((opcode & 0xFFu) << 8);
}

// --- PM4 Packet Emitters (generic over ring/buffer dword sink `emit(uint32_t)`) ---
template <typename Emit>
inline void pm4_set_config_reg(Emit&& emit, uint32_t reg, uint32_t val) {
    emit(pm4_type3(kPm4SetConfigReg, 2u));
    emit((reg - kPm4ConfigRegBase) >> 2);
    emit(val);
}

template <typename Emit>
inline void pm4_set_config_reg_seq(Emit&& emit, uint32_t reg, const uint32_t* vals, uint32_t n) {
    emit(pm4_type3(kPm4SetConfigReg, n + 1u));
    emit((reg - kPm4ConfigRegBase) >> 2);
    for (uint32_t i = 0; i < n; ++i) emit(vals[i]);
}

template <typename Emit>
inline void pm4_set_context_reg(Emit&& emit, uint32_t reg, uint32_t val) {
    emit(pm4_type3(kPm4SetContextReg, 2u));
    emit((reg - kPm4ContextRegBase) >> 2);
    emit(val);
}

template <typename Emit>
inline void pm4_set_context_reg_seq(Emit&& emit, uint32_t reg, const uint32_t* vals, uint32_t n) {
    emit(pm4_type3(kPm4SetContextReg, n + 1u));
    emit((reg - kPm4ContextRegBase) >> 2);
    for (uint32_t i = 0; i < n; ++i) emit(vals[i]);
}

template <typename Emit>
inline void pm4_set_alu_const(Emit&& emit, uint32_t reg, const uint32_t* vals, uint32_t n) {
    emit(pm4_type3(kPm4SetAluConst, n + 1u));
    emit((reg - kPm4AluConstBase) >> 2);
    for (uint32_t i = 0; i < n; ++i) emit(vals[i]);
}

template <typename Emit>
inline void pm4_set_resource(Emit&& emit, uint32_t res_offset_dw, const uint32_t words[7]) {
    emit(pm4_type3(kPm4SetResource, 8u));
    emit(res_offset_dw);
    for (uint32_t i = 0; i < 7u; ++i) emit(words[i]);
}

template <typename Emit>
inline void pm4_set_sampler(Emit&& emit, uint32_t samp_offset_dw, const uint32_t words[3]) {
    emit(pm4_type3(kPm4SetSampler, 4u));
    emit(samp_offset_dw);
    for (uint32_t i = 0; i < 3u; ++i) emit(words[i]);
}

template <typename Emit>
inline void pm4_set_ctl_const(Emit&& emit, uint32_t reg, uint32_t val) {
    emit(pm4_type3(kPm4SetCtlConst, 2u));
    emit((reg - kPm4CtlConstBase) >> 2);
    emit(val);
}

template <typename Emit>
inline void pm4_surface_sync(Emit&& emit, uint32_t coher_cntl,
                             uint32_t coher_size_256b, uint32_t coher_base_256b,
                             uint32_t poll_interval = 10u) {
    emit(pm4_type3(kPm4SurfaceSync, 4u));
    emit(coher_cntl);
    emit(coher_size_256b);
    emit(coher_base_256b);
    emit(poll_interval);
}

template <typename Emit>
inline void pm4_event_write_eop(Emit&& emit, uint32_t event_type, uint32_t event_idx,
                                uint64_t addr, uint32_t data_sel, uint32_t int_sel,
                                uint32_t data_lo, uint32_t data_hi = 0u,
                                uint32_t extra_cntl = 0u) {
    emit(pm4_type3(kPm4EventWriteEop, 5u));
    emit((event_type & 0x3Fu) | ((event_idx & 0xFu) << 8) | extra_cntl);
    emit(static_cast<uint32_t>(addr & 0xFFFFFFFCu));
    emit(static_cast<uint32_t>((addr >> 32) & 0xFFFFu) |
         ((int_sel & 0x3u) << 24) | ((data_sel & 0x7u) << 29));
    emit(data_lo);
    emit(data_hi);
}

template <typename Emit>
inline void pm4_wait_reg_mem(Emit&& emit, uint32_t engine_func,
                             uint32_t poll_addr_lo, uint32_t poll_addr_hi,
                             uint32_t ref, uint32_t mask, uint32_t poll_interval = 10u) {
    emit(pm4_type3(kPm4WaitRegMem, 6u));
    emit(engine_func);
    emit(poll_addr_lo);
    emit(poll_addr_hi);
    emit(ref);
    emit(mask);
    emit(poll_interval);
}

// SHADER_TYPE is bit 1 of the type-3 header for SET_SH_REG and dispatch packets.
enum class Pm4Shader : uint32_t { kGraphics = 0, kCompute = 1u << 1 };

template <typename Emit>
inline void pm4_set_sh_reg(Emit&& emit, uint32_t reg, uint32_t val, Pm4Shader shader = Pm4Shader::kGraphics) {
    emit(pm4_type3(kPm4SetShReg, 2u) | static_cast<uint32_t>(shader));
    emit((reg - kPm4ShRegBase) >> 2);
    emit(val);
}

template <typename Emit>
inline void pm4_set_sh_reg_seq(Emit&& emit, uint32_t reg, const uint32_t* vals, uint32_t n,
                               Pm4Shader shader = Pm4Shader::kGraphics) {
    emit(pm4_type3(kPm4SetShReg, n + 1u) | static_cast<uint32_t>(shader));
    emit((reg - kPm4ShRegBase) >> 2);
    for (uint32_t i = 0; i < n; ++i) emit(vals[i]);
}

template <typename Emit>
inline void pm4_set_uconfig_reg(Emit&& emit, uint32_t reg, uint32_t val) {
    emit(pm4_type3(kPm4SetUconfigReg, 2u));
    emit((reg - kPm4UconfigRegBase) >> 2);
    emit(val);
}

template <typename Emit>
inline void pm4_acquire_mem(Emit&& emit, uint32_t coher_cntl,
                            uint32_t coher_size_256b, uint32_t coher_size_hi,
                            uint32_t coher_base_256b, uint32_t coher_base_hi,
                            uint32_t poll_interval = 10u) {
    emit(pm4_type3(kPm4AcquireMem, 6u));
    emit(coher_cntl);
    emit(coher_size_256b);
    emit(coher_size_hi);
    emit(coher_base_256b);
    emit(coher_base_hi);
    emit(poll_interval);
}

} // namespace fb
