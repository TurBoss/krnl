// Software pipeline backend binding for gpu-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gpu-srv/pipe_srv.h"

namespace gpusrv {

// Bound to gpu/core/util/sw_pipe once the interpreter-based pipeline is integrated;
// until then programmable commands report kErrNotImpl on devices without pipe hooks.
constinit const SwBackend g_sw_backend{};

} // namespace gpusrv
