#!/usr/bin/env python3
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
"""Replay of the log tree of btrfs: Linux changes files at random, with many calls of fsync(), and loses its power. Then it replays the
log of one copy of the volume and btrfs-srv that of another one, and both are to have the same files, as Linux sees them. The same with subvolumes that it had begun to remove.

Needs btrfs-progs, a static C library and the kernel of the host with its modules. usage: test-btrfs-log.py [seed [volumes]]
"""
import importlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

users = importlib.import_module("test-users")
links = importlib.import_module("test-readonly-links")
FORMATS = [[], ["-n", "4096"], ["-O", "^no-holes"], ["-O", "^free-space-tree,^block-group-tree"], ["-M"], ["--csum", "xxhash"]]
FLAGS = "-std=c++20 -g -O2 -Wall -Wextra -fsanitize=address,undefined -I. -Ifs/btrfs-srv -Iinclude -Iuser".split()


def dumps(work, images):
    out = links.fill_with_linux(work, [("btrfs", i) for i in images], "dump")
    return [re.findall(rf"^dump /dev/vd{chr(ord('a') + i)}: (.+)$", out.replace("\r", ""), re.M) for i in range(len(images))]


def check_and_repair(work, image, copy, seed):
    """fsck.btrfs accepts what Linux left, and replays the log when it makes damaged trees again. Returns what is wrong."""
    run = lambda *args: subprocess.run([str(a) for a in args], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    first = run(work / "tools", "check", image)
    if first.returncode:
        return first.stdout[-1500:]
    shutil.copy(image, copy)
    run(work / "tools", "damage", copy, seed, "space")
    done = run(work / "tools", "repair", copy)
    if done.returncode not in (0, 1):
        return done.stdout[-1500:]
    for args in (work / "tools", "check", copy), (users.tool("btrfs"), "check", copy):
        after = run(*args)
        if after.returncode:
            return (done.stdout + after.stdout)[-2500:]
    return None


def compare(work, action, seed, count, formats):
    """How many volumes failed and how many had what is tested"""
    images = [work / f"{action}{i}.img" for i in range(count)]
    for i, image in enumerate(images):
        image.touch()
        os.truncate(image, 160 << 20)
        subprocess.run([users.tool("mkfs.btrfs"), "-q", *formats[i % len(formats)], image], check=True, capture_output=True)
    links.fill_with_linux(work, [("btrfs", i) for i in images], action, seed)
    copies, repaired = [i.with_suffix(".ours") for i in images], [i.with_suffix(".repaired") for i in images]
    found = files = 0
    for image, copy in zip(images, copies):
        shutil.copy(image, copy)
        with open(image, "rb") as f:
            f.seek(0x10060)
            log = f.read(8)
        if action == "fsync":
            found += log != bytes(8)
        else:
            roots = subprocess.run([users.tool("btrfs"), "inspect-internal", "dump-tree", "-t", "root", image], check=True, capture_output=True, text=True).stdout
            found += re.search(r"drop_progress key \([1-9]", roots) is not None
    env = dict(os.environ, PATH=os.environ["PATH"] + ":/usr/sbin:/sbin")
    with ThreadPoolExecutor(4) as pool:
        runs = list(pool.map(lambda c: subprocess.run([work / "fuzz", c], capture_output=True, text=True, env=env), copies))
        good = [i for i, r in enumerate(runs) if r.returncode == 0]
        mended = list(pool.map(lambda i: check_and_repair(work, images[i], repaired[i], seed + i), good))
        for i in sorted(set(range(count)) - set(good)):
            print(f"FAIL: {action} {i} ({' '.join(formats[i % len(formats)])}): {(runs[i].stdout + runs[i].stderr)[-1500:]}")
            check = Path(f"{copies[i]}.log")
            print(check.read_text()[:1500] if check.exists() else "")
        for i, trouble in zip(list(good), mended):
            if trouble:
                print(f"FAIL: fsck.btrfs, {action} {i} ({' '.join(formats[i % len(formats)])}): {trouble}")
                good.remove(i)
        a, b, c = [pool.submit(dumps, work, [kind[i] for i in good]) for kind in (images, copies, repaired)]
        failed = count - len(good)
        for i, linux, ours, after in zip(good, a.result(), b.result(), c.result()):
            files += len(linux)
            if linux != after:
                ours = after
            if linux == ours and linux:
                continue
            failed += 1
            print(f"FAIL: {action} {i} ({' '.join(formats[i % len(formats)])}) differs:")
            for line in sorted(set(linux) ^ set(ours))[:16]:
                print(" linux" if line in linux else " ours ", line)
    return failed, found, files


def main():
    seed = int(sys.argv[1]) if len(sys.argv) > 1 else 1
    count = int(sys.argv[2]) if len(sys.argv) > 2 else 12
    os.makedirs("build", exist_ok=True)
    with tempfile.TemporaryDirectory(dir="build", delete=not os.environ.get("KEEP")) as tmp, ThreadPoolExecutor(2) as pool:
        work = Path(tmp).resolve()
        list(pool.map(lambda name: subprocess.run(["c++", *FLAGS, f"tests/btrfs_{name}.cc", "-o", work / name], check=True), ("fuzz", "tools")))
        logs = pool.submit(compare, work, "fsync", seed, count, FORMATS)
        drops = pool.submit(compare, work, "drop", seed, 6, FORMATS[1:2])
        (failed, found, files), (drop_failed, drop_found, _) = logs.result(), drops.result()
    print(f"test-btrfs-log: {count + 6 - failed - drop_failed} passed, {failed + drop_failed} failed, {found} with a log and {files} files, {drop_found} of 6 within a removal")
    return failed + drop_failed != 0


if __name__ == "__main__":
    sys.exit(main())
