# Debugging User Processes

`kDebug` (`include/abi/ring.h`) lets a process stop another one, look at it and change it.
Drivers and services are processes too, so this also serves for drivers that hang. The kernel
only has the mechanism; everything else is in the library `user/libdbg`.

## The Tool: `dbg`

```
dbg [-c command]... [-y file] -p pid
dbg [-c command]... program [argument]...
```

It attaches to a process or starts a program, and then reads commands from the terminal or a pipe.
With `-c` it executes those and detaches. Its exit status is 0 if all commands succeeded. The shell starts `/boot/dbg` with
`kCapSuper`, so it may attach to any process but init. A copy at another path only gets the usual
rights and can debug the programs it starts.

| Command | | |
|---|---|---|
| `info` | `i` | process, capabilities and threads; `*` marks the one the other commands refer to |
| `thread id` | `t` | chooses a thread |
| `registers [name value]` | `r` | shows all or sets one |
| `examine address [bytes]` | `x` | shows memory |
| `write address byte...` | `w` | changes memory |
| `break [address]` | `b` | sets a breakpoint or lists all |
| `delete address` | `d` | deletes a breakpoint |
| `step [count]` | `s` | executes instructions of the thread |
| `continue` | `c` | runs until there is an event; Ctrl-C stops the process |
| `backtrace` | `bt` | program counter, and the addresses in the code found in the link register and on the stack |
| `symbols file` | `y` | reads the symbols of a program file |
| `kill` | `k` | ends the process |
| `quit` | `q` | detaches, also at the end of the input; the process continues |

Addresses and values are numbers (hexadecimal with `0x`), symbols or registers (`$sp`), also with an
offset: `main+0x10`.

A program started by `dbg` stops at its first instruction, with the symbols of its file:

```
krnl$ dbg -c 'b main' -c c -c bt -c 's 3' -c 'd main' -c c /ext2/bin/env
thread 2573: program started at 0x1000000000 _start+0x0
breakpoint at 0x10000000f0 main+0x0
thread 2573: breakpoint at 0x10000000f0 main+0x0
pc    0x10000000f0 main+0x0
stack 0x10000018a4 _ZL5startv+0x3d4
stack 0x10000000e7
thread 2573: step at 0x10000000f6 main+0x6
PATH=/ext2/bin:/boot:/nfs/x86_64/bin:/nfs/bin
TMPDIR=/ext2/tmp
process 2573 ended, code 0
```

A driver or service that hangs: where is it, and for what does it wait?

```
krnl$ dbg -y /ext2/drv/acpi-srv -c info -c bt -p 11
thread 11: stopped at 0x1000001fe9
process 11 (elf-exec), parent 7, capabilities 0x42, code 0x1000000000-0x1000018e12
* thread 11 B 0x1000001fe9 _ZN4acpi12_GLOBAL__N_17Service5serveEv+0x7b9
pc    0x1000001fe9 _ZN4acpi12_GLOBAL__N_17Service5serveEv+0x7b9
...
process 11 continues
```

Programs in the boot image have no symbols. `-y` takes them from a file that has: those on the disk,
or `build/<arch>/user/*.elf` of the same build. A file whose code has another size is refused. On the
host, `llvm-addr2line` finds the source lines of addresses.
The backtrace uses no unwind tables: old return addresses on the stack appear in it as well.
Do not stop the console service, or the service behind the terminal in use: `dbg` needs it too.

## Operations

`op_flags` selects the operation, `handle` is the id of the process or one of its threads.

| Operation | Effect |
|---|---|
| `kAttach`, `kDetach` | start and end debugging; attaching stops the process, detaching resumes it |
| `kStop`, `kCont` | stop all threads; resume one thread or all, or one for a single instruction (`kDebugStep`) |
| `kWait` | wait for an event, of one process or of any debugged one, with an optional time limit |
| `kInfo` | parent, capabilities, code range, name and threads with their state |
| `kRegs`, `kSetReg` | registers of a stopped thread, with names and roles as in fault reports |
| `kRead`, `kWrite` | memory of the process; returns the bytes copied, up to the first hole |

## Events

| Event | Reported |
|---|---|
| `kDebugStopped` | after `kAttach` or `kStop` |
| `kDebugFault` | before the process would be ended for a fault; `code` is the cause of the architecture, `addr` the address (sparc64: its page) |
| `kDebugBreak` | a breakpoint instruction was executed; `pc` is its address |
| `kDebugStepped` | after one instruction with `kDebugStep` |
| `kDebugFork` | for the child of a debugged process, before its first instruction; `code` is the parent |
| `kDebugExec` | another program was started, before its first instruction |
| `kDebugExit` | the process has ended; `code` is the exit code |

- An event stops all threads. `kWait` reports it once none of them is on a CPU any more, so
  registers and memory stand still from then on. Several threads can have an event at the same
  time; `kCont` fails with `kErrBusy` until all of them were fetched.
- A thread continued after a fault repeats the access. If nothing was repaired, the event
  comes again. After `kDetach` the process is ended as without a debugger.
- The exit event comes for a process that was killed as well, also while it was stopped. Its
  parent gets the exit code as always.

## Breakpoints and Single Steps

A breakpoint is an instruction that the debugger writes into the program; the kernel only reports
it. It also reports breakpoint instructions that are part of the program. Without a debugger both
end the program. `dbg::Session` of the library does the rest:

- `set_break` and `clear_break` keep the old instructions, and `memory` shows those. The kernel
  gives the process a private copy of the page, so others that run the same program are not affected.
- `resume` executes the instruction below a reported breakpoint with the breakpoint taken out and
  all other threads stopped, so that none of them can pass it.
- `next` takes the breakpoints out of a child made by `fork` and detaches it.
- `release` takes all out and detaches. After `detach` alone, or when the debugger just ends,
  breakpoints stay in the program and end it.

| Architecture | Breakpoint | Single step |
|---|---|---|
| x86, x86_64 | `int3` | trap flag |
| aarch64 | `brk #0` | `MDSCR_EL1.SS` |
| ppc, ppc64 | `trap` | `MSR.SE` |
| riscv64 | `c.ebreak` | none |
| mips64, mipsel, mips | `break` | none |
| sparc64 | `ta 1` | none |

Without a single step in the CPU `kDebugStep` fails with `kErrNotImpl`, and `step` places
temporary breakpoints where the instruction can lead to instead. Some details:

- **Atomic sequences**: a trap between a load-reserved and its store-conditional makes the store
  fail every time. `step` goes over such a sequence at once. It needs the store within 64
  instructions without a jump in between.
- **System calls** count as one instruction. If the call waits, `step` reports `kDebugStopped` at
  its time limit, and the call goes on when the process is resumed.
- **x86**: a repeated string instruction is stepped round by round.
- **mips64, mipsel, mips**: a branch and the instruction in its delay slot are one step. A breakpoint in a delay
  slot is refused with `kErrInval`.
- **Threads**: after a stop the thread behind the one that reported gets to run first, so that all
  of them get on when every one runs into breakpoints at once.

## Who May Debug

- The parent, if the process has no capability that the parent lacks, or a holder of
  `kCapSuper`. The shell has it; programs started by it do not, unless it passes it on.
- A process has one debugger. Nobody debugs itself, init, or a process that directly or
  indirectly debugs it.
- All threads of the debugger may use the attachment. A child made by `fork` has none.
- A debugger can do whatever the debugged process may do. `kCapSuper` therefore includes the
  rights of all processes.

## Rules

- **Blocked processes**: a stop does not interrupt a system call or a request to a service. Its
  result is kept and the thread returns with it once it is resumed. The result goes to the
  registers then, over values set by `kSetReg`. `kInfo` shows such threads as `B`.
- **Stopped services**: clients wait for as long as a debugger holds the service they asked, or
  one that this service asked. The usual limit of 5 s starts again afterwards. A debugger that
  needs the service itself, for example the console or the file system of its terminal, waits
  forever.
- **Memory**: pages are made present as by an access of the process. A page shared with another
  process after `fork`, program text included, is replaced by a private copy before it is
  written; the protection of the page does not matter. Shared memory objects and `MAP_SHARED`
  pages can be read only, device mappings not even that. Page protection seen by the process
  does not change.
- **Registers**: status registers accept the bits a program can change itself (flags and
  condition codes). Others keep their value. The program counter has to be in user space.
- **Threads**: new threads of a stopped process start stopped. With one thread resumed, the
  others stay stopped, locks they hold included.
- **`fork`**: the child has the same debugger, as its memory has the same changes. Detach it to
  let it go.
- **Signals**: `SIGKILL` works at any time. Handlers run after the process was resumed.
  `kSigCont` does not resume a process held by a debugger, and `kCont` none stopped by `kSigTstp`.
- **End of the debugger**: however it ends, its processes are detached and continue. The kernel
  does not know what the debugger wrote to memory, so this stays.

## Tests

`debugtest` runs in the boot test (`debug OK`), once with the rights of a plain program and once
with `kCapSuper` for services and processes that are not its children. The second run also uses
`dbg` on a process. The boot test then runs the first example above.
