#!/usr/bin/env python3
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
"""UTF-8 in an x86_64 guest: typed and erased in both shells and in cooked mode, in names on ext4, tmpfs, FAT and exFAT, in patterns and
process names, and on the screen of the terminal.

Needs make INTERACTIVE=1, the ext2_* programs of test-users.py and those in PROGRAMS below, mkfs.fat, fsck.fat, mkfs.exfat and fsck.exfat.
usage: test-utf8.py [picture of the terminal.ppm]
"""
import importlib
import json
import os
import socket
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

users = importlib.import_module("test-users")
PROGRAMS = ["wc", "test", "ps", "sleep", "sed", "grep", "rev", "find"]
NAMES = ["Größe €", "naïve café.txt", "日本語", "Ünïcödé Straße", "emoji 😀"]
LINES = ["Grüße: Größe €5, naïve café", "Ελληνικά Кириллица čšž łőű", "e\u0301 a\u0308 q\u0301", "ab日cd", "┌─┐│└┘█░"]
BACKSPACE, LEFT = "\x7f", "\x1b[D"


def make_volume(work, name, *command):
    image = work / name
    image.touch()
    os.truncate(image, 40 << 20)
    subprocess.run([users.tool(command[0]), *command[1:], image], check=True, capture_output=True)
    return image


def typed(g, keys, expected, prompt=None):
    """Sends keys, and looks for what the line prints"""
    g.console.send(keys.encode())
    out = g.console.receive(marker=prompt).decode(errors="replace")
    good = f"\n{expected}\n" in out
    g.passed += good
    g.failed += not good
    if not good:
        print(f"FAIL: typed {keys!r}: expected {expected!r} in {out[-300:]!r}")


def test_input(g):
    typed(g, f"echo 'Grüx{BACKSPACE}ße 日本{BACKSPACE}語'\r", "Grüße 日語")
    typed(g, f"echo 'ab€cd{LEFT * 3}{BACKSPACE}ö'\r", "aö€cd")
    typed(g, f"echo 'e\u0301x{BACKSPACE * 2}y'\r", "y")
    # Cooked: the console edits the line
    g.console.send(b"cat | sed 's/^/>/'\r")
    time.sleep(0.5)
    typed(g, f"Grüx{BACKSPACE}ße 日本{BACKSPACE * 2}€\r\x04", ">Grüße €")
    g.check("v=Größe; echo ${#v} ${v#Gr?}", True, "5 ße")
    g.check("echo Größe | sed 's/[öß]/<&>/g'", True, "Gr<ö><ß>e")
    g.check("sleep 3 & sleep 0; ps -ef | grep -c sleep", True)


def test_kernel_shell(g):
    """krnl's own small shell, /boot/sh of builds without rivr's"""
    g.check("cp /bin/sleep '/tmp/schläfer'; chmod 755 /tmp/schläfer; /tmp/schläfer 5 & sleep 1; cat /proc/tasks; ps -ef", True, "schläfer")


def test_names(g, at):
    g.check(f"mkdir '{at}/ä'", True)
    for name in NAMES:
        g.check(f"echo 'in {name}' > '{at}/ä/{name}' && cat '{at}/ä/{name}'", True, f"in {name}")
        g.check(f"ls {at}/ä", True, name)
    g.check(f"cd {at}/ä && echo Gr??e* && cd /", True, NAMES[0])
    g.check(f"mv '{at}/ä/日本語' '{at}/ä/中文' && ls {at}/ä", True, "中文")
    g.check(f"find {at}/ä -name 'na?ve*'", True, NAMES[1])
    g.check(f"ls {at}/ä | wc -l", True, str(len(NAMES)))
    g.check(f"rm '{at}/ä/中文' && test ! -e '{at}/ä/中文'", True)


class Screen:
    def __init__(self, path, work):
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.connect(str(path))
        self.stream, self.work = self.sock.makefile("rw"), work
        self.stream.readline()
        self.qmp("qmp_capabilities")

    def qmp(self, command, **arguments):
        self.stream.write(json.dumps({"execute": command, "arguments": arguments}) + "\n")
        self.stream.flush()
        while "return" not in (reply := json.loads(self.stream.readline())):
            if "error" in reply:
                raise RuntimeError(reply)

    def type(self, text):
        codes = {" ": "spc", "/": "slash", "\n": "ret", ".": "dot"}
        for c in text:
            for down in (True, False):
                self.qmp("input-send-event", events=[{"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": codes.get(c, c)}}}])
            time.sleep(0.03)

    def picture(self):
        path = self.work / "screen.ppm"
        self.qmp("screendump", filename=str(path.absolute()))
        data = path.read_bytes()
        _, size, _, pixels = data.split(b"\n", 3)
        width, height = map(int, size.split())
        return data, width, height, pixels


def load_font():
    """Rows of the glyphs by character, or character and mark"""
    b = Path("assets/console8x16.psf").read_bytes()
    _, _, header, _, count, size, height, _ = struct.unpack_from("<8I", b)
    glyphs, table = {}, b[header + count * size:].split(b"\xff")
    for i in range(count):
        first, *sequences = table[i].split(b"\xfe")
        rows = b[header + i * size:header + (i + 1) * size]
        for text in [*first.decode(), *(s.decode() for s in sequences)]:
            glyphs[text] = rows
    return glyphs, height


def test_screen(g, screen, keep):
    """The cells of the terminal hold the glyphs of the font: each line of the text is somewhere in the picture"""
    g.check("echo 'start gpu-srv' > /proc/svc; echo 'start hid-srv' > /proc/svc; sleep 2; ls /dev/dri", True, "card0")
    g.console.send(b"/boot/term &\r")
    g.console.receive()
    time.sleep(4)
    screen.type("cat /text\n")
    time.sleep(2)
    data, width, height, pixels = screen.picture()
    if keep:
        Path(keep).write_bytes(data)
    glyphs, rows = load_font()
    # Bright pixels of each row of the picture as a number
    lit = []
    for y in range(height):
        row = pixels[3 * y * width:3 * (y + 1) * width]
        lit.append(int("".join("1" if max(row[3 * x:3 * x + 3]) > 0x60 else "0" for x in range(width)), 2))
    for line in LINES[:3] + LINES[4:]:
        cells, i = [], 0
        while i < len(line):
            n = 2 if line[i:i + 2] in glyphs and len(line) > i + 1 and "\u0300" <= line[i + 1] < "\u0370" else 1
            if n == 1 and "\u0300" <= line[i] < "\u0370":  # no glyph of its own: the base alone
                i += 1
                continue
            cells.append(glyphs.get(line[i:i + n], glyphs["\ufffd"]))
            i += n
        want = [int.from_bytes(bytes(c[r] for c in cells), "big") for r in range(rows)]
        mask, bits = (1 << 8 * len(cells)) - 1, 8 * len(cells)
        found = any((lit[y] >> (width - bits - x)) & mask == want[0] and all((lit[y + r] >> (width - bits - x)) & mask == want[r] for r in range(rows))
                    for y in range(height - rows + 1) for x in range(0, 17))
        g.passed += found
        g.failed += not found
        if not found:
            print(f"FAIL: the screen does not show {line!r}")


def main():
    users.TOOLS += [name for name in PROGRAMS if name not in users.TOOLS]
    keep = sys.argv[1] if len(sys.argv) > 1 else None
    with tempfile.TemporaryDirectory(dir="build") as work:
        work = Path(work)
        volumes = [("fat", make_volume(work, "fat.img", "mkfs.fat", "-F", "32", "-s", "1")), ("exfat", make_volume(work, "exfat.img", "mkfs.exfat"))]
        disk = users.make_disk(work / "users", {"root": "secret-root"})
        (work / "text").write_text("\n".join(LINES) + "\n")
        subprocess.run([users.tool("debugfs"), "-w", "-R", f"write {work}/text text", disk], check=True, capture_output=True)
        g = users.Guest(disk, users.free_port(), [image for _, image in volumes], ["-vga", "std", "-qmp", f"unix:{work}/qmp,server=on,wait=off"])
        try:
            g.ready()
            test_input(g)
            test_kernel_shell(g)
            test_names(g, "/tmp")
            test_names(g, "/project")
            for i, (fstype, _) in enumerate(volumes):
                g.check(f"echo 'mount /dev/blk{i + 1} /{fstype} rw' > /proc/svc; cat /proc/mounts", True, f"/{fstype} ")
                test_names(g, f"/{fstype}")
            g.check(f"mkdir '/fat/a?b'", False, "Invalid argument")
            g.check("echo 'umount /fat' > /proc/svc; echo 'umount /exfat' > /proc/svc; sleep 1; cat /proc/mounts | grep -c fat", False, "0")
            test_screen(g, Screen(work / "qmp", work), keep)
        finally:
            g.vm.kill()
            g.vm.wait()
        # What Linux's tools say of the names
        for fstype, image in volumes:
            fsck = subprocess.run([users.tool(f"fsck.{fstype}"), "-n", image], capture_output=True, text=True)
            g.passed += fsck.returncode == 0
            g.failed += fsck.returncode != 0
            if fsck.returncode:
                print(f"FAIL: fsck.{fstype}: {fsck.stdout[-500:]}")
    print(f"test-utf8: {g.passed} passed, {g.failed} failed")
    return g.failed != 0


if __name__ == "__main__":
    sys.exit(main())
