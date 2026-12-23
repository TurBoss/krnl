#!/usr/bin/env python3
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
"""Test the packet filter with three interactive x86_64 guests: a - router - b."""

import argparse
import importlib
import os
from pathlib import Path
import re
import socket
import struct
import subprocess
import tempfile
import time

from rivr_console import RivrConsole

wg = importlib.import_module("test-wireguard")
wg.TOOLS += ("fw",)
passed, transfer, wait_for = wg.passed, wg.transfer, wg.wait_for

RULES = {
    "bad": "policy in drop\n# two\nin accept proto tcp port 22\nin accept\n",
    "closed": "policy in drop\npolicy out drop\npolicy forward drop\n",
    "out": "out reject proto tcp dport 81\nout reject proto udp dport 53\n",
    "strict": "policy forward drop\nforward reject proto tcp dport 7009\nforward accept state established,related\nforward accept iif eth0 state new\n",
    "large": "".join(f"forward drop from 198.18.{i >> 8}.{i & 255} proto udp dport {i + 1}\n" for i in range(3000)) +
             "policy forward drop\nforward accept state established\nforward accept iif eth0 state new\n",
    "many": "".join(f"forward drop proto tcp from 198.18.0.{i} dport 7001\n" for i in range(100)) +
            "policy forward drop\nforward accept state established\nforward accept iif eth0 state new\n",
    "fragments": "forward drop proto udp dport 53\nforward drop proto tcp dport 23\n",
}


class Host(wg.Krnl):
    def __init__(self, name, disk, links, extra=()):
        self.name = name
        fds = [switch.far[name].fileno() for switch, _ in links]
        args = ["qemu-system-x86_64", "-machine", "pc", "-smp", "2", "-m", "256M", "-display", "none", "-serial", "stdio", "-monitor", "none", "-no-reboot"]
        for i, (fd, (_, number)) in enumerate(zip(fds, links)):
            args += ["-netdev", f"dgram,id=net{i},local.type=fd,local.str={fd}", "-device", f"virtio-net-pci,netdev=net{i},mac=52:54:00:00:00:{number:02x}"]
        args += ["-drive", f"file={disk},format=raw,if=none,id=hd0,snapshot=on", "-device", "virtio-blk-pci,drive=hd0,disable-modern=on",
                 "-kernel", self.kernel, "-append", "", *extra]
        if os.access("/dev/kvm", os.W_OK):
            args += ["-accel", "kvm", "-cpu", "host"]
        self.vm = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, pass_fds=fds)

    def load(self, name):
        self.run(f"fw load /ext2/etc/{name}")

    def refused(self, address, port, quick):
        """A connection that fails, at once or after the retries."""
        host = f"[{address}]" if ":" in address else address
        begin = time.monotonic()
        self.run(f"nettest get {host}!{port} 1", "no connection", status=1, timeout=60)
        took = time.monotonic() - begin
        if (took < 2) != quick:
            raise RuntimeError(f"{self.name}: the attempt at {host} port {port} took {took:.1f} s")


def examples():
    """The rule sets in the documentation."""
    blocks = re.findall(r"```\n(# A typical (\w+).*?)```", Path("docs/networking.md").read_text(), re.S)
    found = {name: text for text, name in blocks}
    if set(found) != {"host", "router"}:
        raise RuntimeError("the examples are not in docs/networking.md")
    return found


def checksum(data):
    total = sum(struct.unpack(f"!{len(data) // 2}H", data))
    total = (total & 0xffff) + (total >> 16)
    return ~(total + (total >> 16)) & 0xffff


def frame4(proto, payload, ident=0, offset=0, more=False):
    """From a to b, as it arrives at the router."""
    head = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(payload), ident, offset // 8 | (0x2000 if more else 0), 64, proto, 0,
                       socket.inet_aton("10.1.0.2"), socket.inet_aton("10.2.0.2"))
    return bytes.fromhex("525400000001" "525400000002" "0800") + head[:10] + struct.pack("!H", checksum(head)) + head[12:] + payload


def frame6(first, payload):
    head = struct.pack("!IHBB16s16s", 6 << 28, len(payload), first, 64, socket.inet_pton(socket.AF_INET6, "fd01::2"), socket.inet_pton(socket.AF_INET6, "fd02::2"))
    return bytes.fromhex("525400000001" "525400000002" "86dd") + head + payload


def test_fragments(router, near, far):
    router.load("fragments")

    def through(*frames):
        since = time.monotonic()
        for f in frames:
            near.send("a", f)
        time.sleep(0.3)
        return [f for at, origin, f in list(far.log) if at >= since and origin == "router" and (f[12:14] == b"\x08\x00" and f[23] in (6, 17) or f[12:14] == b"\x86\xdd" and f[20] != 58)]

    def udp(port, size=2000):
        return struct.pack("!HHHH", 1000, port, 8 + size, 0) + bytes(size)

    def syn(port):
        return struct.pack("!HHIIBBHHH", 1000, port, 1, 0, 0x50, 2, 1000, 0, 0)

    good, bad = udp(54), udp(53)
    if len(through(frame4(17, good[:1000], 1, 0, True), frame4(17, good[1000:], 1, 1000))) != 2:
        raise RuntimeError("fragments were lost")
    if len(through(frame4(17, good[1000:], 2, 1000), frame4(17, good[:1000], 2, 0, True))) != 2:
        raise RuntimeError("fragments in the wrong order were lost")
    if through(frame4(17, bad[1000:], 3, 1000), frame4(17, bad[:1000], 3, 0, True), frame4(17, bad[1000:], 3, 1000)):
        raise RuntimeError("fragments to a closed port got through")
    if through(frame4(6, syn(23)[:8], 4, 0, True), frame4(6, syn(23)[8:], 4, 8)):
        raise RuntimeError("a divided TCP header got through")
    if len(through(frame4(6, syn(80) + bytes(4), 5, 0, True), frame4(6, syn(23)[8:] + bytes(4), 5, 8))) != 1:
        raise RuntimeError("a fragment over the TCP header got through")
    options = bytes((60, 0, 1, 4, 0, 0, 0, 0)) + bytes((6, 0, 1, 4, 0, 0, 0, 0))
    if through(frame6(0, options + syn(23)), frame6(44, bytes((60, 0, 0, 1, 0, 0, 0, 9)) + bytes((6, 0, 1, 4, 0, 0, 0, 0)))) or len(through(frame6(0, options + syn(80)))) != 1:
        raise RuntimeError("IPv6 options hide the port")
    passed("fragments and IPv6 options do not get around a port rule, and pass otherwise")


def start(near, far, disk, guests):
    guests.append(Host("a", disk, [(near, 2)], ["-netdev", "user,id=user0", "-device", "virtio-net-pci,netdev=user0,mac=52:54:00:00:00:05"]))
    guests.append(Host("router", disk, [(near, 1), (far, 3)]))
    guests.append(Host("b", disk, [(far, 4)]))
    a, router, b = guests
    for g in guests:
        g.ready()
        g.run("ifconfig eth0 static")
    a.run("ifconfig eth1 down")
    router.run("ifconfig eth1 static")
    router.address("eth0", "10.1.0.1/16", "fd01::1/64")
    router.address("eth1", "10.2.0.1/16", "fd02::1/64")
    for g, n in ((a, 1), (b, 2)):
        g.address("eth0", f"10.{n}.0.2/16", f"fd0{n}::2/64")
        g.run(f"(echo route add default via 10.{n}.0.1 > /dev/net/ctl)")
        g.run(f"(echo route add default6 via fd0{n}::1 > /dev/net/ctl)")
    router.run("(echo forward on > /dev/net/ctl)")
    for g, n in ((a, 2), (b, 1)):
        g.ping(f"10.{n}.0.2")
        g.ping(f"fd0{n}::2")
    return guests


class Cable:
    """Joins two guests without a copy of the frames."""
    def __init__(self, names):
        self.far = dict(zip(names, socket.socketpair(socket.AF_UNIX, socket.SOCK_DGRAM)))
        for end in self.far.values():
            end.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4 << 20)


def measure(near, far, disk, rounds):
    """Throughput through the router: the best and the median of several rounds, as the host may be busy."""
    size = 32 << 20
    guests = []
    ms = {}
    try:
        a, router, b = start(near, far, disk, guests)
        has_filter = "firewall" in router.run("ls /dev/net")
        for _ in range(rounds):
            for rules in ("none", "router", "many") if has_filter else ("none",):
                if has_filter:
                    router.run("fw flush" if rules == "none" else f"fw load /ext2/etc/{rules}")
                for address in ("10.2.0.2", "fd02::2"):
                    ms.setdefault((rules, address), []).append(transfer(b, a, address, size, 7001))
                    print(f"{rules} {address}: {ms[rules, address][-1]} ms", flush=True)
        for (rules, address), t in ms.items():
            t.sort()
            print(f"rules: {rules:7} to {address:9} best {size / t[0] / 1000:6.1f} MB/s, median {size / t[len(t) // 2] / 1000:6.1f} MB/s")
    finally:
        for g in guests:
            g.stop()


def test(near, far, disk):
    guests = []
    try:
        a, router, b = start(near, far, disk, guests)
        size = 32 << 20
        plain = [transfer(b, a, "10.2.0.2", size, 7001), transfer(b, a, "fd02::2", size, 7001)]
        if "connections" in router.run("fw"):
            raise RuntimeError("connections are tracked without rules")
        passed(f"three guests without rules, {size} bytes in {plain} ms")

        a.load("host")
        router.load("router")
        b.load("host")
        for address in ("10.2.0.2", "fd02::2", "10.2.0.1", "fd01::1"):
            a.ping(address)
        router.run("fw connections", "icmp 10.1.0.2 ", "icmp6 fd01::2 ")
        b.ping("10.2.0.1")
        b.ping("fd02::1")
        b.ping("10.1.0.2", ok=False)
        b.ping("fd01::2", ok=False)
        passed("the examples of the documentation: ping from inside, to the router, and not to the inside")

        a.run(f"nettest serve 80 {size} &", status=None)
        a.run("nettest serve 81 10 &", status=None)
        a.serving = 80
        b.serving = 0
        b.run(f"nettest serve 80 {size} &", status=None)
        b.serving = 80
        time.sleep(0.5)
        tracked = []
        for server, client, address, source in ((b, a, "10.2.0.2", "10.1.0.2"), (b, a, "fd02::2", "fd01::2"), (a, b, "10.1.0.2", "10.2.0.2"), (a, b, "fd01::2", "fd02::2")):
            tracked.append(transfer(server, client, address, size, 80))
            router.run("fw connections", f"tcp {source} port ", f" to {address} port 80 ")
        b.refused("10.1.0.2", 81, quick=False)
        b.refused("fd01::2", 81, quick=False)
        a.refused("10.2.0.2", 7001, quick=False)
        a.refused("10.2.0.2", 113, quick=True)
        a.refused("fd02::2", 113, quick=True)
        passed(f"TCP to the open port in both directions in {tracked} ms, nothing at others, a reset at port 113")
        shown = router.run("fw", "forward accept state established,related # ", "connections, ")
        if "forward drop state invalid # 0 packets" not in shown or not re.search(r"forward accept state established,related # [1-9]", shown) or not re.search(r"policy forward drop # [1-9]", shown):
            raise RuntimeError(f"counters: {shown}")
        b.run("nettest denied /dev/net/firewall /dev/net/connections")
        passed("counters, connections, no access for users")

        before = re.sub("#.*", "", router.run("fw"))
        router.run("fw load /ext2/etc/bad", 'line 3: unknown word "port"', "the rules are as before", status=1)
        router.run("(echo policy in accept >> /dev/net/firewall)", status=None)
        router.run("(echo in drop; echo in accept) > /dev/net/firewall; fw load /ext2/etc/router", status=None)
        router.run("printf 'policy in accept' > /dev/net/firewall", status=None)
        if re.sub("#.*", "", router.run("fw")) != before:
            raise RuntimeError("a bad rule set changed the rules")
        passed("a bad rule set changes nothing and names the line")

        # A router with a smaller MTU: its errors have to reach b, which drops everything else.
        router.run("ifconfig eth0 mtu 1300")
        for address in ("10.2.0.2", "[fd02::2]"):
            a.run(f"nettest get {address}!80 1000000", " bytes correct")
        if not any(origin == "router" and (f[12:14] == b"\x08\x00" and f[23] == 1 and f[34:36] == b"\x03\x04") for _, origin, f in list(far.log)):
            raise RuntimeError("no ICMP error about the size")
        router.run("ifconfig eth0 mtu 1500")
        passed("path MTU discovery through related errors")

        a.load("out")
        a.refused("10.2.0.2", 81, quick=True)
        a.refused("fd02::2", 81, quick=True)
        a.run("fw flush")
        router.load("strict")
        a.refused("10.2.0.2", 7009, quick=True)
        a.refused("fd02::2", 7009, quick=True)
        passed("reject in the chains out and forward")

        # New rule sets while a transfer runs, some of them larger than one shared memory window of net-srv
        b.run("fw flush")
        length = 128 << 20
        b.run(f"nettest serve 7002 {length} &", status=None)
        time.sleep(0.5)
        for address in ("10.2.0.2", "[fd02::2]"):
            a.run(f"nettest get {address}!7002 {length} > /ext2/tmp/result &", status=None)
            time.sleep(0.3)
            replaced = 0
            while "correct" not in a.run("cat /ext2/tmp/result", status=None) and replaced < 400:
                for name in ("large", "strict", "router"):
                    router.load(name)
                    replaced += 1
                    router.run("fw connections", " port 7002 ", status=None)
            a.run("cat /ext2/tmp/result", f"{length} bytes correct")
            if replaced < 4:
                raise RuntimeError(f"only {replaced} rule sets during the transfer")
            passed(f"{replaced} rule sets during a transfer of {length} bytes from {address}")
        router.load("large")
        if router.run("fw", timeout=60).count("forward drop proto udp from 198.18.") != 3000:
            raise RuntimeError("not all rules of a large set are there")

        test_fragments(router, near, far)

        # Nothing but control traffic is allowed: neighbours and leases are found all the same.
        router.run("fw flush")
        a.load("closed")
        a.ping("10.1.0.1", ok=False)
        a.run("ifconfig eth0 down")
        a.run("ifconfig eth0 up")
        a.run("ifconfig eth1 up")
        wait_for("a DHCP lease", lambda: "10.0.2.15" in a.run("cat /dev/net/interfaces"), 20)
        router.run("ifconfig eth0 del fd01::1/64") # and its neighbours are asked again
        router.address("eth0", "fd01::1/64")
        router.ping("fd01::2", ok=False)
        wait_for("the neighbour", lambda: re.search(r"fd01::2 dev eth0 mac", router.run("cat /dev/net/arp", timeout=30)), 10)
        a.run("ifconfig eth1 down")
        a.run("fw flush")
        router.ping("fd01::2")
        passed("DHCP and neighbour discovery with all chains closed")

        # A tunnel between a and the router
        for g, n in ((router, 1), (a, 2)):
            g.new_keys()
            g.run("(echo wg add wg0 > /dev/net/ctl)")
            g.run(f"wg set wg0 private-key {g.tmp}/key listen-port {wg.PORT}")
            g.address("wg0", f"10.9.0.{n}/24")
        router.run(f"wg set wg0 peer {a.key} allowed-ips 10.9.0.2/32")
        a.run(f"wg set wg0 peer {router.key} endpoint 10.1.0.1:{wg.PORT} allowed-ips 10.9.0.0/24")
        router.load("tunnel")
        a.ping("10.9.0.1")
        a.ping("10.1.0.1", ok=False)
        router.load("tunnel-closed")
        a.ping("10.9.0.1", ok=False)
        if not re.search(r"in drop iif wg0 proto icmp # [1-9]", router.run("fw")):
            raise RuntimeError("the rule for the tunnel did not match")
        passed("rules for packets inside and outside of a tunnel")

        router.run("fw flush")
        if router.run("fw connections").strip():
            raise RuntimeError("connections are left after flush")
        passed("flush")
    finally:
        for g in guests:
            g.stop()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trace", type=Path, help="write the frames on both sides of the router to <file>.a and <file>.b")
    parser.add_argument("--speed", type=int, metavar="ROUNDS", help="only measure the throughput through the router")
    parser.add_argument("--kernel", default="build/x86_64-efi/krnl.bzImage")
    options = parser.parse_args()
    Host.kernel = options.kernel
    with tempfile.TemporaryDirectory(dir="tmp" if Path("tmp").is_dir() else None) as tmp:
        etc = Path(tmp) / "root" / "etc"
        etc.mkdir(parents=True)
        tunnel = f"policy in drop\nin accept iif eth0 proto udp dport {wg.PORT}\n"
        for name, text in {**RULES, **examples(), "tunnel": tunnel + "in accept iif wg0 proto icmp\n", "tunnel-closed": tunnel + "in drop iif wg0 proto icmp\n"}.items():
            (etc / name).write_text(text)
        image = wg.krnl_disk(Path(tmp))
        if options.speed:
            measure(Cable(("a", "router")), Cable(("router", "b")), image, options.speed)
            raise SystemExit
        links = [wg.Switch(names) for names in (("a", "router"), ("router", "b"))]
        for link in links:
            link.start()
        try:
            test(*links, image)
        finally:
            for link, side in zip(links, "ab"):
                link.running = False
                if options.trace:
                    link.save(f"{options.trace}.{side}")
    print("packet filter checks passed")
