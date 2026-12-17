// SMBus access of drivers through i2c-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/i2c.h"
#include "user/common/shm_map.h"

namespace i2c {

class Client {
public:
    explicit Client(abi::IoRing& ring) : ring_(ring), page_(ring) {}
    ~Client() { close(); }
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    bool is_open() const { return fd_ >= 0; }
    void close() {
        if (fd_ >= 0) (void)usr::ring_call(ring_, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd_), 0, 0, 0, 60));
        fd_ = -1;
    }
    // The bus with this driver and register base.
    bool open(const char* driver, uint16_t base) {
        for (uint32_t i = 0;; ++i) {
            char path[32];
            path[usr::append_uint(path, usr::append_str(path, 0, "/dev/i2c/"), i)] = '\0';
            close();
            fd_ = usr::p9_open(ring_, path, abi::kOpenRead | abi::kOpenWrite);
            if (fd_ < 0) return false;
            abi::I2cReq q{};
            q.op = static_cast<uint16_t>(abi::I2cReqOp::kInfo);
            abi::I2cAdapterInfo info{};
            if (call(q, nullptr, 0, &info, sizeof(info)) != static_cast<int32_t>(sizeof(info)) || info.base != base) continue;
            size_t k = 0;
            while (k + 1 < sizeof(info.driver) && driver[k] && driver[k] == info.driver[k]) ++k;
            if (driver[k] == info.driver[k]) return true;
        }
    }
    bool read_word(uint16_t addr, uint8_t cmd, uint16_t* v) {
        uint8_t b[2];
        if (call(request(addr, true, abi::I2cSmbusOp::kWordData, cmd), nullptr, 0, b, 2) != 2) return false;
        *v = static_cast<uint16_t>(b[0] | b[1] << 8);
        return true;
    }
    // Bytes read into out, which holds kI2cSmbusBlockMax, or an error.
    int32_t read_block(uint16_t addr, uint8_t cmd, uint8_t* out) {
        return call(request(addr, true, abi::I2cSmbusOp::kBlockData, cmd), nullptr, 0, out, abi::kI2cSmbusBlockMax);
    }
    // Also to the protected addresses, as superuser.
    bool write_word(uint16_t addr, uint8_t cmd, uint16_t v) {
        const uint8_t b[2] = {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)};
        abi::I2cReq q = request(addr, false, abi::I2cSmbusOp::kWordData, cmd);
        q.flags = abi::kI2cReqForce, q.len = 2;
        return call(q, b, 2, nullptr, 0) == 0;
    }

private:
    static abi::I2cReq request(uint16_t addr, bool read, abi::I2cSmbusOp op, uint8_t cmd) {
        abi::I2cReq q{};
        q.op = static_cast<uint16_t>(abi::I2cReqOp::kSmbus);
        q.addr = addr, q.read = read, q.smbus = static_cast<uint8_t>(op), q.cmd = cmd;
        return q;
    }
    int32_t call(const abi::I2cReq& q, const uint8_t* data, uint32_t n, void* out, uint32_t cap) {
        uint8_t b[sizeof(q) + abi::kI2cSmbusBlockMax];
        __builtin_memcpy(b, &q, sizeof(q));
        if (n) __builtin_memcpy(b + sizeof(q), data, n);
        abi::Sqe s = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd_), reinterpret_cast<uintptr_t>(b), static_cast<uint32_t>(sizeof(q) + n), 0, 61);
        s.flags = abi::kSqeFlagWaitReply;
        if (const int32_t r = usr::call_service(ring_, s); r < 0) return r;
        abi::I2cResp h;
        const int32_t got = page_.read(fd_, 0, true, static_cast<uint32_t>(sizeof(h) + cap));
        if (got < static_cast<int32_t>(sizeof(h))) return got < 0 ? got : static_cast<int32_t>(abi::kErrIo);
        __builtin_memcpy(&h, page_.data(), sizeof(h));
        if (h.status < 0) return h.status;
        if (h.len > cap || h.len + sizeof(h) > static_cast<size_t>(got)) return abi::kErrIo;
        if (h.len) __builtin_memcpy(out, page_.data() + sizeof(h), h.len);
        return h.len;
    }

    abi::IoRing& ring_;
    usr::SharedPage page_;
    int32_t fd_ = -1;
};

} // namespace i2c
