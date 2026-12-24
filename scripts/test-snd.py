#!/usr/bin/env python3
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
"""Programs that play at the same time: what the sound card plays has all their tones, mixed only without a free hardware stream.

Needs make INTERACTIVE=1, the ext2_* programs of test-users.py and those in PROGRAMS below. usage: test-snd.py [hda|ac97|usb|virtio]...
"""
import array
import importlib
import math
import re
import sys
import tempfile
import time
import wave
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

users = importlib.import_module("test-users")
PROGRAMS = ["aplay", "sleep"]
CARDS = {"hda": (["-device", "intel-hda", "-device", "hda-output,audiodev=a"], 1), "ac97": (["-device", "AC97,audiodev=a"], 1),
         "usb": (["-device", "qemu-xhci", "-device", "usb-audio,audiodev=a"], 1),
         "virtio": (["-device", "virtio-sound-pci,audiodev=a,streams=4"], 2)}  # half of the streams record
# name: rate, channels, frequency, seconds
TONES = {"low": (48000, 2, 500, 4), "mid": (48000, 2, 1300, 4), "odd": (22050, 1, 2900, 3)}
LOUD = 0.2


def make_tone(path, rate, channels, hz, seconds):
    with wave.open(str(path), "wb") as w:
        w.setnchannels(channels), w.setsampwidth(2), w.setframerate(rate)
        w.writeframes(array.array("h", [int(LOUD * 32767 * math.sin(2 * math.pi * hz * i / rate)) for i in range(rate * seconds) for _ in range(channels)]).tobytes())


def loudest(path, hz):
    """The level of a tone in each 100 ms of a recording"""
    raw = Path(path).read_bytes()
    channels, rate = int.from_bytes(raw[22:24], "little"), int.from_bytes(raw[24:28], "little")
    s = array.array("h", raw[44:44 + (len(raw) - 44) // 4 * 4])[::channels]
    n, levels = rate // 10, []
    for at in range(0, len(s) - n, n):
        w = 2 * math.cos(2 * math.pi * hz / rate)
        a = b = 0.0
        for v in s[at:at + n]:
            a, b = v + w * a - b, a
        levels.append(2 * math.sqrt(max(0.0, a * a + b * b - w * a * b)) / n / 32767)
    return levels


def seconds_of(levels):
    """How long a tone is heard at its level, and how often it breaks off"""
    on = [abs(v - LOUD) < LOUD * 0.15 for v in levels]
    first, last = (on.index(True), len(on) - on[::-1].index(True)) if any(on) else (0, 0)
    return sum(on) / 10, sum(not v for v in on[first:last])


def status(g):
    out = g.run("cat /dev/snd/controlC0")[0]
    return {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", out)}, out


def test(card):
    args, streams = CARDS[card]
    with tempfile.TemporaryDirectory(dir="build") as work:
        work = Path(work)
        (work / "root/snd").mkdir(parents=True)
        for name, tone in TONES.items():
            make_tone(work / f"root/snd/{name}.wav", *tone)
        record = work / "out.wav"
        g = users.Guest(users.make_disk(work, {}), users.free_port(), [],
                        ["-audiodev", f"wav,id=a,path={record},out.frequency=48000,out.channels=2,out.format=s16", *args])
        report = []

        def expect(ok, what):
            g.passed, g.failed = g.passed + bool(ok), g.failed + (not ok)
            if not ok:
                report.append(f"FAIL {card}: {what}")

        try:
            g.ready()
            if card == "usb":
                g.run("echo start snd-srv > /proc/svc")  # started at boot for PCI cards only
            for _ in range(10):  # the drivers start in the background
                try:
                    if "pcmC0D0p" in g.run("sleep 1; ls /dev/snd")[0]:
                        break
                except RuntimeError:
                    pass
            g.run("echo -n 'vol 100' > /dev/snd/controlC0")
            g.run("aplay /snd/low.wav > /tmp/1 &")
            time.sleep(1.5)
            one, text = status(g)
            expect(one.get("direct") == 1 and one.get("mixed") == 0, f"one program plays directly: {text.strip()}")
            time.sleep(4)
            g.run("aplay /snd/mid.wav > /tmp/1 & aplay /snd/low.wav > /tmp/2 & aplay /snd/odd.wav > /tmp/3 &")
            time.sleep(1.5)
            all_three, text = status(g)
            expect(all_three.get("direct", 0) + all_three.get("mixed", 0) == 3, f"three programs play: {text.strip()}")
            expect(all_three.get("direct") == (streams - 1 if streams > 1 else 0), f"mixed only without a free stream: {text.strip()}")
            expect(all_three.get("rate", 0) >= 44100, f"mixed at a rate for all of them: {text.strip()}")
            time.sleep(4)
            g.run("sh -c 'echo note 0 880 1; sleep 1; echo note 0 880 0' > /dev/snd/opl3")
            time.sleep(1)
            idle, text = status(g)
            g.check("mkdir -p /ext2/tmp && aplay --selftest", True, "aplay OK")
            expect(idle.get("underruns") == 0, f"underruns: {text.strip()}")
            report.append(f"{card}: {text.strip()}")
        finally:
            g.vm.terminate()
            g.vm.wait()
        for name, seconds in (("low", 8), ("mid", 4), ("odd", 3)):
            heard, gaps = seconds_of(loudest(record, TONES[name][2]))
            expect(abs(heard - seconds) <= 0.5, f"{name} is heard for {heard} s of {seconds}")
            if gaps:
                report.append(f"{card}: {name} in tenths of its level: " + " ".join(f"{v / LOUD * 10:.0f}" for v in loudest(record, TONES[name][2])))
        note = sum(v > 0.03 for v in loudest(record, 880)) / 10
        expect(0.8 <= note <= 1.5, f"the FM note is heard for {note} s")
        report.append(f"test-snd {card}: {g.passed} passed, {g.failed} failed")
        return report, g.failed


def main():
    users.TOOLS += PROGRAMS
    cards = sys.argv[1:] or list(CARDS)
    with ThreadPoolExecutor(len(cards)) as pool:
        results = list(pool.map(test, cards))
    for report, _ in results:
        print("\n".join(report))
    return any(failed for _, failed in results)


if __name__ == "__main__":
    sys.exit(main())
