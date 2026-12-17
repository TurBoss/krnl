#!/usr/bin/env python3
# Plugs and unplugs USB disks in QEMU and checks partitions, data and writing back
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
#
#   make ARCH=x86_64 INTERACTIVE=1 && make ARCH=x86_64 DISK_IMG=objs/disk.img objs/disk.img
#   scripts/test-usb-hotplug.py [xhci|ehci|uhci]-[uas|msc|hub]...     (default: all that QEMU can do)

import os, select, socket, subprocess, sys, tempfile, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OVMF = os.environ.get('OVMF', '/usr/share/qemu/edk2-x86_64-code.fd')
DISK = f'{ROOT}/objs/disk.img'  # its partitions are those of the disk that is plugged in as well
CONTROLLERS = {'xhci': 'qemu-xhci', 'ehci': 'usb-ehci', 'uhci': 'piix3-usb-uhci'}
ALL = ['xhci-uas', 'xhci-msc', 'xhci-hub', 'ehci-uas', 'ehci-msc', 'uhci-msc']
PROMPT = b'krnl$ '


class Guest:
    def __init__(self, controller, kind, image, directory):
        monitor = f'{directory}/monitor'
        hub = ['-device', 'usb-hub,id=hub,bus=usb.0,port=1'] if kind == 'hub' else []
        self.kind = kind
        self.qemu = subprocess.Popen([
            'qemu-system-x86_64', '-machine', 'pc', '-smp', '2', '-no-reboot', '-m', '256M', '-display', 'none', '-serial', 'stdio',
            '-drive', f'if=pflash,format=raw,readonly=on,file={OVMF}',
            '-drive', f'file={DISK},format=raw,if=none,id=hd0,snapshot=on', '-device', 'virtio-blk-pci,drive=hd0,disable-modern=on',
            '-blockdev', f'driver=file,filename={image},node-name=file1', '-blockdev', 'driver=raw,file=file1,node-name=hd1',
            '-device', f'{CONTROLLERS[controller]},id=usb', *hub, '-monitor', f'unix:{monitor},server=on,wait=off',
            '-drive', f'format=raw,file=fat:rw:{ROOT}/build/x86_64-efi/esp'],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if PROMPT.decode() not in self.until_prompt(90):
            raise RuntimeError('no shell prompt')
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
        return out.decode(errors='replace').replace('\r', '')

    def run(self, command):
        self.qemu.stdin.write(command.encode() + b'\r')
        self.qemu.stdin.flush()
        return self.until_prompt(60)

    def wait_for(self, command, text, there=True, seconds=20):
        end = time.time() + seconds
        while time.time() < end:
            if (text in self.run(command)) == there:
                return True
            time.sleep(0.3)
        return False

    def hmp(self, *commands):
        for c in commands:
            self.monitor.sendall(c.encode() + b'\n')
            time.sleep(0.3)

    def plug(self):
        if self.kind == 'uas':  # the unit has to be there before the device shows up
            self.hmp('device_add usb-uas,id=dev,bus=usb.0,attached=off', 'device_add scsi-hd,bus=dev.0,drive=hd1', 'qom-set dev attached true')
        else:
            self.hmp('device_add usb-storage,id=dev,bus=usb.0,drive=hd1' + (',port=1.2' if self.kind == 'hub' else ''))


def test(name, directory):
    controller, kind = name.split('-')
    image = f'{directory}/usb.img'
    blocks = 64 if controller == 'xhci' else 8
    noise = os.urandom(blocks * 4096)
    with open(DISK, 'rb') as src, open(image, 'wb') as dst:
        dst.write(src.read())
    failed = []

    def check(what, ok):
        if not ok:
            failed.append(what)

    def content(offset, size):
        with open(image, 'rb') as f:
            f.seek(offset)
            return f.read(size)

    guest = Guest(controller, kind, image, directory)
    try:
        start = None
        for turn in ('unplug', 'detach'):
            guest.plug()
            check(f'{turn}: partitions', guest.wait_for('cat /dev/blk0.ctl', 'blk2=') and guest.wait_for('cat /dev/blk2.parts', '/dev/blk2p1 lba='))
            start = int(guest.run('cat /dev/blk2.parts').split('/dev/blk2p1 lba=')[1].split()[0]) * 512
            # Through the guest and back: written when the descriptor is closed
            with open(image, 'r+b') as f:
                f.seek(start)
                f.write(noise)
            guest.run(f'dd if=/dev/blk2p1 of=/ext2/copy bs=4096 count={blocks}')
            guest.run(f'dd if=/ext2/copy of=/dev/blk2p2 bs=4096 count={blocks}')
            second = int(guest.run('cat /dev/blk2.parts').split('/dev/blk2p2 lba=')[1].split()[0]) * 512
            check(f'{turn}: data', content(second, len(noise)) == noise)
            if turn == 'detach':
                guest.run('echo detach blk2 > /dev/blk0.ctl')
                check('detach', guest.wait_for('cat /dev/blk0.ctl', 'blk2=', False, 2))
            guest.hmp('device_del dev')
            check(f'{turn}: removed', guest.wait_for('cat /dev/blk0.ctl', 'blk2=', False) and
                  guest.wait_for('dd if=/dev/blk2 of=/ext2/x bs=512 count=1', 'No such file'))
            noise = os.urandom(len(noise))
        check('other disks', 'drv=virtio-blk' in guest.run('cat /dev/blk0.ctl'))
    finally:
        guest.qemu.kill()
        guest.qemu.wait()
    print(f'{"FAIL" if failed else "PASS"} (usb hotplug {name})', *failed, sep=' ' if not failed else ': ')
    return not failed


ok = True
for name in sys.argv[1:] or ALL:
    with tempfile.TemporaryDirectory(dir=f'{ROOT}/objs') as directory:
        ok &= test(name, directory)
sys.exit(not ok)
