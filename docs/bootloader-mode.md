# Firmware-Hosted Bootloader Mode (`krnl` as a Multi-Arch Bootloader)

## Goal

Reuse the `krnl` microkernel, `io_uring` ABI, planB namespace, PIE ELF loader (`kern/elf.cc`), and user-space tools (`sh`, `fs-srv`, menu/loader) as a **firmware-hosted bootloader** on platforms like **SGI MIPS ARCS** (IP22/IP27/IP30/IP32), **x86_64 UEFI**, and **PowerMac Open Firmware** — without taking over the firmware's page tables or losing access to firmware disk, filesystem, console, and network (BOOTP/TFTP) services.

---

## Why `krnl` Fits Naturally

1. **Same-privilege HAL abstraction:** `kern/` never touches MMU hardware, TLBs, or firmware structures directly; all platform interactions go through `hal::HalOps`. A bootloader-mode HAL can preserve firmware state cleanly without altering the microkernel core.
2. **PIE (`ET_DYN`) dynamic relocation:** `kern/elf.cc` already loads and relocates `ET_DYN` user binaries at arbitrary base addresses (`pie_bias`) across all 6 ISAs (`riscv64`, `aarch64`, `x86`, `x86_64`, `ppc32`, `mips64`), removing the requirement for a fixed virtual address space.
3. **Existing SGI ARCS groundwork:** `hal/mips64/sgi-ip32/hal.cc` already parses the ARCS System Parameter Block (`0xFFFFFFFF80001000`) and invokes `FirmwareVector` for `GetMemoryDescriptor` (preserving firmware memory regions) and `PowerDown`.
4. **planB `/fw/*` namespace:** Firmware I/O and filesystem calls map cleanly onto a virtual namespace (`/fw/*` or `/dev/fw`), letting `sh`, `ls`, `cat`, and the ELF loader inspect firmware disks, SGI DVH volume headers, CD-ROMs, and TFTP without needing native storage/NIC drivers during early boot.

---

## Running User-Space "Processes" Without Taking Over Firmware Page Tables

There are two clean execution models depending on how much hardware isolation is needed during the bootloader stage:

### Option 1: Software-TLB Coexistence (Best for SGI MIPS ARCS — True U-Mode Isolation)

MIPS has no hardware page-table root register (`CR3`/`SATP`); it uses a software-refilled TLB, and ARCS executes in unmapped `KSEG0`/`KSEG1` (`0x80000000..0xBFFFFFFF`).

- **Preserve `CP0_Wired`:** Read `CP0_Wired` at entry and restrict `hal_xtlb_refill` to unwired TLB slots (`>= CP0_Wired`), tagged with per-task `ASID`, for user `XUSEG` mappings (`0x1000000000+`). Never evict or flush wired ARCS entries.
- **Save/restore exception vectors around firmware calls:** Back up ARCS's original vectors at `0x80000000`, `0x80000080`, and `0x80000180` before installing `krnl`'s handlers. On any firmware call:
  1. Mask interrupts (`CP0_Status.IE = 0`).
  2. Restore ARCS's saved exception vectors and flush D-cache/I-cache.
  3. Call `FirmwareVector` using a low-RAM `KSEG0` bounce buffer (`< 256 MiB` for 32-bit ARCS compatibility).
  4. Re-install `krnl`'s exception vectors, flush caches, and resume U-mode tasks.
- **Result:** Full hardware U-mode isolation *and* live ARCS `Open`/`Read`/`Write`/`Seek`/`GetDirectoryEntry` access simultaneously.

### Option 2: Single-Address-Space PIE Tasks (Universal: ARCS + UEFI + Open Firmware)

When **zero** MMU, TLB, or exception-vector takeover is desired (for example, keeping UEFI `BootServices` alive before `ExitBootServices()`, or Open Firmware live on PowerMac):

1. **Allocate & relocate with PIE:** Allocate free RAM from firmware (`GetMemoryDescriptor` / UEFI `AllocatePages` / OF `claim`) and load each task via `kern::load_elf(..., pie_bias = phys_addr)`. No page-table modifications are required.
2. **Call-trampoline `io_uring`:** Instead of trapping via `syscall`/`ecall`/`int 0x80` (which requires owning the IDT/exception vector), pass a `ring_enter` function pointer to `_start` (or a HAL trampoline). `usr::ring_call()` invokes the kernel's `io_uring` dispatcher as a direct call — keeping the entire `io_uring` ABI, `/fw/*`, pipes, and `sh` unchanged.
3. **Cooperative context switching:** Switch tasks on `kYield`, IPC, or I/O by saving/restoring callee-saved registers and stack pointer (`setjmp`/`longjmp`-style `TaskContext`) on each task's private stack.
4. **Tradeoff:** Hardware memory isolation is deferred until the target OS is chainloaded, in exchange for 100% firmware compatibility across ARCS, UEFI, and Open Firmware.

---

## Platform Firmware I/O Mapping (`/fw/*`)

| Platform | Firmware Interface | Key Firmware Calls | Memory Allocation |
| --- | --- | --- | --- |
| **SGI MIPS (IP22/IP32)** | ARCS32 SPB (`0xFFFFFFFF80001000`, 4-byte sign-extended vectors) | `Open` (`0x58`), `Close` (`0x5C`), `Read` (`0x60`), `Write` (`0x68`), `Seek` (`0x6C`), `GetDirectoryEntry` (`0x54`), `GetEnvironmentVariable` | `GetMemoryDescriptor` (`0x48`), `KSEG0` bounce buffers `< 256 MiB` |
| **SGI MIPS (IP27/IP30)** | ARCS64 SPB (8-byte vectors) | Same ARCS vector table (64-bit pointers) | `GetMemoryDescriptor` |
| **`x86_64` UEFI** | `EFI_SYSTEM_TABLE` (pre-`ExitBootServices`) | `EFI_SIMPLE_FILE_SYSTEM_PROTOCOL`, `EFI_BLOCK_IO_PROTOCOL`, `EFI_GOP` | `BootServices->AllocatePages` |
| **PowerMac `ppc32`** | Open Firmware client interface (`r5`) | `finddevice`, `open`, `close`, `read`, `seek`, `getprop` | `claim` / `release` |

---

## Chainloading (`kChainload` / `kexec`)

To boot a target OS kernel (full `krnl`, Linux, NetBSD, IRIX):

1. Load and validate the target ELF/ECOFF image from `/fw/...` into free physical RAM discovered from firmware.
2. Add a `hal::HalOps::chainload(entry, sp, arg0)` hook:
   - Disable interrupts and quiesce timers.
   - Flush D-cache and invalidate I-cache over the loaded image.
   - Restore original firmware vectors (for ARCS-aware kernels) or call `ExitBootServices()` (for UEFI kernels, if requested).
   - Jump to the target entry point with the platform's expected boot arguments (`argc`/`argv`/`envp`/SPB on ARCS, `BootInfo` on `krnl`, DTB/OF entry on PowerPC).
