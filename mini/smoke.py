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


def tap(stream, x, y):
    # VirtIO tablet positions are relative to the whole display, in 0..32767.
    events = [{'type': 'abs', 'data': {'axis': axis, 'value': round(p * 32767 / size)}}
              for axis, p, size in [('x', x, 800), ('y', y, 600)]]
    for down in (True, False):
        events.append({'type': 'btn', 'data': {'button': 'left', 'down': down}})
        qmp(stream, 'input-send-event', events=events)
        events = []
        sleep(0.05)


def wait_for_screen(stream, ppm, state, matches):
    end = monotonic() + 22
    while monotonic() < end:
        qmp(stream, 'screendump', filename=ppm)
        with Image.open(ppm) as image:
            # Match flat colors in layout units, never resample in the guest.
            w, h = (1024, 768) if image.width >= 1024 and image.height >= 768 else (800, 600)
            x, y = (image.width - w) // 2, (image.height - h) // 2
            if x >= 0 and y >= 0:
                panel = image.crop((x, y, x + w, y + h))
                if matches(panel.resize((800, 600), Image.Resampling.NEAREST)):
                    return w
        sleep(0.15)
    raise TimeoutError(f'Panel did not show {state}')


def connected(stream, ppm):
    return wait_for_screen(stream, ppm, 'connected network',
                           lambda im: im.getpixel((58, 212)) == (81, 230, 189) and
                           im.crop((50, 230, 450, 271)).convert('L').getextrema()[1] >= 240)


def masked(stream, ppm, length):
    wait_for_screen(stream, ppm, 'masked password',
                    lambda im: all(im.getpixel((47 + i * 10, 210)) == (20, 35, 63)
                                   for i in range(length)))


def manual_form(stream, ppm, available):
    tap(stream, 572, 114)
    color = (21, 89, 220) if available else (87, 112, 146)
    wait_for_screen(stream, ppm, 'manual SSID and password form',
                    lambda im: im.getpixel((25, 119)) == (21, 89, 220) and
                    im.getpixel((554, 275)) == color)


def tap_ssid(stream):
    # "Mini Тест": Shift, M, i, n, i, space, РУ, Shift, Т, е, с, т, Далее.
    for x, y in [(53, 513), (660, 513), (592, 406), (572, 513), (592, 406),
                 (335, 566), (155, 566), (53, 513), (430, 513), (304, 406),
                 (249, 513), (430, 513), (698, 566)]:
        tap(stream, x, y)


def tap_password(stream, password):
    # The disposable passphrase starts with an uppercase T and a symbol.
    for x, y in [(53, 513), (362, 406), (69, 565), (50, 406), (69, 565)]:
        tap(stream, x, y)
    for ch in password[2:]:
        for row, y, margin in [('1234567890', 353, 16), ('qwertyuiop', 406, 16),
                               ('asdfghjkl', 459, 46), ('zxcvbnm', 512, 98)]:
            if ch in row:
                x = margin + (800 - 2 * margin) * (row.index(ch) + 0.5) / len(row)
                tap(stream, x, y)
                break


def wifi_login(vm, stream, ppm, lab, dual):
    if dual:
        connected(stream, ppm)
        if b'default via 10.0.2.2 dev eth0' not in console(vm, b'ip route'):
            raise RuntimeError('Second adapter did not start on Ethernet')
        manual_form(stream, ppm, True)
        tap_ssid(stream)
    else:
        wait_for_screen(stream, ppm, 'connection choices',
                        lambda im: im.getpixel((50, 205)) == (18, 39, 80))
        key(stream, 'f2')
        # The first row is selectable only after a real scan has completed.
        wait_for_screen(stream, ppm, 'a Wi-Fi network',
                        lambda im: im.getpixel((48, 161)) == (225, 236, 255))
        key(stream, 'ret')
    wait_for_screen(stream, ppm, 'password focus',
                    lambda im: im.getpixel((25, 193)) == (21, 89, 220))
    for code in 'wrongpass':
        key(stream, code)
    masked(stream, ppm, 9)
    key(stream, 'ret')
    wait_for_screen(stream, ppm, 'wrong password',
                    lambda im: (185, 39, 56) in im.crop((24, 253, 495, 301)).getdata())
    output = console(vm, b'ls /run; ip route; wpa_cli -p /run/wpa -i wlan0 status')
    if any(s in output for s in (b'COMPLETED', b'udhcpc.pid', b'default via')):
        raise RuntimeError('Authentication failure did not block access')

    # Enter the test key through the panel, not through a shell or wpa_cli.
    config = (lab / 'ap.conf').read_text()
    password = config.split('wpa_passphrase=')[1].strip()
    if dual:
        tap_password(stream, password)
        masked(stream, ppm, len(password))
        tap(stream, 638, 276)
    else:
        for ch in password:
            key(stream, *{'T': ('shift', 't'), '!': ('shift', '1')}.get(ch, (ch,)))
        key(stream, 'ret')
    output = console(vm, b'while [ ! -s /run/lease ]; do sleep 1; done; '
                     b'wpa_cli -p /run/wpa -i wlan0 status; ps')
    if b'wpa_state=COMPLETED' not in output or b'key_mgmt=WPA2-PSK' not in output:
        raise RuntimeError('WPA2 association failed')
    if password.encode() in output:
        raise RuntimeError('Unexpected password on the serial console')


def switch_to_ethernet(vm, stream, ppm):
    tap(stream, 199, 125)
    wait_for_screen(stream, ppm, 'active Ethernet adapter',
                    lambda im: im.getpixel((49, 122)) == (21, 89, 220) and
                    im.getpixel((58, 212)) == (81, 230, 189))
    output = console(vm, b'ip route; ip -4 addr show dev wlan0; '
                     b'wpa_cli -p /run/wpa -i wlan0 status')
    if (b'default via 10.0.2.2 dev eth0' not in output or b'COMPLETED' in output or
            b'inet ' in output or output.count(b'default via') != 1):
        raise RuntimeError('Ethernet switch left a stale Wi-Fi configuration')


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
    if args.dual:
        # One NIC is the AP's bridge port, the second is the client's eth0.
        cmd += ['-nic', 'user,model=virtio-net-pci,ipv6=off']
    elif wifi:
        cmd += ['-append', 'quiet console=ttyS0,115200 vga=0x343']
    if args.package:
        cmd = media_command(tmp, args.package, args.uefi, args.usb)
    monitor = f'{tmp}/qmp'
    ppm = f'{tmp}/screen.ppm'
    start = monotonic()
    vm = Popen([*cmd, '-display', 'none', '-qmp', f'unix:{monitor},server=on,wait=off'],
               stdin=PIPE, stdout=PIPE, stderr=STDOUT)
    try:
        console(vm)
        print(f'QEMU start to shell: {monotonic() - start:.2f}s')
        with socket(AF_UNIX) as sock:
            sock.settimeout(10)
            sock.connect(monitor)
            with sock.makefile('rwb', buffering=0) as stream:
                stream.readline()  # QMP greeting
                qmp(stream, 'qmp_capabilities')
                if wifi:
                    wifi_login(vm, stream, ppm, folder, args.dual)
                output = console(vm, b'while [ ! -s /run/lease ]; do sleep 1; done; ip -4 addr; '
                                 b'ip route; cat /etc/resolv.conf; ping -c 1 -W 2 10.0.2.2')
                interface = b'wlan0' if wifi else b'eth0'
                for expected in (b'inet 10.0.2.15/24', b'default via 10.0.2.2 dev ' + interface,
                                 b'nameserver 10.0.2.3', b'bytes from 10.0.2.2'):
                    if expected not in output:
                        raise RuntimeError(output.decode(errors='replace'))
                width = connected(stream, ppm)
                if not args.package and width != (800 if wifi and not args.dual else 1024):
                    raise RuntimeError(f'Unexpected width: {width}')
                if args.dual:
                    switch_to_ethernet(vm, stream, ppm)
                elif wifi:
                    key(stream, 'f4')
                    output = console(vm, b'while [ -f /run/udhcpc.pid ]; do sleep 1; done; '
                                     b'ip route; ip -4 addr show dev wlan0; cat /etc/resolv.conf')
                    if any(s in output for s in (b'default via', b'inet ', b'nameserver ')):
                        raise RuntimeError('Stale Wi-Fi lease after disconnect')
                elif not args.package:
                    # No radio: manual entry is visible, but cannot fake a connection.
                    manual_form(stream, ppm, False)
                    tap(stream, 120, 207)
                    tap(stream, 85, 458)
                    masked(stream, ppm, 1)
                    tap(stream, 89, 39)
                    connected(stream, ppm)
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
    parser.add_argument('--dual', action='store_true', help='also provide a client Ethernet NIC')
    parser.add_argument('--usb', action='store_true', help='boot the ISO as a raw USB drive')
    parser.add_argument('--uefi', action='store_true', help='boot with OVMF instead of SeaBIOS')
    args = parser.parse_args()
    if args.dual and not args.wifi:
        parser.error('--dual requires --wifi')
    if (args.usb or args.uefi) and not args.package:
        parser.error('--usb and --uefi require --package')
    with TemporaryDirectory() as directory:
        smoke(directory, args)
    mode = 'Wi-Fi (touch keyboard, manual SSID, WPA2, Ethernet switch)' if args.dual else (
        'Wi-Fi (scan, wrong password, WPA2, disconnect)' if args.wifi else 'Ethernet')
    print('OK:', mode + ',',
          'DHCP, route, DNS configuration, gateway, GLFW, F10 power-off')
