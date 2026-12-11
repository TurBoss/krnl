# krnl: API design & security findings

Copyright (C) 2026 René Rebe <rene@exactco.de>

Static review of `kern/`, `include/abi/`, `include/hal/`, all six HALs, and
spot checks of `fs/ext2-srv`, `user/init`, `user/rshd` (2026-12-11, nothing
executed). Line numbers refer to commit `8dc23ae`.

Severity: **C** = critical (reachable from an unprivileged task), **H** = high,
**M** = medium, **D** = API design.

---

## Critical

### C1. SHM read offset overflow: arbitrary physical memory write
- `kern/main.cc` all `kSqeFlagShm` read paths, e.g. 1752, 1803, 1852, 1869,
  1892, 1997, 2024, 2052, 2090, 2120, 2164, 2216, 2265, 2320, 2359, 2422,
  2509, 2545.
- Check `sqe.offset + sqe.len > page_size` wraps in 64-bit for
  `offset >= 2^64 - 2^32`; then `phys_write(g_shm_pages[id-1] + offset, ...)`
  is a raw identity store (`hal/riscv64/qemu-virt/hal.cc:333`,
  `hal/x86/pc-bios/hal.cc:417`).
- Content is attacker-controlled: write payload to `/proc/env`, read
  `/proc/env` with SHM flag. `kShmCreate` requires no capability.
- Same paths never check `g_shm_pages[idx] != 0` (freed SHM) → writes near PA 0.
- Read paths bound by `page_size`, write path (1625) by `shm_cap`: inconsistent.

### C2. SHM has no access control
- `handle_shm_map` (`kern/main.cc:3333`) maps any global `shm_id` for any task:
  all IPC buffers, fs block cache, DMA buffers are readable/writable.
- Servers map any `shm_id` named by a client (`fs/ext2-srv/main.cc:30`,
  `user/common/ring_client.h:117`) → confused deputy: client A makes a server
  read B's buffer into a file or write file data into B's buffer.

### C3. SHM use-after-free
- `handle_shm_unmap` / `release_task_shm` (`kern/main.cc:3358-3397`) free the
  pages but never remove the mappings from any aspace; the freed frame can be
  reused as page table or another task's memory while still mapped RW.
- SHM created with `refs = 0` and never mapped is leaked forever.
- Core 1 `kShmMap` (`kern/main.cc:5327`) maps without any refcount.

### C4. CoW / shared page protection bypass
- `handle_protect` (`kern/main.cc:4232-4235`) overwrites `owned_flags` and drops
  `kPageFlagCow`; RO pages shared at fork without CoW (`kern/main.cc:4489`) can
  be made writable → child writes parent's frames. Fork child lacks
  `kCapSuper`, parent (`sh`/`init`) has it → privilege escalation.
- i386: `CR0.WP` never set (`hal/x86/pc-bios/hal.cc:336-338`); mips64:
  `copy_to_user` checks only the V bit, not D (`hal/mips64/sgi-ip32/hal.cc:279-308`)
  → kernel writes through RO/CoW pages, `read()` in a child modifies the parent.
- x86_64: `CR0.WP` also never set explicitly (depends on firmware state).

### C5. Kernel-mode faults inside user copies are mishandled (all HALs)
- `copy_*_user` range-checks the user window but dereferences without a PTE
  walk, so a lazy / CoW / unmapped in-window page faults in kernel mode:
  - ppc32: trap always uses the SPRG2 stack top → nested DSI overwrites the live
    syscall frame; supervisor frame copied into task ctx
    (`hal/ppc32/mac99/trap.S`, `hal.cc:399`).
  - riscv64: `*g_current_task = *frame` also for S-mode traps
    (`hal/riscv64/qemu-virt/hal.cc:525`) → user ctx replaced by kernel frame
    (SPP=1), later `sret` into S-mode; `sscratch` re-armed with nested sp
    (`trap.S:90`) leaks stack.
  - aarch64: EL1 fault handled as user fault, eret to EL0 abandons the syscall
    without resetting SP_EL1 → stack depth lost each time, overflow into .bss
    (`hal/aarch64/qemu-virt/hal.cc:512-518`).
  - x86_64: `halt()` on any kernel-mode fault, even when resolved
    (`hal/x86_64/efi/hal.cc:1209-1220`) → any task stops the machine.
  - i386: kernel #PF frame (cs=0x08) stored into ctx, iret to ring 0; 8 bytes
    beyond the 68-byte frame accessed.
- x86 / x86_64: no `cld` on trap entry (`hal/x86/pc-bios/trap.S`,
  `hal/x86_64/efi/trap.S`) → `std; int $0x80` reverses kernel `rep movs`
  (i386 `hal_trap_handler` uses `rep movsl`).

### C6. Unauthenticated IPC replies
- `handle_ipc_reply` (`kern/main.cc:2939`) wakes whoever waits on
  `sqe.handle`; `req_id` is a global sequential counter → any `kCapServer` task
  forges replies (fids, stat results, status) for any other server's clients.
- `req_id 0` wakes every task blocked with `blocked_req_id == 0` (sleep, pipe,
  wait, irq waiters).
- Core 1 `kIpcReply` (`kern/main.cc:5338`) has no capability check at all.

---

## High

### H1. Stale / default uid
- `spawn_elf_task` (`kern/main.cc:5614-5757`) never sets `uid`/`gid`: child gets
  the previous occupant's values of the task slot (0 in fresh BSS); setuid drop
  is not inherited for boot-module spawns.
- All tasks default to uid 0; uid 0 may `kSetUid`, `kSetPrio`, `kSetAffinity`
  on any task (`kern/main.cc:4778`, `4799`, `4826`).

### H2. Stale credentials in IPC messages
- `handle_rename` (`kern/main.cc:1458-1470`) and `handle_close`
  (`kern/main.cc:2699-2707`) reuse the queue slot without setting
  `client_uid`/`client_gid`/`reserved` → server sees the previous request's uid.

### H3. Namespace bypass
- `handle_prefix_meta_op` (unlink/stat/mkdir, `kern/main.cc:1338`) and
  `handle_rename` (`kern/main.cc:1413`) ignore binds, whiteouts and
  `private_ns`; unlink/stat/mkdir also ignore cwd.
- Absolute paths are not normalized (`kern/main.cc:1126`): `/fs/./x` escapes a
  whiteout on `/fs/x`; `..` components are passed to servers.

### H4. Open mode bypass via resubmission
- Blocked `kOpen` completes on resubmit with the *new* SQE's `op_flags`
  (`kern/main.cc:1112`); ext2-srv checks write permission only at open
  (`fs/ext2-srv/main.cc:1073`) → open read-only, resubmit with `kOpenWrite`,
  get a writable fd on a read-only file.
- `pending_ipc_done` is consumed by whatever opcode comes next
  (`handle_chdir` 3928, `handle_prefix_meta_op` 1339, `handle_rename` 1414).

### H5. Threads outlive their address space
- `reap_task` (`kern/main.cc:3449`), kill/exit of the main task and
  `handle_exec` (`kern/main.cc:4610`) destroy the aspace and free its pages while
  threads sharing it stay runnable → execution on freed frames.

### H6. Core 1 multi-kernel path
- `on_user_fault` uses Core 0 `current_task()` and calls `schedule_next()` even
  when the fault comes from Core 1 (`kern/main.cc:5457-5545`) → wrong task
  killed, Core 0 state mutated concurrently from Core 1.
- Core 1 dispatch (`kern/main.cc:5253`) has no capability checks; `kServe`
  overwrites `g_c1.services[0]` and registers an arbitrary path on Core 0 via
  unsynchronized `g_xcore_mount_path`.
- Single handoff slots `g_xcore_spawn_task` / `g_c1_remote_rec`
  (`kern/main.cc:3691`, `5120`): a second `kSpawnCore1` overwrites the record
  (leaks first task's pages); first task's exit (`kern/main.cc:687-708`) then
  destroys the second task's aspace while it runs. Slot choice 2/3 can
  overwrite a live task.
- riscv: `sfence` on destroy is local to the hart while Core 0 destroys Core 1
  aspaces (mitigated by per-switch ASID flush on non-boot harts).

### H7. Device delegation equals kernel privilege
- No IOMMU. Any `kCapServer` task writes `bind BB:SS.F drv <pid>` to
  `/dev/pci` (`kern/main.cc:1493-1572`) → takes ownership of any device and
  enables bus mastering → DMA to all physical memory.
- MSI setup (`kern/main.cc:3114-3153`) writes x86 address `0xFEE00000` on every
  arch with a user-chosen vector (can target arbitrary IDT vectors).
- `kIrqClaim` accepts any IRQ number for console/blk/net caps
  (`kern/main.cc:4650`); `g_irq_owner` is a slot bitmask never cleared on reap →
  next task in the slot inherits IRQ ownership.
- `task_grant_io` on i386/x86_64 sets IOPL 3 without a TSS I/O bitmap
  (`hal/x86/pc-bios/hal.cc:572`, `hal/x86_64/efi/hal.cc:853`): all ports,
  `cli`/`sti`, PCI config 0xCF8/0xCFC, reset via 0xCF9. Also granted to threads
  (`kern/main.cc:4321`), for any PCI device with an I/O BAR and `kDevMap`
  `op_flags == 5`.

### H8. Service squatting / global binds
- `kServe` (`kern/main.cc:880`) has no uniqueness or authority check over the
  path; any `kCapServer` task can take `/dev/cons` before the real server or
  after it exits.
- `kBind` by a server writes the global `g_binds` (`kern/main.cc:912`),
  affecting every non-private task.

### H9. ELF loader trusts user-supplied images (`kSpawnElfBuf`, `kExec`)
- `load_segment` (`kern/elf.cc`): `p_offset + p_filesz` overflow → copies kernel
  memory before `g_elf_stage` into a user page (disclosure); same for
  `PT_DYNAMIC` `p_offset + p_filesz`, `vaddr_to_file_off`, 64-bit
  `e_phoff + i * phentsize`.
- Relocation write at page offset `0xFFC` (8-byte word) spills into the adjacent
  physical page (`find_loaded_pa` + `phys_write`).
- `ElfLoadResult` tracks 16 pages only (`kern/elf.h`): extra pages leak on exit,
  relocations into them fail; a huge `p_memsz` exhausts RAM permanently.
- Pages allocated before a failure in `load_elf` are not freed.

### H10. HAL: stale TLB entries on mips64
- `aspace_destroy` scans 48 TLB entries while `tlb_init` uses 64 (R10000)
  (`hal/mips64/sgi-ip32/hal.cc:175`); ASID reused without flush → new process can
  reach the previous owner's freed frames.

---

## Medium

- **M1** Spawn fd inheritance does not bump socket refcounts
  (`kern/main.cc:3751-3762`). Shared `kService` fds (fork/dup2/spawn): every
  close sends `kClose` for the same server fid (`kern/main.cc:2695`) → server
  frees and reuses the fid while another holder still uses it.
- **M2** Fork error path calls `reap_task(child)` on a slot still holding the
  previous occupant's fd table (`kern/main.cc:4452`, `4457`, `4463`, ...) → closes
  foreign pipe ends.
- **M3** No process relationship: `kWait`/`kWaitAny` reap any task
  (`kern/main.cc:4034`); `kSignal` with `kCapConsole`/`kCapSpawn` hits any
  non-server task regardless of uid (`kern/main.cc:3882`).
- **M4** Servers space SHM slots by 4 KiB per `shm_id`
  (`fs/ext2-srv/main.cc:33`, `user/common/ring_client.h:119`) while `kShmMap`
  maps up to 4 pages → mappings of `shm_id+1..+3` overlaid. Servers use
  `msg.shm_offset` unchecked (`fs/ext2-srv/main.cc:1129` ff.).
- **M5** SHM write path truncates the 64-bit offset to `uint32_t shm_offset`
  after the (wrapping) check (`kern/main.cc:1633`, `2637`).
- **M6** `/dev/urandom` is xoshiro256** seeded from timer/RTC, not a CSPRNG
  (`kern/main.cc:2229`).
- **M7** Information exposure to every task: `/proc/<pid>/status` incl. caps,
  `/proc/<pid>/fds`, `/proc/top`, `/dev/klog`, `/dev/pci`, `/boot/*`.
- **M8** Fallback ring path writes back user-owned `sq_tail`/`cq_head`
  (`kern/main.cc:5096`) → lost updates; neither ring path checks CQ overflow.
- **M9** Service `kRead` returns `sqe.len` regardless of server result
  (`kern/main.cc:2658`); `kWrite` returns before the server processed it →
  errors and short reads are lost.
- **M10** MMIO/framebuffer mappings use fixed page counts (8/4/2/1, 80 FB pages,
  `fb_vsize`) independent of BAR size (`kern/main.cc:3024-3069`, `3174`) → may
  map neighbouring devices' registers.
- **M11** `kDmaAlloc` pages not tracked in `owned_pages` → leaked on exit; mapped
  at an unchecked caller VA (`kern/main.cc:3289-3296`).
- **M12** FPU/SIMD state not saved: x86_64 XMM and i386 x87 leak across tasks;
  aarch64 depends on reset CPACR_EL1.
- **M13** ppc32 installs only vectors 0x300/0x400/0x700/0x900/0xC00
  (`hal/ppc32/mac99/hal.cc:437-441`); FP-unavailable, alignment and external
  interrupt vectors run firmware leftovers.
- **M14** Shared framebuffer page table `g_fb_pt` on i386/x86_64
  (`hal/x86/pc-bios/hal.cc:243/381`, `hal/x86_64/efi/hal.cc:393/516`): mappings
  outlive processes, unmap in one aspace affects all.
- **M15** Kernel register values leak on first user entry
  (`hal_enter_user_mode_asm` sets only pc/sp/arg on all arches; mips `k0` holds
  `&TrapFrame` after every eret).
- **M16** No SMEP/SMAP/PAN/PXN; riscv kernel RAM mapped RWX
  (`hal/riscv64/qemu-virt/hal.cc:250`); riscv SUM left set if a copy faults;
  `aspace_map_page` never validates the PA.
- **M17** x86 default exception stub pushes a dummy error code also for vectors
  8/10/11/12/17/21 → misaligned frames.
- **M18** `rshd` (unauthenticated TCP 2323) holds `kCapSpawn | kCapBind` but only
  echoes; `sh` receives `kCapSuper` (`user/init/main.cc:87`, `122`).

---

## API design

- **D1** "Capabilities" are a 7-bit ambient privilege mask; all object handles
  (`shm_id`, service index, `req_id`, task id, IRQ number, PCI BDF) are global
  guessable integers. Root cause of C2, C3, C6, H6–H8. Proposal: per-task handle
  table of kernel objects with rights (SHM, endpoint, IRQ, device, one-shot
  reply), explicit transfer over IPC.
- **D2** Completion-by-resubmission with a single per-task `pending_ipc_*` slot
  (root cause of H4). Proposal: kernel keeps the in-flight request and posts the
  CQE on reply, correlated by `user_data` (true async as the README describes).
- **D3** TCB size: `kern/main.cc` (5.9k lines) contains `/proc` & `/dev`
  formatting, RTC calendar, PCI enumeration/config, path normalization,
  mount/bind tables, pipes, sockets, PRNG. Most belongs into user-space servers.
- **D4** 18 duplicated SHM/user output blocks in `handle_read` (why C1 exists 18
  times). Proposal: one checked `emit_read_result(sqe, buf, len)` helper.
- **D5** Overloaded opcodes: `kDevMap` `op_flags` 1–7 with different permission
  rules; `/dev/pci` write as privileged control channel. Split into explicit,
  separately gated operations.
- **D6** Static limits that silently truncate: `ElfLoadResult` 16 pages,
  `kMaxTaskPages` 128 (`kern/main.cc:5685` drops pages → leak), PMM 128 MiB
  (`kern/pmm.h`), 32 tasks, `RemoteExitRecord` 16 pages, 104-byte inline IPC
  payload, 64-byte paths, 16-bit uid in `IpcMsg`.
- **D7** Pathname semantics split between kernel and servers (normalization only
  for relative paths, raw subpaths with `..` forwarded).

---

## Suggested fix order

1. One bounds-checked SHM/user output helper (`off <= cap && len <= cap - off`,
   SHM alive check); remove the 18 copies (C1, M5).
2. Fault-tolerant user copies in every HAL (fixup table or U/W/D page walk);
   save trap frame into task ctx only for user-mode traps; `cld`; `CR0.WP` (C4, C5).
3. Bind SHM and replies to owners (ACL or handle table), unmap SHM on unmap,
   reply tokens tied to endpoint + request (C2, C3, C6).
4. Keep `kPageFlagCow` in `kProtect`, refuse or copy shared frames on write (C4).
5. Set uid/gid on every spawn path; build IPC messages in one function that sets
   all credential fields (H1, H2).
6. Overflow-safe, page-bounded ELF loader with dynamic page tracking (H9).
7. Kill threads with their aspace; per-core fault handling and queued Core 1
   spawn handoff (H5, H6).
8. Gate `/dev/pci` bind, IRQ claim and MSI on real device ownership; TSS I/O
   bitmap instead of IOPL (H7).
