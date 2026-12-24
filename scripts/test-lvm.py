#!/usr/bin/env python3
# Logical volumes with missing, returned and failing disks: volumes made by Linux, used by blk-srv, and checked by Linux again
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
#
#   LVM=<static lvm> DMSETUP=<static dmsetup> scripts/test-lvm.py [host [runs]] [krnl]
#   host: tests/host/lvm-test/raid_test on images. krnl: a guest with USB disks that are pulled, after make ARCH=x86_64 INTERACTIVE=1
#   Needs KVM and a kernel with its modules in /lib/modules/$(uname -r). Without arguments: both.

import importlib, os, platform, re, select, shutil, socket, subprocess, sys, tempfile, time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'scripts'))
modules_in_order = importlib.import_module('test-readonly-links').modules_in_order
MODULES = ['dm_mod', 'dm_raid', 'raid1', 'raid456', 'dm_mirror', 'virtio_blk', 'virtio_pci']
WORK = ROOT / 'objs/lvm-test'
MIB = 1 << 20


def linux(commands, disks, timeout=90):
    """What a Linux guest with these disks prints for the lines of commands"""
    with tempfile.TemporaryDirectory(prefix='guest-', dir=WORK) as name:
        root = Path(name, 'root')
        root.mkdir()
        shutil.copy(WORK / 'linux-lvm', root / 'init')
        for variable, program in ('LVM', 'lvm'), ('DMSETUP', 'dmsetup'):
            if not os.environ.get(variable):
                sys.exit(f'{variable} has to name a static {program}')
            shutil.copy(os.environ[variable], root / program)
        for i, module in enumerate(modules_in_order(MODULES)):
            shutil.copy(module, root / f'{i}.ko')
        (root / 'commands').write_text(commands)
        names = '\n'.join(p.name for p in root.iterdir())
        with open(Path(name, 'initrd'), 'wb') as out:
            subprocess.run(['cpio', '-o', '-H', 'newc', '--quiet'], input=names.encode(), stdout=out, cwd=root, check=True)
        command = ['qemu-system-x86_64', '-nodefaults', '-display', 'none', '-serial', 'stdio', '-no-reboot', '-m', '512M', '-smp', '2', '-accel', 'kvm',
                   '-cpu', 'host', '-kernel', f'/boot/vmlinuz-{platform.release()}', '-initrd', f'{name}/initrd', '-append', 'console=ttyS0 loglevel=4 panic=-1']
        for i, disk in enumerate(disks):
            command += ['-drive', f'file={disk},format=raw,if=none,id=v{i}', '-device', f'virtio-blk-pci,drive=v{i}']
        out = subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True, text=True, errors='replace', timeout=timeout).stdout.replace('\r', '')
    if 'commands: done' not in out and 'crash' not in commands:
        raise RuntimeError(f'the Linux guest did not finish:\n{out[-3000:]}')
    return out[out.find('$ '):]


def empty_disks(directory, count, size):
    directory.mkdir(parents=True, exist_ok=True)
    disks = [directory / f'd{i}.img' for i in range(count)]
    for disk in disks:
        disk.unlink(missing_ok=True)
        disk.touch()
        os.truncate(disk, size)
    return disks


def make_raid(directory):
    """raid1 with two and three legs, raid5 with three and four, one linear volume"""
    disks = empty_disks(directory, 4, 32 * MIB)
    new = '/lvm lvcreate -y --regionsize 256K -n'
    out = linux(f'''/lvm pvcreate /dev/vda /dev/vdb /dev/vdc /dev/vdd
/lvm vgcreate -s 1M vg /dev/vda /dev/vdb /dev/vdc /dev/vdd
{new} r1 --type raid1 -m1 -L 4M vg /dev/vda /dev/vdb
{new} r3 --type raid1 -m2 -L 2M vg /dev/vda /dev/vdb /dev/vdc
{new} r5 --type raid5 -i2 -L 8M vg /dev/vda /dev/vdb /dev/vdc
{new} r4 --type raid5 -i3 -I 16K -L 6M vg /dev/vda /dev/vdb /dev/vdc /dev/vdd
/lvm lvcreate -y -n lin -L 2M vg /dev/vdd
sleep 1
fill /dev/vg/r1 1
fill /dev/vg/r3 2
fill /dev/vg/r5 3
fill /dev/vg/r4 4
fill /dev/vg/lin 5
sleep 6
/lvm vgchange -an vg
''', disks)
    if 'exit status' in out:
        raise RuntimeError(out)
    return disks


def make_mirror(directory):
    """The older type mirror, with a log on disk and with one in memory"""
    disks = empty_disks(directory, 3, 16 * MIB)
    out = linux('''/lvm pvcreate /dev/vda /dev/vdb /dev/vdc
/lvm vgcreate -s 1M old /dev/vda /dev/vdb /dev/vdc
/lvm lvcreate -y -n mi --type mirror -m1 --mirrorlog disk --regionsize 256K -L 4M old /dev/vda /dev/vdb /dev/vdc
/lvm lvcreate -y -n co --type mirror -m1 --mirrorlog core --regionsize 256K -L 2M old /dev/vda /dev/vdb
/lvm lvcreate -y -n ra --type raid1 -m1 --regionsize 256K -L 2M old /dev/vda /dev/vdb
sleep 1
fill /dev/old/mi 1
fill /dev/old/co 2
fill /dev/old/ra 3
sleep 6
/lvm vgchange -an old
''', disks)
    if 'exit status' in out:
        raise RuntimeError(out)
    return disks


def run_random(images, directory, seed, steps, end):
    """Hashes of the volumes that were left on copies of the images"""
    directory.mkdir(parents=True, exist_ok=True)
    disks = [Path(shutil.copy(image, directory)) for image in images]
    run = subprocess.run([WORK / 'raid_test', str(seed), str(steps), end, *disks], capture_output=True, text=True)
    if run.returncode:
        raise RuntimeError(f'raid_test, seed {seed}, {steps} steps, {end}:\n{run.stdout[-2000:]}{run.stderr[-2000:]}')
    return disks, {name.replace('-', '/', 1): (hash_, state) for name, hash_, state in re.findall(r'^volume lvm:(\S+) (\w+) (.*)$', run.stdout, re.M)}


def dumps(out):
    return {name: hash_ for name, hash_ in re.findall(r'^dump /dev/(\S+): .* 0 unreadable, hash (\w+)$', out, re.M)}


def check_raid(images, seed):
    """Linux has to read the same, to bring the disk that was left behind up to date, and to find no differences between the legs"""
    end = ['clean', 'crash', 'degraded:0', 'degraded:1', 'degraded:2', 'degraded:3'][seed % 6]
    with tempfile.TemporaryDirectory(prefix='raid-', dir=WORK) as name:
        disks, volumes = run_random(images, Path(name), seed, 1500, end)
        raids = [v for v in volumes if v != 'vg/lin']
        out = linux('/lvm vgchange -ay vg\n' + ''.join(f'dump /dev/{v} 0\n' for v in volumes) + 'sleep 3\n' +
                    ''.join(f'/lvm lvchange --syncaction check {v}\n' for v in raids) + 'sleep 3\n' +
                    '/lvm lvs --noheadings --separator : -o vg_name,name,sync_percent,raid_sync_action,raid_mismatch_count vg\n' +
                    ''.join(f'dump /dev/{v} 0\n' for v in volumes) + '/lvm vgchange -an vg\n', disks)
    halves = out.split('--noheadings')
    failed = []
    for when, text in ('at once', halves[0]), ('when complete', halves[1]):
        found = dumps(text)
        failed += [f'{v} differs {when}' for v in volumes if found.get(v) != volumes[v][0]]
    for v in raids:
        if f"{v.replace('/', ':')}:100.00:idle:0" not in out:
            failed.append(f'{v} is not complete')
    return f'seed {seed} {end}: {", ".join(failed) if failed else "ok"}', failed and out


def check_mirror(images, seed):
    """Linux has to call the disk missing that was left out, and to find the data on the other"""
    with tempfile.TemporaryDirectory(prefix='mirror-', dir=WORK) as name:
        disks, volumes = run_random(images, Path(name), seed, 300, 'mirror')
        left_out = any('missing' in state for _, state in volumes.values())
        repair = ''.join(f'/lvm lvconvert -y --repair {v}\n' for v in volumes) + '/lvm vgreduce --removemissing --force old\n'
        out = linux('/lvm pvs --noheadings -o name,attr\n' + (repair if left_out else '') + '/lvm vgchange -ay old\nsleep 2\n' +
                    ''.join(f'dump /dev/{v} 0\n' for v in volumes) + '/lvm lvs -a -o name,attr,copy_percent,devices old\n/lvm vgchange -an old\n', disks)
    found = dumps(out)
    failed = [f'{v} differs' for v in volumes if found.get(v) != volumes[v][0]]
    if left_out and not re.search(r'^ +/dev/vd\w +\S*m\S*', out, re.M):
        failed.append('no disk is called missing')
    return f'seed {seed} mirror: {", ".join(failed) if failed else "ok"}', failed and out


PROMPT = b'$ \x1b[K'


class Guest:
    """krnl with the disks d0, d1 ... on USB; those in `without` are not plugged in yet"""

    def __init__(self, disks, directory, without=()):
        self.names = [f'd{i}' for i in range(len(disks))]
        monitor = f'{directory}/monitor'
        command = ['qemu-system-x86_64', '-machine', 'pc', '-smp', '2', '-no-reboot', '-m', '512M', '-display', 'none', '-serial', 'stdio',
                   *(['-accel', 'kvm', '-cpu', 'host'] if os.access('/dev/kvm', os.W_OK) else []),
                   '-drive', f"if=pflash,format=raw,readonly=on,file={os.environ.get('OVMF', '/usr/share/qemu/edk2-x86_64-code.fd')}",
                   '-drive', f'file={ROOT}/objs/disk.img,format=raw,if=none,id=root,snapshot=on', '-device', 'virtio-blk-pci,drive=root,disable-modern=on',
                   '-device', 'qemu-xhci,id=usb,p2=8,p3=8', '-monitor', f'unix:{monitor},server=on,wait=off',
                   '-drive', f'format=raw,file=fat:rw:{ROOT}/build/x86_64-efi/esp', '-kernel', f'{ROOT}/build/x86_64-efi/esp/EFI/BOOT/BOOTX64.EFI', '-append', 'root=/dev/blk0p2']
        for name, disk in zip(self.names, disks):
            command += ['-blockdev', f'driver=file,filename={disk},node-name={name}file', '-blockdev', f'driver=raw,file={name}file,node-name={name}']
            if name not in without:
                command += ['-device', f'usb-storage,id=usb{name},bus=usb.0,drive={name}']
        self.qemu = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.log = ''
        if PROMPT.decode() not in self.until_prompt(120):
            self.power_off()
            raise RuntimeError(f'no shell prompt\n{self.log[-3000:]}')
        self.monitor = socket.socket(socket.AF_UNIX)
        self.monitor.connect(monitor)

    def until_prompt(self, seconds):
        out, end = b'', time.time() + seconds
        while PROMPT not in out and time.time() < end:
            if select.select([self.qemu.stdout], [], [], 0.2)[0]:
                data = os.read(self.qemu.stdout.fileno(), 65536)
                if not data:
                    break
                out += data
        text = out.decode(errors='replace').replace('\r', '')
        self.log += text
        return text

    def run(self, command, seconds=60):
        self.start(command)
        return self.until_prompt(seconds)

    def good(self, command, seconds=60):
        """Whether it ends with status 0; the line that is typed does not count"""
        out = self.run(command + ' && echo go""od', seconds)
        if re.search(r'^good$', out, re.M):
            return True
        print(f'  {out.strip()}')
        return False

    def mount(self, volume):
        return self.good(f'mkdir -p /tmp/{volume} && echo mount /dev/mapper/vg-{volume} /tmp/{volume} rw > /proc/svc') and \
            self.wait_for('cat /proc/mounts', rf'ext2-srv /tmp/{volume} ext2 rw', seconds=20)

    def start(self, command):
        self.qemu.stdin.write(command.encode() + b'\r')
        self.qemu.stdin.flush()

    def wait_for(self, command, *texts, seconds=60):
        end, out = time.time() + seconds, ''
        while time.time() < end:
            out = self.run(command)
            if all(re.search(t, out) for t in texts):
                return True
            time.sleep(0.5)
        print(f'  {command}: {out.strip()}')
        return False

    def hmp(self, command):
        self.monitor.sendall(command.encode() + b'\n')
        time.sleep(0.3)

    def pull(self, name):
        self.hmp(f'device_del usb{name}')

    def plug(self, name):
        self.hmp(f'device_add usb-storage,id=usb{name},bus=usb.0,drive={name}')

    def number(self, volume):
        found = re.search(rf'(blk\d+)=lvm:{volume}\b', self.run('cat /dev/blk0.ctl'))
        return found[1] if found else None

    def power_off(self):
        self.qemu.kill()
        self.qemu.wait()


def check_krnl():
    """Mounted volumes on USB disks that are pulled while files are written, and come back"""
    failed = []

    def check(what, ok):
        print(f'  {what}: {"ok" if ok else "FAIL"}')
        if not ok:
            failed.append(what)

    with tempfile.TemporaryDirectory(prefix='krnl-', dir=WORK) as name:
        directory = Path(name)
        disks = make_raid(directory)
        systems = []
        size = {'r1': 384 * 1024, 'r5': 1024 * 1024}
        for mib in 4, 8:
            systems.append(directory / f'ext4-{mib}.img')
            subprocess.run(['/sbin/mke2fs', '-q', '-F', '-t', 'ext4', systems[-1], f'{mib}M'], check=True)
        linux('/lvm vgchange -ay vg\ncopy /dev/vde /dev/vg/r1\ncopy /dev/vdf /dev/vg/r5\nsleep 6\n/lvm vgchange -an vg\n', disks + systems)
        guest = Guest(disks, directory)
        try:
            volumes = 'cat /dev/blk0.ctl'
            check('all volumes at boot', guest.wait_for(volumes, *(f'lvm:vg-{v}' for v in ('r1', 'r3', 'r5', 'r4', 'lin'))))
            number = {v: guest.number(f'vg-{v}') for v in ('r1', 'r5', 'r4', 'lin')}

            def state(volume, *texts, seconds=60):
                return guest.wait_for(f'cat /dev/{number[volume]}.parts', *texts, seconds=seconds)

            check('complete', state('r1', 'raid=raid1 state=complete') and state('r5', 'raid=raid5 state=complete'))
            check('mounted', guest.mount('r1') and guest.mount('r5'))
            check('first files', guest.good(f'head -c {size["r1"]} /dev/urandom > /tmp/a && head -c {size["r5"]} /dev/urandom > /tmp/b && cp /tmp/a /tmp/r1/first && cp /tmp/b /tmp/r5/first && sync'))

            guest.start('for i in 1 2 3 4 5 6 7 8 9 10 11 12; do cp /tmp/a /tmp/r1/f$i || echo lost r1; cp /tmp/b /tmp/r5/second || echo lost r5; sync || echo lost sync; rm /tmp/r1/f$i; echo round $i; done; cp /tmp/a /tmp/r1/second && echo go""od')
            time.sleep(0.4)
            guest.pull('d1')
            out = guest.until_prompt(120)
            pulled, last = out.find('usb-msc removed'), out.find('round 12\n')
            check('writes go on when a disk is pulled', 0 <= pulled < last and re.search(r'^good$', out, re.M) and not re.search(r'^(lost|cp:|sync:|rm:)', out, re.M))
            if failed:
                print(out)
            check('degraded', state('r1', 'state=degraded', 'leg1=missing') and state('r5', 'state=degraded', 'leg1=missing'))
            check('same numbers', all(guest.number(f'vg-{v}') == n for v, n in number.items()))
            same = 'cmp /tmp/a /tmp/r1/first && cmp /tmp/a /tmp/r1/second && cmp /tmp/b /tmp/r5/first && cmp /tmp/b /tmp/r5/second'
            check('data without the disk', guest.good(same))

            guest.plug('d1')
            check('complete again', state('r1', 'state=complete', '(?!.*sync=)') and state('r5', 'state=complete') and state('r4', 'state=complete'))
            check('data with the disk', guest.good(same))

            guest.pull('d3')
            check('a linear volume ends with its disk', guest.wait_for(f'dd if=/dev/{number["lin"]} of=/tmp/x bs=512 count=1', 'No such file'))
            check('others go on', state('r4', 'leg3=missing') and state('r1', 'state=complete') and state('r5', 'state=complete'))
            guest.plug('d3')
            check('it is back with its disk', guest.wait_for(volumes, 'lvm:vg-lin'))

            guest.pull('d0')
            check('another disk is pulled', state('r1', 'leg0=missing') and state('r5', 'leg0=missing'))
            check('files without it', guest.good('cp /tmp/b /tmp/r5/third && cp /tmp/a /tmp/r1/third && sync'))
        finally:
            guest.power_off()

        guest = Guest(disks, directory, without=['d0'])
        try:
            check('start without the disk', guest.wait_for(volumes, 'lvm:vg-r1', 'lvm:vg-r5'))
            number = {v: guest.number(f'vg-{v}') for v in ('r1', 'r5')}
            check('mounted without the disk', guest.mount('r1') and guest.mount('r5'))
            check('files are there', guest.good('test -s /tmp/r1/third && cmp /tmp/r1/first /tmp/r1/third && test -s /tmp/r5/third && cmp /tmp/r5/first /tmp/r5/third'))
            check('more files', guest.good('cp /tmp/r1/first /tmp/r1/fourth && cp /tmp/r5/first /tmp/r5/fourth && sync'))
        finally:
            guest.power_off()

        # The disk that was away is there again, and Linux has to see that it is out of date.
        for image in systems:
            os.truncate(image, 0)
            os.truncate(image, int(image.stem.split('-')[1]) * MIB)
        raids = 'r1', 'r3', 'r5', 'r4'
        out = linux('/lvm vgchange -ay vg\ncopy /dev/vg/r1 /dev/vde\ncopy /dev/vg/r5 /dev/vdf\nsleep 3\n' + ''.join(f'/lvm lvchange --syncaction check vg/{v}\n' for v in raids) +
                    'sleep 3\n/lvm lvs --noheadings --separator : -o vg_name,name,sync_percent,raid_sync_action,raid_mismatch_count vg\n/lvm vgchange -an vg\n', disks + systems)
        for v in raids:
            check(f'Linux: {v} complete, no differences', f'vg:{v}:100.00:idle:0' in out)
        for image, volume in zip(systems, ('r1', 'r5')):
            subprocess.run(['/sbin/e2fsck', '-p', image], stdout=subprocess.DEVNULL)  # the journal
            fsck = subprocess.run(['/sbin/e2fsck', '-fn', image], capture_output=True, text=True)
            check(f'e2fsck: {volume}', fsck.returncode == 0)
            files = [subprocess.run(['/sbin/debugfs', '-R', f'cat /{f}', image], capture_output=True).stdout for f in ('first', 'second', 'third', 'fourth')]
            check(f'files on {volume}', len(files[0]) == size[volume] and files.count(files[0]) == 4)
        if failed:
            print(out)
    print(f'{"FAIL" if failed else "PASS"} (LVM in krnl)', *failed, sep=': ' if failed else ' ')
    return not failed


def check_host(runs):
    subprocess.run([ROOT / 'tests/host/lvm-test/build.sh'], check=True)
    ok = True
    images = {'raid': make_raid(WORK / 'raid'), 'mirror': make_mirror(WORK / 'mirror')}
    for kind, steps, end in ('raid', 3000, 'clean'), ('mirror', 600, 'mirror'):
        good = 0
        for seed in range(runs * 8):
            with tempfile.TemporaryDirectory(prefix='run-', dir=WORK) as name:
                try:
                    run_random(images[kind], Path(name), seed, steps, end)
                    good += 1
                except RuntimeError as e:
                    print(e)
        print(f'{"PASS" if good == runs * 8 else "FAIL"} (LVM {kind}, random faults): {good} of {runs * 8} runs')
        ok &= good == runs * 8
    for kind in images:
        with tempfile.TemporaryDirectory(prefix='apart-', dir=WORK) as name:
            try:
                run_random(images[kind], Path(name), 1, 0, 'apart')
                print(f'PASS (LVM {kind}, each leg used without the other)')
            except RuntimeError as e:
                print(f'{e}\nFAIL (LVM {kind}, each leg used without the other)')
                ok = False
    for kind, judge, count in ('raid', check_raid, runs), ('mirror', check_mirror, (runs + 1) // 2):
        lines = []
        for seed in range(count):
            line, out = judge(images[kind], seed)
            lines.append(line.endswith(': ok'))
            print(f'  {line}')
            if out:
                print(out)
        print(f'{"PASS" if all(lines) else "FAIL"} (LVM {kind}, checked by Linux): {sum(lines)} of {count} runs')
        ok &= all(lines)
    return ok


def main():
    WORK.mkdir(parents=True, exist_ok=True)
    subprocess.run(['cc', '-O2', '-Wall', '-static', '-o', WORK / 'linux-lvm', ROOT / 'scripts/linux-lvm.c'], check=True)
    runs = next((int(a) for a in sys.argv[1:] if a.isdigit()), 6)
    ok = True
    if 'krnl' in sys.argv or 'host' not in sys.argv:
        ok &= check_krnl()
    if 'host' in sys.argv or 'krnl' not in sys.argv:
        ok &= check_host(runs)
    return ok


if __name__ == '__main__':
    sys.exit(not main())
