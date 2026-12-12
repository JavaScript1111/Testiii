# SPDX-License-Identifier: GPL-2.0-only
"""Boot the actual image headlessly. No root, KVM or public network required."""
import json
import os
from pathlib import Path
from select import select
from socket import AF_UNIX, socket
from subprocess import PIPE, STDOUT, Popen
from tempfile import TemporaryDirectory
from time import monotonic

from PIL import Image


def console(vm):
    output = b''
    end = monotonic() + 30
    while b'# ' not in output:
        if not select([vm.stdout], [], [], max(0, end - monotonic()))[0]:
            raise TimeoutError(output.decode(errors='replace'))
        chunk = os.read(vm.stdout.fileno(), 4096)
        if not chunk:
            raise RuntimeError(output.decode(errors='replace'))
        output += chunk
    return output


def qmp(stream, cmd, **args):
    stream.write(json.dumps({'execute': cmd, 'arguments': args}).encode() + b'\n')
    while True:
        reply = json.loads(stream.readline())
        if 'event' not in reply:
            if 'error' in reply:
                raise RuntimeError(reply['error'])
            return reply['return']


def smoke(tmp):
    run = Path(__file__).resolve().parents[1] / 'build' / 'run'
    monitor = f'{tmp}/qmp'
    ppm = f'{tmp}/screen.ppm'
    vm = Popen([run, '-display', 'none', '-qmp', f'unix:{monitor},server=on,wait=off'],
               stdin=PIPE, stdout=PIPE, stderr=STDOUT)
    try:
        console(vm)
        vm.stdin.write(b'while [ ! -s /run/lease ]; do sleep 1; done; ip -4 addr; '
                       b'ip route; cat /etc/resolv.conf; ping -c 1 -W 2 10.0.2.2\n')
        vm.stdin.flush()
        output = console(vm)
        for expected in (b'inet 10.0.2.15/24', b'default via 10.0.2.2',
                         b'nameserver 10.0.2.3', b'bytes from 10.0.2.2'):
            if expected not in output:
                raise RuntimeError(output.decode(errors='replace'))

        with socket(AF_UNIX) as sock:
            sock.settimeout(10)
            sock.connect(monitor)
            with sock.makefile('rwb', buffering=0) as stream:
                stream.readline()  # QMP greeting
                qmp(stream, 'qmp_capabilities')
                qmp(stream, 'screendump', filename=ppm)
                with Image.open(ppm) as image:
                    # Bright Cyrillic headline on the dark network panel.
                    heading = image.crop((64, 134, 450, 174)).convert('L')
                    if image.size != (800, 600) or heading.getextrema()[1] < 240:
                        raise RuntimeError('No heading on the GLFW panel')
                qmp(stream, 'send-key', keys=[{'type': 'qcode', 'data': 'f10'}])
                if vm.wait(timeout=15):
                    raise RuntimeError('Guest did not power off cleanly')
    finally:
        if vm.poll() is None:
            vm.kill()
            vm.wait()


if __name__ == '__main__':
    with TemporaryDirectory() as directory:
        smoke(directory)
    print('OK: boot, DHCP, route, DNS configuration, gateway, GLFW, F10 power-off')
