#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Test the real-mode VBE handoff of an INTERACTIVE=1 x86_64 bzImage."""
import argparse
import os
import re
import select
import subprocess
import time


def boot(image, options):
    cmd = ["qemu-system-x86_64", "-m", "320", "-smp", "2", "-vga", "std",
           "-display", "none", "-monitor", "none", "-serial", "stdio",
           "-no-reboot", "-kernel", image, "-append", options]
    with subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as proc:
        output = bytearray()
        deadline = time.monotonic() + 30
        try:
            while b"krnl$ " not in output:
                timeout = deadline - time.monotonic()
                if timeout <= 0 or not select.select([proc.stdout], [], [], timeout)[0]:
                    raise TimeoutError(f"Boot timed out with {options!r}")
                data = os.read(proc.stdout.fileno(), 8192)
                if not data:
                    raise RuntimeError(output.decode(errors="replace"))
                output.extend(data)
        finally:
            proc.terminate()
    match = re.search(rb"\[hal\] vbe framebuffer at \S+ (\d+x\d+) pitch=(\d+)", output)
    return match.groups() if match else None


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", nargs="?", default="build/x86_64-efi/krnl.bzImage")
    args = parser.parse_args()
    for options, expected in [
        ("vbe=1", (b"1024x768", b"4096")),
        ("quiet vbe=1920x1080 test", (b"1920x1080", b"7680")),
        ("vbe=800x600", (b"800x600", b"3200")),
        ("vbe=1234x567", (b"1024x768", b"4096")),
        ("novbe=1", None),
        ("vbe=1920x", None),
    ]:
        actual = boot(args.image, options)
        if actual != expected:
            raise SystemExit(f"{options}: expected {expected}, got {actual}")
        print("PASS", options, flush=True)
