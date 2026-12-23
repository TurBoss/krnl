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
    // Open /dev/i2c/<index> directly and optionally return its I2cAdapterInfo.
    bool open_index(uint32_t index, abi::I2cAdapterInfo* info_out = nullptr) {
        char path[32];
        path[usr::append_uint(path, usr::append_str(path, 0, "/dev/i2c/"), index)] = '\0';
        close();
        fd_ = usr::p9_open(ring_, path, abi::kOpenRead | abi::kOpenWrite);
        if (fd_ < 0) return false;
        if (!info_out) return true;
        abi::I2cReq q{};
        q.op = static_cast<uint16_t>(abi::I2cReqOp::kInfo);
        if (call(q, nullptr, 0, info_out, sizeof(*info_out)) != static_cast<int32_t>(sizeof(*info_out))) {
            close();
            return false;
        }
        return true;
    }
    // Combined raw I2C transaction (I2cReqOp::kXfer). Returns total bytes read or negative error.
    int32_t xfer(const abi::I2cMsg* msgs, uint8_t nmsgs, const uint8_t* tx, uint16_t tx_len,
                 uint8_t* rx, uint16_t rx_cap, uint16_t flags = 0) {
        if (fd_ < 0 || !msgs || nmsgs == 0 || nmsgs > abi::kI2cXferMaxMsgs) return abi::kErrInval;
        const size_t msg_bytes = static_cast<size_t>(nmsgs) * sizeof(abi::I2cMsg);
        const size_t total = sizeof(abi::I2cReq) + msg_bytes + tx_len;
        if (total > abi::kI2cIoMax || rx_cap > abi::kI2cIoMax - sizeof(abi::I2cResp)) return abi::kErrInval;
        uint8_t buf[abi::kI2cIoMax];
        abi::I2cReq q{};
        q.op = static_cast<uint16_t>(abi::I2cReqOp::kXfer);
        q.flags = flags;
        q.addr = msgs[0].addr;
        q.nmsgs = nmsgs;
        q.len = tx_len;
        __builtin_memcpy(buf, &q, sizeof(q));
        __builtin_memcpy(buf + sizeof(q), msgs, msg_bytes);
        if (tx_len && tx) __builtin_memcpy(buf + sizeof(q) + msg_bytes, tx, tx_len);
        // Write request in chunks <= 512 bytes if needed; i2c-srv reassembles until req_total() bytes arrive.
        size_t sent = 0;
        while (sent < total) {
            const size_t chunk = (total - sent > 512u) ? 512u : (total - sent);
            abi::Sqe s = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd_),
                                       reinterpret_cast<uintptr_t>(buf + sent), static_cast<uint32_t>(chunk), 0, 61);
            s.flags = abi::kSqeFlagWaitReply;
            const int32_t r = usr::call_service(ring_, s);
            if (r < 0) return r;
            sent += chunk;
        }
        abi::I2cResp h{};
        const int32_t got = page_.read(fd_, 0, true, static_cast<uint32_t>(sizeof(h) + rx_cap));
        if (got < static_cast<int32_t>(sizeof(h))) return got < 0 ? got : static_cast<int32_t>(abi::kErrIo);
        __builtin_memcpy(&h, page_.data(), sizeof(h));
        if (h.status < 0) return h.status;
        if (h.len > rx_cap || h.len + sizeof(h) > static_cast<size_t>(got)) return abi::kErrIo;
        if (h.len && rx) __builtin_memcpy(rx, page_.data() + sizeof(h), h.len);
        return h.len;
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
