// SGI VPro (Odyssey) 3D: the fixed-function pipe over the shared T&L layer
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sgi-vpro/vpro.h"

namespace fb::vpro {

// Depth and stencil the board holds newer go back to the host surface
bool flush_zs(VproDev* d, uint32_t i) {
    d->objs[i].zs.clean();
    return !d->dead;
}

// The X state again after GL drew
void leave_3d(VproDev* d) {
    if (!d->state_3d) return;
    d->state_3d = false;
}

void init_pipe(FbDev&) {}

} // namespace fb::vpro
