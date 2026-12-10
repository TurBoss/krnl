#include "../common/ring_client.hpp"

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    static constexpr char kPath[] = "/dev/cons";
    const int32_t ep = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                          reinterpret_cast<uintptr_t>(kPath),
                                                          sizeof(kPath) - 1, 0, 100));
    static constexpr char kReady[] = "[cons-srv] serving /dev/cons in isolated ELF aspace\n";
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kHwConsoleWrite, 0,
                                       reinterpret_cast<uintptr_t>(kReady),
                                       sizeof(kReady) - 1, 0, 101));

    abi::IpcMsg msg;
    for (;;) {
        const int32_t r = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcRecv,
                                                             static_cast<uint32_t>(ep),
                                                             reinterpret_cast<uintptr_t>(&msg),
                                                             sizeof(msg), 0, 102));
        if (r > 0) {
            usr::ring_push(ring, usr::make_sqe(abi::OpCode::kHwConsoleWrite, 0,
                                               reinterpret_cast<uintptr_t>(msg.data),
                                               msg.len, 0, 103));
            usr::ring_push(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id,
                                               0, 0, abi::kErrOk, 104));
            abi::sys_ring_enter(&ring, 0);
            abi::Cqe cqe;
            while (usr::ring_pop_cqe(ring, cqe)) {
            }
        }
    }
}
