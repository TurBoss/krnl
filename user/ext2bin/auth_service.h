// /dev/auth: changes the user of a process that writes the name and the password of an account
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include "common/accounts.h"
#include "common/klog.h"
#include "common/ring_client.h"
#include "common/shm_map.h"
#include "crypto/wipe.h"

namespace auth {

inline constexpr char kPath[] = "/dev/auth";
inline constexpr size_t kRequestMax = 512; // name, NUL, password

template <class PasswordOk> class Service {
public:
    Service(abi::IoRing& ring, PasswordOk password_ok) : ring_(ring), password_ok_(password_ok) {}

    // Returns only if the path cannot be served.
    int32_t run() {
        const int32_t ep = usr::ring_call(ring_, usr::with_mode(usr::make_sqe(abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(kPath),
                                                                              sizeof(kPath) - 1, 0, 0), 0222));
        if (ep < 0) return ep;
        for (;;) {
            abi::IpcMsg msg{};
            const uint32_t wait = answer_failed();
            abi::Sqe recv = usr::make_sqe(abi::OpCode::kIpcRecv, static_cast<uint32_t>(ep), reinterpret_cast<uintptr_t>(&msg), sizeof(msg),
                                          wait ? abi::kIpcRecvTimeout : 0u, 0);
            recv.aux[1] = wait;
            if (usr::ipc_recv(ring_, recv) <= 0 || !msg.req_id) continue;
            if (msg.op != static_cast<uint32_t>(abi::OpCode::kWrite)) {
                reply(msg.req_id, msg.op == static_cast<uint32_t>(abi::OpCode::kRead) ? abi::kErrInval : abi::kErrOk);
                continue;
            }
            const int32_t rc = change_user(msg);
            crypto::wipe(text_, sizeof(text_));
            crypto::wipe(&msg.data, sizeof(msg.data));
            if (rc != abi::kErrPerm) reply(msg.req_id, rc);
            else if (!failed_.push(Failed{msg.client_uid, msg.req_id, now_ms() + kDelayMs})) reply(msg.req_id, rc);
        }
    }

private:
    static constexpr uint32_t kDelayMs = 3000; // less than the time limit of a request

    // The answer to a wrong password comes late, and until then the user has no other try.
    struct Failed {
        uint32_t uid, req_id;
        uint64_t until;
    };

    uint64_t now_ms() { return usr::clock_us(ring_) / 1000u; }

    void reply(uint32_t req_id, int32_t status) {
        usr::ring_call(ring_, usr::make_sqe(abi::OpCode::kIpcReply, req_id, 0, 0, static_cast<uint32_t>(status), 0));
    }

    // Time until the next answer in ms, 0: none is left
    uint32_t answer_failed() {
        uint64_t next = 0;
        const uint64_t now = failed_.empty() ? 0 : now_ms();
        for (size_t i = 0; i < failed_.size();) {
            if (failed_[i].until <= now) {
                reply(failed_[i].req_id, abi::kErrPerm);
                failed_[i] = failed_.back();
                failed_.pop();
                continue;
            }
            const uint64_t left = failed_[i++].until - now;
            if (!next || left < next) next = left;
        }
        return static_cast<uint32_t>(next);
    }

    int32_t change_user(const abi::IpcMsg& msg) {
        for (const Failed& f : failed_) if (f.uid == msg.client_uid) return abi::kErrBusy;
        const char* from = msg.data;
        if (msg.len < 2 || msg.len > kRequestMax || (!msg.shm_id && msg.len > sizeof(msg.data))) return abi::kErrInval;
        if (msg.shm_id) {
            const char* const page = usr::map_client_shm<4096>(ring_, msg.shm_id, msg.shm_offset, msg.len);
            if (!page) return abi::kErrInval;
            from = page + msg.shm_offset;
        }
        __builtin_memcpy(text_, from, msg.len); // the client could change its own memory meanwhile
        text_[msg.len] = '\0';
        const size_t name_len = usr::cstr_len(text_);
        if (name_len + 1 > msg.len) return abi::kErrInval;

        usr::Accounts accounts; // they may have changed
        usr::Account a;
        const bool known = accounts.load(ring_) && accounts.by_name(text_, a);
        const bool ok = password_ok_(text_ + name_len + 1, msg.len - name_len - 1, known ? accounts.hash(a.name) : nullptr);
        usr::KlogLine log(ring_);
        log.s("[auth] uid ").u(msg.client_uid).s(ok ? " becomes " : ": wrong password for ").s(known ? a.name : "an unknown user");
        if (!ok) return abi::kErrPerm;
        usr::Vec<uint16_t> groups;
        if (!accounts.groups(a.name, groups)) return abi::kErrNoMem;
        abi::Sqe set = usr::make_sqe(abi::OpCode::kSetUid, a.uid, reinterpret_cast<uintptr_t>(groups.data()),
                                     static_cast<uint32_t>(groups.size()), a.gid, 0);
        set.aux[0] = msg.req_id;
        const int32_t rc = usr::ring_call(ring_, set);
        if (rc != abi::kErrOk) log.s(", refused");
        return rc != abi::kErrOk ? rc == abi::kErrPerm ? abi::kErrIo : rc : static_cast<int32_t>(msg.len);
    }

    abi::IoRing& ring_;
    PasswordOk password_ok_;
    usr::Vec<Failed> failed_;
    char text_[kRequestMax + 1];
};

} // namespace auth
