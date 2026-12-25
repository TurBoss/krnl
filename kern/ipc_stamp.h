// The credentials of a sender in a request to a server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "abi/ring.h"

namespace kern_int {

// Caps of the calling thread, as the kernel enforces them for it; whatever the message held before is overwritten.
template <typename Sender>
inline void stamp_sender(abi::IpcMsg& msg, const Sender& t) {
    msg.client_id = t.pid;
    msg.client_uid = t.uid;
    msg.client_gid = t.gid;
    msg.client_caps = t.caps;
}

} // namespace kern_int
