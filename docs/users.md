# Users and Permissions

Every process has a uid, a gid and supplementary groups (`kSetUid`, `kGroups`). The kernel puts uid and gid into each request to a server, so
a client cannot claim to be somebody else. uid 0 may do everything; any other uid loses the capabilities of root with `kSetUid` and cannot get
them back by itself. There are no set-uid programs; `su` asks a [service](#su).

## Capabilities

Beside the uid each process has capabilities (`abi::CapBits` in `include/abi/ring.h`). The kernel also puts those of the sending
thread into each request (`IpcMsg::client_caps`); a server that asks another one for a client sends its own.

| Capability | Allows | Who has it |
|------------|--------|------------|
| `kCapSuper` | ending servers (`kKill`), `/proc/svc` commands, kexec, AML eval and the raw EC of acpi-srv | init, the shells of root (console, login, rshd), devmgr and acpi-srv; spawn and fork drop it |
| `kCapHwCtl` | hardware control writes in servers: I2C writes and scans, CPU speed and power controllers (cpu-power, apple-cpufreq, apple-smc, bcm-temp) | init, the root sessions and the programs they start, devmgr; setuid to root through the [service](#su) adds it, another uid drops it |
| `kCapHwmon` | reading allow-listed CPU and sideband registers, config of host bridges | the temperature drivers, devmgr |
| `kCapServer`, `kCapSpawn`, `kCapBind`, `kCapConsole`, `kCapBlk`, `kCapNet` | serving paths, starting programs, binding names, and the console, disks and network devices | as init's tables give them |

Root administration in a server (`abi::client_root()`) is uid 0, or `kCapSuper` of a server of another uid.

The capabilities fall into two classes (`abi::kRoleCaps`, `abi::kPrivilegeCaps`; a static_assert keeps every bit in exactly one):

- Role: `kCapServer`, `kCapBind`. They only let a server do its own job.
- Privilege: `kCapConsole`, `kCapBlk`, `kCapNet` (map, IRQs and DMA of every unowned device of their class, port I/O; `kCapNet`
  also any physical range outside RAM), `kCapSpawn` (with `kCapServer` every PCI device), `kCapSuper`, `kCapHwmon`, `kCapHwCtl`.

devmgr starts a driver for a `/dev/drivers` writer only by its manifest, and the names in a request are file names, never paths.
A writer with `kCapSuper` may start any driver; root administration (`client_root()`) a driver whose privilege caps it holds
itself, and it may rescan. Other writers get `kErrPerm`.
A module without manifest runs with `kCapServer` at most (no caps without `srv`), never with those of devmgr or of the writer.

A driver is privileged when it gets a privilege cap from its manifest or a device bound to it (its BARs and DMA). devmgr
starts a privileged driver only from the boot modules, also at its own scans and for "autospawn" of a writer without
`kCapSuper`; without a boot module the start fails, and a binary of the same name in `/ext2/drv` or `/drv` is not used
(logged as "is privileged: the boot module, not ..."). A writer with `kCapSuper` (the root console, rshd) may start one from
there with "spawn" or "autospawn", logged as "override: <driver> from <path> for #<client>"; this keeps reloading a driver
from rshd on the hardware. Drivers without privilege come from `/ext2/drv` or `/drv` first, as before.

Known limit: an explicit start by a writer with `kCapSuper` trusts the file in `/ext2/drv` or `/drv`. The drivers that are
privileged (bound to a PCI device) and exist only there are e1000-drv, virtio-net-drv, virtio-blk-drv, ahci-drv, nvme-drv,
virtio-input-drv, bochs-vbe-drv and virtio-gpu-drv; none of them starts unattended (no "auto" in the manifest, and neither
init nor acpi-srv asks for them), so devmgr starts them only for such a writer. The USB network drivers get no PCI device and
no privilege cap and load from there as other drivers.
Before an ext2-only privileged driver may get "auto" and start unattended, it needs a hashed trust list: devmgr hashes the
binary it read into memory and spawns from that buffer, the list of names and SHA-256 sums is part of the boot modules and made
by the same make target as the ext2 image, a mismatch is logged and refused, and the SHA-256 is in-tree code tested with the
standard vectors.

## Files

All file servers use the same check. A server only tells what it knows about a file; it contains no rules of its own.

| Header | Content |
|--------|---------|
| `user/common/access.h` | `Owner` (uid, gid, mode) and `Client`, the process behind a request: may it read, write, search, remove, chmod or chown? |
| `user/common/path_walk.h` | path lookup with symbolic links, and the checks for open, create, remove and rename |

The rules are those of POSIX:

- The owner bits count for the owner, the group bits for the group and its supplementary members, the others for everybody else.
- Each directory of a path needs the search permission (x), also behind symbolic links.
- Creating, removing and renaming need write and search permission of the directory. In a directory with the sticky bit, as `/tmp`, only the
  owner of the file or of the directory removes and renames.
- A directory with the set-group-id bit passes its group on to new files.
- In a directory with the sticky bit that all may write to, a symbolic link of another user is not followed, unless it belongs to the owner of the
  directory. Nobody can lead root from `/tmp` to a file that it did not mean ([mounting.md](mounting.md#symbolic-links)).
- Only the owner changes permissions and times. Only root gives a file away.

The mode is checked when a file is opened. The check costs no extra message, except for the group bits of a file: then the server asks the
kernel for the supplementary groups, and only if the result depends on them.

| Server | Owner and mode |
|--------|----------------|
| `ext2-srv`, `btrfs-srv`, `tmpfs-srv` | stored, can be changed |
| `squashfs-srv`, `udf-srv`, `hfs-srv`, `iso9660-srv` with Rock Ridge | stored, read only |
| `nfs-srv` | the NFS server checks uid and gid of each request (AUTH_SYS, without supplementary groups) |
| `fat-srv`, `iso9660-srv` without Rock Ridge, `cdda-srv`, `p9-srv`, `smb-srv` | none, or those of one account on the server: everybody reads, only root writes |

The kernel leaves the bits of the umask of the process (`kUmask`, 022 at first) out of the mode of new files.

## Devices

Paths in `/dev` are for root alone unless the server says otherwise ([device-model.md](device-model.md)). The groups are those of T2: `video` 16,
`audio` 17, `input` 31.

`chown` and `chmod` change a device until its server ends.

A pseudo-terminal belongs to the user who opened `/dev/pts/ptmx`; `login` passes it on to the user who logs in.

## Accounts

`/etc/passwd`, `/etc/group` and `/etc/shadow` have the format of Linux; if the root file system has none, those of the disk at `/ext2` count. Ids
have 16 bits. Passwords are SHA-512 hashes (`$6$`), as from `openssl passwd -6`. An account without such a hash cannot log in with a password.

| Command | Use |
|---------|-----|
| `login` | asks for name and password and starts the shell of the user; for uid 0 only |
| `su [-] [user] [-c command]` | the same from a running shell; root needs no password. Without `-` it stays in the current directory |
| `passwd [user]` | sets a password; for uid 0 only |
| `chown`, `chgrp`, `chmod`, `id`, `whoami` | as usual |

The serial console, the screen console and the terminal of a graphical boot start `login` if an account of the volume at `/` (`root=`) has such a
password, and again after each session. Without one nobody could log in, so they start a shell of root, as they do with `login.disable` on the kernel command
line. Who can change the command line or the disk is root anyway. This needs the POSIX shell of rivr (`INTERACTIVE=1`).

`rshd` still has its own shared password; with `rshd.login` it starts `login` for each connection ([remote-login.md](remote-login.md)).

### su

`init` starts `login -s` together with the accounts. It serves `/dev/auth`, which everybody may write to: the name of an account, a zero byte and the
password in one request. If they are right, the kernel changes the user of the process that waits for the answer (`kSetUid` with the request in `aux[0]`), so
`su` keeps its terminal, files and place in the shell's job. The service knows the uid that asks from the kernel. The answer to a wrong password comes after
3 seconds; until then the same uid gets `kErrBusy` for other tries. Each try is in the kernel log. A process under a debugger cannot change its user.

## Tests

    make test-access                    # the check itself, on the host
    python3 scripts/test-users.py       # several users on an ext4 disk in QEMU
    python3 scripts/test-dev.py         # types, permissions and errors in /dev and /proc
