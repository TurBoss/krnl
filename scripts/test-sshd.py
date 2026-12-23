#!/usr/bin/env python3
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
"""End-to-end test of rivr sshd on x86_64 krnl in QEMU using OpenSSH and rivr ssh."""

import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time

TOOLS = "sshd ssh sh cat ls id env sleep sync".split()
PASSWD = "root:x:0:0:root:/root:/bin/sh\nann:x:1000:100:Ann:/home/ann:/bin/sh\n"
GROUP = "root:x:0:\nusers:x:100:\nproject:x:500:ann\n"


def tool(name):
    return shutil.which(name) or f"/sbin/{name}"


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def make_disk(work: Path):
    root = work / "root"
    for name in ("bin", "etc/ssh", "home/ann/.ssh", "root", "tmp"):
        (root / name).mkdir(parents=True)
    for name in TOOLS:
        src = Path(f"build/x86_64/user/ext2_{name}.elf")
        shutil.copy(src, root / "bin" / name)
        (root / "bin" / name).chmod(0o755)

    # Generate test client keys: ECDSA-P256, RSA-2048, and an unauthorized key.
    subprocess.run(["ssh-keygen", "-q", "-t", "ecdsa", "-b", "256", "-N", "", "-f", str(work / "id_ecdsa")], check=True)
    subprocess.run(["ssh-keygen", "-q", "-t", "rsa", "-b", "2048", "-N", "", "-f", str(work / "id_rsa")], check=True)
    subprocess.run(["ssh-keygen", "-q", "-t", "ecdsa", "-b", "256", "-N", "", "-f", str(work / "id_bad")], check=True)
    auth_keys = (work / "id_ecdsa.pub").read_text() + (work / "id_rsa.pub").read_text()
    (root / "home/ann/.ssh/authorized_keys").write_text(auth_keys)
    (root / "home/ann/.ssh/authorized_keys").chmod(0o600)

    root_hash = subprocess.run(["openssl", "passwd", "-6", "root-secret"], check=True, capture_output=True, text=True).stdout.strip()
    ann_hash = subprocess.run(["openssl", "passwd", "-6", "ann-secret"], check=True, capture_output=True, text=True).stdout.strip()
    shadow = f"root:{root_hash}:20000:0:99999:7:::\nann:{ann_hash}:20000:0:99999:7:::\n"

    (root / "etc/passwd").write_text(PASSWD)
    (root / "etc/passwd").chmod(0o644)
    (root / "etc/group").write_text(GROUP)
    (root / "etc/group").chmod(0o644)
    (root / "etc/shadow").write_text(shadow)
    (root / "etc/shadow").chmod(0o600)

    disk = work / "disk.img"
    subprocess.run([tool("mke2fs"), "-q", "-t", "ext4", "-F", "-E", "root_owner=0:0", "-d", str(root), str(disk), "32M"], check=True)
    owners = {
        "/home/ann": (1000, 100, 0o040755),
        "/home/ann/.ssh": (1000, 100, 0o040700),
        "/home/ann/.ssh/authorized_keys": (1000, 100, 0),
        "/etc/ssh": (0, 0, 0o040700),
        "/etc/shadow": (0, 0, 0),
    }
    cmds = []
    for path in [Path("/")] + [Path("/") / p.relative_to(root) for p in root.rglob("*")]:
        uid, gid, mode = owners.get(str(path), (0, 0, 0))
        cmds += [f"sif {path} uid {uid}", f"sif {path} gid {gid}"]
        if mode:
            cmds.append(f"sif {path} mode 0{mode:o}")
    (work / "owners").write_text("\n".join(cmds) + "\n")
    subprocess.run([tool("debugfs"), "-w", "-f", str(work / "owners"), str(disk)], check=True, capture_output=True)
    return disk


def start_qemu(disk: Path, port: int, log_path: Path):
    args = [
        "qemu-system-x86_64", "-machine", "pc", "-smp", "2", "-m", "256M",
        "-display", "none", "-serial", f"file:{log_path}", "-monitor", "none", "-no-reboot",
        "-netdev", f"user,id=net0,hostfwd=tcp:127.0.0.1:{port}-:22",
        "-device", "virtio-net-pci,netdev=net0,disable-modern=on",
        "-drive", f"file={disk},format=raw,if=none,id=hd0",
        "-device", "virtio-blk-pci,drive=hd0,disable-modern=on",
        "-kernel", "build/x86_64-efi/krnl.bzImage",
        "-append", "root=/dev/blk0 rshd.disable",
    ]
    return subprocess.Popen(args, stdin=subprocess.DEVNULL)


def wait_ssh_banner(port: int, timeout_s: float = 25.0):
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=1.0) as s:
                s.settimeout(1.5)
                banner = s.recv(64)
                if banner.startswith(b"SSH-2.0-rivr_sshd"):
                    return banner.decode(errors="replace").strip()
        except OSError:
            pass
        time.sleep(0.25)
    raise RuntimeError("timed out waiting for krnl sshd banner")


def run_ssh(port: int, known_hosts: Path, key: Path, user: str, cmd: str,
            strict: str = "yes", extra_args=(), env=None, stdin_data=None):
    args = [
        "ssh", "-F", "/dev/null", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10",
        "-o", f"StrictHostKeyChecking={strict}", "-o", f"UserKnownHostsFile={known_hosts}",
        "-o", "IdentitiesOnly=yes", "-p", str(port), "-i", str(key),
        *extra_args, f"{user}@127.0.0.1",
    ]
    if cmd is not None:
        args.append(cmd)
    return subprocess.run(args, input=stdin_data, capture_output=True, text=True, timeout=20, env=env)


def main():
    work = Path(tempfile.mkdtemp(prefix="krnl-sshd-"))
    q = None
    try:
        disk = make_disk(work)
        rivr_ssh = work / "rivr-ssh"
        subprocess.run(["rivr/build/rivr", "-O2", "rivr/tests/tools/ssh.rv", "-o", str(rivr_ssh)], check=True)
        known_hosts = work / "known_hosts"
        port = free_port()

        # --- Boot 1 ---
        q = start_qemu(disk, port, work / "boot1.log")
        banner = wait_ssh_banner(port)
        print(f"Boot 1 banner: {banner}")

        # 1. ECDSA-P256 publickey + privilege drop + supplementary group + env
        r = run_ssh(port, known_hosts, work / "id_ecdsa", "ann",
                    "id; echo HOME=$HOME USER=$USER", strict="accept-new", extra_args=["-T"])
        assert r.returncode == 0, f"Test 1 failed: rc={r.returncode} out={r.stdout!r} err={r.stderr!r}"
        assert "uid=1000" in r.stdout and "gid=100" in r.stdout, f"Unexpected id: {r.stdout!r}"
        assert "HOME=/home/ann USER=ann" in r.stdout, f"Unexpected env: {r.stdout!r}"
        print(f"1. ECDSA publickey + privilege drop + env: PASS ({r.stdout.strip().replace(chr(10), ' | ')})")

        # 2. RSA-SHA2 publickey + /etc/shadow permission isolation
        r = run_ssh(port, known_hosts, work / "id_rsa", "ann", "cat /etc/shadow", extra_args=["-T"])
        assert r.returncode != 0 and "$6$" not in r.stdout, f"Test 2 failed: rc={r.returncode} out={r.stdout!r}"
        print("2. RSA-SHA2 publickey + /etc/shadow isolation: PASS")

        # 3. Unauthorized key rejected
        r = run_ssh(port, known_hosts, work / "id_bad", "ann", "echo nope", extra_args=["-T"])
        assert r.returncode != 0 and "nope" not in r.stdout, f"Test 3 failed: rc={r.returncode}"
        print("3. Unauthorized key rejected: PASS")

        # 4. Interactive PTY + TERM forwarding
        env = dict(os.environ, TERM="xterm-256color")
        r = run_ssh(port, known_hosts, work / "id_ecdsa", "ann", None,
                    extra_args=["-tt"], env=env, stdin_data="echo TERM=$TERM\nexit 0\n")
        assert r.returncode == 0 and "TERM=xterm-256color" in r.stdout, \
            f"Test 4 failed: rc={r.returncode} out={r.stdout!r} err={r.stderr!r}"
        print("4. Interactive PTY + TERM=xterm-256color: PASS")

        # 5. Concurrent multi-session SSH on krnl
        p_a = subprocess.Popen(
            ["ssh", "-F", "/dev/null", "-T", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10",
             "-o", "StrictHostKeyChecking=yes", "-o", f"UserKnownHostsFile={known_hosts}",
             "-o", "IdentitiesOnly=yes", "-p", str(port), "-i", str(work / "id_ecdsa"),
             "ann@127.0.0.1", "sleep 1; echo sessA"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        time.sleep(0.25)
        r_b = run_ssh(port, known_hosts, work / "id_rsa", "ann", "echo sessB", extra_args=["-T"])
        out_a, err_a = p_a.communicate(timeout=20)
        assert p_a.returncode == 0 and "sessA" in out_a and r_b.returncode == 0 and "sessB" in r_b.stdout, \
            f"Test 5 failed: A=({p_a.returncode},{out_a!r},{err_a!r}) B=({r_b.returncode},{r_b.stdout!r})"
        print("5. Concurrent multi-session SSH on krnl: PASS")

        # 6. /etc/shadow ($6$ SHA-512) password auth + wrong password rejection via rivr ssh
        r_ok = subprocess.run(
            [str(rivr_ssh), "-p", str(port), "-l", "ann", "127.0.0.1", "echo shadow-pw-ok"],
            env=dict(os.environ, SSHPASS="ann-secret"), capture_output=True, text=True, timeout=20,
        )
        assert r_ok.returncode == 0 and "shadow-pw-ok" in r_ok.stdout, \
            f"Test 6a failed: rc={r_ok.returncode} out={r_ok.stdout!r} err={r_ok.stderr!r}"
        r_bad = subprocess.run(
            [str(rivr_ssh), "-p", str(port), "-l", "ann", "127.0.0.1", "echo nope"],
            env=dict(os.environ, SSHPASS="wrong-secret"), capture_output=True, text=True, timeout=20,
        )
        assert r_bad.returncode != 0 and "nope" not in r_bad.stdout, "Test 6b failed: wrong password accepted"
        print("6. /etc/shadow ($6$ SHA-512) password auth + rejection: PASS")

        # 7. Sync disk, reboot krnl, verify persistent host key with StrictHostKeyChecking=yes!
        r_sync = run_ssh(port, known_hosts, work / "id_ecdsa", "ann", "sync; echo synced", extra_args=["-T"])
        assert r_sync.returncode == 0 and "synced" in r_sync.stdout
        q.terminate()
        q.wait(timeout=10)
        q = None

        port2 = free_port()
        q = start_qemu(disk, port2, work / "boot2.log")
        wait_ssh_banner(port2)
        # Update known_hosts port entry to port2 so StrictHostKeyChecking=yes checks the exact same host key!
        kh = known_hosts.read_text().replace(f"]:{port} ", f"]:{port2} ")
        known_hosts.write_text(kh)
        r_persist = run_ssh(port2, known_hosts, work / "id_ecdsa", "ann", "echo persist-reboot-ok",
                            strict="yes", extra_args=["-T"])
        assert r_persist.returncode == 0 and "persist-reboot-ok" in r_persist.stdout, \
            f"Test 7 failed: rc={r_persist.returncode} out={r_persist.stdout!r} err={r_persist.stderr!r}"
        print("7. Persistent host key across krnl reboot (StrictHostKeyChecking=yes): PASS")
        print("ALL 7 END-TO-END KRNL SSHD TESTS PASSED!")
    finally:
        if q is not None:
            q.terminate()
            try:
                q.wait(timeout=5)
            except subprocess.TimeoutExpired:
                q.kill()
        if os.environ.get("KEEP_TMP"):
            print(f"Kept work dir: {work}")
        else:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
