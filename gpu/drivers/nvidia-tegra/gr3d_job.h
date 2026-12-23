// NVIDIA Tegra20/30 GR3D jobs: the open command stream of the 3D channel, its register shadow, upload memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nvidia-tegra/driver.h"

namespace fb::tegra::gr3d {

// Memory the GPU reads during a job (converted indices, program blocks): blocks retire with the job's fence
struct Arena {
    struct Block {
        Bo bo;
        uint32_t used = 0, fence = 0;
        bool in_job = false; // used by the open job
    };
    gpu::Vec<Block> blocks;
    uint32_t block_bytes = 64u << 10;
    bool alloc(Device& d, const Channel& ch, uint32_t bytes, uint32_t align, uint8_t*& cpu, uint32_t& iova);
    // The block holding iova is used by the open job, too
    void hold(uint32_t iova);
    void retire(uint32_t fence);
    void release(Device& d);
};

constexpr uint32_t kRegs = 0x1000; // class register space (12 bit offsets)
constexpr uint32_t kJobWords = 16u << 10;
constexpr uint32_t kMaxJobDraws = 64;   // small jobs: a lockup in a large one blocks the push buffer (grate)

struct Job {
    Driver* drv = nullptr;
    Stream s;
    bool open = false;
    uint32_t draws = 0;
    uint32_t serial = 0; // counts the jobs begun
    uint32_t fence = 0; // sync point value of the newest submitted job
    // registers this job wrote last (the init table included)
    uint32_t regs[kRegs] = {};
    uint32_t valid[kRegs / 32] = {};
    // programs, units and targets this job has set up
    uint64_t vs_id = 0, fs_id = 0;
    bool fp_dma = false;      // the descriptor list at 0x520 was written by a fetched program
    bool rt_set = false;
    uint32_t tex_valid = 0;   // units whose pointer and descriptors are known
    bool vs_consts_valid = false;
    gpu::Vec<uint32_t> vs_consts; // VP constants this job uploaded
    uint32_t wait2d = 0;      // gr2d fence the job's stream waits for
    Arena arena;

    bool held(uint32_t reg, const uint32_t* v, uint32_t n) const;
    void forget(uint32_t reg, uint32_t n);
};

// Ensures an open job with room for words; a full or long job is submitted and a new one starts with the job init
bool job_room(Job& j, uint32_t words);
bool job_submit(Job& j);
// Submits and waits for the newest job
bool job_idle(Job& j);

void job_push(Job& j, uint32_t w);
// Register writes (imm for 16 bit values), always written; shadowed
void job_reg(Job& j, uint32_t reg, uint32_t v);
void job_regs(Job& j, uint32_t reg, const uint32_t* v, uint32_t n);
// Only when they differ from what this job wrote last
bool job_emit(Job& j, uint32_t reg, uint32_t v);
bool job_emit_regs(Job& j, uint32_t reg, const uint32_t* v, uint32_t n);
// MASK opcode: registers reg + i for the bits i of mask, values in order
void job_mask(Job& j, uint32_t reg, uint32_t mask, const uint32_t* v);
// Ports: non-incrementing writes of n words
void job_port(Job& j, uint32_t reg, const uint32_t* v, uint32_t n);
// Sync point increment with a condition; the stream waits for it with job_wait_self
void job_sync(Job& j, uint32_t cond);
void job_wait_self(Job& j);
// Host WAIT_SYNCPT for another channel's sync point
void job_wait(Job& j, uint32_t syncpt, uint32_t thresh);
// Words of the job start (job_init)
uint32_t job_init_words();

} // namespace fb::tegra::gr3d
