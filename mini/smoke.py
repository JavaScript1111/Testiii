# SPDX-License-Identifier: GPL-2.0-only
"""Boot the actual image headlessly. No root, KVM or public network required."""
import argparse
import json
import os
from pathlib import Path
from select import select
from shutil import copyfile
from socket import AF_UNIX, socket
from subprocess import PIPE, STDOUT, Popen
from tempfile import TemporaryDirectory
from time import monotonic, sleep

from PIL import Image


def console(vm, command=None):
    if command:
        vm.stdin.write(command + b'\n')
        vm.stdin.flush()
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


def key(stream, *codes):
    keys = [{'type': 'qcode', 'data': code} for code in codes]
    qmp(stream, 'send-key', keys=keys, **{'hold-time': 30})
    sleep(0.09)  # Let the emulated keyboard release the keys before the next chord.


def wait_for_screen(stream, ppm, state, matches):
    end = monotonic() + 22
    while monotonic() < end:
        qmp(stream, 'screendump', filename=ppm)
        with Image.open(ppm) as image:
            # Some GOP implementations expose only larger graphics modes.
            x, y = (image.width - 800) // 2, (image.height - 600) // 2
            if x >= 0 and y >= 0 and matches(image.crop((x, y, x + 800, y + 600))):
                return
        sleep(0.2)
    raise TimeoutError(f'Panel did not show {state}')


def wifi_login(vm, stream, ppm, lab):
    # The first row is selectable only after a real scan has completed.
    wait_for_screen(stream, ppm, 'a Wi-Fi network',
                    lambda im: im.getpixel((48, 202)) == (234, 241, 255))
    key(stream, 'ret')
    for code in 'wrongpass':
        key(stream, code)
    wait_for_screen(stream, ppm, 'masked password',
                    lambda im: all(im.getpixel((82 + i * 10, 351)) == (23, 36, 60)
                                   for i in range(9)))
    key(stream, 'ret')
    wait_for_screen(stream, ppm, 'wrong password',
                    lambda im: (183, 49, 60) in im.crop((62, 403, 420, 430)).getdata())
    output = console(vm, b'ls /run; ip route; wpa_cli -p /run/wpa -i wlan0 status')
    if any(s in output for s in (b'COMPLETED', b'udhcpc.pid', b'default via')):
        raise RuntimeError('Authentication failure did not block access')

    # Enter the test key via the graphical panel, not through a shell or wpa_cli.
    config = (lab / 'ap.conf').read_text()
    password = config.split('wpa_passphrase=')[1].strip()
    for ch in password:
        key(stream, *{'T': ('shift', 't'), '!': ('shift', '1')}.get(ch, (ch,)))
    key(stream, 'ret')
    output = console(vm, b'while [ ! -s /run/lease ]; do sleep 1; done; '
                     b'wpa_cli -p /run/wpa -i wlan0 status; ps')
    if b'wpa_state=COMPLETED' not in output or b'key_mgmt=WPA2-PSK' not in output:
        raise RuntimeError('WPA2 association failed')
    if password.encode() in output:
        raise RuntimeError('Unexpected password on the serial console')


def media_command(tmp, package, uefi, usb):
    iso = package / 'MiniLinux.iso'
    if not iso.is_file() or (package / 'bzImage').exists():
        raise RuntimeError('Expected the extracted ZIP with a standalone MiniLinux.iso')
    if not uefi and not usb:
        # The shipped launcher must boot the optical disc without -kernel.
        return [package / 'run']

    cmd = ['qemu-system-x86_64', '-nodefaults', '-machine', 'q35', '-m', '256M',
           '-device', 'VGA', '-nic', 'user,model=e1000,ipv6=off', '-serial', 'stdio']
    if uefi:
        firmware = Path('/usr/share/OVMF')
        copyfile(firmware / 'OVMF_VARS_4M.fd', f'{tmp}/vars.fd')
        cmd += ['-drive', f'if=pflash,format=raw,readonly=on,file={firmware}/OVMF_CODE_4M.fd',
                '-drive', f'if=pflash,format=raw,file={tmp}/vars.fd']
    if usb:
        # Expose the exact same bytes as a USB disk, not a USB CD-ROM.
        cmd += ['-device', 'qemu-xhci', '-drive', f'if=none,id=stick,format=raw,snapshot=on,file={iso}',
                '-device', 'usb-storage,drive=stick,bootindex=1']
    else:
        cmd += ['-cdrom', iso, '-boot', 'order=d']
    return cmd


def smoke(tmp, args):
    root = Path(__file__).resolve().parents[1]
    wifi = args.wifi
    folder = root / ('.cache/mini/wifi-test' if wifi else 'build')
    cmd = [folder / 'run']
    if args.package:
        cmd = media_command(tmp, args.package, args.uefi, args.usb)
    monitor = f'{tmp}/qmp'
    ppm = f'{tmp}/screen.ppm'
    vm = Popen([*cmd, '-display', 'none', '-qmp', f'unix:{monitor},server=on,wait=off'],
               stdin=PIPE, stdout=PIPE, stderr=STDOUT)
    try:
        console(vm)
        with socket(AF_UNIX) as sock:
            sock.settimeout(10)
            sock.connect(monitor)
            with sock.makefile('rwb', buffering=0) as stream:
                stream.readline()  # QMP greeting
                qmp(stream, 'qmp_capabilities')
                if wifi:
                    wifi_login(vm, stream, ppm, folder)
                output = console(vm, b'while [ ! -s /run/lease ]; do sleep 1; done; ip -4 addr; '
                                 b'ip route; cat /etc/resolv.conf; ping -c 1 -W 2 10.0.2.2')
                interface = b'wlan0' if wifi else b'eth0'
                for expected in (b'inet 10.0.2.15/24', b'default via 10.0.2.2 dev ' + interface,
                                 b'nameserver 10.0.2.3', b'bytes from 10.0.2.2'):
                    if expected not in output:
                        raise RuntimeError(output.decode(errors='replace'))
                wait_for_screen(stream, ppm, 'connected network',
                                lambda im: im.getpixel((69, 115)) == (81, 230, 189) and
                                im.crop((64, 134, 450, 174)).convert('L').getextrema()[1] >= 240)
                if wifi:
                    key(stream, 'f4')
                    output = console(vm, b'while [ -f /run/udhcpc.pid ]; do sleep 1; done; '
                                     b'ip route; ip -4 addr show dev wlan0; cat /etc/resolv.conf')
                    if any(s in output for s in (b'default via', b'inet ', b'nameserver ')):
                        raise RuntimeError('Stale Wi-Fi lease after disconnect')
                key(stream, 'f10')
                if vm.wait(timeout=15):
                    raise RuntimeError('Guest did not power off cleanly')
    finally:
        if vm.poll() is None:
            vm.kill()
            vm.wait()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group()
    source.add_argument('--wifi', action='store_true', help='use the image from smoke-wifi.sh')
    source.add_argument('--package', type=Path, help='directory containing the extracted ZIP')
    parser.add_argument('--usb', action='store_true', help='boot the ISO as a raw USB drive')
    parser.add_argument('--uefi', action='store_true', help='boot with OVMF instead of SeaBIOS')
    args = parser.parse_args()
    if (args.usb or args.uefi) and not args.package:
        parser.error('--usb and --uefi require --package')
    with TemporaryDirectory() as directory:
        smoke(directory, args)
    print('OK:', 'Wi-Fi (wrong password, WPA2, disconnect),' if args.wifi else 'Ethernet,',
          'DHCP, route, DNS configuration, gateway, GLFW, F10 power-off')
