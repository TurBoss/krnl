#!/usr/bin/env python3
# Build a Piglit ext2 disk image and run Piglit tests on krnl under headless QEMU VirGL.
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only

import argparse
import json
import os
import re
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import time

DEFAULT_SHADER_TESTS = [
    "tests/spec/glsl-1.10/execution/and-operator-short-circuit.shader_test",
    "tests/spec/glsl-1.10/execution/chained-assignment.shader_test",
    "tests/spec/glsl-1.10/execution/cmod-cmp-to-add-e.shader_test",
    "tests/spec/glsl-1.10/execution/cmod-cmp-to-add-g.shader_test",
    "tests/spec/glsl-1.10/execution/cmod-cmp-to-add-ge.shader_test",
    "tests/spec/glsl-1.10/execution/cmod-cmp-to-add-l.shader_test",
    "tests/spec/glsl-1.10/execution/cmod-cmp-to-add-le.shader_test",
    "tests/spec/glsl-1.10/execution/cmod-cmp-to-add-ne.shader_test",
    "tests/spec/glsl-1.10/execution/fs-bool-less-compare-false.shader_test",
    "tests/spec/glsl-1.10/execution/fs-bool-less-compare-true.shader_test",
    "tests/spec/glsl-1.10/execution/vs-float-main-return.shader_test",
    "tests/spec/glsl-1.10/execution/fs-loop-bounds-unrolled.shader_test",
]


def find_ovmf():
    for cand in (
        os.environ.get("OVMF"),
        "/usr/share/qemu/edk2-x86_64-code.fd",
        "/usr/share/edk2/ovmf/OVMF_CODE.fd",
        "/usr/share/OVMF/OVMF_CODE.fd",
    ):
        if cand and os.path.exists(cand):
            return cand
    raise RuntimeError("OVMF firmware not found (set OVMF env var)")


def build_piglit_disk(krnl_root, piglit_src, piglit_bin_dir, shader_tests, disk_path, wanted_bins=None):
    base_root = os.path.join(krnl_root, "build", "x86_64", "image", "ext2root")
    if not os.path.isdir(base_root):
        raise RuntimeError(f"Missing {base_root}; build krnl first (make ARCH=x86_64 DISK_IMG=build/test-disk.img build/test-disk.img)")

    with tempfile.TemporaryDirectory(prefix="krnl_piglit_root_") as tmpdir:
        root = os.path.join(tmpdir, "root")
        shutil.copytree(base_root, root)
        pbin = os.path.join(root, "piglit", "bin")
        os.makedirs(pbin, exist_ok=True)

        bins = []
        for name in sorted(os.listdir(piglit_bin_dir)):
            if wanted_bins is not None and name not in wanted_bins:
                continue
            src = os.path.join(piglit_bin_dir, name)
            if os.path.isfile(src):
                dst = os.path.join(pbin, name)
                shutil.copy2(src, dst)
                subprocess.run(["llvm-strip", "--strip-debug", dst], check=False)
                bins.append(name)

        copied_shaders = []
        for rel in shader_tests:
            src = os.path.join(piglit_src, rel)
            if os.path.isfile(src):
                dst = os.path.join(root, "piglit", rel)
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                shutil.copy2(src, dst)
                copied_shaders.append("/piglit/" + rel)

        total_bytes = 0
        for dirpath, _, filenames in os.walk(root):
            for fn in filenames:
                total_bytes += os.path.getsize(os.path.join(dirpath, fn))
        size_mib = max(16, int((total_bytes * 1.35) // (1024 * 1024)) + 16)

        ext2_img = os.path.join(tmpdir, "ext2.img")
        subprocess.run(
            ["/sbin/mke2fs", "-q", "-t", "ext2", "-b", "1024", "-O", "none,filetype", "-F",
             "-d", root, ext2_img, f"{size_mib}M"],
            check=True,
        )

        # Create MBR disk image with ext2 at LBA 2048
        total_bytes = (size_mib + 2) * 1024 * 1024
        with open(disk_path, "wb") as f:
            f.truncate(total_bytes)
            with open(ext2_img, "rb") as ef:
                f.seek(2048 * 512)
                shutil.copyfileobj(ef, f)
            f.seek(446)
            p1 = struct.pack("<BBBBBBBBII", 0, 0, 0, 0, 0x7F, 0, 0, 0, 64, 1984)
            p2 = struct.pack("<BBBBBBBBII", 0, 0, 0, 0, 0x83, 0, 0, 0, 2048, 2048 * size_mib)
            f.write(p1 + p2 + bytes(32) + b"\x55\xaa")

    return bins, copied_shaders


def read_until(proc, marker, timeout_s=15.0):
    buf = bytearray()
    fd = proc.stdout.fileno()
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        rem = max(0.05, deadline - time.monotonic())
        r, _, _ = select.select([fd], [], [], min(rem, 0.25))
        if r:
            chunk = os.read(fd, 8192)
            if not chunk:
                break
            buf.extend(chunk)
            if marker.encode() in buf:
                return buf.decode("utf-8", errors="replace"), True
    return buf.decode("utf-8", errors="replace"), False


def main():
    ap = argparse.ArgumentParser(description="Run Piglit tests on krnl under headless QEMU VirGL")
    ap.add_argument("--krnl-root", default=os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))
    ap.add_argument("--piglit-src", default="/home/ai/src/krnl/piglit.git")
    ap.add_argument("--test", action="append", help="Specific test binary name or .shader_test path to run")
    ap.add_argument("--timeout", type=float, default=20.0, help="Per-test timeout in seconds")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()

    piglit_bin_dir = os.path.join(args.krnl_root, "build", "x86_64", "piglit", "bin")
    if not os.path.isdir(piglit_bin_dir):
        sys.exit(f"No built Piglit binaries in {piglit_bin_dir}; run scripts/build-piglit.sh first.")

    shader_tests = DEFAULT_SHADER_TESTS
    if args.test:
        extra_shaders = [t for t in args.test if t.endswith(".shader_test")]
        if extra_shaders:
            shader_tests = extra_shaders

    wanted_bins = None
    if args.test:
        wanted_bins = set()
        for t in args.test:
            if t.endswith(".shader_test"):
                wanted_bins.add("shader_runner")
            else:
                wanted_bins.add(t)

    disk_path = os.path.join(args.krnl_root, "build", "piglit-disk.img")
    bins, copied_shaders = build_piglit_disk(
        args.krnl_root, args.piglit_src, piglit_bin_dir, shader_tests, disk_path, wanted_bins=wanted_bins
    )

    commands = []
    if args.test:
        for t in args.test:
            if t.endswith(".shader_test"):
                p = t if t.startswith("/ext2/piglit/") else "/ext2/piglit/" + t.lstrip("/")
                commands.append((os.path.basename(t), f"/ext2/piglit/bin/shader_runner {p} -auto"))
            else:
                commands.append((t, f"/ext2/piglit/bin/{t} -auto"))
    else:
        for b in bins:
            if b == "shader_runner":
                continue
            commands.append((b, f"/ext2/piglit/bin/{b} -auto"))
        if "shader_runner" in bins:
            for s in copied_shaders:
                commands.append((os.path.basename(s), f"/ext2/piglit/bin/shader_runner /ext2{s} -auto"))

    ovmf = find_ovmf()
    esp_dir = os.path.join(args.krnl_root, "build", "x86_64-efi", "esp")
    nvvars = os.path.join(esp_dir, "NvVars")
    if os.path.exists(nvvars):
        os.unlink(nvvars)

    env = os.environ.copy()
    env.setdefault("LIBGL_DRIVERS_PATH", "/usr/lib64/dri")
    env.setdefault("LIBGL_ALWAYS_SOFTWARE", "1")
    env.setdefault("GALLIUM_DRIVER", "llvmpipe")

    qemu_cmd = [
        "qemu-system-x86_64", "-machine", "pc", "-smp", "2", "-no-reboot", "-m", "512M",
        "-drive", f"if=pflash,format=raw,readonly=on,file={ovmf}",
        "-drive", f"file={disk_path},format=raw,if=ide",
        "-drive", f"format=raw,file=fat:rw:{esp_dir},if=ide",
        "-display", "egl-headless", "-vga", "none",
        "-device", "virtio-vga-gl,id=gpu0",
        "-serial", "stdio", "-monitor", "none",
    ]

    proc = subprocess.Popen(
        qemu_cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        env=env, bufsize=0,
    )

    results = {"pass": [], "fail": [], "skip": [], "warn": [], "crash": []}
    try:
        boot_out, ok = read_until(proc, "krnl$ ", timeout_s=20.0)
        if args.verbose or not ok:
            print(boot_out)
        if not ok:
            sys.exit("ERROR: timed out waiting for krnl shell prompt")

        # Start gpu-srv (VirtIO-GPU VirGL)
        proc.stdin.write(b"echo start gpu-srv > /proc/svc\n")
        proc.stdin.flush()
        srv_out, _ = read_until(proc, "krnl$ ", timeout_s=10.0)
        time.sleep(1.5)
        if args.verbose:
            print(srv_out)

        piglit_re = re.compile(r'PIGLIT:\s*(\{.*\})')
        for idx, (label, cmd) in enumerate(commands):
            marker = f"__PIGLIT_DONE_{idx}__"
            proc.stdin.write(f"{cmd}\n".encode())
            proc.stdin.flush()
            out, done = read_until(proc, "krnl$ ", timeout_s=args.timeout)
            status = "crash" if not done else "unknown"
            for m in piglit_re.finditer(out):
                try:
                    data = json.loads(m.group(1))
                    if "result" in data:
                        status = data["result"]
                except json.JSONDecodeError:
                    pass
            if status not in results:
                status = "crash"
            results[status].append(label)
            print(f"[{status.upper():5s}] {label}")
            if args.verbose or status in ("fail", "crash"):
                for line in out.splitlines():
                    if marker not in line and line.strip():
                        print(f"    {line}")
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()

    print("\n=== Piglit Summary ===")
    for k in ("pass", "fail", "skip", "warn", "crash"):
        print(f"  {k:5s}: {len(results[k])}")
    return 0 if not results["fail"] and not results["crash"] else 1


if __name__ == "__main__":
    sys.exit(main())
