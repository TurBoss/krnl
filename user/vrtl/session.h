// vrtl: the program of a container: its start, input, output and end, over vsock
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "guest/agent.h"
#include "sync.h"

#include "common/byte_queue.h"

#include <string>
#include <vector>

namespace vrtl {

class Machine;
class Vsock;

// What the guest's init shall run
struct Program {
    struct Mount {
        std::string share, path;
        bool read_only;
    };
    uint32_t flags = 0; // AgentFlags
    std::string host_name = "vrtl", directory, user;
    std::vector<Mount> mounts;
    std::vector<std::string> arguments, variables;
};

class Session {
public:
    ~Session();
    bool open(Vsock& sockets, const Program& program);
    bool start(Machine& machine); // which ends with the program
    void join() { _thread.join(); }
    int exit_code() const { return _code; } // -1: it has not run to its end

private:
    static constexpr uint32_t kMaxMessage = 1u << 20;

    void work();
    void send(uint32_t type, const void* data, size_t n);
    bool receive(); // false after the last message
    void read_input();
    void tell_window();

    Machine* _machine = nullptr;
    Thread _thread;
    Waker _waker; // for signals
    int _from = -1, _to = -1;
    usr::ByteQueue _messages, _output; // from the guest, to it
    bool _terminal = false, _input = true;
    AgentWindow _window{};
    int _code = -1;
};

} // namespace vrtl
