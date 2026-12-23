#!/usr/bin/env python3
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
"""Test WireGuard between three interactive x86_64 guests, or with --linux between krnl guests and a Linux guest."""

import argparse
import base64
import collections
import hashlib
import os
from pathlib import Path
import re
import select
import shutil
import socket
import struct
import subprocess
import tempfile
import threading
import time

from rivr_console import RivrConsole

PORT = 51820
TOOLS = ("cat", "ping", "ifconfig", "wg", "tcpdump", "nettest", "sync")


class Switch(threading.Thread):
    """An Ethernet segment on socket pairs that records and repeats frames. A port that is behind loses some."""
    limit = 2048

    def __init__(self, names):
        super().__init__(daemon=True)
        self.near, self.far = {}, {}
        for name in names:
            self.near[name], self.far[name] = socket.socketpair(socket.AF_UNIX, socket.SOCK_DGRAM)
            for sock in (self.near[name], self.far[name]):
                sock.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 1 << 20)
            self.near[name].setblocking(False)
        self.queues = {name: collections.deque() for name in names}
        self.log, self.lost, self.running = [], 0, True

    def run(self):
        names = {sock: name for name, sock in self.near.items()}
        while self.running:
            busy = [self.near[name] for name, queue in self.queues.items() if queue]
            for sock in select.select(list(names), [], [], 0.0005 if busy else 0.02)[0]:
                try:
                    frame = sock.recv(1 << 16)
                except ConnectionError:
                    continue
                self.log.append((time.monotonic(), names[sock], frame))
                self.send(names[sock], frame)
            for sock in busy:
                self.flush(sock, self.queues[names[sock]])

    @staticmethod
    def flush(sock, queue):
        while queue:
            try:
                sock.send(queue[0])
            except BlockingIOError:
                return
            except ConnectionError:
                pass
            queue.popleft()

    def send(self, origin, frame):
        for name, queue in self.queues.items():
            if name != origin and len(queue) < self.limit:
                queue.append(frame)
            elif name != origin:
                self.lost += 1

    def tunnel(self, since=0.0, name=None, kind=None):
        """The WireGuard messages: (sender, frame, message)."""
        found = []
        for at, origin, frame in list(self.log):
            if at < since or (name and name != origin):
                continue
            msg = None
            if frame[12:14] == b"\x08\x00" and frame[23] == 17:
                msg = frame[14 + (frame[14] & 15) * 4:]
            elif frame[12:14] == b"\x86\xdd" and frame[20] == 17:
                msg = frame[54:]
            if msg and PORT in struct.unpack_from("!HH", msg) and (kind is None or msg[8] == kind):
                found.append((origin, frame, msg[8:]))
        return found


    def save(self, path):
        with open(path, "wb") as f:
            f.write(struct.pack("<IHHiIII", 0xa1b2c3d4, 2, 4, 0, 0, 65535, 1))
            for at, _, frame in self.log:
                f.write(struct.pack("<IIII", int(at), int(at % 1 * 1e6), len(frame), len(frame)) + frame)


class Guest:
    def start(self, args, switch, name, number):
        self.name = name
        sock = switch.far[name]
        args = ["qemu-system-x86_64", "-machine", "pc", "-smp", "2", "-m", "256M", "-display", "none", "-serial", "stdio",
                "-monitor", "none", "-no-reboot", "-netdev", f"dgram,id=net0,local.type=fd,local.str={sock.fileno()}",
                "-device", f"virtio-net-pci,netdev=net0,mac=52:54:00:00:00:{number:02x}"] + args
        if os.access("/dev/kvm", os.W_OK):
            args += ["-accel", "kvm", "-cpu", "host"]
        self.vm = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, pass_fds=(sock.fileno(),))

    def stop(self):
        self.vm.terminate()
        self.vm.wait(timeout=10)

    def run(self, line, *expected, status=0, timeout=30):
        out, actual = self.execute(line, timeout)
        for token in expected:
            if token not in out:
                raise RuntimeError(f"{self.name}: {line}: missing {token!r} in {out!r}")
        if status is not None and actual != status:
            raise RuntimeError(f"{self.name}: {line}: expected status {status}, got {actual}: {out!r}")
        return out

    def new_keys(self):
        self.run(f"wg genkey > {self.tmp}/key")
        self.key = re.search(r"[A-Za-z0-9+/]{43}=", self.run(f"wg pubkey < {self.tmp}/key"))[0]

    def peers(self):
        """What `wg show` says, by public key."""
        out = self.run("wg show wg0")
        found = {}
        for part in re.split(r"\npeer: ", out)[1:]:
            lines = part.splitlines()
            found[lines[0].strip()] = dict(line.strip().split(": ", 1) for line in lines[1:] if ": " in line)
        return found


class Krnl(Guest):
    tmp = "/ext2/tmp"

    def __init__(self, switch, name, number, disk):
        self.start(["-drive", f"file={disk},format=raw,if=none,id=hd0,snapshot=on", "-device", "virtio-blk-pci,drive=hd0,disable-modern=on",
                    "-kernel", "build/x86_64-efi/krnl.bzImage", "-append", ""], switch, name, number)

    def ready(self):
        self.console = RivrConsole(self.vm)
        self.console.mount_disk("/dev/blk0")

    def execute(self, line, timeout):
        out, _ = self.console.command(line, timeout)
        return out.decode(errors="replace"), self.console.status()

    def address(self, interface, *addresses):
        for a in addresses:
            self.run(f"ifconfig {interface} add {a}")

    def ping(self, target, ok=True):
        file = "ping6" if ":" in target else "ping"
        self.run(f"(echo {target} > /dev/net/{file})", status=None)
        out = self.run(f"cat /dev/net/{file}", status=None)
        if (out.rstrip().endswith(" ok") or out.startswith(f"\npong6 {target} ")) != ok:
            raise RuntimeError(f"{self.name}: ping {target}: expected {'an' if ok else 'no'} answer: {out!r}")


class Linux(Guest):
    tmp = "/tmp"
    marker = b"__status="

    def __init__(self, switch, name, number, kernel, initrd):
        self.start(["-kernel", kernel, "-initrd", initrd, "-append", "console=ttyS0 quiet rdinit=/init"], switch, name, number)
        self.pending = b""

    def ready(self):
        self.receive(b"linux ready\n", 60)
        self.run("true")

    def receive(self, marker, timeout):
        deadline = time.monotonic() + timeout
        while marker not in self.pending:
            left = deadline - time.monotonic()
            if left <= 0 or not select.select([self.vm.stdout], [], [], left)[0]:
                raise TimeoutError(f"{self.name}: waiting for {marker!r}: {self.pending[-1500:]!r}")
            data = os.read(self.vm.stdout.fileno(), 8192)
            if not data:
                raise RuntimeError(f"{self.name} exited: {self.pending[-1500:]!r}")
            self.pending += data.replace(b"\r", b"")
        out, _, self.pending = self.pending.partition(marker)
        return out

    def execute(self, line, timeout):
        self.vm.stdin.write(line.encode() + b"\necho __status=$?.\n")
        self.vm.stdin.flush()
        out = self.receive(self.marker, timeout)
        return out.decode(errors="replace"), int(self.receive(b".\n", 5))

    def address(self, interface, *addresses):
        for a in addresses:
            self.run(f"ip addr add {a} dev {interface}" + (" nodad" if ":" in a else ""))

    def ping(self, target, ok=True):
        self.run(f"ping -c 1 -W 6 {target}", status=0 if ok else 1)

    def peers(self):
        found = super().peers()
        for p in found.values(): # in the words of krnl
            if m := re.search(r"([\d.]+) (\S+) received", p.get("transfer", "")):
                p["transfer"] = f"{int(float(m[1]) * {'B': 1, 'KiB': 1024, 'MiB': 1 << 20}[m[2]])} B received"
        return found


def received(guest, key):
    m = re.match(r"(\d+) B received", guest.peers()[key].get("transfer", ""))
    return int(m[1]) if m else 0


def wait_for(what, test, timeout=15):
    deadline = time.monotonic() + timeout
    while not test():
        if time.monotonic() >= deadline:
            raise TimeoutError(what)
        time.sleep(0.2)


def passed(text):
    print(f"ok: {text}", flush=True)


def transfer(server, client, address, size, port):
    if not getattr(server, "serving", None) == port:
        server.run(f"nettest serve {port} {size} &", status=None)
        server.serving = port
        time.sleep(0.5)
    host = f"[{address}]" if ":" in address else address
    out = client.run(f"nettest get {host}!{port} {size}", f"{size} bytes correct", timeout=90)
    return int(re.search(r"correct in (\d+) ms", out)[1])


def krnl_disk(directory):
    root = directory / "root"
    for d in ("bin", "tmp"):
        (root / d).mkdir(parents=True)
    for tool in TOOLS:
        shutil.copy(f"build/x86_64/user/ext2_{tool}.elf", root / "bin" / tool)
    disk = directory / "disk.img"
    subprocess.run([shutil.which("mke2fs") or "/sbin/mke2fs", "-q", "-t", "ext2", "-F", "-d", root, disk, "16M"], check=True)
    return disk


def flood(switch, victim, key, seconds):
    """Initiations with a right first MAC and otherwise random contents, from an address that does not answer."""
    mac1_key = hashlib.blake2s(b"mac1----" + base64.b64decode(key)).digest()
    until = time.monotonic() + seconds
    while time.monotonic() < until:
        for _ in range(30):
            msg = struct.pack("<I", 1) + os.urandom(112)
            msg += hashlib.blake2s(msg, key=mac1_key, digest_size=16).digest() + bytes(16)
            udp = struct.pack("!HHHH", 40000 + os.urandom(1)[0], PORT, 8 + len(msg), 0) + msg
            head = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(udp), 0, 0, 64, 17, 0, socket.inet_aton("192.0.2.200"), socket.inet_aton("192.0.2.2"))
            total = sum(struct.unpack("!10H", head))
            total = (total & 0xffff) + (total >> 16)
            head = head[:10] + struct.pack("!H", ~(total + (total >> 16)) & 0xffff) + head[12:]
            switch.queues[victim].append(bytes.fromhex("525400000002" "0200000000c8" "0800") + head + udp)
        time.sleep(0.008)


def test_krnl(switch, disk, minutes):
    hub, one, two = guests = [Krnl(switch, name, i + 1, disk) for i, name in enumerate(("hub", "one", "two"))]
    try:
        for i, g in enumerate(guests):
            g.ready()
            g.run("ifconfig eth0 static")
            g.address("eth0", f"192.0.2.{i + 1}/24", f"2001:db8::{i + 1}/64")
            g.new_keys()
            g.run("(echo wg add wg0 > /dev/net/ctl)")
            g.run(f"wg set wg0 private-key {g.tmp}/key listen-port {PORT}")
            g.address("wg0", f"10.9.0.{i + 1}/24", f"fd09::{i + 1}/64")
        hub.run("wg genpsk > /ext2/tmp/psk")
        psk = re.search(r"[A-Za-z0-9+/]{43}=", hub.run("cat /ext2/tmp/psk"))[0]
        one.run(f"(echo {psk} > /ext2/tmp/psk)")
        hub.run("(echo forward on > /dev/net/ctl)")
        hub.run(f"wg set wg0 peer {one.key} preshared-key /ext2/tmp/psk allowed-ips 10.9.0.2/32,fd09::2/128")
        hub.run(f"wg set wg0 peer {two.key} allowed-ips 10.9.0.3/32,fd09::3/128")
        # One spoke uses the tunnel over IPv4, the other over IPv6.
        one.run(f"wg set wg0 peer {hub.key} preshared-key /ext2/tmp/psk endpoint 192.0.2.1:{PORT} allowed-ips 10.9.0.0/24,fd09::/64")
        two.run(f"wg set wg0 peer {hub.key} endpoint [2001:db8::1]:{PORT} allowed-ips 10.9.0.0/24,fd09::/64")
        passed("keys, interfaces and peers set up with wg")

        for g in (one, two):
            g.ping("10.9.0.1")
            g.ping("fd09::1")
        hub.ping("10.9.0.2")
        hub.ping("fd09::3")
        passed("ping between the hub and both peers, IPv4 and IPv6, over IPv4 and IPv6")
        one.ping("10.9.0.3")
        two.ping("fd09::2")
        mine, other = (bytes.fromhex(f"5254000000{n:02x}") for n in (2, 3))
        if any(f[6:12] == mine and f[:6] == other for _, _, f in switch.log):
            raise RuntimeError("a packet went directly between the peers")
        for _, _, f in switch.log:
            if bytes((10, 9, 0, 1)) in f[:60] or bytes.fromhex("fd09" + "00" * 13 + "01") in f[:80]:
                raise RuntimeError(f"an inner address is on the wire: {f[:80].hex()}")
        passed("ping between the peers through the hub, nothing in the clear")

        shown = hub.run("wg show")
        secrets = [re.search(r"[A-Za-z0-9+/]{43}=", hub.run("cat /ext2/tmp/key"))[0], psk]
        for path in ("wg0/peers", "wg0/status", "interfaces", "route", "stats"):
            shown += hub.run(f"cat /dev/net/{path}")
        if any(s in shown for s in secrets) or "preshared key: (hidden)" not in shown:
            raise RuntimeError(f"a secret key is readable: {shown}")
        hub.run("cat /dev/net/route", "10.9.0.2/32", "peer")
        hub.run("nettest denied /dev/net/ctl /dev/net/wg0/ctl")
        passed("no secret key in the status files, no configuration by users, allowed ips are routes")

        size = 4 << 20
        times = [transfer(hub, one, "10.9.0.1", size, 7001), transfer(hub, two, "fd09::1", size, 7001),
                 transfer(one, two, "10.9.0.2", size, 7001), transfer(one, two, "fd09::2", size, 7001)]
        passed(f"TCP transfers of {size} bytes, two of them through the hub: {times} ms")
        largest = max(len(f) for _, f, m in switch.tunnel(kind=4))
        if largest > 1514:
            raise RuntimeError(f"a frame of {largest} bytes")

        # Outer packets in fragments
        for g in (hub, one):
            g.run("ifconfig wg0 mtu 4000")
        transfer(hub, one, "10.9.0.1", size, 7001)
        if not any(f[12:14] == b"\x08\x00" and f[20] & 0x20 for _, _, f in switch.log):
            raise RuntimeError("no fragments")
        for g in (hub, one):
            g.run("ifconfig wg0 mtu 1420")
        passed("a larger MTU, with fragments outside")

        # Replay: the hub must not count or answer a data packet that it has had.
        since = time.monotonic()
        one.ping("10.9.0.1")
        time.sleep(0.5)
        data = [f for _, f, m in switch.tunnel(since, "one", 4)]
        before, answers = received(hub, one.key), len(switch.tunnel(name="hub", kind=4))
        for f in data * 3:
            switch.send("one", f)
        altered = bytearray(data[0])
        altered[-1] ^= 1
        altered[14 + 20 + 6:14 + 20 + 8] = bytes(2) # no UDP checksum, so that the tag has to find it
        switch.send("one", bytes(altered))
        time.sleep(1)
        if received(hub, one.key) != before or len(switch.tunnel(name="hub", kind=4)) != answers:
            raise RuntimeError("a repeated or altered packet was taken")
        # The same for an initiation
        first = switch.tunnel(name="one", kind=1)[0][1]
        answers = len(switch.tunnel(name="hub", kind=2))
        switch.send("one", first)
        time.sleep(1)
        if len(switch.tunnel(name="hub", kind=2)) != answers:
            raise RuntimeError("a repeated initiation was answered")
        one.ping("10.9.0.1")
        passed(f"{3 * len(data)} repeated data packets, an altered one and a repeated initiation had no effect")

        # A packet of peer one with an address of peer two
        one.address("wg0", "10.9.0.99/24")
        one.run("ifconfig wg0 del 10.9.0.2/24")
        one.ping("10.9.0.1", ok=False)
        if "refused" not in hub.peers()[one.key]:
            raise RuntimeError("no refused packet is counted")
        one.address("wg0", "10.9.0.2/24")
        one.run("ifconfig wg0 del 10.9.0.99/24")
        one.ping("10.9.0.1")
        passed("a source address that is not allowed is refused")

        # Roaming
        if hub.peers()[one.key]["endpoint"] != f"192.0.2.2:{PORT}":
            raise RuntimeError(f"wrong endpoint: {hub.peers()}")
        one.address("eth0", "192.0.2.77/24")
        one.run("ifconfig eth0 del 192.0.2.2/24")
        one.ping("10.9.0.1")
        if hub.peers()[one.key]["endpoint"] != f"192.0.2.77:{PORT}":
            raise RuntimeError(f"the endpoint did not follow: {hub.peers()}")
        hub.ping("10.9.0.2")
        two.ping("10.9.0.2")
        passed("the endpoint of a peer that got a new address follows")

        # Wrong keys
        two.run("wg genkey > /ext2/tmp/other")
        two.run("wg set wg0 private-key /ext2/tmp/other")
        two.ping("10.9.0.1", ok=False)
        two.run("wg set wg0 private-key /ext2/tmp/key")
        two.ping("10.9.0.1")
        one.run("wg genpsk > /ext2/tmp/badpsk")
        one.run(f"wg set wg0 peer {hub.key} remove")
        one.run(f"wg set wg0 peer {hub.key} preshared-key /ext2/tmp/badpsk endpoint 192.0.2.1:{PORT} allowed-ips 10.9.0.0/24,fd09::/64")
        one.ping("10.9.0.1", ok=False)
        one.run(f"wg set wg0 peer {hub.key} preshared-key /ext2/tmp/psk")
        wait_for("a session with the right key", lambda: "latest handshake" in one.peers()[hub.key], 20)
        one.ping("10.9.0.1")
        passed("no traffic with a wrong private or preshared key, and again with the right one")

        # The endpoint itself is an allowed address, as with a default route: the outer packets must not go into the tunnel.
        one.run(f"wg set wg0 peer {hub.key} allowed-ips +192.0.2.1/32,0.0.0.0/0,::/0")
        one.ping("10.9.0.1")
        one.ping("10.9.0.3")
        one.run(f"wg set wg0 peer {hub.key} allowed-ips 10.9.0.0/24,fd09::/64")
        if "192.0.2.1/32" in one.run("cat /dev/net/route"):
            raise RuntimeError("the route of a removed allowed address is still there")
        one.ping("10.9.0.1")
        passed("everything through the tunnel, the endpoint included")

        # Rekey while a peer sends once in a while
        if minutes:
            since, before = time.monotonic(), len(switch.tunnel(name="one", kind=1))
            while time.monotonic() - since < 60 * minutes:
                one.ping("10.9.0.1")
                hub.ping("fd09::2")
                time.sleep(4)
            count = len(switch.tunnel(name="one", kind=1)) - before
            indices = {m[4:8] for _, _, m in switch.tunnel(since, "one", 4)}
            if count < 1 or len(indices) < 2:
                raise RuntimeError(f"no new session: {count} initiations, {len(indices)} indices")
            passed(f"{count} new handshakes in {minutes} minutes of traffic without a lost ping")

        # Capture, and removal at runtime
        one.console.send(b"tcpdump -i wg0 -nn -c 2 icmp\r")
        one.console.receive(15, b"snapshot length")
        hub.ping("10.9.0.2")
        out = one.console.receive(15)
        if b"ICMP echo request" not in out or b"ICMP echo reply" not in out:
            raise RuntimeError(f"tcpdump on wg0: {out!r}")
        one.run("(echo wg del wg0 > /dev/net/ctl)")
        if "wg0" in one.run("cat /dev/net/interfaces") + one.run("cat /dev/net/route"):
            raise RuntimeError("wg0 is still there")
        one.ping("192.0.2.1")
        passed("tcpdump on the tunnel, removal of the interface")
    finally:
        for g in guests:
            g.stop()


def linux_initrd(directory, modules):
    root = directory / "initrd"
    for d in ("bin", "sbin", "proc", "sys", "dev", "tmp", "run", "etc", "root"):
        (root / d).mkdir(parents=True)
    path = os.environ["PATH"] + ":/sbin:/usr/sbin"
    for tool in ("bash", "cat", "mount", "ip", "wg", "ping", "socat", "sha256sum", "sleep", "sysctl", "insmod", "timeout", "stty"):
        binary = shutil.which(tool, path=path)
        shutil.copyfile(binary, root / "bin" / tool) # not setuid
        (root / "bin" / tool).chmod(0o755)
        for lib in re.findall(r"(/\S+) \(0x", subprocess.run(["ldd", binary], capture_output=True, text=True).stdout):
            to = root / lib[1:]
            to.parent.mkdir(parents=True, exist_ok=True)
            if not to.exists():
                shutil.copy(lib, to)
    # Modules in the order of their needs
    needs = {}
    for line in (modules / "modules.dep").read_text().splitlines():
        name, _, rest = line.partition(":")
        needs[name] = rest.split()
    order = []
    for name in ("virtio_pci", "virtio_net", "ipv6", "wireguard"):
        file = next((n for n in needs if Path(n).name.split(".")[0] == name), None)
        for m in [*reversed(needs[file]), file] if file else []:
            if m not in order:
                order.append(m)
    for m in order:
        shutil.copy(modules / m, root / "root" / Path(m).name)
    load = "\n".join(f"insmod /root/{Path(m).name}" for m in order)
    (root / "init").write_text(f"""#!/bin/bash
export PATH=/bin:/sbin WG_COLOR_MODE=never
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev
{load}
exec < /dev/ttyS0 > /dev/ttyS0 2>&1
stty -echo
echo linux ready
while IFS= read -r line; do eval "$line"; done
""")
    (root / "init").chmod(0o755)
    image = directory / "initrd.cpio"
    with open(image, "wb") as out:
        names = subprocess.run(["find", "."], cwd=root, capture_output=True, check=True).stdout
        subprocess.run([shutil.which("cpio") or "/bin/cpio", "-o", "-H", "newc", "-R", "0:0", "--quiet"], cwd=root, input=names, stdout=out, check=True)
    shutil.rmtree(root)
    return image


def test_linux(switch, disk, directory, kernel, modules, minutes):
    initrd = linux_initrd(directory, modules)
    lin, one, two = guests = [Linux(switch, "linux", 1, kernel, initrd), Krnl(switch, "one", 2, disk), Krnl(switch, "two", 3, disk)]
    try:
        lin.ready()
        print("  " + lin.run("cat /proc/version").strip())
        lin.run("ip link set lo up; ip link set eth0 up; sysctl -qw net.ipv4.ip_forward=1 net.ipv6.conf.all.forwarding=1")
        lin.address("eth0", "192.0.2.1/24", "2001:db8::1/64")
        lin.new_keys()
        lin.run("wg genpsk > /tmp/psk")
        psk = re.search(r"[A-Za-z0-9+/]{43}=", lin.run("cat /tmp/psk"))[0]
        lin.run("ip link add wg0 type wireguard")
        lin.run(f"wg set wg0 private-key /tmp/key listen-port {PORT}")
        lin.address("wg0", "10.9.0.1/24", "fd09::1/64")
        lin.run("ip link set wg0 up")
        for i, g in ((2, one), (3, two)):
            g.ready()
            g.run("ifconfig eth0 static")
            g.address("eth0", f"192.0.2.{i}/24", f"2001:db8::{i}/64")
            g.new_keys()
            # The configuration file of wg-quick
            endpoint = "192.0.2.1" if g is one else "[2001:db8::1]"
            secret = re.search(r"[A-Za-z0-9+/]{43}=", g.run("cat /ext2/tmp/key"))[0]
            lines = ["[Interface]", f"PrivateKey = {secret}", f"Address = 10.9.0.{i}/24, fd09::{i}/64", f"ListenPort = {PORT}", "",
                     "[Peer]", *([f"PresharedKey = {psk}"] if g is one else []), f"Endpoint = {endpoint}:{PORT} # the hub", f"PublicKey={lin.key}", "AllowedIPs = 10.9.0.0/24, fd09::/64"]
            for k, line in enumerate(lines):
                g.run(f"(echo '{line}' {'>>' if k else '>'} /ext2/tmp/wg0.conf)")
            lin.run(f"wg set wg0 peer {g.key} {'preshared-key /tmp/psk ' if g is one else ''}allowed-ips 10.9.0.{i}/32,fd09::{i}/128")
            g.run("wg setconf wg0 /ext2/tmp/wg0.conf")
        passed("the same configuration for Linux and krnl")
        for g in (one, two):
            g.ping("10.9.0.1")
            g.ping("fd09::1")
        if not switch.tunnel(name="one", kind=1) or not switch.tunnel(name="linux", kind=2):
            raise RuntimeError("krnl did not begin the handshake")
        passed("krnl begins the handshake, Linux answers; ping over IPv4 (with a preshared key) and IPv6")
        one.ping("10.9.0.3")
        two.ping("fd09::2")
        passed("krnl to krnl through a Linux hub")

        # Linux begins
        lin.run(f"wg set wg0 peer {one.key} remove")
        since = time.monotonic()
        lin.run(f"wg set wg0 peer {one.key} preshared-key /tmp/psk endpoint 192.0.2.2:{PORT} allowed-ips 10.9.0.2/32,fd09::2/128")
        lin.ping("10.9.0.2")
        lin.ping("fd09::2")
        if not switch.tunnel(since, "linux", 1) or not switch.tunnel(since, "one", 2):
            raise RuntimeError("Linux did not begin the handshake")
        passed("Linux begins the handshake, krnl answers")

        lin.run(f"wg set wg0 peer {one.key} remove")
        attack = threading.Thread(target=flood, args=(switch, "one", one.key, 14))
        attack.start()
        time.sleep(2)
        since = time.monotonic()
        lin.run(f"wg set wg0 peer {one.key} preshared-key /tmp/psk endpoint 192.0.2.2:{PORT} allowed-ips 10.9.0.2/32,fd09::2/128")
        lin.run("ping -c 1 -W 11 10.9.0.2")
        proven = [m for _, _, m in switch.tunnel(since, "linux", 1) if any(m[132:148])]
        attack.join()
        if not switch.tunnel(since, "one", 3) or not proven:
            raise RuntimeError("no cookie was asked for under load")
        passed("under a flood of initiations krnl asks for a cookie, which Linux returns")

        lin.run("ping -c 3 -s 1392 -M do -W 5 10.9.0.2")
        lin.run("ping -c 3 -s 4000 -W 5 fd09::2")
        passed("packets as large as the MTU, and fragments")

        size, port = 8 << 20, 7001
        body = hashlib.sha256(bytes((((i * 2654435761 & 0xffffffffffffffff) >> 13) ^ (i >> 16)) & 255 for i in range(size))).hexdigest()
        one.run(f"nettest serve {port} {size} &", status=None)
        time.sleep(0.5)
        for to in ("TCP4:10.9.0.2", "TCP6:[fd09::2]"):
            lin.run(f"timeout 60 socat -u {to}:{port} - | sha256sum", body, timeout=70)
        passed(f"TCP transfers of {size} bytes from krnl to Linux, IPv4 and IPv6, with the right hash")
        lin.run("timeout 60 socat -u TCP6:[fd09::2]:7001 - > /tmp/body", timeout=70)
        for family, host in (("TCP4", "10.9.0.1"), ("TCP6", "[fd09::1]")):
            listen = f"{family}-LISTEN:7002,reuseaddr"
            lin.run(f"socat -u OPEN:/tmp/body {listen} > /dev/null 2>&1 & sleep 1")
            one.run(f"nettest get {host}!7002 {size}", f"{size} bytes correct", timeout=90)
        passed("the same from Linux to krnl")

        # Linux takes the new endpoint from krnl, and krnl from Linux.
        one.address("eth0", "192.0.2.77/24")
        one.run("ifconfig eth0 del 192.0.2.2/24")
        one.ping("10.9.0.1")
        if lin.peers()[one.key]["endpoint"] != f"192.0.2.77:{PORT}":
            raise RuntimeError(f"the endpoint did not follow: {lin.peers()}")
        lin.address("eth0", "192.0.2.78/24")
        lin.run("ip addr del 192.0.2.1/24 dev eth0; ip addr add 192.0.2.78/24 dev eth0", status=None)
        wait_for("the new endpoint of Linux", lambda: lin.run("ping -c 1 -W 2 10.9.0.2", status=None) and
                 one.peers()[lin.key]["endpoint"] == f"192.0.2.78:{PORT}")
        one.ping("10.9.0.1")
        passed("endpoints follow in both directions")

        two.run("wg genkey > /ext2/tmp/other")
        two.run("wg set wg0 private-key /ext2/tmp/other")
        two.ping("10.9.0.1", ok=False)
        two.run("wg set wg0 private-key /ext2/tmp/key")
        two.ping("10.9.0.1")
        passed("a wrong private key gets no answer from Linux")

        if minutes:
            since = time.monotonic()
            while time.monotonic() - since < 60 * minutes:
                one.ping("10.9.0.1")
                lin.ping("fd09::3")
                time.sleep(4)
            for a, b in (("one", "linux"), ("linux", "two")):
                sessions = {m[4:8] for _, _, m in switch.tunnel(since, a, 4)}
                if len(sessions) < 2:
                    raise RuntimeError(f"no new session from {a} to {b}")
            begun = {n: len(switch.tunnel(since, n, 1)) for n in ("linux", "one", "two")}
            passed(f"new sessions in {minutes} minutes of traffic without a lost ping, initiations {begun}")
    finally:
        for g in guests:
            g.stop()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--linux", type=Path, metavar="KERNEL", help="test with this Linux kernel instead of a krnl hub")
    parser.add_argument("--modules", type=Path, help="its directory in /lib/modules")
    parser.add_argument("--minutes", type=float, default=4.5, help="length of the rekey test, 0 leaves it out")
    parser.add_argument("--trace", type=Path, help="write the frames between the guests to this pcap file")
    options = parser.parse_args()
    names = ("linux", "one", "two") if options.linux else ("hub", "one", "two")
    with tempfile.TemporaryDirectory() as tmp:
        switch = Switch(names)
        switch.start()
        disk = krnl_disk(Path(tmp))
        try:
            if options.linux:
                test_linux(switch, disk, Path(tmp), options.linux, options.modules, options.minutes)
            else:
                test_krnl(switch, disk, options.minutes)
        finally:
            switch.running = False
            if options.trace:
                switch.save(options.trace)
    print("WireGuard checks passed")
