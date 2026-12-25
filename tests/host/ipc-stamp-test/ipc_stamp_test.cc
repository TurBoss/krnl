// Credentials of requests to servers: stamp_sender() overwrites what a message held, and every request that kern/
// builds is stamped (or marked as the kernel's own).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <string>
#include <vector>

#include "kern/ipc_stamp.h"

namespace {

int g_failed = 0;

void check(bool ok, const std::string& what) {
    if (!ok) ++g_failed, std::printf("FAIL: %s\n", what.c_str());
}

struct Sender {
    uint32_t pid;
    uint16_t uid, gid;
    uint32_t caps;
};

void test_overwrite() {
    abi::IpcMsg msg;
    std::memset(&msg, 0xff, sizeof(msg));
    kern_int::stamp_sender(msg, Sender{42, 1000, 100, abi::kCapSpawn});
    check(msg.client_id == 42 && msg.client_uid == 1000 && msg.client_gid == 100, "id, uid and gid");
    check(msg.client_caps == abi::kCapSpawn, "client_caps of a forged message is overwritten");
    kern_int::stamp_sender(msg, Sender{7, 0, 0, 0});
    check(msg.client_caps == 0 && msg.client_uid == 0, "a sender without caps");
}

// A line that makes a request: a message in a queue slot or a local one to send (copies of those are not counted)
bool builds_request(const std::string& l) {
    if (l.find("IpcMsg") == std::string::npos) return false;
    if (l.find("const abi::IpcMsg") != std::string::npos || l.find("svc.head") != std::string::npos) return false;
    if (l.find("(") != std::string::npos && l.find("abi::IpcMsg&") != std::string::npos && l.find("= ") == std::string::npos)
        return false; // a parameter
    return l.find("abi::IpcMsg& ") != std::string::npos || l.find("abi::IpcMsg msg") != std::string::npos ||
           l.find("abi::IpcMsg remote") != std::string::npos;
}

void test_sources() {
    constexpr size_t kWindow = 60; // lines from the message to its stamp
    DIR* dir = opendir("kern");
    check(dir != nullptr, "kern/ readable");
    if (!dir) return;
    size_t sites = 0;
    while (const dirent* e = readdir(dir)) {
        const std::string name = e->d_name;
        if (name.size() < 4 || name.compare(name.size() - 3, 3, ".cc") != 0) continue;
        FILE* f = std::fopen(("kern/" + name).c_str(), "r");
        if (!f) continue;
        std::vector<std::string> lines;
        char buf[4096];
        while (std::fgets(buf, sizeof(buf), f)) lines.emplace_back(buf);
        std::fclose(f);
        for (size_t i = 0; i < lines.size(); ++i) {
            if (!builds_request(lines[i])) continue;
            ++sites;
            if (lines[i].find("// stamped:") != std::string::npos) continue;
            bool stamped = false;
            for (size_t k = i > kWindow ? i - kWindow : 0; k < lines.size() && k < i + kWindow && !stamped; ++k)
                stamped = lines[k].find("stamp_client(") != std::string::npos;
            check(stamped, "kern/" + name + ":" + std::to_string(i + 1) + " builds a request without stamp_client()");
        }
    }
    closedir(dir);
    check(sites >= 10, "found the request paths of kern/ (" + std::to_string(sites) + ")");
}

} // namespace

int main() {
    test_overwrite();
    test_sources();
    std::printf("ipc_stamp_test: %s\n", g_failed ? "FAILED" : "all passed");
    return g_failed != 0;
}
