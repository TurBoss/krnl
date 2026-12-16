// Chooses the speed of a CPU from its load
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "power/cpu/governor.h"

namespace power {

void LoadMeter::sample(uint64_t busy_us, uint64_t idle_us) {
    busy_ = busy_us - busy_at_, total_ = busy_ + (idle_us - idle_at_);
    busy_at_ = busy_us, idle_at_ = idle_us;
}

void LoadMeter::judge(uint32_t speed, uint32_t highest, uint8_t preference) {
    constexpr uint32_t kSaturated = 95;
    if (!total_) return;
    const uint64_t need = load() >= kSaturated ? highest : busy_ * speed * 100 / (total_ * target_load(preference));
    const uint64_t drop = highest * total_ / fall_us(preference);
    const uint64_t held = need_ > drop ? need_ - drop : 0;
    const uint64_t now = need > held ? need : held;
    need_ = now < highest ? static_cast<uint32_t>(now) : highest;
}

} // namespace power
