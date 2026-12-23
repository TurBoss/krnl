// vrtl: random numbers of the host for the guest
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "virtio_workers.h"

namespace vrtl {

class VirtioRng : public VirtioWorkers {
public:
    ~VirtioRng() override;
    static VirtioRng* open(Vm& vm); // or prints why it cannot

private:
    VirtioRng(Vm& vm, int fd);

    size_t request(uint32_t queue, Chain& chain) override;

    int _fd;
};

} // namespace vrtl
