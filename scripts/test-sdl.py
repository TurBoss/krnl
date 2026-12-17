#!/usr/bin/env python3
# The SDL ports (ports/sdl3, sdl2-compat, sdl12-compat) in QEMU: their upstream test suites (auto) or the smoke tests (smoke)
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
"""Boot one x86_64 guest per SDL API with the test programs of the ports on an ext2 disk, keep the serial logs and JSON results."""
import argparse
from array import array
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import select
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
APIS = {"3": "sdl3", "2": "sdl2-compat", "12": "sdl12-compat"}
# Pinned upstream releases. A truncated listing must never count as full coverage.
EXPECTED = {"3": (26, 377), "2": (23, 318), "12": (1, 10)}
ANSI = re.compile(rb"\x1b\[[0-9;]*m")
# The QEMU tablet positions of the SDL3 smoke test, in its range 0..0x7fff
TABLET = (0x1000, 0x5000)


def make_disk(api, args, directory):
    """The ext2 root of krnl's disk.img, with the test programs of the port in /sdl, as partition 2 of an MBR disk."""
    root = directory / "root"
    shutil.copytree(ROOT / "build/x86_64/image/ext2root", root)
    (root / "sdl").mkdir()
    for prog in sorted((args.ports / APIS[api] / "test").iterdir()):
        if prog.is_file() and not prog.suffix:
            shutil.copy2(prog, root / "sdl" / prog.name)
    size = sum(f.stat().st_size for f in root.rglob("*") if f.is_file()) * 5 // 4 // (1 << 20) + 16
    part = directory / "ext2.img"
    subprocess.run(["/sbin/mke2fs", "-q", "-t", "ext2", "-b", "1024", "-O", "none,filetype", "-F", "-d", str(root),
                    str(part), f"{size}M"], check=True)
    disk = directory / "disk.img"
    with disk.open("wb") as f:
        f.truncate((size + 1) << 20)
        f.seek(2048 * 512)
        with part.open("rb") as p:
            shutil.copyfileobj(p, f)
        f.seek(446)
        f.write(bytes(16) + struct.pack("<BBBBBBBBII", 0, 0, 0, 0, 0x83, 0, 0, 0, 2048, size * 2048) + bytes(32) + b"\x55\xaa")
    shutil.rmtree(root)
    part.unlink()
    return disk


class Guest:
    def __init__(self, api, args, directory, log, devices):
        self.log = log
        self.directory = directory
        self.qmp_stream = None
        disk = make_disk(api, args, directory)
        cmd = ["qemu-system-x86_64", "-machine", "pc", "-smp", "2", "-m", "512M", "-display", "none", "-monitor", "none",
               "-serial", "stdio", "-no-reboot", "-drive", f"if=pflash,format=raw,readonly=on,file={args.firmware}",
               "-drive", f"file={disk},format=raw,if=ide", "-kernel", str(args.image), "-append", "root=/dev/blk0p2",
               "-qmp", f"unix:{directory}/qmp,server=on,wait=off", *devices]
        self.proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)

    def close(self):
        # quit lets the audio backend complete the WAV header
        try:
            self.qmp_stream = self.qmp_stream or self.connect()
            self.qmp_stream.write(b'{"execute": "quit"}\n')
            self.proc.wait(timeout=10)
        except (OSError, ValueError, subprocess.TimeoutExpired):
            self.proc.kill()
            self.proc.wait()
        if self.qmp_stream:
            self.qmp_stream.close()

    def expect(self, marker, cmd="", timeout=60):
        """Send cmd and read the serial output up to marker."""
        if cmd:
            self.proc.stdin.write((cmd + "\n").encode())
        data = bytearray()
        deadline = time.monotonic() + timeout
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not select.select([self.proc.stdout], [], [], remaining)[0]:
                raise TimeoutError(f"timeout waiting for {marker!r} after {cmd or 'boot'}")
            chunk = os.read(self.proc.stdout.fileno(), 65536)
            if not chunk:
                raise RuntimeError(f"QEMU stopped during {cmd or 'boot'}")
            self.log.write(chunk)
            data.extend(chunk)
            # Background services can print after the marker in the same read.
            if marker.encode() in data[-len(chunk) - len(marker):]:
                break
        return ANSI.sub(b"", data).decode(errors="replace").replace("\r", "")

    def command(self, cmd="", timeout=60):
        return self.expect("krnl$ ", cmd, timeout)

    def connect(self):
        sock = socket.socket(socket.AF_UNIX)
        sock.settimeout(10)
        sock.connect(str(self.directory / "qmp"))
        stream = sock.makefile("rwb", buffering=0)
        json.loads(stream.readline())
        stream.write(b'{"execute": "qmp_capabilities"}\n')
        json.loads(stream.readline())
        return stream

    def qmp(self, command, **arguments):
        self.qmp_stream = self.qmp_stream or self.connect()
        self.qmp_stream.write(json.dumps({"execute": command, "arguments": arguments}).encode() + b"\n")
        while True:
            result = json.loads(self.qmp_stream.readline())
            if "error" in result:
                raise RuntimeError(f"QMP {command}: {result['error']}")
            if "return" in result:
                return result["return"]

    def screen(self):
        """A function of x and y that gives the RGB bytes of the scanout."""
        path = self.directory / "frame.ppm"
        self.qmp("screendump", filename=str(path))
        magic, size, depth, pixels = path.read_bytes().split(b"\n", 3)
        width, height = map(int, size.split())
        if magic != b"P6" or depth != b"255" or width < 640 or height < 480:
            raise RuntimeError("unexpected QEMU framebuffer format")
        return lambda x, y: pixels[3 * (y * width + x):3 * (y * width + x) + 3]

    def boot(self):
        self.command()
        for service in ("gpu", "hid", "snd"):
            self.command(f"svc start {service}-srv")
            time.sleep(0.35)
        # The tests create and remove files in the current directory: one of their own on the volume of root=
        self.command("mkdir /ext2/tmp/sdl")
        self.command("cd /ext2/tmp/sdl")
        if "/ext2/tmp/sdl" not in self.command("pwd"):
            raise RuntimeError("guest scratch directory unavailable")


def inventory(text, api):
    suite = "Standalone"
    cases = {}
    for line in text.splitlines():
        if line.startswith("Test suite: "):
            suite = line.split(": ", 1)[1]
        elif line.strip().startswith("test: "):
            name = line.strip()[6:].removesuffix(" (disabled)")
            if name in cases:
                raise RuntimeError(f"duplicate test {name}")
            cases[name] = suite
    counts = len(set(cases.values())), len(cases)
    if counts != EXPECTED[api]:
        raise RuntimeError(f"unexpected suite and case counts {counts}, expected {EXPECTED[api]}")
    return cases


def verdict(result):
    if result in ("Passed", "Incomplete"):
        return result
    if result in ("Skipped (Disabled)", "Skipped (Programmatically)"):
        return "Skipped"
    return "Failed"


def parse(text, cases):
    results = {}
    active = None
    for line in text.splitlines():
        start = re.search(r"----- Test Case \d+\.\d+: '([^']+)' started", line)
        if start:
            active = start[1]
        if ">>> Suite Setup " in line and "Failed" in line and active:
            results[active] = "Failed (setup)"
        end = re.search(r">>> Test '([^']+)': (.+)", line)
        if end:
            # An aborted test emits both a detailed result and a final failure.
            results.setdefault(end[1], end[2].strip())
    summary = re.search(r"Run Summary: Total=(\d+) Passed=(\d+) Failed=(\d+) Skipped=(\d+)", text)
    if not summary or results.keys() != cases.keys():
        raise RuntimeError(f"incomplete harness output, last case {active}, missing {sorted(cases.keys()-results.keys())[:5]}")
    counts = Counter(map(verdict, results.values()))
    passed, failed, skipped = counts["Passed"], counts["Failed"], counts["Skipped"]
    if tuple(map(int, summary.groups())) != (len(results), passed, failed, skipped):
        raise RuntimeError("per-case results disagree with SDL run summary")
    if f"Exit code: {int(bool(failed))}" not in text:
        raise RuntimeError("missing or inconsistent SDL exit status")
    return results


def automation(guest, api, args):
    prog = f"/ext2/sdl/sdl{api}auto"
    cases = inventory(guest.command(f"{prog} --list"), api)
    if args.filter:
        cases = {n: s for n, s in cases.items() if args.filter.lower() in (n.lower(), s.lower())}
        if not cases:
            raise RuntimeError(f"unknown test or suite {args.filter}")
    if api == "12":
        results = {}
        options = {"testsem": " 1", "testblitspeed": " --seconds 1"}
        for name in cases:
            text = guest.command(f"{prog} {name}{options.get(name, '')}", args.timeout)
            match = re.search(rf"\[sdl12auto\] {re.escape(name)} exit=(-?\d+)", text)
            results[name] = ("Passed" if match[1] == "0" else "Failed") if match else "Incomplete"
    else:
        cmd = f"{prog} --seed {args.seed}"
        if args.filter:
            cmd += " --filter " + args.filter
        results = parse(guest.command(cmd, args.timeout), cases)
    return {name: {"suite": suite, "result": results[name]} for name, suite in cases.items()}


def tone(path, frames, rate):
    """The length of the signal in the HDA capture, from its first to its last loud sample, against what was played."""
    # QEMU may leave the sizes in the header at zero: the samples are the rest of the file
    raw = path.read_bytes()
    if raw[:4] != b"RIFF" or raw[8:16] != b"WAVEfmt " or raw[36:40] != b"data":
        raise RuntimeError("unexpected WAV header of the HDA capture")
    channels, wav_rate = struct.unpack_from("<HI", raw, 22)
    if struct.unpack_from("<H", raw, 34)[0] != 16:
        raise RuntimeError("expected 16-bit PCM in the HDA capture")
    data = array("h", raw[44:44 + (len(raw) - 44) // 2 * 2])
    if sys.byteorder != "little":
        data.byteswap()
    loud = [i for i, s in enumerate(data) if abs(s) > 500]
    if not loud:
        raise RuntimeError("no audio signal in the HDA capture")
    seconds = (loud[-1] // channels - loud[0] // channels + 1) / wav_rate
    if not frames:
        return f"{seconds * 1000:.1f} ms of HDA signal"
    if abs(seconds - frames / rate) > 0.005:
        raise RuntimeError(f"{seconds * 1000:.1f} ms of signal in the HDA capture instead of {frames / rate * 1000:.1f} ms")
    return f"{seconds * 1000:.1f} ms of HDA signal for {frames / rate * 1000:.1f} ms played"


def smoke(guest, api):
    name = {"3": "sdl3", "2": "sdl2", "12": "sdl12"}[api]
    if api == "3":
        # The program waits for the tablet, then reports its movement in relative mode
        guest.expect(f"[{name}] tablet", f"/ext2/sdl/{name}smoke")
        for x in TABLET:
            guest.qmp("input-send-event", events=[{"type": "abs", "data": {"axis": "x", "value": x}}])
            time.sleep(0.3)
        text = guest.command()
    else:
        text = guest.command(f"/ext2/sdl/{name}smoke")
    if f"[{name}] PASS" not in text:
        raise RuntimeError(f"{name} smoke test failed")
    results = []
    if api == "3":
        # The software window moved to (-80, 40), its marker from (100, 60) to (20, 100), then shrank to 200x150:
        # the area it left is black.
        pixel = guest.screen()
        for x, y, rgb in ((32, 112, (220, 50, 60)), (100, 170, (40, 120, 200)), (160, 200, (0, 0, 0)), (280, 200, (0, 0, 0))):
            if pixel(x, y) != bytes(rgb):
                raise RuntimeError(f"SDL3 scanout at {(x, y)} is {pixel(x, y).hex()} instead of {bytes(rgb).hex()}")
        results.append("window moved, shrunk and clipped")
    # The upstream examples run until stopped
    example = {"3": "sdl3clear", "2": "sdl2chess", "12": "sdl12gray"}[api]
    guest.proc.stdin.write(f"/ext2/sdl/{example}\n".encode())
    colors = set()
    for _ in range(40):
        time.sleep(0.25)
        pixel = guest.screen()
        if api == "12":
            # graywin sets a reversed 8-bit palette and fills by scanline.
            if all(pixel(x, y) == bytes([255 - y * 255 // 480]) * 3 for y in range(15, 480, 30) for x in (50, 320, 590)):
                return results + ["upstream graywin"]
        elif api == "2":
            # The centre of all 64 squares of testdrawchessboard
            if all(pixel(40 + c * 80, 30 + r * 60) == bytes([255 * ((r + c) % 2)]) * 3 for r in range(8) for c in range(8)):
                return results + ["upstream chessboard"]
        else:
            samples = {pixel(x, y) for x, y in ((80, 60), (550, 70), (370, 280), (540, 410))}
            if len(samples) == 1:
                rgb = samples.pop()
                if max(rgb) - min(rgb) > 100 and 375 <= sum(rgb) <= 390:
                    colors.add(rgb)
            if len(colors) >= 2:
                return results + ["upstream clear " + " ".join(sorted(c.hex() for c in colors))]
    raise RuntimeError(f"unexpected scanout of {example}")


def run(api, args):
    prefix = args.output / f"{args.mode}-sdl{api}"
    report = {"api": api, "mode": args.mode}
    if args.mode == "auto":
        report.update(seed=args.seed if api != "12" else None, filter=args.filter)
    try:
        with tempfile.TemporaryDirectory(dir=args.output) as tmp, prefix.with_suffix(".log").open("wb", buffering=0) as log:
            directory = Path(tmp)
            devices = ["-device", "intel-hda", "-device", "qemu-xhci", "-device", "usb-tablet"]
            if args.mode == "smoke":
                devices += ["-audiodev", f"wav,id=snd,path={directory}/audio.wav", "-device", "hda-output,audiodev=snd"]
            else:
                devices += ["-audiodev", "none,id=snd", "-device", "hda-duplex,audiodev=snd"]
            guest = Guest(api, args, directory, log, devices)
            try:
                guest.boot()
                if args.mode == "auto":
                    report["cases"] = automation(guest, api, args)
                else:
                    report["results"] = smoke(guest, api)
            finally:
                guest.close()
            if args.mode == "smoke":
                # SDL3 and SDL2 play 4096 samples at 22050 Hz, SDL 1.2 callbacks for as long as the test waits
                report["results"].append(tone(directory / "audio.wav", 0 if api == "12" else 4096, 22050))
    except (RuntimeError, OSError) as exc:
        report["error"] = str(exc)
    if "cases" in report:
        report["summary"] = Counter(verdict(c["result"]) for c in report["cases"].values())
    prefix.with_suffix(".json").write_text(json.dumps(report, indent=2) + "\n")
    if "error" in report:
        print(f"{prefix}: {report['error']}", file=sys.stderr)
        return 2
    if args.mode == "smoke":
        print(f"{prefix}: PASS, " + ", ".join(report["results"]), flush=True)
        return 0
    counts = report["summary"]
    for name, case in report["cases"].items():
        if verdict(case["result"]) in ("Failed", "Incomplete"):
            print(f"SDL{api} {case['suite']}.{name}: {case['result']}")
    print(f"{prefix}: {dict(counts)}", flush=True)
    return 2 if counts["Incomplete"] else int(bool(counts["Failed"]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("auto", "smoke"))
    parser.add_argument("--api", choices=APIS, help="default: all three")
    parser.add_argument("--filter", help="auto: one suite or case, requires --api")
    parser.add_argument("--seed", default="KRNL")
    parser.add_argument("--timeout", type=int, default=600, help="seconds per guest invocation")
    parser.add_argument("--output", type=Path, default=ROOT / "build/sdl-results")
    parser.add_argument("--ports", type=Path, default=ROOT / "ports/build/x86_64", help="where the ports were built")
    parser.add_argument("--image", type=Path, default=ROOT / "build/x86_64-efi/esp/EFI/BOOT/BOOTX64.EFI")
    args = parser.parse_args()
    if args.filter and not args.api:
        parser.error("--filter requires --api")
    for value in [args.seed, args.filter or "all"]:
        if not re.fullmatch(r"[a-zA-Z0-9_.-]+", value):
            parser.error("seed and filter must be shell-safe identifiers")
    locations = ["/usr/share/OVMF/OVMF_CODE_4M.fd", "/usr/share/qemu/edk2-x86_64-code.fd", "/usr/share/OVMF/OVMF_CODE.fd"]
    args.firmware = os.getenv("OVMF") or next((p for p in locations if Path(p).is_file()), None)
    if not args.firmware:
        parser.error("set OVMF to the x86-64 firmware code file")
    args.output.mkdir(parents=True, exist_ok=True)
    with ThreadPoolExecutor(max_workers=3) as pool:
        return max(pool.map(lambda api: run(api, args), [args.api] if args.api else APIS))


if __name__ == "__main__":
    sys.exit(main())
