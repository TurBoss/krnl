# Waiting for files: kPoll, kReady, kFileStatus

`include/abi/ring.h` has the exact fields of the operations below.

## Programs

- **`kPoll`** takes an array of `PollFd` and a time in milliseconds. 0 only looks, `kPollForever` has no limit.
  The task blocks until an event is true. The result is the number of descriptors with events, 0 after the time.
  `kErrIntr` means that a signal handler ran meanwhile. Like other requests that wait, it stays at the head of the
  ring until it is done, and `usr::ring_call` enters the kernel again for it.
- `kPollHup` and `kPollNval` are reported whether asked for or not. A descriptor that another thread closes
  during the wait gets `kPollNval`.
- `/proc/<pid>/status` gets `kPollHup` when the process has ended, by itself or by a signal or fault, and `kWait` can
  collect it. It stays so afterwards: the open file belongs to this process even if the id is used again. With
  the id of a thread other than the first, it is the end of that thread.
- A pipe has `kPollOut` when `PIPE_BUF` (4096) bytes fit. A write of up to that size is not split.
- **`kFileStatus`** reads the open mode and sets `kStatusNonBlock`. The flag belongs to the open file, so copies
  made by `kDup2`, fork and spawn share it. Reads and writes that would wait then give `kErrWouldBlock`.
  `kSqeFlagNonBlock` does the same for one request.
- libc builds `poll`, `select`, `fcntl`, `O_NONBLOCK` and `MSG_DONTWAIT` on these.

### Reads and writes in libc

- A read waits for data. It gives 0 only at the end of a file: for a terminal that is Ctrl-D or a hang-up. On the
  raw interface, a read of an idle `/dev/cons` still gives 0 at once, unless it asks with `kSqeFlagNonBlock` or
  waits in the server with file offset 1.
- `write` and `pwrite` write everything. After an error or on a full non-blocking file they return a short count,
  and -1 with `errno` when nothing was written. Pipes, sockets and terminals have no position: `ESPIPE`.

### Close-on-exec

`kOpenCloseOnExec` belongs to a descriptor, not to the open file. `kOpen`, `kPipe`, `kSocketPair` and `kDup2` take
it, `kFileStatus` with `kStatusSetFd` changes it. `kFork` copies it, other copies start without it. `kExec` closes
these descriptors once the new program is loaded. `kSpawn` passes on only the standard streams of its request, and
the new program keeps those. In libc: `O_CLOEXEC`, `SOCK_CLOEXEC`, `F_SETFD`, `F_DUPFD_CLOEXEC`, `pipe2`, `dup3`,
`accept4` and `fopen` mode `e`.

## Services

The kernel knows the state of pipes. For the files of a service it has to be told:

1. The service passes `kServePoll` to `kServe`. Without it, its files are always ready, as before.
2. The first poll of an open file sends the service one message with the operation `kPoll`.
3. The service answers at once with `kReady` and the events that are true now, and again on **every** change until
   the file is closed. It has to do so before it replies to the request that made the change.
4. From then on polls use the last events and send no messages.

`usr::ReadyFiles` (`user/common/ready_files.h`) keeps the polled files of a service and sends only changes.
Messages to such a service can carry `kIpcFlagNonBlock` in the upper half of `reserved`, so `usr::msg_endpoint()`
has to be used for the endpoint. Such a request is answered at once, with `kErrWouldBlock` if it would have to wait.

The terminals (`/dev/cons`, `/dev/tty*`, `/dev/pts`), `/net` and the input events (`/dev/kbd`, `/dev/mouse`) do this.

## Limits

- There is no `kPollErr`. An error of a socket shows as readable and writable with `kPollHup`.
- `F_SETFL` changes only `O_NONBLOCK`.

## Test

`polltest` (`waittest` in the shell) runs in the boot test. It ends with the time of a round trip through pipes and TCP.
`filetest` checks large reads and writes and close-on-exec, `debugtest` stops processes that wait in poll.
