// USB service protocol: requests through /dev/usb/ctl, transfers through shared memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

// Request: write to /dev/usb/ctl with a UsbRequest in shared memory (kSqeFlagShm | kSqeFlagWaitReply); the result is the
// status of the write, answers are stored in the request. Control data starts kUsbReqData bytes after the request.
// An inline write of any length announces new transfers in a pipe's ring while UsbEvents::idle is set.
enum class UsbOp : uint32_t {
    kAttach    = 0, // -> shm_id of the caller's UsbEvents page
    kNext      = 1, // next device with an id above `device` -> info
    kConfigure = 2, // selects configuration value `arg`; no interface may be claimed
    kClaim     = 3, // interface `arg` for driver `name`
    kRelease   = 4, // all interfaces and pipes of the device
    kControl   = 5, // `setup`, data -> bytes transferred
    kPipeOpen  = 6, // `pipe` -> pipe.id, pipe.shm_id, pipe.data
    kPipeReset = 7, // pipe `arg`: drops all transfers and restarts the data toggle
    kPipeClose = 8, // pipe `arg`
    kReset     = 9, // resets the device through its port. The interfaces stay claimed, with setting 0; all pipes end (`gone`).
                    // -> kErrBusy if others have claimed some, kErrNoEnt if the device did not come back as it was
};

constexpr uint32_t kUsbReqData  = 256;
constexpr uint32_t kUsbCtrlMax  = 4096; // largest control data stage
constexpr uint32_t kUsbReqBytes = kUsbReqData + kUsbCtrlMax;

struct UsbDevInfo {
    uint32_t id;         // never used again
    uint16_t vendor, product;
    uint8_t  controller; // number of the host controller
    uint8_t  dev_class;
    uint8_t  speed;      // usb::UsbSpeed
    uint8_t  configs;    // number of configurations
    uint8_t  config;     // value of the selected configuration
    uint8_t  addr;
    uint16_t ep0_max_pkt;
    uint32_t max_buf;    // largest transfer buffer of the controller
    uint32_t max_streams; // streams of a bulk pipe the controller supports
};

enum UsbPipeType : uint8_t { kUsbBulk = 0, kUsbIntr = 1, kUsbIsoc = 2 };

struct UsbPipeInfo {
    uint8_t  ep;        // endpoint address, 0x80 = IN
    uint8_t  type;      // UsbPipeType
    uint16_t max_pkt;
    uint8_t  max_burst, interval;
    uint16_t streams;   // bulk streams 1 to `streams`, 0 = none
    uint32_t slots;     // power of two
    uint32_t bufs, buf_size;
    uint32_t id, shm_id;
    uint32_t data;      // offset of the first buffer; the UsbRing is at 0
};

struct UsbRequest {
    UsbOp       op;
    uint32_t    device;
    uint32_t    arg;
    uint32_t    shm_id;
    uint8_t     setup[8];
    char        name[16];
    UsbDevInfo  info;
    UsbPipeInfo pipe;
};
static_assert(sizeof(UsbRequest) <= kUsbReqData);

// One page per client. `event` changes with every completion and every change of the device list.
struct UsbEvents {
    uint32_t event;
    uint32_t waiting; // the `event` at which the client waits (futex, kIpcRecvWakeFutex); the service only reads it
    uint32_t idle;    // set by the service while it only notices new transfers when told
    uint32_t devices; // changes with the device list
};

enum UsbXferStatus : uint32_t { kUsbPending = 0, kUsbDone = 1, kUsbError = 2 };

// Transfers complete in order, those of different streams are reported in order.
// All counters run freely; entry n is at n & (slots - 1).
struct UsbRing {
    uint32_t tail; // transfers queued by the client
    uint32_t done; // transfers finished by the service
    uint32_t gone; // the device was removed
    uint32_t pad;
    struct Entry {
        uint32_t buf; // ~0 = zero-length packet
        uint32_t len; // requested, then transferred bytes
        uint32_t status;
        uint32_t stream; // 0 on a pipe without streams
    } xfer[];
};

} // namespace abi
