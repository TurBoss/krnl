// vrtl: ports of the host that lead to the guest
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"
#include "libc/poll.h"

#include <stdint.h>

namespace vrtl {

struct PublishedPort {
    uint32_t address = 0; // of the host, 0: all
    uint16_t host = 0, guest = 0;
    bool udp = false;
    int fd = -1;

    // [ADDRESS:]HOST:GUEST[/tcp|/udp]; false if it is something else
    bool parse(const char* text);
    // Opens the socket, or prints why it cannot.
    bool open();
    // The next connection of a TCP port, or -1
    int accept(uint32_t& peer, uint16_t& peer_port) const;
};

} // namespace vrtl
