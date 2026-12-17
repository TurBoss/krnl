# Remote Login (`rshd`) on Real Hardware

`rshd` serves password-protected telnet logins to the interactive `sh`. Design notes:
DESIGN.md §31.

## 1. Enable it on the kernel command line

rshd stays off unless the boot loader passes a password:

```
rshd.password=<secret> [rshd.port=<port>]
```

- The default port is 2323. The password ends at the first space and must be shorter than 128 bytes.
- init starts rshd only when `rshd.password=` is present. Without it, a manual start
  (`echo start rshd > /proc/svc`) logs
  `rshd: remote login disabled (no rshd.password= on kernel command line)` and exits.
- All architectures but mips64 pass a command line to `/proc/cmdline`. Outside x86 it is `bootargs` in `/chosen`; on x86:

| Boot path | How to pass it |
|-----------|----------------|
| UEFI shell | `fs0:\EFI\BOOT\BOOTX64.EFI rshd.password=secret` (the load options) |
| UEFI boot entry | `efibootmgr -c -d /dev/sdX -p 1 -L krnl -l '\EFI\BOOT\BOOTX64.EFI' -u 'rshd.password=secret'` |
| GRUB, x86_64 bzImage | `linux /krnl.bzImage rshd.password=secret` (32-bit Linux boot protocol) or `linux16` |
| GRUB, x86 (32-bit) | `multiboot /krnl.elf rshd.password=secret` |
| QEMU | `-kernel build/x86_64-efi/krnl.bzImage -append "rshd.password=secret"` |

The real-mode bzImage setup path (SeaBIOS/QEMU `-kernel`, GRUB `linux16`) copies at most 127
characters. The UEFI, boot-protocol and Multiboot paths take up to 255.

## 2. Network

- net-srv takes its address from DHCP (`cat /net/ip` shows it). The board must be
  reachable from the client: same LAN, or a route through the gateway.
- Accepted connections answer the peer's MAC directly, so clients on the local segment work without
  going through the router.
- `/proc/svc` lists `rshd:#<pid>` while it runs.

## 3. Log in

```
$ telnet 192.168.1.50 2323
krnl - krnl 0.16 (planB multi-server microkernel)

Password:
krnl sh (type 'help' or 'exit')
$ ls
```

- `nc 192.168.1.50 2323` works as well. nc prints the 6 telnet negotiation bytes as noise, and the
  password is echoed locally.
- `exit` or `Ctrl-D` on an empty line ends the session. `Ctrl-C` interrupts the foreground program.
- Arrow keys, history and tab completion work as on the console.
- Three wrong passwords close the connection; each failure costs 2 s. An idle login prompt times out
  after 60 s.
- The console log shows `[rshd] login from <addr>!<port> pty=N sh=#PID`,
  `[rshd] login failed from ...` and the session end.

## 4. Security

- Telnet is clear text: password and session can be read on the wire. Use it on trusted networks only.
- Any local task can read the password from `/proc/cmdline`.
- A login shell has the same capabilities as the console sh (`kCapSuper | kCapSpawn | kCapBind`). A
  remote login is therefore equivalent to console access.
- `echo stop rshd > /proc/svc` turns remote login off until the next boot or `start rshd` and hangs up
  the open sessions.

## 5. Troubleshooting

- No banner: check `/proc/svc` for `rshd`, `cat /proc/cmdline` for the parameter, and the boot log for
  `[rshd] remote login on tcp port N`. `cannot announce tcp port` means another listener owns the port.
- Banner but no prompt after the password: the system ran out of tasks (32) or of fds in rshd
  (16, about 6 sessions). The client gets `rshd: cannot start sh` or a refused connection.
- A session that hangs on output: `cat /net/tcp/N/ctl` shows the peer's window (`wnd`) and the bytes
  waiting (`queued`).

## 6. Host test

`scripts/rshd-e2e.cc` checks a running guest end to end. Boot QEMU with
`-append "rshd.password=s3cret-pw"` and `-netdev user,id=net0,hostfwd=tcp:127.0.0.1:2323-:2323`, then:

```
g++ -O2 -std=c++20 -o rshd-e2e scripts/rshd-e2e.cc
./rshd-e2e 2323 s3cret-pw
```
