# SPDX-License-Identifier: GPL-2.0-only
"""Boot the actual image headlessly. No root, KVM or public network required."""
import argparse
import json
import os
import ssl
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
from select import select
from shutil import copyfile
from socket import AF_UNIX, socket
from subprocess import DEVNULL, PIPE, STDOUT, Popen, run
from tempfile import TemporaryDirectory
from threading import Thread
from time import monotonic, sleep

from PIL import Image


BLUE = (21, 89, 220)
INK = (22, 22, 22)
PAPER = (244, 244, 244)
WHITE = (255, 255, 255)


def read_until(vm, marker, timeout):
    output = b''
    end = monotonic() + timeout
    while marker not in output:
        if not select([vm.stdout], [], [], max(0, end - monotonic()))[0]:
            raise TimeoutError(output.decode(errors='replace'))
        chunk = os.read(vm.stdout.fileno(), 4096)
        if not chunk:
            raise RuntimeError(output.decode(errors='replace'))
        output += chunk
    return output.replace(b'\r', b'')


def console(vm, command):
    vm.stdin.write(command + b'\n')
    vm.stdin.flush()
    return read_until(vm, b'guest$ ', 30)


def guest_console(vm, args):
    banner = read_until(vm, b'Please press Enter to activate this console.', 75)
    if args.secure_boot and b'Mini Linux | UEFI Secure Boot enabled' not in banner:
        raise RuntimeError('Kernel did not confirm Secure Boot')
    console(vm, b'')
    output = console(vm, b'id -u; id -g; id -G; grep ^CapEff /proc/self/status; '
                     b'[ -w . ] && [ ! -w /etc ] && [ ! -w /run ] && [ ! -r /root ]; echo rc=$?')
    if (b'\n1000\n1000\n1000\n' not in output or b'CapEff:\t0000000000000000' not in output
            or b'\nrc=0\n' not in output):
        raise RuntimeError(output.decode(errors='replace'))
    if not args.wifi:
        output = console(vm, b'[ -d /run/wpa ] && [ ! -x /run/wpa ]; echo rc=$?')
        if b'\nrc=0\n' not in output:
            raise RuntimeError('Guest can access the private supplicant directory')


@contextmanager
def gateway(body, tls=None):
    # QEMU user networking maps the guest gateway to the host loopback. Serve
    # fixed test data only; never expose the checkout or use a public server.
    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path == '/redirect':
                self.send_response(302)
                self.send_header('Location', 'http://10.0.2.2/')
                self.end_headers()
                return
            self.send_response(200)
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *args):
            pass

    with HTTPServer(('127.0.0.1', 0), Handler) as server:
        if tls:
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.load_cert_chain(*tls)
            server.socket = context.wrap_socket(server.socket, server_side=True)
        thread = Thread(target=server.serve_forever, args=(0.05,), daemon=True)
        thread.start()
        try:
            yield f'10.0.2.2:{server.server_port}'.encode()
        finally:
            server.shutdown()
            thread.join()


def check_tls(vm):
    output = console(vm, b'openssl version -d; openssl x509 -noout -in /usr/lib/ssl/cert.pem; echo rc=$?')
    if b'OPENSSLDIR: "/usr/lib/ssl"' not in output or b'\nrc=0\n' not in output:
        raise RuntimeError('Missing OpenSSL or default CA file')
    # Use a temporary trust anchor only for individual invocations, never
    # change the guest trust store. Test the real helper inside the initramfs.
    with TemporaryDirectory() as tmp:
        cert, keyfile = Path(tmp) / 'crt', Path(tmp) / 'key'
        for address in ('10.0.2.2', '192.0.2.1'):
            run(['openssl', 'req', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256',
                 '-nodes', '-x509', '-days', '1', '-subj', '/CN=Mini test only',
                 '-addext', 'subjectAltName=IP:' + address, '-keyout', keyfile, '-out', cert],
                check=True, stderr=DEVNULL)
            with gateway(cert.read_bytes()) as host:
                output = console(vm, b'wget -T 5 -qO cert.pem http://' + host + b'/; echo rc=$?')
                if b'\nrc=0\n' not in output:
                    raise RuntimeError('Could not transfer the temporary test certificate')
            with gateway(b'verified peer\n', (cert, keyfile)) as host:
                get = b'wget -T 5 -qO - https://' + host + b'/'
                trusted = b'SSL_CERT_FILE=$HOME/cert.pem ' + get
                result = b'; echo rc=$?'
                output = console(vm, get + result)
                if b'\nrc=0\n' in output or b'verified peer' in output:
                    raise RuntimeError('wget accepted an untrusted certificate')
                output = console(vm, trusted + result)
                if address == '10.0.2.2':
                    if b'verified peer\nrc=0\n' not in output:
                        raise RuntimeError(output.decode(errors='replace'))
                    output = console(vm, trusted + b'redirect' + result)
                    if b'refusing HTTPS downgrade' not in output or b'\nrc=0\n' in output:
                        raise RuntimeError('wget did not reject a TLS downgrade')
                elif b'\nrc=0\n' in output or b'verified peer' in output:
                    raise RuntimeError('wget accepted the wrong identity')
    console(vm, b'rm cert.pem')
    print('OK: trusted TLS, untrusted CA, identity mismatch and downgrade')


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


def click(stream, x, y):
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
                    # Test the actual framebuffer, including glyph edges, at native size.
                    for _, rgb in panel.getcolors(w * h):
                        if 0 < max(rgb) - min(rgb) <= 12:
                            raise RuntimeError(f'Near-neutral pixel {rgb} on {state}')
                    return w
        sleep(0.15)
    raise TimeoutError(f'Panel did not show {state}')


def home(stream, ppm):
    return wait_for_screen(stream, ppm, 'connection choices',
                           lambda im: im.getpixel((40, 258)) == INK and
                           im.getpixel((58, 212)) == INK and im.getpixel((608, 87)) == WHITE)


def connected(stream, ppm, wired):
    edge = 25 if wired else 281
    return wait_for_screen(stream, ppm, 'active adapter and DHCP lease',
                           lambda im: im.getpixel((edge, 118)) == BLUE and
                           im.getpixel((61, 338)) == BLUE and im.getpixel((528, 528)) == BLUE)


def desktop(stream, ppm):
    return wait_for_screen(stream, ppm, 'desktop, gradient and taskbar',
                           lambda im: im.getpixel((390, 558)) == PAPER and
                           im.getpixel((710, 40))[2] > 220 and
                           im.getpixel((300, 505))[2] < 180 and
                           im.getpixel((196, 250))[2] > im.getpixel((196, 250))[0])


def desktop_controls(stream, ppm):
    click(stream, 56, 570)
    wait_for_screen(stream, ppm, 'Start menu', lambda im: im.getpixel((20, 268)) == WHITE)
    click(stream, 114, 324)

    def window():
        wait_for_screen(stream, ppm, 'system window',
                        lambda im: im.getpixel((196, 250)) == WHITE and
                        im.getpixel((193, 156)) == (210, 210, 210))

    window()
    click(stream, 593, 130)  # Minimize and restore from the taskbar.
    desktop(stream, ppm)
    click(stream, 178, 570)
    window()
    key(stream, 'esc')
    click(stream, 78, 280)
    wait_for_screen(stream, ppm, 'gradient choices',
                    lambda im: im.getpixel((205, 240)) == BLUE)
    click(stream, 570, 250)
    wait_for_screen(stream, ppm, 'graphite gradient',
                    lambda im: im.getpixel((505, 240)) == BLUE and
                    len(set(im.getpixel((710, 40)))) == len(set(im.getpixel((710, 510)))) == 1 and
                    im.getpixel((710, 40)) != im.getpixel((710, 510)))
    key(stream, 'right')  # Wrap back to the first wallpaper.
    key(stream, 'esc')
    desktop(stream, ppm)


def check_offline(vm):
    # Give the carrier worker another poll: a live Ethernet cable must not
    # cause DHCP to silently restart. The loopback address stays available.
    output = console(vm, b'sleep 2; ls /run; ps; ip -4 addr; ip route; cat /etc/resolv.conf')
    addresses = [line.split()[1] for line in output.splitlines()
                 if line.lstrip().startswith(b'inet ')]
    stale = (b'udhcpc', b'lease', b'default via', b'nameserver ')
    if addresses != [b'127.0.0.1/8'] or any(s in output for s in stale):
        raise RuntimeError('Offline mode left a client, address, route or resolver')


def masked(stream, ppm, length):
    wait_for_screen(stream, ppm, 'masked password',
                    lambda im: all(im.getpixel((126 + i * 8, 337)) == INK
                                   for i in range(length)))


def manual_form(stream, ppm, available):
    click(stream, 372, 114)
    color = BLUE if available else (112, 112, 112)
    wait_for_screen(stream, ppm, 'physical keyboard form',
                    lambda im: im.getpixel((105, 226)) == BLUE and
                    im.getpixel((457, 459)) == color and im.getpixel((150, 555)) == PAPER)


def type_ssid(stream):
    # US keys for "Mini Тест", including one corrected multibyte letter.
    key(stream, 'shift', 'm')
    for code in ('i', 'n', 'i', 'spc', 'f8'):
        key(stream, code)
    key(stream, 'shift', 'n')
    for code in ('t', 'c', 'c', 'backspace', 'n', 'tab'):
        key(stream, code)


def wifi_login(vm, stream, ppm, lab, dual):
    if dual:
        connected(stream, ppm, True)
        if b'default via 10.0.2.2 dev eth0' not in console(vm, b'ip route'):
            raise RuntimeError('Second adapter did not start on Ethernet')
        manual_form(stream, ppm, True)
        type_ssid(stream)
    else:
        key(stream, 'f2')
        # The first row is selectable only after a real scan has completed.
        wait_for_screen(stream, ppm, 'a Wi-Fi network',
                        lambda im: im.getpixel((48, 161)) == (232, 232, 232))
        key(stream, 'ret')
    wait_for_screen(stream, ppm, 'password focus',
                    lambda im: im.getpixel((105, 322)) == BLUE)
    for code in 'wrongpass':
        key(stream, code)
    masked(stream, ppm, 9)
    key(stream, 'ret')
    wait_for_screen(stream, ppm, 'wrong password',
                    lambda im: (185, 39, 56) in im.crop((104, 372, 696, 432)).getdata())
    output = console(vm, b'ls /run; ip route; wpa_cli -p /run/wpa -i wlan0 status')
    if any(s in output for s in (b'COMPLETED', b'udhcpc.pid', b'default via')):
        raise RuntimeError('Authentication failure did not block access')

    # Enter the test key through the panel, not through a shell or wpa_cli.
    config = (lab / 'ap.conf').read_text()
    password = config.split('wpa_passphrase=')[1].strip()
    for ch in password:
        key(stream, *{'T': ('shift', 't'), '!': ('shift', '1')}.get(ch, (ch,)))
    masked(stream, ppm, len(password))
    if dual:
        click(stream, 550, 475)
    else:
        key(stream, 'ret')
    output = console(vm, b'while [ ! -s /run/lease ]; do sleep 1; done; '
                     b'wpa_cli -p /run/wpa -i wlan0 status; ps')
    if b'wpa_state=COMPLETED' not in output or b'key_mgmt=WPA2-PSK' not in output:
        raise RuntimeError('WPA2 association failed')
    if password.encode() in output:
        raise RuntimeError('Unexpected password on the serial console')


def switch_to_ethernet(vm, stream, ppm):
    click(stream, 165, 125)
    connected(stream, ppm, True)
    output = console(vm, b'ip route; ip -4 addr show dev wlan0; '
                     b'wpa_cli -p /run/wpa -i wlan0 status')
    if (b'default via 10.0.2.2 dev eth0' not in output or b'COMPLETED' in output or
            b'inet ' in output or output.count(b'default via') != 1):
        raise RuntimeError('Ethernet switch left a stale Wi-Fi configuration')


def online(vm, stream, ppm, folder, args):
    if args.wifi:
        wifi_login(vm, stream, ppm, folder, args.dual)
    output = console(vm, b'while [ ! -s /run/lease ]; do sleep 1; done; ip -4 addr; '
                     b'ip route; cat /etc/resolv.conf')
    interface = b'wlan0' if args.wifi else b'eth0'
    for expected in (b'inet 10.0.2.15/24', b'default via 10.0.2.2 dev ' + interface,
                     b'nameserver 10.0.2.3'):
        if expected not in output:
            raise RuntimeError(output.decode(errors='replace'))
    # No raw sockets or setuid ping. Exercise the configured gateway over TCP.
    with gateway(b'gateway OK\n') as host:
        if b'gateway OK' not in console(vm, b'wget -T 5 -qO - http://' + host + b'/'):
            raise RuntimeError('No TCP route to the gateway')
    connected(stream, ppm, not args.wifi)
    if not args.package and not args.wifi:
        check_tls(vm)
        # No radio: physical input still works, but cannot fake a connection.
        manual_form(stream, ppm, False)
        key(stream, 'f9')
        wait_for_screen(stream, ppm, 'open network warning',
                        lambda im: im.getpixel((122, 323)) == (255, 239, 209))
        key(stream, 'f9')
        key(stream, 'tab')
        key(stream, 'a')
        masked(stream, ppm, 1)
        click(stream, 151, 474)
        connected(stream, ppm, True)
        click(stream, 638, 549)
    else:
        key(stream, 'ret')
    desktop(stream, ppm)
    key(stream, 'f9')
    connected(stream, ppm, not args.wifi)
    if args.dual:
        switch_to_ethernet(vm, stream, ppm)
    elif args.wifi:
        key(stream, 'f4')
        output = console(vm, b'while [ -f /run/udhcpc.pid ]; do sleep 1; done; '
                         b'ip route; ip -4 addr show dev wlan0; cat /etc/resolv.conf')
        if any(s in output for s in (b'default via', b'inet ', b'nameserver ')):
            raise RuntimeError('Stale Wi-Fi lease after disconnect')


def media_command(tmp, package, uefi, usb, secure_boot):
    iso = package / 'MiniLinux.iso'
    if not iso.is_file() or (package / 'bzImage').exists():
        raise RuntimeError('Expected the extracted ZIP with a standalone MiniLinux.iso')
    if not uefi and not usb:
        # The shipped launcher must boot the optical disc without -kernel.
        return [package / 'run']

    cmd = ['qemu-system-x86_64', '-nodefaults', '-machine', 'q35', '-m', '256M',
           '-device', 'VGA', '-nic', 'user,model=e1000,ipv6=off', '-serial', 'stdio']
    if uefi:
        firmware = Path(os.environ.get('OVMF_DIR', '/usr/share/OVMF'))
        code = firmware / 'OVMF_CODE_4M.fd'
        template = firmware / 'OVMF_VARS_4M.fd'
        if secure_boot:
            # Private, disposable platform keys. Only the packaged certificate
            # goes into db. Never touch EFI variables on the build machine.
            code = firmware / 'OVMF_CODE_4M.secboot.fd'
            run(['virt-fw-vars', '--input', template, '--output', f'{tmp}/vars.fd',
                 '--enroll-generate', 'Mini Linux OVMF test', '--microsoft-db', 'none',
                 '--microsoft-kek', 'none', '--add-db', '0e367ca7-0027-492c-a988-d07a33bcdb18',
                 package / 'SECURE-BOOT.pem', '--secure-boot'], check=True)
            cmd += ['-machine', 'smm=on', '-global', 'driver=cfi.pflash01,property=secure,value=on']
        else:
            copyfile(template, f'{tmp}/vars.fd')
        cmd += ['-drive', f'if=pflash,format=raw,readonly=on,file={code}',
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
    if args.offline:
        cmd += ['--offline']
    elif args.dual:
        # One NIC is the AP's bridge port, the second is the client's eth0.
        cmd += ['-nic', 'user,model=virtio-net-pci,ipv6=off']
    elif wifi:
        cmd += ['-append', 'vga=0x343']
    if args.package:
        cmd = media_command(tmp, args.package, args.uefi, args.usb, args.secure_boot)
    monitor = f'{tmp}/qmp'
    ppm = f'{tmp}/screen.ppm'
    start = monotonic()
    vm = Popen([*cmd, '-display', 'none', '-qmp', f'unix:{monitor},server=on,wait=off'],
               stdin=PIPE, stdout=PIPE, stderr=STDOUT)
    try:
        guest_console(vm, args)
        print(f'QEMU start to guest console: {monotonic() - start:.2f}s')
        with socket(AF_UNIX) as sock:
            sock.settimeout(10)
            sock.connect(monitor)
            with sock.makefile('rwb', buffering=0) as stream:
                stream.readline()  # QMP greeting
                qmp(stream, 'qmp_capabilities')
                width = home(stream, ppm)
                if not args.package and width != (800 if wifi and not args.dual else 1024):
                    raise RuntimeError(f'Unexpected width: {width}')
                if not args.offline:
                    online(vm, stream, ppm, folder, args)
                if not args.package:
                    if args.offline:
                        click(stream, 617, 127)
                    else:
                        key(stream, 'f7')
                    desktop(stream, ppm)
                    check_offline(vm)
                    if args.offline:
                        desktop_controls(stream, ppm)
                    elif not wifi:
                        # Re-open settings. Only an explicit request can restart DHCP.
                        click(stream, 567, 571)
                        home(stream, ppm)
                        key(stream, 'f1')
                        connected(stream, ppm, True)
                        if b'default via 10.0.2.2 dev eth0' not in console(vm, b'ip route'):
                            raise RuntimeError('Failed to restore Ethernet after offline mode')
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
    source.add_argument('--offline', action='store_true', help='test desktop with no NIC')
    source.add_argument('--wifi', action='store_true', help='use the image from smoke-wifi.sh')
    source.add_argument('--package', type=Path, help='directory containing the extracted ZIP')
    parser.add_argument('--dual', action='store_true', help='also provide a client Ethernet NIC')
    parser.add_argument('--usb', action='store_true', help='boot the ISO as a raw USB drive')
    parser.add_argument('--uefi', action='store_true', help='boot with OVMF instead of SeaBIOS')
    parser.add_argument('--secure-boot', action='store_true', help='require Secure Boot in OVMF')
    args = parser.parse_args()
    if args.secure_boot:
        args.uefi = True
    if args.dual and not args.wifi:
        parser.error('--dual requires --wifi')
    if (args.usb or args.uefi) and not args.package:
        parser.error('--usb, --uefi and --secure-boot require --package')
    with TemporaryDirectory() as directory:
        smoke(directory, args)
    if args.offline:
        mode = 'No NIC, Start menu, window controls, themes'
    else:
        mode = 'Ethernet'
        if args.dual:
            mode = 'Wi-Fi (physical keyboard, manual SSID, WPA2, Ethernet switch)'
        elif args.wifi:
            mode = 'Wi-Fi (scan, wrong password, WPA2, disconnect)'
        mode += ', DHCP, route, DNS configuration, gateway'
    print('OK:', mode + ', desktop, GLFW, F10 power-off')
