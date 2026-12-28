# SPDX-License-Identifier: GPL-2.0-only
"""Boot the actual image headlessly. No root, KVM or public network required."""
import argparse
import json
import os
import ssl
from contextlib import contextmanager
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
from select import select
from shutil import copyfile
from socket import AF_INET, AF_UNIX, SO_REUSEADDR, SOL_SOCKET, SOCK_STREAM, socket
from subprocess import DEVNULL, PIPE, STDOUT, Popen, run
from tempfile import TemporaryDirectory
from threading import Thread
from time import monotonic, sleep, time
from traceback import extract_tb

from PIL import Image


APPS = ('computer', 'network', 'appearance', 'files', 'terminal', 'snake', 'studio',
        'importer', 'browser')
BLACK = (0, 0, 0)
PAPER = (53, 53, 53)
CARD = (73, 73, 73)
EDGE = (125, 125, 125)
GRAY = (218, 218, 218)
INK = (255, 255, 255)
WHITE = (255, 255, 255)
BUTTON = (84, 84, 84)
BUTTON_TEXT = (255, 255, 255)
BUTTON_OFF = (168, 168, 168)
BUTTON_RISK = (156, 58, 76)
BUTTON_RED = (148, 21, 42)
BUTTON_ON = (63, 116, 162)
BUTTON_MARK = (79, 195, 232)


# Every face is a vertical ramp between two exact stops, so a button
# pixel must land inside its band instead of matching one colour.
def face(px):
    r, g, b = px
    return r == g == b and 0x3a <= r <= 0x54


def off_face(px):
    r, g, b = px
    return r == g == b and 0x90 <= r <= 0xa8


def risk_face(px):
    r, g, b = px
    return 0x78 <= r <= 0x9c and 0x29 <= g <= 0x3a and 0x3a <= b <= 0x4c


def on_face(px):
    r, g, b = px
    return 0x2f <= r <= 0x3f and 0x5a <= g <= 0x74 and 0x80 <= b <= 0xa2


# Window, menu and dialog surfaces are vertical ramps now: a pixel must
# land inside the family band instead of matching one exact stop.
def paper(px):
    r, g, b = px
    return r == g == b and 0x26 <= r <= 0x35


def panel_blue(px):
    r, g, b = px
    return 0x25 <= r <= 0x2e and 0x39 <= g <= 0x47 and 0x4f <= b <= 0x63


def warn_bg(px):
    r, g, b = px
    return 0x37 <= r <= 0x45 and 0x27 <= g <= 0x31 and 0x12 <= b <= 0x17


def code_bg(px):
    r, g, b = px
    return 0x16 <= r <= 0x1b and 0x22 <= g <= 0x2a and 0x35 <= b <= 0x42


def card(px):
    r, g, b = px
    return r == g == b and 0x3b <= r <= 0x49
BLUE = (158, 210, 255)
RED = (255, 164, 173)
SUCCESS = (131, 234, 186)
HIGHLIGHT = (51, 81, 110)
DANGER = (185, 39, 56)


def read_until(vm, marker, timeout, output=b''):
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
    global boot_log
    vm.stdin.write(command + b'\n')
    vm.stdin.flush()
    out = read_until(vm, b'guest$ ', 30)
    boot_log += out
    return out


def require(vm, command):
    output = console(vm, command + b'; echo rc=$?')
    if b'\nrc=0\n' not in output:
        raise RuntimeError(output.decode(errors='replace'))


boot_log = b''


def guest_console(vm, args):
    global boot_log
    banner = read_until(vm, b'Please press Enter to activate this console.', 75)
    boot_log = banner
    if args.secure_boot and b'Corex | UEFI Secure Boot enabled' not in banner:
        raise RuntimeError('Kernel did not confirm Secure Boot')
    if args.virtio:
        renderer = b'Corex | renderer: VirtIO / KMS 2D'
        boot_log += read_until(vm, renderer, 20, banner)[len(banner):]
        print('OK: VirtIO / KMS 2D scanout')
    console(vm, b'')
    output = console(vm, b'id -u; id -g; id -G; grep ^CapEff /proc/self/status; '
                     b'[ -w . ] && [ ! -w /etc ] && [ ! -w /run ] && [ ! -r /root ]; echo rc=$?')
    if (output.count(b'1000') < 3 or b'CapEff:\t0000000000000000' not in output
            or b'\nrc=0\n' not in output):
        raise RuntimeError(output.decode(errors='replace'))
    require(vm, b'! su && ! fileops --root && [ ! -w /sys/fs/cgroup/terminal/cgroup.kill ]')
    require(vm, b'[ ! -x /run/start ] && [ ! -r /sys/bus/pci/devices/0000:00:1c.0/resource2 ]')
    if not args.wifi:
        output = console(vm, b'[ -d /run/wpa ] && [ ! -x /run/wpa ]; echo rc=$?')
        if b'\nrc=0\n' not in output:
            raise RuntimeError('Guest can access the private supplicant directory')
    # The boot integrity check must pass on a pristine image; a failure
    # names the exact files in the annotation instead of a red screen.
    # The patterns come only from the log itself, never from the echoed
    # command line above the prompt.
    output = console(vm, b'if [ -s /run/system-broken.log ]; then '
                         b'cat /run/system-broken.log; fi; echo CHECKED')
    if any(s in output for s in (b': FAILED', b'missing: ', b'did NOT match',
                                 b'unrecognized option')):
        raise RuntimeError('Boot integrity: ' +
                           output.decode(errors='replace')[:520])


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
            # The QEMU gateway is also named in the guest /etc/hosts, so
            # its certificate carries the name as well as the address.
            san = 'IP:' + address
            if address == '10.0.2.2':
                san += ',DNS:host.containers.internal'
            run(['openssl', 'req', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256',
                 '-nodes', '-x509', '-days', '1', '-subj', '/CN=Mini test only',
                 '-addext', 'subjectAltName=' + san, '-keyout', keyfile, '-out', cert],
                check=True, stderr=DEVNULL)
            issued = int(time())
            with gateway(cert.read_bytes()) as host:
                output = console(vm, b'wget -T 5 -qO cert.pem http://' + host + b'/; echo rc=$?')
                if b'\nrc=0\n' not in output:
                    raise RuntimeError('Could not transfer the temporary test certificate')
            # OpenSSL sets notBefore on the host. The emulated RTC can lag by
            # a few seconds. Even negative tests must use a time-valid cert.
            # Bound the wait with the normal serial console timeout.
            console(vm, f'until [ "$(date +%s)" -ge {issued} ]; do sleep 1; done'.encode())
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
                    # The same fetch by hostname. Resolution comes from
                    # the shipped /etc/hosts; the certificate must match
                    # the name, not just the gateway address.
                    port = host.split(b':')[1]
                    named = (b'SSL_CERT_FILE=$HOME/cert.pem wget -T 5 -qO - '
                             b'https://host.containers.internal:' + port + b'/')
                    output = console(vm, named + result)
                    if b'verified peer\nrc=0\n' not in output:
                        raise RuntimeError('wget by hostname failed: ' +
                                           output.decode(errors='replace'))
                    # Direct glibc client: resolving the name here needs
                    # the shipped NSS modules, unlike the wget fetch above.
                    direct = (b'openssl s_client -connect host.containers.internal:' + port +
                              b' -verify_hostname host.containers.internal' +
                              b' -verify_return_error -CAfile $HOME/cert.pem </dev/null')
                    output = console(vm, direct + result)
                    if b'Verify return code: 0 (ok)' not in output:
                        raise RuntimeError('openssl s_client by hostname failed: ' +
                                           output.decode(errors='replace'))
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


def type_keys(stream, text):
    keys = {'>': ('shift', 'dot'), ';': ('semicolon',), ' ': ('spc',), '\n': ('ret',),
            '&': ('shift', '7'), '/': ('slash',), '!': ('shift', '1'), '$': ('shift', '4'),
            '?': ('shift', 'slash'), '|': ('shift', 'backslash'),
            '.': ('dot',), '(': ('shift', '9'), ')': ('shift', '0'), '*': ('shift', '8'),
            '"': ('shift', 'apostrophe'), '=': ('equal',), '-': ('minus',),
            '{': ('shift', 'bracket_left'), '}': ('shift', 'bracket_right'),
            ':': ('shift', 'semicolon')}
    for ch in text:
        if ch.isupper():
            key(stream, 'shift', ch.lower())
        else:
            key(stream, *keys.get(ch, (ch,)))


def pointer(x, y):
    # VirtIO tablet positions are relative to the whole display, in 0..32767.
    return [{'type': 'abs', 'data': {'axis': axis, 'value': round(p * 32767 / size)}}
            for axis, p, size in [('x', x, 800), ('y', y, 600)]]


def click(stream, x, y):
    events = pointer(x, y)
    for down in (True, False):
        events.append({'type': 'btn', 'data': {'button': 'left', 'down': down}})
        qmp(stream, 'input-send-event', events=events)
        events = []
        sleep(0.05)


def desktop_client(vm, name, running=True, *, native=False):
    # Require the real PE process on normal boots, the isolated static client
    # in the recovery test, and neither process after closing the window.
    args = [f'/Apps/{name}.exe'.encode(), b'--desktop']
    rows = [line.split() for line in console(vm, b'ps').splitlines()]
    clients = [row for row in rows if row[5:] == args]
    loader = b'deskapp' if native else b'wibo'
    expected = [(b'desktop', loader)] if running else []
    if [(row[1], row[4]) for row in clients] != expected:
        raise RuntimeError(f'Incorrect client for {name}: {clients!r}')
    if running:
        pid = clients[0][0]
        status = console(vm, b'cat /proc/' + pid + b'/status').splitlines()
        required = {b'Uid:' + 4 * b'\t1001', b'Gid:' + 4 * b'\t1001',
                    b'CapEff:\t0000000000000000', b'NoNewPrivs:\t1'}
        if not required.issubset(status):
            raise RuntimeError(f'Unexpected privileges for {name} under {loader!r}')
        return pid


def taskbar(stream, app):
    click(stream, 171 + 42 * APPS.index(app), 570)
    # A freshly launched window slides for 220ms; screen predicates can
    # match its content mid-flight, and keys sent before the client is
    # up are dropped. Let the open settle before the caller looks.
    sleep(0.3)


def wait_for_screen(stream, ppm, state, matches, probes=()):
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
                    image_state = 'PNG' in state or 'wallpaper' in state
                    for count, rgb in panel.getcolors(w * h):
                        if 0 < max(rgb) - min(rgb) <= 12 and not image_state:
                            xy = next((i % w, i // w) for i, p in
                                      enumerate(panel.getdata())
                                      if p == rgb)
                            raise RuntimeError(
                                f'Near-neutral pixel {rgb} x{count} at {xy} '
                                f'on {state}')
                        # Several light controls can share a fill. Keep the
                        # window, page and taskbar themselves on grey layers.
                        limit = 4 if rgb in (BUTTON, BUTTON_ON) else 12
                        if min(rgb) >= 200 and count > w * h // limit:
                            raise RuntimeError(f'Large light surface {rgb} on {state}')
                    return w
        sleep(0.15)
    # Keep the diagnosis numeric: the annotation must never carry guest text.
    seen = {name: panel.getpixel(point) for name, point in probes}

    def cell(px):
        r, g, b = px
        if r > 240 and g > 240 and b > 240:
            return 'W'
        if r < 25 and g < 25 and b < 25:
            return 'K'
        if r == g == b:
            return 'dcfml'[0 if r < 46 else 1 if r < 58 else 2 if r <= 84
                           else 3 if r <= 160 else 4]
        if b > r + 30 and b > 70:
            return 'B'
        if r > g + 40 and r > b + 40:
            return 'R'
        return '?'

    grid = '|'.join(''.join(cell(panel.getpixel((int((i + .5) * w / 16),
                                                 int((j + .5) * h / 20))))
                           for i in range(16)) for j in range(20))
    raise TimeoutError(f'Panel did not show {state}; grid={grid}')


def pixels(ppm, rect):
    # Compare the messages themselves, not just a shared red border.
    # Use the exact frame that passed wait_for_screen, before any more input.
    with Image.open(ppm) as im:
        return im.resize((800, 600), Image.Resampling.NEAREST).crop(rect).tobytes()


def home(stream, ppm):
    return wait_for_screen(stream, ppm, 'connection choices',
                           lambda im: panel_blue(im.getpixel((40, 258))) and
                           panel_blue(im.getpixel((58, 212))) and
                           face(im.getpixel((608, 87))) or on_face(im.getpixel((608, 87))))


def choose_language(vm, stream, ppm, args):
    def screen(state, matches):
        return wait_for_screen(stream, ppm, state, matches)

    try:
        width = wait_for_screen(
            stream, ppm, 'English selected by default',
            lambda im: card(im.getpixel((160, 276))) and
            im.getpixel((183, 271)) == BUTTON_MARK and face(im.getpixel((195, 362))),
            probes=[('card', (160, 276)), ('mark', (183, 271)),
                    ('face', (195, 362))])
    except TimeoutError as exc:
        raw = console(vm, b'ps')
        # Everything the panel printed as it died sits in this backlog.
        drain = raw.splitlines()[:-1]
        rows = [line.split()[-1] for line in raw.splitlines()
                if line.strip() and not line.split()[-1].startswith(b'[')]
        diag = console(vm, b'/etc/panel; echo done=$?')
        after = (boot_log[boot_log.find(b"panel: start") + 12:]
                 if b"panel: start" in boot_log else b"")[:260]
        raise TimeoutError(f'{exc}; after={after!r}; '
                           f'trace={[l for l in boot_log.splitlines() if b"starting pid" in l or b"panel" in l]!r}; '
                           f'drain={[l for l in drain if b"panel" in l][:6]!r}; '
                           f'procs={sorted(set(rows))[:24]}; '
                           f'panel={diag.decode(errors="replace")[-160:]!r}') from exc
    russian = args.usb or (args.wifi and not args.dual)
    if args.offline:
        # Move on the unselected choice first, away from its text and other icons.
        qmp(stream, 'input-send-event', events=pointer(422, 394))
        screen('white pointer with a black outline',
               lambda im: {BLACK, WHITE}.issubset(im.crop((416, 390, 450, 423)).getdata()))
        click(stream, 348, 285)
    elif args.package:
        key(stream, '2' if russian else '1')
    else:
        if russian:
            key(stream, 'down')
            screen('Russian selected', lambda im: im.getpixel((183, 362)) == BUTTON_MARK)
        key(stream, 'ret')
    home(stream, ppm)
    desktop_client(vm, 'Network')
    # The Russian heading for Offline extends farther right than the English one.
    screen('localized network page',
           lambda im: (BUTTON_TEXT in im.crop((666, 128, 752, 150)).getdata()) == russian)
    welcome = Path(__file__).with_name('Welcome.ru.txt' if russian else 'Welcome.txt')
    digest = sha256(welcome.read_bytes()).hexdigest().encode()
    if digest not in console(vm, b'sha256sum Welcome.txt'):
        raise RuntimeError('Wrong localized Welcome.txt')
    print('OK: language selector and', 'Russian' if russian else 'English', 'desktop guide')
    return width, b'ru_RU.UTF-8' if russian else b'en_US.UTF-8'


def connected(stream, ppm, wired):
    edge = 31 if wired else 287
    return wait_for_screen(
        stream, ppm, 'active adapter and DHCP lease',
        lambda im: im.getpixel((edge, 118)) == BUTTON_MARK and
        face(im.getpixel((61, 338))) and face(im.getpixel((528, 528))),
        probes=[('mark', (edge, 118)), ('a', (61, 338)), ('b', (528, 528))])


def desktop(stream, ppm):
    return wait_for_screen(
        stream, ppm, 'desktop, Ocean gradient and taskbar',
        lambda im: paper(im.getpixel((144, 544))) and
                           im.getpixel((710, 40)) == (38, 121, 150) and
                           110 < im.getpixel((300, 505))[2] < 120 and
                           140 < im.getpixel((510, 245))[2] < 150 and
                           im.getpixel((294, 400))[2] > im.getpixel((294, 400))[0],
        probes=[('bar', (144, 544)), ('tr', (710, 40)), ('low', (300, 505)),
                ('mid', (510, 245)), ('hint', (294, 400))])


def desktop_controls(vm, stream, ppm, *, native=False):
    desktop_client(vm, 'Network', False)
    # App launch keys must not open a window or leave the desktop.
    for code in ('f1', 'f2', 'f3', 'f9'):
        key(stream, code)
        desktop(stream, ppm)
    # The tray speaker opens the volume popup; the slider sets the level
    # and the same button closes it again.
    click(stream, 690, 570)
    # Manual poll: on timeout the annotation must carry the actual
    # pixels, not just a coarse grid.
    for attempt in range(80):
        qmp(stream, 'screendump', filename=ppm)
        with Image.open(ppm) as shot:
            w, h = (1024, 768) if shot.width >= 1024 and shot.height >= 768 \
                else (800, 600)
            frame = shot.crop(((shot.width - w) // 2, (shot.height - h) // 2,
                               (shot.width + w) // 2, (shot.height + h) // 2)) \
                .resize((800, 600), Image.Resampling.NEAREST)
            if card(frame.getpixel((600, 470))) and \
                    frame.getpixel((700, 481)) == BLUE:
                break
        sleep(0.15)
    else:
        probes = {xy: frame.getpixel(xy) for xy in
                  ((690, 570), (600, 470), (700, 481), (560, 440),
                   (155, 107), (523, 487), (400, 300), (144, 544))}
        raise RuntimeError(
            f'Volume popup missing after click ({shot.width}x{shot.height}): {probes}')
    click(stream, 700, 481)
    wait_for_screen(stream, ppm, 'volume lowered',
                    lambda im: im.getpixel((720, 481)) != BLUE and
                    im.getpixel((660, 481)) == BLUE)
    click(stream, 690, 570)
    wait_for_screen(stream, ppm, 'volume popup closed',
                    lambda im: im.getpixel((700, 481)) != BLUE)
    click(stream, 56, 570)
    wait_for_screen(stream, ppm, 'Start menu', lambda im: card(im.getpixel((20, 268))))
    qmp(stream, 'input-send-event', events=pointer(212, 343))
    wait_for_screen(stream, ppm, 'no highlight on mouseover',
                    lambda im: BLACK in im.crop((208, 340, 238, 374)).getdata() and
                    card(im.getpixel((270, 348))) and
                    card(im.getpixel((270, 154))))
    click(stream, 114, 138)

    def window():
        wait_for_screen(stream, ppm, 'system window',
                        lambda im: card(im.getpixel((196, 250))) and
                        im.getpixel((193, 156)) == EDGE)

    window()
    computer = desktop_client(vm, 'Computer', native=native)
    click(stream, 593, 130)  # Minimize and restore from the taskbar.
    desktop(stream, ppm)
    taskbar(stream, 'computer')
    window()
    if desktop_client(vm, 'Computer', native=native) != computer:
        raise RuntimeError('Minimizing replaced the client')
    click(stream, 545, 130)  # Fullscreen control maximizes the window.
    wait_for_screen(stream, ppm, 'window maximized',
                    lambda im: im.getpixel((0, 270)) == EDGE and
                    card(im.getpixel((400, 300))) and
                    paper(im.getpixel((400, 570))))
    key(stream, 'esc')  # Escape leaves fullscreen before closing.
    window()
    button = {'type': 'btn', 'data': {'button': 'left', 'down': True}}
    qmp(stream, 'input-send-event', events=pointer(353, 132) + [button])
    sleep(0.1)
    # Observe the cached move while grabbed, not just the redraw on release.
    qmp(stream, 'input-send-event', events=pointer(403, 172))
    wait_for_screen(stream, ppm, 'window moved by dragging its title',
                    lambda im: card(im.getpixel((246, 285))) and
                    im.getpixel((196, 250)) == (33, 66, 116))
    button['data']['down'] = False
    qmp(stream, 'input-send-event', events=[button])
    sleep(0.1)
    key(stream, 'esc')
    click(stream, 78, 280)
    wait_for_screen(stream, ppm, 'gradient choices',
                    lambda im: im.getpixel((205, 240)) == BLUE)
    desktop_client(vm, 'Computer', False)
    desktop_client(vm, 'Appearance', native=native)
    click(stream, 570, 250)
    wait_for_screen(stream, ppm, 'graphite gradient',
                    lambda im: im.getpixel((505, 240)) == BLUE and
                    len(set(im.getpixel((710, 40)))) == len(set(im.getpixel((710, 510)))) == 1 and
                    im.getpixel((710, 40)) != im.getpixel((710, 510)))
    key(stream, 'right')  # Wrap back to the first wallpaper.
    key(stream, 'esc')
    desktop(stream, ppm)
    desktop(stream, ppm)


def check_artwork(vm, stream, ppm):
    # The PNGs in the live filesystem must match the actual build inputs.
    output = console(vm, b'sha256sum /usr/share/icons/mini/*.png')
    for name in (*APPS, 'document'):
        path = Path(__file__).with_name('icons') / (name + '.png')
        expected = f'{sha256(path.read_bytes()).hexdigest()}  /usr/share/icons/mini/{path.name}'
        if expected.encode() not in output:
            raise RuntimeError(f'Missing or changed icon: {path.name}')

    # Each application needs its own icon on the neutral taskbar.
    # Papirus includes near-monochrome dark icons (computer, terminal,
    # gamepad), so "present" means chromatic pixels or any pixel
    # outside the button face's neutral ramp.
    def colorful(image, center):
        tile = image.crop((center - 16, 553, center + 16, 585))
        return sum(max(rgb) - min(rgb) > 50 or not face(rgb)
                   for rgb in tile.getdata()) > 35

    wait_for_screen(stream, ppm, 'color application icons',
                    lambda im: all(colorful(im, 171 + 42 * i) for i in range(len(APPS))))


def check_browser(vm, stream, ppm, *, native=False, net=False):
    def screen(state, matches):
        wait_for_screen(stream, ppm, state, matches)

    desktop(stream, ppm)
    # The ninth pin sits just before the tray and opens the address bar.
    taskbar(stream, 'browser')
    desktop_client(vm, 'Browser', native=native)
    screen('browser with address bar',
           lambda im: any(face(px) for px in im.crop((684, 103, 756, 127)).getdata()) and
           GRAY in im.crop((146, 489, 560, 506)).getdata())
    click(stream, 649, 66)  # Fullscreen control in the title bar.
    try:
        screen('browser fullscreen',
               lambda im: face(im.getpixel((760, 14))) and
               not paper(im.getpixel((400, 590))))
    except Exception:
        try:
            trace = console(vm, b'tail -n 30 /run/full.log')
        except Exception:
            trace = b'<console dead>'
        raise RuntimeError(f'browser fullscreen trace={trace!r}')
    click(stream, 767, 25)  # Only the corner exit button remains.
    try:
        screen('browser window restored',
               lambda im: paper(im.getpixel((144, 544))) and
               any(face(px) for px in im.crop((684, 103, 756, 127)).getdata()))
    except Exception:
        try:
            trace = console(vm, b'tail -n 30 /run/full.log')
        except Exception:
            trace = b'<console dead>'
        raise RuntimeError(f'browser fullscreen exit trace={trace!r}')
    # .invalid never resolves; the fetch must fail into the status line.
    type_keys(stream, 'nonexistent.invalid\n')
    screen('browser load failure',
           lambda im: RED in im.crop((146, 489, 640, 506)).getdata())
    click(stream, 741, 66)  # Close the window and drop the client.
    desktop(stream, ppm)
    desktop_client(vm, 'Browser', False)
    # The grid shortcut in the third column opens the same window.
    click(stream, 350, 305)
    desktop_client(vm, 'Browser', native=native)
    key(stream, 'esc')
    desktop(stream, ppm)
    desktop_client(vm, 'Browser', False)
    if net:
        # One real page over the real network path: the gateway serves it.
        # The page carries real CSS: body background, per-element colours
        # and a sized centred heading must all reach the framebuffer.
        # Colours are chromatic so glyph antialiasing stays far from the
        # near-neutral band that wait_for_screen rejects.
        with gateway(b'<html><head><style>'
                     b'body{background:#123456;color:#ff0000}'
                     b'h1{color:#00ff00;font-size:28px;text-align:center}'
                     b'p{color:#ffcc00}'
                     b'</style></head><body>'
                     b'<h1>STYLED-HEADING</h1>'
                     b'<p>MINI-LOCAL-PAGE</p></body></html>') as host:
            click(stream, 350, 305)
            desktop_client(vm, 'Browser', native=native)
            type_keys(stream, 'http://' + host.decode() + '/\n')
            screen('browser local page',
                   lambda im: RED not in im.crop((146, 489, 640, 506)).getdata() and
                   sum(1 for px in im.crop((146, 149, 640, 489)).getdata()
                       if px == (0x12, 0x34, 0x56)) > 500 and
                   any(px == (0, 255, 0)
                       for px in im.crop((146, 149, 640, 300)).getdata()) and
                   any(px == (255, 204, 0)
                       for px in im.crop((146, 149, 640, 489)).getdata()))
            click(stream, 741, 66)
            desktop(stream, ppm)
            desktop_client(vm, 'Browser', False)
        # Stage 2: an inline <script> drives the DOM. The background, the
        # paragraph text and its colour must all come from JavaScript; a
        # script that never runs leaves the page white and uncoloured.
        with gateway(b'<html><body style="background:#ffffff">'
                     b'<p id="t">placeholder</p>'
                     b"<script>"
                     b"document.body.style.background='#123456';"
                     b"var t=document.getElementById('t');"
                     b"t.textContent='scripted';"
                     b"t.style.color='#ffcc00';"
                     b"t.style.fontSize='28px';"
                     b"</script></body></html>") as host:
            click(stream, 350, 305)
            desktop_client(vm, 'Browser', native=native)
            # By hostname this time: /etc/hosts must resolve the gateway
            # name for the fetch, not only the numeric address above.
            type_keys(stream, 'http://host.containers.internal:' +
                      host.decode().split(':')[1] + '/\n')
            screen('browser scripted page',
                   lambda im: RED not in im.crop((146, 489, 640, 506)).getdata() and
                   sum(1 for px in im.crop((146, 149, 640, 489)).getdata()
                       if px == (0x12, 0x34, 0x56)) > 500 and
                   sum(1 for px in im.crop((146, 149, 640, 489)).getdata()
                       if px == (255, 204, 0)) > 200)
            click(stream, 741, 66)
            desktop(stream, ppm)
            desktop_client(vm, 'Browser', False)
    print('OK: Browser window, address entry, failed load, grid shortcut')


def red_grid(ppm):
    """Cell map of the panel crop: R red, W white, K black, . other."""
    cells = ''
    with Image.open(ppm) as image:
        w, h = (1024, 768) if image.width >= 1024 and image.height >= 768 \
            else (800, 600)
        x, y = (image.width - w) // 2, (image.height - h) // 2
        grid = image.crop((x, y, x + w, y + h))
        grid = grid.resize((800, 600), Image.Resampling.NEAREST)
        for row in range(18):
            line = ''
            for col in range(16):
                px = grid.getpixel(((col + .5) * 50, (row + .5) * 33))
                r, g, b = px[0], px[1], px[2]
                if r > g + 40 and r > b + 40:
                    line += 'R'
                elif r > 240 and g > 240 and b > 240:
                    line += 'W'
                elif r < 25 and g < 25 and b < 25:
                    line += 'K'
                else:
                    line += '.'
            cells += line + '|'
    return cells


def check_broken(vm, stream, ppm):
    # A damaged system file must fail into the full red screen, not a
    # desktop that only looks alive; repairing it brings the panel back.
    # The root command grants the role, so a fresh Terminal reopens the
    # root shell (the role lives with the panel process, which has not
    # restarted yet).
    def diagnosed(text, polls='', mid=''):
        out = console(vm, b'grep -cE "^[0-9]+ 0 " /tmp/panel-hb; '
                          b'grep -E "^[0-9]+ 0 " /tmp/panel-hb|head -n 2; '
                          b'tail -n 3 /tmp/panel-hb; '
                          b'cat /tmp/gs 2>/dev/null; '
                          b'head -n 2 /tmp/panel-saw /tmp/panel-drew '
                          b'2>/dev/null; '
                          b"for p in /proc/[0-9]*;do grep -qx panel "
                          b"$p/comm 2>/dev/null&&{ echo P=$p; grep -E "
                          b"'^(State|PPid)' $p/status; };done; "
                          b'ls -d /run/system-broken* 2>/dev/null; '
                          b'echo DUMPED')
        # The serial echo of this long command would swallow the whole
        # annotation budget; the outputs start after it.
        mark = out.find(b'echo DUMPED')
        extra = out[mark + 11:] if mark >= 0 else out
        with Image.open(ppm) as image:
            w, h = (1024, 768) if image.width >= 1024 and image.height >= 768 \
                else (800, 600)
            x, y = (image.width - w) // 2, (image.height - h) // 2
            panel = image.crop((x, y, x + w, y + h))
            panel = panel.resize((800, 600), Image.Resampling.NEAREST)
            spots = [panel.getpixel(p) for p in
                     ((15, 15), (785, 15), (15, 585), (785, 585), (400, 300))]
        return RuntimeError(
            'dump=' + extra.decode(errors='replace')[:600] +
            ' | ' + text.split(' grid=')[0] +
            ' | log=' + boot_log[-150:].decode(errors='replace') +
            f' | mid={mid} pixels={spots} polls={polls[-80:]}')

    # The root command grants the role, Files follows it, and the next
    # Terminal opens straight into the root shell with no second prompt.
    taskbar(stream, 'files')
    files_home(stream, ppm, False)
    taskbar(stream, 'terminal')
    prompt(stream, ppm)
    type_keys(stream, 'on\ny\n')
    prompt(stream, ppm, root=True)
    taskbar(stream, 'files')
    files_home(stream, ppm, True)
    taskbar(stream, 'terminal')
    prompt(stream, ppm, root=True)
    # Prove the shell really is root before trusting the damage to land.
    # chmod: the root shell's umask hides the file from the serial guest.
    type_keys(stream, 'id -u > /tmp/idg; chmod 644 /tmp/idg\n')
    sleep(1)
    output = console(vm, b'cat /tmp/idg')
    if b'\n0\n' not in output:
        raise RuntimeError('The elevated shell is not root: ' +
                           output.decode(errors='replace')[:160])
    # js, not fileops: the worker process makes fileops ETXTBSY for
    # any write-open (the captured error was "Text file busy").
    console(vm, b'cp /bin/js /tmp/js.good')
    # The whole scenario runs from a script written over the serial
    # console: typed GUI lines lose their tails under load (a truncated
    # printf silently exited 0 without touching the file), so the root
    # shell only has to start one short command.
    script = [
        'printf X > /bin/js',
        '/etc/integrity',
        'test -e /run/system-broken',
        'echo $? > /tmp/gs; chmod 644 /tmp/gs',
        'ls -la /run > /tmp/runls; chmod 644 /tmp/runls',
        'sleep 25',
        'cp /tmp/js.good /bin/js',
        'chmod 755 /bin/js',
        '/etc/integrity',
        'echo ok > /tmp/ir; chmod 644 /tmp/ir',
    ]
    console(vm, ('printf "%s\\n" ' +
                 ' '.join("'%s'" % line for line in script) +
                 ' > /tmp/dmg.sh').encode())
    type_keys(stream, 'sh /tmp/dmg.sh\n')
    corners = ((15, 15), (785, 15), (15, 585), (785, 585))
    deadline = time() + 60  # sha256 over the whole manifest is slow on TCG.
    flag_seen = False
    polls = ''
    mid = ''
    ticks = 0
    while True:
        qmp(stream, 'screendump', filename=ppm)
        with Image.open(ppm) as image:
            w, h = (1024, 768) if image.width >= 1024 and image.height >= 768 \
                else (800, 600)
            x, y = (image.width - w) // 2, (image.height - h) // 2
            panel = image.crop((x, y, x + w, y + h))
            panel = panel.resize((800, 600), Image.Resampling.NEAREST)
            if all(panel.getpixel(xy) == BUTTON_RED for xy in corners):
                break
        if time() > deadline:
            raise diagnosed('no red screen within 60s; flag on serial=' +
                            str(flag_seen) + ' grid=' + red_grid(ppm),
                            polls, mid)
        ticks += 1
        if ticks % 7 == 0:
            # test -e output, not the echoed command, decides: YES\n only
            # appears when the flag really exists right now.
            out = console(vm, b'test -e /run/system-broken && echo YES '
                              b'|| echo NO')
            if b'YES\n' in out and not flag_seen:
                # First sighting: give the panel a beat to paint, then
                # snapshot screen and processes while the flag is up.
                sleep(1.5)
                qmp(stream, 'screendump', filename=ppm)
                psnap = console(vm, b"for p in /proc/[0-9]*;do "
                                    b"grep -qx panel $p/comm 2>/dev/null&&"
                                    b"{ echo P=$p; grep -E '^(State|PPid)' "
                                    b"$p/status; };done")
                mark = psnap.rfind(b'done')
                psnap = psnap[mark + 4:] if mark >= 0 else psnap
                mid = (f't{ticks} ' +
                       psnap.decode(errors='replace')
                       .replace('\n', ' ')[:160] + ' ' +
                       red_grid(ppm))
            flag_seen = flag_seen or b'YES\n' in out
            polls += out.decode(errors='replace')[:120]
        sleep(0.3)
    # Wait for the repair to clear the flag, then leave the terminal the
    # way the following checks expect to find the desktop.
    output = console(vm, b'while [ ! -f /tmp/ir ]; do sleep 1; done; '
                         b'while [ -f /run/system-broken ]; do sleep 1; done; '
                         b'echo cleared')
    if b'cleared' not in output:
        raise diagnosed(output.decode(errors='replace')[:180])
    key(stream, 'esc')
    key(stream, 'esc')
    desktop(stream, ppm)
    # The script's /tmp/ir belongs to the root shell and /tmp is
    # sticky: the unprivileged serial console cannot remove it, and
    # nothing after this check reads it.
    output = console(vm, b'test ! -f /run/system-broken && '
                         b'[ "$(sha256sum < /bin/js)" = '
                         b'"$(sha256sum < /tmp/js.good)" ] && '
                         b'rm -f /tmp/js.good; echo rc=$?')
    if b'\nrc=0\n' not in output:
        raise diagnosed(output.decode(errors='replace')[:180])
    print('OK: damaged system fails into the red screen and recovers')


def check_gpu_policy(tmp, folder):
    # Pass the strict launch policy to an intentionally 2D VM. Neither
    # a missing capset nor the firmware framebuffer may enable a CPU scene.
    monitor = f'{tmp}/policy-qmp'
    ppm = f'{tmp}/policy.ppm'
    cmd = [folder / 'run', '--virtio', '--offline', '-display', 'none',
           '-fw_cfg', 'name=opt/mini/gpu-required,string=1',
           '-qmp', f'unix:{monitor},server=on,wait=off']
    vm = Popen(cmd, stdin=PIPE, stdout=PIPE, stderr=STDOUT)
    try:
        read_until(vm, b'GPU required: hardware OpenGL not confirmed; 3D disabled', 75)
        with socket(AF_UNIX) as sock:
            sock.settimeout(10)
            sock.connect(monitor)
            with sock.makefile('rwb', buffering=0) as stream:
                stream.readline()
                qmp(stream, 'qmp_capabilities')
                wait_for_screen(stream, ppm, 'language selection with strict GPU policy',
                                lambda im: im.getpixel((183, 271)) == BUTTON_MARK)
                key(stream, '2')
                home(stream, ppm)
                key(stream, 'f7')
                desktop(stream, ppm)
                taskbar(stream, 'studio')
                wait_for_screen(stream, ppm, 'GPU required, no software scene',
                                lambda im: card(im.getpixel((172, 99))) and
                                RED in im.crop((185, 201, 742, 244)).getdata())
                key(stream, 'esc')
                desktop(stream, ppm)
                key(stream, 'f10')
                if vm.wait(timeout=15):
                    raise RuntimeError('Power off failed after GPU refusal')
    finally:
        if vm.poll() is None:
            vm.terminate()
            vm.wait(timeout=15)
    print('OK: strict GPU policy refuses 2D, desktop still usable')


def check_studio(vm, stream, ppm, *, native=False):
    view = (162, 87, 587, 412)
    sky = (16, 27, 57)

    def screen(state, matches):
        wait_for_screen(stream, ppm, state, matches)

    taskbar(stream, 'studio')
    screen('3D lighthouse', lambda im: im.getpixel((610, 150)) == BUTTON_MARK and
           im.getpixel((172, 99)) == sky and im.getpixel((374, 250)) != sky)
    desktop_client(vm, 'Studio', native=native)
    initial = pixels(ppm, view)
    screen('animated view', lambda im: im.crop(view).tobytes() != initial)
    play = (615, 370, 760, 406)
    running = pixels(ppm, play)
    key(stream, 'spc')
    screen('pause rotation', lambda im: face(im.getpixel((610, 390))) and
           im.crop(play).tobytes() != running)
    still = pixels(ppm, view)
    sleep(.2)
    qmp(stream, 'screendump', filename=ppm)
    if pixels(ppm, view) != still:
        raise RuntimeError('Scene moved on pause')
    key(stream, '2')
    screen('3D trefoil', lambda im: im.getpixel((610, 196)) == BUTTON_MARK and
           im.getpixel((374, 250)) == sky and im.crop(view).tobytes() != still)
    click(stream, 696, 243)
    screen('3D robot', lambda im: im.getpixel((610, 242)) == BUTTON_MARK and
           im.getpixel((374, 250)) != sky)
    robot = pixels(ppm, view)
    # A partial overlap must not replace the menu with a 3D blit or
    # make the uncovered part of a paused model disappear.
    exposed = (305, 110, 575, 400)
    right = pixels(ppm, exposed)
    key(stream, 'meta_l')
    screen('menu over paused scene', lambda im: card(im.getpixel((270, 348))) and
           im.crop(exposed).tobytes() == right)
    key(stream, 'esc')
    screen('restored scene', lambda im: im.crop(view).tobytes() == robot)
    key(stream, 'right')
    screen('manual turn', lambda im: im.crop(view).tobytes() != robot)
    key(stream, 'r')
    screen('reset camera', lambda im: im.crop(view).tobytes() == robot)

    # Send a burst without sleeps. Even a release in the same event batch
    # must apply the last accumulated turn. A cursor alone does not count.
    button = {'type': 'btn', 'data': {'button': 'left', 'down': True}}
    qmp(stream, 'input-send-event', events=pointer(285, 210) + [button])
    for x in range(300, 446, 15):
        qmp(stream, 'input-send-event', events=pointer(x, 258))
    button['data']['down'] = False
    qmp(stream, 'input-send-event', events=[button])
    qmp(stream, 'input-send-event', events=pointer(696, 243))
    screen('drag to rotate', lambda im: sum(a != b for a, b in
           zip(im.crop(view).tobytes(), robot)) > 4096)
    key(stream, 'r')
    screen('no stale pixels after drag', lambda im: im.crop(view).tobytes() == robot)
    key(stream, 'esc')
    desktop(stream, ppm)
    desktop_client(vm, 'Studio', False)
    print('OK: 3D animation, pause, three models, keyboard, drag and reset')


def prompt(stream, ppm, y=131, root=False):
    badge = DANGER if root else PAPER
    cursor = 245 if root else 255
    wait_for_screen(stream, ppm, ('root' if root else 'guest') + ' PTY prompt',
                    lambda im: (im.getpixel((688, 550)) == badge if root
                                else paper(im.getpixel((688, 550)))) and
                    im.getpixel((760, 105)) == BLACK and im.getpixel((cursor, y)) == WHITE)


def check_apps(vm, stream, ppm, lang):
    def screen(state, matches):
        wait_for_screen(stream, ppm, state, matches)

    def check_file(name):
        data = console(vm, b'cat ' + name)
        if (b'uid=1000(guest) gid=1000(guest)' not in data or b'\n/dev/pts/' not in data
                or lang + '\nмир\n'.encode() not in data):
            raise RuntimeError(data.decode(errors='replace'))

    # Both consoles and Files must see exactly the same bytes, not simulated
    # output. Type into the graphical terminal, verify via the serial shell.
    click(stream, 212, 174)
    prompt(stream, ppm)
    screen('flat black terminal', lambda im: not im.crop((265, 145, 782, 447)).getbbox())
    type_keys(stream, 'id>u;tty>>u;echo $LANG>>u\necho ')
    key(stream, 'f8')
    type_keys(stream, 'vbh')  # мир
    key(stream, 'f8')
    type_keys(stream, '>>u\n')
    prompt(stream, ppm, 171)
    check_file(b'u')
    click(stream, 710, 44)  # Minimize without hanging up the shell.
    desktop(stream, ppm)

    def row():
        screen('first file selected', lambda im: im.getpixel((580, 177)) == HIGHLIGHT)

    def place(y):
        click(stream, 194, y)
        screen('folder selection', lambda im: im.getpixel((161, y)) == BUTTON_MARK)

    feedback = (222, 286, 700, 315)

    def rejected(warning=None):
        # On a deletion, the initial warning is already red. Wait until
        # the worker has replaced it with an actual error before cancelling.
        screen('operation rejected', lambda im: RED in im.crop(feedback).getdata() and
               im.crop(feedback).tobytes() != warning)

    taskbar(stream, 'files')
    row()

    def clean_list(im):
        buttons = (176, 545, 604, 656, 760)
        return (all(any(face(px) for px in im.crop((x - 15, 90, x + 15, 112)).getdata()) and
                    BUTTON_TEXT in im.crop((x - 15, 90, x + 15, 112)).getdata() for x in buttons) and
                all(card(im.getpixel((202, 176 + 44 * i))) for i in range(5)) and
                im.getpixel((161, 156)) == BUTTON_MARK and
                on_face(im.getpixel((301, 156))) and face(im.getpixel((301, 199))) and
                all(card(px) for px in im.crop((156, 396, 769, 421)).getdata()))

    screen('light toolbar, separate shortcuts and empty status line', clean_list)
    click(stream, 202, 176)  # The gap is not part of either hit target.
    qmp(stream, 'input-send-event', events=pointer(790, 520))
    screen('gap ignored', clean_list)
    key(stream, 'end')
    key(stream, 'ret')
    screen('text preview', lambda im: paper(im.getpixel((368, 316))) and
           INK in im.crop((164, 142, 250, 158)).getdata() and
           INK in im.crop((156, 440, 285, 464)).getdata())
    click(stream, 176, 100)
    key(stream, 'ctrl', 'c')
    place(199)  # Documents
    key(stream, 'ctrl', 'v')
    key(stream, 'ret')
    row()
    check_file(b'Documents/u')
    key(stream, 'ctrl', 'v')
    key(stream, 'ret')
    rejected()  # No implicit replacement.
    key(stream, 'esc')
    click(stream, 656, 100)  # Cut, change directory and paste with a new name.
    place(242)
    click(stream, 708, 100)
    type_keys(stream, 'v\n')
    row()
    check_file(b'Downloads/v')
    key(stream, 'f4')
    type_keys(stream, 'w\n')
    row()
    key(stream, 'delete')
    screen('confirm deletion', lambda im: risk_face(im.getpixel((498, 343))))
    check_file(b'Downloads/w')  # No deletion before confirmation.
    key(stream, 'ret')
    screen('empty folder', lambda im: im.getpixel((161, 242)) == BUTTON_MARK and
           paper(im.getpixel((580, 177))))
    require(vm, b'[ ! -e Documents/u ] && [ ! -e Downloads/v ] && [ ! -e Downloads/w ]')
    key(stream, 'ctrl', 'n')
    type_keys(stream, 'd\n')
    row()
    key(stream, 'ret')
    screen('new folder', lambda im: face(im.getpixel((301, 242))) and
           paper(im.getpixel((580, 177))))
    key(stream, 'insert')
    type_keys(stream, 'a\n')
    row()
    require(vm, b'[ -f Downloads/d/a ] && mkdir Downloads/d/sub && '
            b'touch Documents/keep Downloads/d/.hidden && '
            b'ln -s /home/guest/Documents Downloads/d/sub/link && '
            b'ln -s .. Downloads/d/sub/loop && (cd Downloads/d/sub && touch $(seq 1 210))')
    key(stream, 'backspace')
    screen('return to parent', lambda im: im.getpixel((161, 242)) == BUTTON_MARK)
    key(stream, 'delete')
    screen('folder warning', lambda im: risk_face(im.getpixel((498, 343))) and
           RED in im.crop(feedback).getdata())
    warning = pixels(ppm, feedback)
    click(stream, 350, 356)  # Cancel must leave the entire tree alone.
    row()
    require(vm, b'[ -f Downloads/d/a ] && [ -f Downloads/d/.hidden ] && '
            b'[ -f Downloads/d/sub/210 ] && [ -f Downloads/d/sub/link/keep ]')
    key(stream, 'delete')
    screen('folder confirmation', lambda im: risk_face(im.getpixel((498, 343))))
    # Replace the selected directory while the modal is up, then confirm.
    require(vm, b'mv Downloads/d Downloads/old && mkdir Downloads/d && touch Downloads/d/new')
    key(stream, 'ret')
    rejected(warning)
    key(stream, 'esc')
    row()
    require(vm, b'[ -f Downloads/d/new ] && [ -f Downloads/old/sub/210 ]')
    require(vm, b'mv Downloads/d Documents/moved && mv Downloads/old Downloads/d')
    key(stream, 'f5')
    row()
    key(stream, 'delete')
    screen('recursive delete', lambda im: risk_face(im.getpixel((498, 343))))
    click(stream, 572, 356)
    screen('tree removed', lambda im: im.getpixel((161, 242)) == BUTTON_MARK and
           paper(im.getpixel((580, 177))))
    require(vm, b'[ ! -e Downloads/d ] && [ -f Documents/keep ] && [ -f Documents/moved/new ]')
    place(328)  # The file worker must not be able to create files in /etc.
    key(stream, 'insert')
    type_keys(stream, 'x\n')
    rejected()
    require(vm, b'[ ! -e /etc/x ] && ln -s /etc/passwd z')
    key(stream, 'esc')
    place(156)
    key(stream, 'end')
    key(stream, 'ret')
    screen('link target, not file contents',
           lambda im: RED in im.crop((156, 396, 238, 420)).getdata() and
           GRAY in im.crop((242, 396, 371, 420)).getdata())
    # The guest cannot remove home just because its contents are writable.
    key(stream, 'backspace')
    screen('home parent', lambda im: face(im.getpixel((301, 156))))
    key(stream, 'delete')
    key(stream, 'ret')
    rejected(warning)
    key(stream, 'esc')
    row()
    require(vm, b'[ -f Documents/keep ] && [ -f Welcome.txt ]')
    place(285)
    key(stream, 'end')  # Scroll to the last system PNG (terminal.png).
    key(stream, 'ret')
    screen('PNG preview', lambda im: im.getpixel((468, 260))[0] < 60 and
           im.getpixel((469, 305))[2] < 90)
    key(stream, 'esc')
    # A renamed PNG works, replacing its contents must invalidate the preview.
    require(vm, b'cp /usr/share/icons/mini/terminal.png Downloads/image')
    place(242)
    row()
    key(stream, 'ret')
    screen('renamed PNG', lambda im: im.getpixel((468, 260))[0] < 60 and
           im.getpixel((469, 305))[2] < 90)
    key(stream, 'esc')
    require(vm, b'echo text > Downloads/image')
    key(stream, 'ret')
    screen('new preview', lambda im: paper(im.getpixel((468, 260))) and
           INK in im.crop((164, 142, 212, 158)).getdata())
    key(stream, 'esc')
    key(stream, 'esc')
    desktop(stream, ppm)
    taskbar(stream, 'terminal')
    prompt(stream, ppm, 171)
    type_keys(stream, 'sleep 30\n')
    key(stream, 'ctrl', 'c')
    type_keys(stream, 'exit\n')
    screen('shell exit', lambda im: RED in im.crop((159, 459, 653, 488)).getdata())
    key(stream, 'ret')
    prompt(stream, ppm)
    key(stream, 'esc')
    desktop(stream, ppm)
    no_ptys(vm)
    if b'/bin/fileops' in console(vm, b'ps'):
        raise RuntimeError('Files worker still running after closing its window')
    print('OK: PNG bytes, guest PTY, UTF-8, shared files, copy, move, recursive delete and denials')


def check_win32(vm):
    output = console(vm, b"wibo Apps/Lua.exe -e 'print(_VERSION,6*7);io.flush()'; echo rc=$?")
    if b'\nLua 5.4\t42\nrc=0\n' not in output:
        raise RuntimeError(output.decode(errors='replace'))
    output = console(vm, b"tcc Apps/Calc.c -o cli.exe && echo '21 * 2' | wibo cli.exe; echo rc=$?")
    if b'Win32 calculator' not in output or b'= 42\n' not in output or b'rc=0\n' not in output:
        raise RuntimeError(output.decode(errors='replace'))
    require(vm, b'rm cli.exe && [ ! -w /Apps ] && [ ! -w /Apps/Terminal.exe ]')
    out = console(vm, b"echo Guest | wibo Apps/Hello.exe; printf '+\\nr\\nq\\n' | wibo Apps/Counter.exe")
    if b'Welcome, Guest!' not in out or b'Counter: 1' not in out:
        raise RuntimeError(out.decode(errors='replace'))
    print('OK: Win32 Lua 5.4, TinyCC cross compiler and calculator')


def import_source(tmp, root):
    # A known-good PE, a corrupt image with a valid-looking prefix and two
    # host files we must never expose, even when given a whole directory.
    path = Path(tmp) / 'source, with spaces'
    path.mkdir()
    image = (root / '.cache/mini/Calc.exe').read_bytes()
    (path / 'From PC.EXE').write_bytes(image)
    (path / 'broken.exe').write_bytes(image[:512])
    (path / 'other.txt').write_text('not selected')
    (path / 'linked.exe').symlink_to('From PC.EXE')
    return path


def check_import(vm, stream, ppm, host):
    def screen(state, matches):
        wait_for_screen(stream, ppm, state, matches)

    def ready(im):
        return face(im.getpixel((591, 440)))

    def installed():
        screen('copied but not started', lambda im: ready(im) and
               SUCCESS in im.crop((167, 418, 561, 457)).getdata())
        no_ptys(vm)
        require(vm, b'grep -q "populated 0" /sys/fs/cgroup/apps/cgroup.events')

    def preview():
        screen('PE preview', lambda im: face(im.getpixel((674, 101))) and
               BLUE in im.crop((345, 140, 710, 170)).getdata())

    # Exercise the real Programs shortcut and the Windows-to-window route.
    taskbar(stream, 'files')
    files_home(stream, ppm, False)
    click(stream, 543, 100)
    screen('system clients', lambda im: face(im.getpixel((301, 156))) and
           im.getpixel((580, 177)) == HIGHLIGHT)
    key(stream, 'end')
    key(stream, 'ret')  # /Apps/Terminal.exe
    preview()
    desktop_client(vm, 'Terminal', False)
    key(stream, 'ctrl', 'ret')
    prompt(stream, ppm)
    desktop_client(vm, 'Terminal')
    key(stream, 'esc')
    desktop(stream, ppm)
    desktop_client(vm, 'Terminal', False)
    taskbar(stream, 'files')
    preview()
    key(stream, 'esc')
    key(stream, 'esc')
    desktop(stream, ppm)
    desktop_client(vm, 'Files', False)

    require(vm, b'cp Apps/Counter.exe Downloads/Local.exe && '
            b'ln -s Local.exe Downloads/link.exe && [ ! -e Apps/Local.exe ]')
    if host:
        mounted = console(vm, b'cat /proc/mounts')
        if b'mini-import /Import 9p ro,nosuid,nodev,noexec' not in mounted:
            raise RuntimeError('VirtFS inbox was not mounted read-only')
        require(vm, b'[ ! -e /Import/other.txt ] && [ ! -e /Import/linked.exe ] && '
                b'! touch /Import/new && [ ! -e "Apps/From PC.EXE" ]')
        # The guest sees a launch-time snapshot, not a live host directory.
        (host / 'From PC.EXE').write_bytes(b'changed')
    taskbar(stream, 'importer')
    screen('import sources', ready)
    desktop_client(vm, 'Import')
    if host:
        key(stream, 'end')
        screen('truncated EXE', lambda im: off_face(im.getpixel((591, 440))) and
               RED in im.crop((168, 415, 559, 465)).getdata())
        key(stream, 'ret')
        require(vm, b'[ ! -e Apps/broken.exe ]')
        key(stream, 'home')
        screen('host EXE', ready)
        click(stream, 682, 436)
        installed()
        hashes = console(vm, b'sha256sum Apps/Calc.exe "Apps/From PC.EXE"').splitlines()
        if hashes[1].split()[0] != hashes[2].split()[0]:
            raise RuntimeError('Import changed the bytes of the selected EXE')
        key(stream, 'ret')
        preview()
        no_ptys(vm)
        key(stream, 'ctrl', 'ret')
        screen('imported calculator', lambda im: im.getpixel((190, 192)) == WHITE and
               im.getpixel((706, 353)) == BLACK)
        type_keys(stream, '6 * 7\n')
        screen('result from imported PE', lambda im: WHITE in im.crop((182, 205, 203, 219)).getdata())
        key(stream, 'esc')
        key(stream, 'esc')
        desktop(stream, ppm)
        taskbar(stream, 'importer')
        screen('restored importer', ready)
        key(stream, 'tab')
    screen('Downloads EXE', lambda im: ready(im) and im.getpixel((346, 112)) == BUTTON_MARK)
    require(vm, b'mv Downloads/Local.exe Downloads/bak && cp Apps/Calc.exe Downloads/Local.exe')
    key(stream, 'ret')
    screen('changed import rejected', lambda im: RED in im.crop((168, 415, 559, 465)).getdata())
    require(vm, b'[ ! -e Apps/Local.exe ]')
    key(stream, 'f5')
    screen('refreshed EXE', lambda im: ready(im) and RED not in im.crop((168, 415, 559, 465)).getdata())
    key(stream, 'ret')
    installed()
    require(vm, b'echo keep >Apps/Local.exe')
    key(stream, 'f5')
    screen('refresh after import', lambda im: ready(im) and
           SUCCESS not in im.crop((167, 418, 561, 457)).getdata())
    key(stream, 'ret')
    screen('no overwrite', lambda im: RED in im.crop((168, 415, 559, 465)).getdata())
    require(vm, b'[ "$(cat Apps/Local.exe)" = keep ] && [ ! -e Apps/link.exe ] && '
            b'rm Downloads/Local.exe Downloads/link.exe Downloads/bak Apps/Local.exe')
    if host:
        require(vm, b'rm "Apps/From PC.EXE"')
    key(stream, 'esc')
    desktop(stream, ppm)
    desktop_client(vm, 'Import', False)
    print('OK: desktop PE processes, explicit import, guest only, no autorun or overwrite; host:', bool(host))


def check_workspace(vm, stream, ppm):
    def screen(state, matches):
        wait_for_screen(stream, ppm, state, matches)

    def address(path):
        key(stream, 'ctrl', 'l')
        type_keys(stream, path + '\n')

    def listing():
        screen('directory rows', lambda im: HIGHLIGHT in im.crop((578, 160, 590, 387)).getdata()
               and any(face(px) for px in im.crop((710, 432, 767, 438)).getdata()))

    def source():
        screen('editable document', lambda im: code_bg(im.getpixel((158, 391))))

    def program_button(im, match):
        return match(im.getpixel((675, 104)))

    def result(error=False):
        screen('program exit status', lambda im: im.getpixel((706, 353)) == BLACK and
               program_button(im, face) and
               (RED in im.crop((155, 438, 670, 465)).getdata()) == error)

    # The addresses are resolved by the session worker. These mounts used
    # to be excluded entirely, even for listing and reading ordinary files.
    taskbar(stream, 'files')
    listing()
    address('/proc/version')
    screen('live /proc/version', lambda im: paper(im.getpixel((562, 307))) and
           INK in im.crop((163, 142, 408, 161)).getdata() and
           program_button(im, paper))
    key(stream, 'esc')
    # The bundled fixture decodes in the preview, the wallpaper button
    # promotes it over the desktop gradient, and pressing it again gives
    # the background back to the theme.
    if b'rc=0' in console(vm, b'[ -f /home/guest/Documents/'
                             b'corex-background-test.png ]; echo rc=$?'):
        address('/home/guest/Documents/corex-background-test.png')
        screen('wallpaper staged', lambda im:
               im.getpixel((468, 260))[1] > im.getpixel((468, 260))[0] + 30 and
               BUTTON_TEXT in im.crop((666, 84, 756, 116)).getdata())
        click(stream, 722, 101)  # Promote the staged image.
        key(stream, 'esc')
        key(stream, 'esc')
        wait_for_screen(stream, ppm, 'wallpaper replaces the gradient',
                        lambda im: im.getpixel((144, 544)) == (22, 35, 63))
        taskbar(stream, 'files')
        listing()
        address('/home/guest/Documents/corex-background-test.png')
        click(stream, 722, 101)  # Same entry again: restore the theme.
        key(stream, 'esc')
        key(stream, 'esc')
        desktop(stream, ppm)
        taskbar(stream, 'files')
        listing()
    for path in ('/sys', '/dev'):
        address(path)
        listing()
        screen(path + ' read-only', lambda im: off_face(im.getpixel((335, 440))))
    address('/bin/busybox')
    screen('binary hex preview', lambda im: BLUE in im.crop((264, 439, 315, 464)).getdata()
           and INK in im.crop((163, 142, 408, 161)).getdata())
    key(stream, 'esc')
    require(vm, b'mkdir many && cd many && touch $(seq 1 240) && echo old >z && cd ..')
    address('/home/guest/many')
    listing()
    key(stream, 'end')
    screen('last file on a later page', lambda im: im.getpixel((581, 372)) == HIGHLIGHT)
    key(stream, 'ret')
    screen('text edit available', lambda im: program_button(im, face))
    key(stream, 'ctrl', 'e')
    source()
    key(stream, 'ctrl', 'a')
    key(stream, 'f8')
    type_keys(stream, 'vbh\n')
    key(stream, 'f8')
    key(stream, 'ctrl', 's')
    screen('UTF-8 saved', lambda im: BLUE in im.crop((391, 439, 540, 465)).getdata())
    require(vm, '[ "$(cat many/z)" = мир ] && echo external >many/z'.encode())
    type_keys(stream, 'unsaved')
    key(stream, 'ctrl', 's')
    screen('refuse stale save', lambda im: RED in im.crop((156, 436, 720, 466)).getdata())
    key(stream, 'esc')
    screen('discard confirmation', lambda im: risk_face(im.getpixel((500, 355))))
    key(stream, 'ret')
    listing()
    require(vm, b'[ "$(cat many/z)" = external ]')

    # Launch is always explicit. Test actual canvas input and a real JS
    # process on its own PTY, not just a pre-rendered sample window.
    address('/home/guest/Apps')
    listing()
    click(stream, 398, 446)  # + App
    type_keys(stream, 'demo\n')
    source()
    require(vm, b'[ -x Apps/demo.js ] && [ ! -e Apps/out ] && '
            b'[ ! -w /sys/fs/cgroup/apps/cgroup.kill ]')
    key(stream, 'ctrl', 'ret')
    label = (390, 195, 535, 235)
    screen('JS canvas', lambda im: face(im.getpixel((315, 281))) and
           program_button(im, risk_face) and INK in im.crop(label).getdata())
    initial = pixels(ppm, label)
    click(stream, 372, 298)
    screen('JS counter click', lambda im: im.crop(label).tobytes() != initial)
    rows = [line.split() for line in console(vm, b'ps').splitlines()]
    if not any(row[1:2] == [b'guest'] and row[4:5] == [b'/bin/js'] for row in rows):
        raise RuntimeError('No guest JS process')
    key(stream, 'esc')
    source()
    key(stream, 'ctrl', 'a')
    type_keys(stream, 'print(6*7)\nsh("id>out")\n')
    # The tablet and PS/2 keyboard are separate devices. Don't let a click
    # overtake the final Enter on an emulated, heavily loaded display.
    screen('third line caret', lambda im: im.getpixel((224, 192)) == WHITE and
           code_bg(im.getpixel((158, 391))))
    click(stream, 604, 101)  # Save
    screen('JS source saved', lambda im: BLUE in im.crop((391, 439, 540, 465)).getdata())
    require(vm, b'[ "$(head -n 1 Apps/demo.js)" = "print(6*7)" ] && [ ! -e Apps/out ]')
    click(stream, 722, 101)  # Run
    result()
    require(vm, b'grep -q "uid=1000(guest) gid=1000(guest)" Apps/out')
    key(stream, 'esc')
    source()
    key(stream, 'ctrl', 'a')
    type_keys(stream, 'print(')
    key(stream, 'ctrl', 'ret')  # Save, then surface the interpreter's real error.
    result(error=True)
    screen('JS syntax error on PTY', lambda im: WHITE in im.crop((166, 139, 540, 165)).getdata())
    key(stream, 'esc')
    key(stream, 'esc')
    listing()
    key(stream, 'ctrl', 'p')
    type_keys(stream, 'input.sh\n')
    source()
    key(stream, 'ctrl', 'a')
    type_keys(stream, 'read x\necho $x>answer\nexit 7\n')
    key(stream, 'ctrl', 'ret')
    screen('interactive shell app', lambda im: im.getpixel((706, 353)) == BLACK
           and program_button(im, risk_face))
    type_keys(stream, 'hello\n')
    result(error=True)
    require(vm, b'[ "$(cat Apps/answer)" = hello ]')
    no_ptys(vm)
    key(stream, 'esc')
    key(stream, 'esc')
    listing()

    def win32_prompt(y):
        screen('Win32 console input', lambda im: program_button(im, risk_face) and
               im.getpixel((190, y)) == WHITE and im.getpixel((706, 353)) == BLACK)
        jobs = [row.split() for row in console(vm, b'ps').splitlines()]
        members = console(vm, b'cat /sys/fs/cgroup/apps/cgroup.procs').splitlines()[1:-1]
        if not any(row[1:2] == [b'guest'] and row[4:5] == [b'wibo'] and row[0] in members
                   for row in jobs):
            raise RuntimeError('No Win32 guest process in the app cgroup')

    # An .exe name creates real C source. A pre-existing file must survive
    # compilation; identical rebuilds must not fill RAM with copies.
    require(vm, b'echo keep >Apps/win.exe && cp Apps/Lua.exe Apps/l.EXE')
    key(stream, 'ctrl', 'p')
    type_keys(stream, 'win.exe\n')
    source()
    for launch in ('click', 'shortcut'):
        if launch == 'click':
            click(stream, 722, 101)
        else:
            key(stream, 'ctrl', 'ret')
        win32_prompt(212)
        type_keys(stream, '6 * 7\nq\n')
        result()
        require(vm, b'[ "$(cat Apps/win.exe)" = keep ] && [ -s Apps/win-2.exe ] && '
                b'[ ! -e Apps/win-3.exe ] && [ -f Apps/win.c ]')
        key(stream, 'esc')
        source()
    key(stream, 'ctrl', 'a')
    type_keys(stream, 'int main(){return 7;}')
    key(stream, 'ctrl', 'ret')
    result(error=True)
    require(vm, b'wibo Apps/win-3.exe; [ "$?" = 7 ]')
    key(stream, 'esc')
    source()
    key(stream, 'ctrl', 'a')
    type_keys(stream, 'int (')
    key(stream, 'ctrl', 'ret')
    result(error=True)
    require(vm, b'[ ! -e Apps/win-4.exe ]')
    key(stream, 'esc')
    key(stream, 'esc')
    listing()
    address('/home/guest/Apps/win.exe')
    screen('invalid EXE', lambda im: RED in im.crop((245, 140, 725, 170)).getdata())
    key(stream, 'ctrl', 'ret')
    no_ptys(vm)
    key(stream, 'esc')
    listing()

    def preview_exe():
        address('/home/guest/Apps/l.EXE')
        screen('Win32 preview', lambda im: program_button(im, face) and
               BLUE in im.crop((345, 140, 710, 170)).getdata())

    preview_exe()
    require(vm, b'mv Apps/l.EXE Apps/old && cp Apps/old Apps/l.EXE')
    key(stream, 'ctrl', 'ret')
    result(error=True)  # Replaced since preview; even identical bytes are a new file.
    key(stream, 'esc')
    listing()
    preview_exe()
    click(stream, 722, 101)
    win32_prompt(172)
    type_keys(stream, 'print(12*12)\n')
    screen('Lua.exe REPL', lambda im: im.getpixel((190, 212)) == WHITE and
           WHITE in im.crop((166, 184, 198, 201)).getdata())
    key(stream, 'esc')
    listing()
    no_ptys(vm)
    require(vm, b'grep -q "populated 0" /sys/fs/cgroup/apps/cgroup.events')
    print('OK: PE preview and replacement, C build, no clobber, Win32 PTY, exit and stop')
    key(stream, 'esc')
    desktop(stream, ppm)
    print('OK: system mounts, binary, large folder, UTF-8 edits, conflict, JS GUI, PTY and exit')


def ptys(vm):
    # The new shell can reuse either old PTY number, or get a different
    # one if the previous slaves have not finished closing yet.
    names = b' '.join(console(vm, b'ls /dev/pts').splitlines()[1:-1]).split()
    if b'ptmx' not in names:
        raise RuntimeError('Missing devpts multiplexer')
    names.remove(b'ptmx')
    return names


def no_ptys(vm):
    if ptys(vm):
        raise RuntimeError('Leftover PTY after closing the session')


def processes(vm, root, background=False, terminal=True, app=False, *, native=False):
    # The privileged shell/worker changes UID, its controller never does.
    desktop_client(vm, 'Files', native=native)
    desktop_client(vm, 'Terminal', terminal, native=native)
    user = b'root' if root else b'guest'
    users = [b'guest', user] if terminal else [b'guest']
    # Check both jobs and their actual cgroup, not just the badge or the
    # number of devices. Allow exec and cgroup.kill to finish in any order.
    end = monotonic() + 5
    while monotonic() < end:
        rows = [line.split() for line in console(vm, b'ps').splitlines()]
        shells = sorted(r[1] for r in rows if r[-2:] == [b'/bin/sh', b'-i'])
        workers = [r[1] for r in rows if r[4:5] == [b'/bin/fileops']]
        jobs = [r[1] for r in rows if r[-2:] == [b'sleep', b'73']]
        scripts = [r for r in rows if r[4:] == [b'/bin/sh', b'/proc/self/fd/3']]
        children = [r for r in rows if r[-2:] == [b'sleep', b'74']]
        members = console(vm, b'cat /sys/fs/cgroup/apps/cgroup.procs').splitlines()[1:-1]
        devices = ptys(vm)
        if (shells == users and workers == [user] and jobs == ([user] if background else [])
                and [r[1] for r in scripts] == [r[1] for r in children] == ([user] if app else [])
                and sorted(members) == sorted(r[0] for r in scripts + children)
                and len(devices) == int(terminal) + int(app)):
            return
        sleep(0.1)
    raise RuntimeError(f'Incorrect session: {shells=}, {workers=}, {jobs=}, '
                       f'{scripts=}, {children=}, {members=}, {devices=}')


def files_home(stream, ppm, root):
    badge = DANGER if root else PAPER
    wait_for_screen(stream, ppm, 'fresh home and empty clipboard',
                    lambda im: (im.getpixel((688, 550)) == badge if root
                                else paper(im.getpixel((688, 550)))) and
                    off_face(im.getpixel((694, 105))) and im.getpixel((161, 156)) == BUTTON_MARK and
                    im.getpixel((580, 177)) == HIGHLIGHT)


def check_root_app(vm, stream, ppm):
    # Files is at /etc as root; the already running root Terminal must not
    # share its PTY or cgroup with this program. Use only disposable VM files.
    def screen(state, matches, probes=()):
        wait_for_screen(stream, ppm, state, matches, probes=probes)

    def source():
        screen('root script editor', lambda im: code_bg(im.getpixel((158, 391))))

    def confirm():
        key(stream, 'ctrl', 'ret')
        screen('confirm running as root', lambda im: risk_face(im.getpixel((500, 355))) and
               im.getpixel((688, 550)) == DANGER)

    key(stream, 'ctrl', 'l')
    type_keys(stream, '/home/guest/Apps/Calc.exe\n')
    # The root PE preview paints its red exe hint on the header line; the
    # old not-face probe there now trips over the darker button band.
    screen('EXE preview as root', lambda im:
           RED in im.crop((230, 144, 420, 166)).getdata())
    key(stream, 'ctrl', 'ret')
    processes(vm, True)
    key(stream, 'esc')
    click(stream, 194, 156)
    screen('home of root', lambda im: im.getpixel((161, 156)) == BUTTON_MARK)
    key(stream, 'ret')  # /root/Apps
    screen('empty Apps', lambda im: face(im.getpixel((301, 156))) and
           paper(im.getpixel((580, 177))))
    key(stream, 'ctrl', 'p')
    type_keys(stream, 'proof.sh\n')
    source()
    key(stream, 'ctrl', 'a')
    type_keys(stream, 'umask 022\nid>/etc/app\nsleep 74 &\nread x\n')
    confirm()
    key(stream, 'esc')
    source()
    processes(vm, True)
    require(vm, b'[ ! -e /etc/app ]')
    confirm()
    key(stream, 'ret')
    screen('root app PTY', lambda im: im.getpixel((706, 353)) == BLACK and
           risk_face(im.getpixel((675, 104))))
    processes(vm, True, app=True)
    require(vm, b'grep -q "uid=0(root) gid=0(root)" /etc/app')
    # Leave both the script and a background job running until logout.
    print('OK: root app requires confirmation, cancellation, separate PTY and UID 0')


def check_access(vm, stream, ppm):
    def screen(state, matches):
        wait_for_screen(stream, ppm, state, matches)

    def files(root):
        taskbar(stream, 'files')
        files_home(stream, ppm, root)
        processes(vm, root)
        key(stream, 'ctrl', 'x')
        screen('file clipboard', lambda im: face(im.getpixel((694, 105))))

    # The terminal asks for consent before granting: su declines first,
    # then on accepts. Rows: banner 0-1, prompt 2 (command echo),
    # marker 3, prompt 4 (probe and su echo), question 5 (cy 191),
    # Cancelled 6, prompt 7 (on echo), question 8 (cy 251).
    # A probe key and a marker line prove keystrokes and rendering before
    # the consent predicate is allowed to blame the su/on scripts.
    taskbar(stream, 'terminal')
    prompt(stream, ppm)
    files(False)
    taskbar(stream, 'terminal')
    prompt(stream, ppm)
    type_keys(stream, 'echo ZZZZZZZZZZ\n')
    screen('row below prompt prints',
           lambda im: WHITE in im.crop((175, 146, 500, 168)).getdata())
    type_keys(stream, 'x')
    screen('key echo before su',
           lambda im: WHITE in im.crop((265, 164, 300, 180)).getdata())
    key(stream, 'backspace')
    type_keys(stream, 'su\n')
    screen('root consent question',
           lambda im: WHITE in im.crop((175, 187, 782, 447)).getdata() and
           paper(im.getpixel((688, 550))))
    type_keys(stream, 'n\n')
    type_keys(stream, 'on\n')
    screen('root consent question again',
           lambda im: WHITE in im.crop((300, 246, 782, 447)).getdata() and
           paper(im.getpixel((688, 550))))
    type_keys(stream, 'y\n')
    prompt(stream, ppm, root=True)
    files(True)
    click(stream, 194, 328)  # /etc was not writable with the old worker.
    screen('system directory', lambda im: im.getpixel((161, 328)) == BUTTON_MARK)
    key(stream, 'insert')
    type_keys(stream, 'admin\n')
    screen('root file created', lambda im: im.getpixel((161, 328)) == BUTTON_MARK)
    require(vm, b'[ -f /etc/admin ] && [ ! -w /etc/admin ] && [ "$(id -u)" = 1000 ]')
    check_root_app(vm, stream, ppm)
    taskbar(stream, 'terminal')
    prompt(stream, ppm, root=True)
    type_keys(stream, 'umask 022;id>/etc/r;pwd>>/etc/r;sleep 73 &\n')
    processes(vm, True, background=True, app=True)
    output = console(vm, b'cat /etc/r')
    if b'uid=0(root) gid=0(root) groups=0(root)\n/root\n' not in output:
        raise RuntimeError('The graphical shell did not become root in /root')
    type_keys(stream, 'exit\n')
    prompt(stream, ppm)
    files(False)  # Neither the root worker, app, clipboard nor either job may survive.
    taskbar(stream, 'terminal')
    prompt(stream, ppm)
    type_keys(stream, 'on\ny\n')
    prompt(stream, ppm, root=True)
    processes(vm, True)
    type_keys(stream, 'off\n')
    prompt(stream, ppm)
    processes(vm, False)
    key(stream, 'esc')
    taskbar(stream, 'files')
    click(stream, 765, 45)  # Close Files, even if the refresh is still underway.
    desktop(stream, ppm)
    no_ptys(vm)
    require(vm, b'[ ! -w /etc ]')
    print('OK: root consent (su/on), on and off commands, root Files and PTY, guest logout')


def check_restarts(vm, stream, ppm, args):
    # Run both like a stand-alone ISO (no dedicated memory) and through
    # the shipped BIOS launcher. Do not infer privilege from a badge alone.
    retained = not args.offline
    if retained:
        require(vm, b'[ -e /sys/bus/pci/devices/0000:00:1c.0/resource2 ]')
    else:
        require(vm, b'[ ! -e /sys/bus/pci/devices/0000:00:1c.0/resource2 ]')
    mounts = console(vm, b'cat /proc/mounts')

    def menu():
        click(stream, 56, 570)
        # The tablet rounds the position down by a pixel, so aim at the
        # middle of the row rather than its top edge.
        click(stream, 136, 471)
        wait_for_screen(stream, ppm, 'Quick restart selected',
                        lambda im: im.getpixel((159, 205)) == BUTTON_MARK and
                        face(im.getpixel((408, 470))))

    def restart(full, root):
        require(vm, b'touch marker')
        if full:
            # Reach Restart with the keyboard alone. Select the full reboot.
            for code in ('meta_l', 'up', 'up', 'ret', 'down'):
                key(stream, code)
            wait_for_screen(stream, ppm, 'Full reboot selected',
                            lambda im: im.getpixel((159, 303)) == BUTTON_RED and
                            risk_face(im.getpixel((408, 470))))
            key(stream, 'ret')
        else:
            menu()
            click(stream, 527, 486)
        guest_console(vm, args)  # Fresh serial login; must still be unprivileged.
        jobs = console(vm, b'ps')
        if (b'/bin/init live' in jobs) == full or b'sleep 73' in jobs or b'/bin/fileops' in jobs:
            raise RuntimeError('Incorrect init or leftover applications after restart')
        if mounts != console(vm, b'cat /proc/mounts'):
            raise RuntimeError('Changed or stacked mounts after restart')
        require(vm, b'[ ! -e marker ]' if full else b'[ -f marker ]')
        no_ptys(vm)
        choose_language(vm, stream, ppm, args)
        if args.offline:
            key(stream, 'f7')
        else:
            connected(stream, ppm, True)
            key(stream, 'ret')
        desktop(stream, ppm)
        taskbar(stream, 'files')
        files_home(stream, ppm, root)
        processes(vm, root, terminal=False)

    # Enter root from the terminal command; the role reaches Files while
    # the shell stays open. Cancel once.
    taskbar(stream, 'files')
    files_home(stream, ppm, False)
    taskbar(stream, 'terminal')
    prompt(stream, ppm)
    type_keys(stream, 'on\ny\n')
    prompt(stream, ppm, root=True)
    taskbar(stream, 'files')
    files_home(stream, ppm, True)
    processes(vm, True)
    menu()
    click(stream, 210, 318)
    key(stream, 'esc')
    files_home(stream, ppm, True)
    restart(full=False, root=True)
    require(vm, b'[ -f /etc/admin ] && [ ! -w /etc/admin ]')
    click(stream, 194, 328)
    wait_for_screen(stream, ppm, 'system folder', lambda im: im.getpixel((161, 328)) == BUTTON_MARK)
    key(stream, 'insert')
    type_keys(stream, 'again\n')
    wait_for_screen(stream, ppm, 'root write after restart',
                    lambda im: im.getpixel((161, 328)) == BUTTON_MARK)
    require(vm, b'[ -f /etc/again ] && [ ! -w /etc/again ]')

    # Closing Files as the only privileged app must revoke the saved role.
    click(stream, 765, 45)
    desktop(stream, ppm)
    restart(full=retained, root=False)
    taskbar(stream, 'terminal')
    prompt(stream, ppm)
    type_keys(stream, 'on\ny\n')
    prompt(stream, ppm, root=True)
    taskbar(stream, 'files')
    files_home(stream, ppm, True)
    taskbar(stream, 'terminal')
    prompt(stream, ppm, root=True)
    if args.offline:
        taskbar(stream, 'importer')
        wait_for_screen(stream, ppm, 'import unavailable in root session',
                        lambda im: RED in im.crop((448, 201, 493, 249)).getdata())
        processes(vm, True)  # No new root or guest file worker for imports.
        key(stream, 'esc')
        taskbar(stream, 'terminal')
        prompt(stream, ppm, root=True)
        # Removing the PE must disable its window: no native substitute.
        type_keys(stream, 'mv /Apps/Computer.exe /Apps/hold\n')
        require(vm, b'[ ! -e /Apps/Computer.exe ] && [ -s /Apps/hold ]')
        taskbar(stream, 'computer')
        wait_for_screen(stream, ppm, 'missing Computer.exe',
                        lambda im: RED in im.crop((220, 220, 640, 260)).getdata())
        desktop_client(vm, 'Computer', False)
        taskbar(stream, 'terminal')
        type_keys(stream, 'mv /Apps/hold /Apps/Computer.exe\n')
        require(vm, b'[ -s /Apps/Computer.exe ]')
        taskbar(stream, 'computer')
        wait_for_screen(stream, ppm, 'restored Computer.exe',
                        lambda im: INK in im.crop((235, 178, 519, 214)).getdata())
        desktop_client(vm, 'Computer')
        key(stream, 'esc')
        taskbar(stream, 'terminal')
    # Only in the disposable guest RAM filesystem. An already-running
    # process survives a rename, but the next exec must really fail.
    type_keys(stream, 'mv /bin/fileops /bin/worker;sleep 73 &\n')
    processes(vm, True, background=True)
    require(vm, b'[ ! -e /bin/fileops ] && [ -x /bin/worker ]')
    taskbar(stream, 'files')
    files_home(stream, ppm, True)
    click(stream, 765, 45)
    desktop(stream, ppm)
    taskbar(stream, 'files')
    reason = (350, 277, 763, 320)

    def failed(im):
        return (RED in im.crop((330, 203, 769, 244)).getdata() and
                INK in im.crop(reason).getdata())

    wait_for_screen(stream, ppm, 'missing file service and OS error', failed)
    missing = pixels(ppm, reason)
    if b'/bin/fileops' in console(vm, b'ps'):
        raise RuntimeError('Missing file service still running')
    # Keep the executable bit but break the format: ENOEXEC, not ENOENT.
    taskbar(stream, 'terminal')
    type_keys(stream, 'mv /bin/worker /bin/fileops;echo bad >/bin/fileops\n')
    require(vm, b'[ -x /bin/fileops ] && [ "$(cat /bin/fileops)" = bad ]')
    taskbar(stream, 'files')
    wait_for_screen(stream, ppm, 'invalid executable format',
                    lambda im: failed(im) and im.crop(reason).tobytes() != missing)
    restart(full=True, root=retained)
    require(vm, b'[ -x /bin/fileops ] && [ ! -e /bin/worker ]')
    require(vm, b'[ ! -e /etc/admin ] && [ ! -e /etc/again ]')
    if not retained:
        # On a fresh, diskless boot the root switch works immediately.
        taskbar(stream, 'terminal')
        prompt(stream, ppm)
        type_keys(stream, 'on\ny\n')
        prompt(stream, ppm, root=True)
        taskbar(stream, 'files')
        files_home(stream, ppm, True)
    taskbar(stream, 'terminal')
    prompt(stream, ppm, root=True)
    processes(vm, True)
    type_keys(stream, 'off\n')
    prompt(stream, ppm)
    processes(vm, False)
    print('OK: Files login, live restart, guest logout, full reboot, VM RAM:', retained)
    if not retained:
        type_keys(stream, 'on\ny\n')
        prompt(stream, ppm, root=True)
        processes(vm, True)
        check_recovery(vm, stream, ppm)


def check_recovery(vm, stream, ppm):
    # Start in the root terminal on the last offline boot. Disable the
    # actual loader in guest RAM, not via a privileged debug switch.
    type_keys(stream, 'mv /bin/wibo /bin/w;cd /Apps;mv Computer.exe c;ln Files.exe Computer.exe\n')
    require(vm, b'[ ! -e /bin/wibo ] && [ /Apps/Computer.exe -ef /Apps/Files.exe ]')
    taskbar(stream, 'network')
    home(stream, ppm)
    desktop_client(vm, 'Network', native=True)
    key(stream, 'f7')
    wait_for_screen(stream, ppm, 'back from offline mode',
                    lambda im: im.getpixel((760, 105)) == BLACK and
                    im.getpixel((688, 550)) == DANGER)
    desktop_client(vm, 'Network', False)
    # The PE exists and is valid but belongs to a different application.
    taskbar(stream, 'computer')
    wait_for_screen(stream, ppm, 'mismatched system PE rejected',
                    lambda im: RED in im.crop((220, 220, 640, 260)).getdata())
    desktop_client(vm, 'Computer', False)
    taskbar(stream, 'terminal')
    type_keys(stream, 'mv c Computer.exe\n')
    require(vm, b'[ -s /Apps/Computer.exe ] && [ ! -e /Apps/c ]')
    # Switching users must close both old PE controllers and recreate the
    # PTY and file worker without relying on wibo, even for the next login.
    type_keys(stream, 'off\n')
    prompt(stream, ppm)
    processes(vm, False, native=True)
    type_keys(stream, 'echo alive >ok\n')
    require(vm, b'grep -q alive ok')
    key(stream, 'esc')
    desktop(stream, ppm)
    taskbar(stream, 'files')
    files_home(stream, ppm, False)
    click(stream, 765, 45)
    desktop(stream, ppm)
    taskbar(stream, 'importer')
    wait_for_screen(stream, ppm, 'Import without wibo',
                    lambda im: BUTTON_MARK in (im.getpixel((176, 112)), im.getpixel((346, 112))))
    desktop_client(vm, 'Import', native=True)
    key(stream, 'esc')
    desktop(stream, ppm)
    desktop_controls(vm, stream, ppm, native=True)
    check_studio(vm, stream, ppm, native=True)
    check_snake(vm, stream, ppm, native=True)
    check_browser(vm, stream, ppm, native=True)
    no_ptys(vm)
    print('OK: all nine desktop apps without wibo; mismatched PE refused')


def check_snake(vm, stream, ppm, *, native=False):
    head = (181, 252, 70)

    def score():
        with Image.open(ppm) as image:
            panel = image.resize((800, 600), Image.Resampling.NEAREST)
            return panel.crop((640, 154, 767, 198)).tobytes()

    taskbar(stream, 'snake')
    wait_for_screen(stream, ppm, 'Snake board and apple',
                    lambda im: im.getpixel((485, 285)) == head and
                    im.getpixel((557, 286)) == (255, 70, 85))
    desktop_client(vm, 'Snake', native=native)
    zero = score()
    click(stream, 707, 404)
    key(stream, 'spc')
    wait_for_screen(stream, ppm, 'paused game',
                    lambda im: face(im.getpixel((639, 400))) and
                    BUTTON_TEXT in im.crop((656, 396, 672, 415)).getdata())
    key(stream, 'ret')  # Continue straight, collect the apple and hit the wall.
    wait_for_screen(stream, ppm, 'Snake game over',
                    lambda im: im.getpixel((610, 285)) == head and risk_face(im.getpixel((639, 400))))
    if score() == zero:
        raise RuntimeError('Apple did not change the score')
    key(stream, 'ret')
    key(stream, 'up')
    wait_for_screen(stream, ppm, 'restart and turn',
                    lambda im: head in im.crop((478, 132, 620, 274)).getdata())
    if score() != zero:
        raise RuntimeError('Score was not cleared on restart')
    key(stream, 'esc')
    desktop(stream, ppm)
    desktop_client(vm, 'Snake', False)
    print('OK: Snake, pause, score, collision, restart and turn')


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
    match = face if available else off_face
    wait_for_screen(stream, ppm, 'physical keyboard form',
                    lambda im: im.getpixel((105, 226)) == BLUE and
                    match(im.getpixel((457, 459))) and paper(im.getpixel((150, 555))))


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
                        lambda im: im.getpixel((48, 161)) == HIGHLIGHT)
        key(stream, 'ret')
    wait_for_screen(stream, ppm, 'password focus',
                    lambda im: im.getpixel((105, 322)) == BLUE)
    type_keys(stream, 'x\n')
    wait_for_screen(stream, ppm, 'short Wi-Fi password',
                    lambda im: RED in im.crop((104, 372, 696, 432)).getdata())
    rejection = pixels(ppm, (104, 372, 696, 432))
    for code in 'wrongpass':
        key(stream, code)
    masked(stream, ppm, 9)
    key(stream, 'ret')
    wait_for_screen(stream, ppm, 'wrong password',
                    lambda im: RED in im.crop((104, 372, 696, 432)).getdata())
    if pixels(ppm, (104, 372, 696, 432)) != rejection:
        raise RuntimeError('Short Wi-Fi key produced a different password error')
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
                        lambda im: warn_bg(im.getpixel((122, 323))))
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
    # Some optical and USB boots only have a keyboard, no tablet.
    for code in ('meta_l', 'down', 'ret'):
        key(stream, code)
    connected(stream, ppm, not args.wifi)
    if args.dual:
        switch_to_ethernet(vm, stream, ppm)
    elif args.wifi:
        key(stream, 'f4')
        output = console(vm, b'while [ -f /run/udhcpc.pid ]; do sleep 1; done; '
                         b'ip route; ip -4 addr show dev wlan0; cat /etc/resolv.conf')
        if any(s in output for s in (b'default via', b'inet ', b'nameserver ')):
            raise RuntimeError('Stale Wi-Fi lease after disconnect')


def check_bios_cd(iso):
    # Cold-start a plain IDE CD at 2 GiB as well as testing the 96 MiB launcher.
    # A 32-bit-only emulator must explain the requirement before switching to VBE.
    for cpu, expected in [('qemu64', b'Corex | guest console:'),
                          ('qemu32', b'Corex requires an x86-64 CPU (long mode).')]:
        cmd = ['qemu-system-x86_64', '-nodefaults', '-machine', 'pc', '-m', '2048M',
               '-cpu', cpu, '-device', 'VGA', '-display', 'none', '-serial', 'stdio',
               '-cdrom', iso, '-boot', 'order=d', '-no-reboot']
        with Popen(cmd, stdin=DEVNULL, stdout=PIPE, stderr=STDOUT) as vm:
            try:
                banner = read_until(vm, expected, 75)
                loading = b'Corex | BIOS: loading x86-64 kernel' in banner
                if loading != (cpu == 'qemu64'):
                    raise RuntimeError(f'Wrong BIOS kernel selection for {cpu}')
            finally:
                vm.terminate()
        print('OK: BIOS CD, 2048 MiB,', cpu, expected.decode())


def check_no_acpi(iso):
    # The browser emulator runs this image with acpi: false on a virtio NIC,
    # so firmware tables alone must still route interrupts to a DHCP lease.
    # rtl8139 is interrupt-pin only, the class v86's virtio uses (no MSI-X).
    for model in ('virtio-net-pci', 'rtl8139'):
        cmd = ['qemu-system-x86_64', '-nodefaults', '-machine', 'pc,acpi=off',
               '-m', '2048M', '-cpu', 'qemu64', '-device', 'VGA', '-display',
               'none', '-nic', f'user,model={model},ipv6=off', '-serial',
               'stdio', '-cdrom', iso, '-boot', 'order=d', '-no-reboot']
        with Popen(cmd, stdin=PIPE, stdout=PIPE, stderr=STDOUT) as vm:
            try:
                read_until(vm, b'Please press Enter to activate this console.', 75)
                console(vm, b'')
                output = console(vm, b'for i in a b c d e f g h i j k l m n o p q r s t; '
                                 b'do [ -s /run/lease ] && break; sleep 1; done; '
                                 b'ip -4 addr; ip route; cat /etc/resolv.conf')
                for expected in (b'inet 10.0.2.15/24', b'default via 10.0.2.2 dev eth0',
                                 b'nameserver 10.0.2.3'):
                    if expected not in output:
                        raise RuntimeError(output.decode(errors='replace'))
                with gateway(b'gateway OK\n') as host:
                    if b'gateway OK' not in console(vm, b'wget -T 5 -qO - http://' + host + b'/'):
                        raise RuntimeError('No TCP route to the gateway')
            finally:
                vm.terminate()
        print('OK: no-ACPI boot with', model, 'reaches DHCP and the gateway')


def media_command(tmp, package, uefi, usb, secure_boot):
    iso = package / 'Corex.iso'
    if not iso.is_file() or (package / 'bzImage').exists():
        raise RuntimeError('Expected the extracted ZIP with a standalone Corex.iso')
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
                 '--enroll-generate', 'Corex OVMF test', '--microsoft-db', 'none',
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
    if args.offline and args.virtio:
        check_gpu_policy(tmp, folder)
    cmd = [folder / 'run', '--virtio' if args.virtio else '--vga']
    host = import_source(tmp, root) if args.import_exe else None
    if host:
        cmd += ['--import', host]
    if args.offline:
        cmd += ['--offline']
    elif args.dual:
        # One NIC is the AP's bridge port, the second is the client's eth0.
        cmd += ['-nic', 'user,model=virtio-net-pci,ipv6=off']
    elif wifi:
        # Only this test kernel boots with nofsgsbase. The 800x600 run
        # exercises all nine PE clients and Calc.exe, not the fallback.
        cmd += ['-append', 'vga=0x343', '-cpu', 'qemu64,+fsgsbase']
    if args.package:
        cmd = media_command(tmp, args.package, args.uefi, args.usb, args.secure_boot)
        if not args.uefi and not args.usb:
            check_bios_cd(args.package / 'Corex.iso')
            check_no_acpi(args.package / 'Corex.iso')
        if args.virtio:
            cmd.append('--virtio')
    monitor = f'{tmp}/qmp'
    ppm = f'{tmp}/screen.ppm'
    stall = None
    if args.package:
        # A silent host listener: slirp forwards 10.0.2.2 to the host
        # loopback, so the guest's fetch connects and then stalls until
        # wget's own timer fires, as in the field report.
        stall = socket(AF_INET, SOCK_STREAM)
        stall.setsockopt(SOL_SOCKET, SO_REUSEADDR, 1)
        stall.bind(('127.0.0.1', 0))
        stall.listen(4)
        stall_port = stall.getsockname()[1]

        def hold_accept():
            while True:
                try:
                    conn, _ = stall.accept()
                except OSError:
                    return

                def hold(c=conn):
                    try:
                        c.recv(4096)  # read the request, never answer
                        c.recv(4096)
                    except OSError:
                        pass

                Thread(target=hold, daemon=True).start()

        Thread(target=hold_accept, daemon=True).start()
    start = monotonic()
    vm = Popen([*cmd, '-display', 'none', '-qmp', f'unix:{monitor},server=on,wait=off'],
               stdin=PIPE, stdout=PIPE, stderr=STDOUT,
               env=dict(os.environ, MINI_VM_LOGIN='0' if args.offline else '1'))
    try:
        guest_console(vm, args)
        print(f'QEMU start to guest console: {monotonic() - start:.2f}s')
        if wifi and not args.dual:
            require(vm, b'grep -q nofsgsbase /proc/cmdline && ! grep -q fsgsbase /proc/cpuinfo')
        with socket(AF_UNIX) as sock:
            sock.settimeout(10)
            sock.connect(monitor)
            with sock.makefile('rwb', buffering=0) as stream:
                stream.readline()  # QMP greeting
                qmp(stream, 'qmp_capabilities')
                width, lang = choose_language(vm, stream, ppm, args)
                if not args.package and width != (800 if wifi and not args.dual else 1024):
                    raise RuntimeError(f'Unexpected width: {width}')
                if not args.offline:
                    online(vm, stream, ppm, folder, args)
                if args.package:
                    # Field report: a fetch that timed out oopsed the kernel.
                    # The output carries kallsyms names when it does.
                    out = console(vm, b'wget -T 4 -q http://10.0.2.2:%d/; echo rc=$?'
                                 % stall_port)
                    out += console(vm, b'echo post-timeout')
                    if b'Oops' in out or b'BUG: kernel' in out:
                        raise RuntimeError(
                            f'Kernel oops after wget timeout: '
                            f'{out.decode(errors="replace")[-900:]}')
                    if b'timed out' not in out:
                        raise RuntimeError(
                            f'Fetch did not time out: '
                            f'{out.decode(errors="replace")[-400:]}')
                    # The panel re-arms its inotify watches in place while
                    # the desktop reacts to directory bursts; hammer the
                    # watched icon directory so the fsnotify connector
                    # teardown path runs hot, as in the field session.
                    out = console(vm, b'i=0; while [ $i -lt 40 ]; do '
                                 b'echo x > /usr/share/icons/mini/zz$i; '
                                 b'rm -f /usr/share/icons/mini/zz$i; '
                                 b'i=$((i+1)); done; echo churned')
                    out += console(vm, b'sleep 3; echo settled')
                    if b'Oops' in out or b'BUG: kernel' in out:
                        raise RuntimeError(
                            f'Kernel oops during icon directory churn: '
                            f'{out.decode(errors="replace")[-900:]}')
                if args.package and not args.uefi and not args.usb:
                    # Test both runtimes and the privilege switch on the optical ISO.
                    check_win32(vm)
                    key(stream, 'esc')
                    desktop(stream, ppm)
                    check_access(vm, stream, ppm)
                    check_broken(vm, stream, ppm)
                    check_restarts(vm, stream, ppm, args)
                if not args.package:
                    if args.offline:
                        click(stream, 617, 127)
                    else:
                        key(stream, 'f7')
                    desktop(stream, ppm)
                    check_offline(vm)
                    if args.offline or width == 800:
                        # Test the two native layouts without booting extra guests.
                        check_artwork(vm, stream, ppm)
                        desktop_controls(vm, stream, ppm)
                        check_studio(vm, stream, ppm)
                        check_browser(vm, stream, ppm,
                                      net=not args.offline and
                                      (args.dual or not args.wifi))
                        check_win32(vm)
                        check_import(vm, stream, ppm, host)
                        check_apps(vm, stream, ppm, lang)
                        check_workspace(vm, stream, ppm)
                        check_access(vm, stream, ppm)
                        check_broken(vm, stream, ppm)
                        check_snake(vm, stream, ppm)
                        if args.offline:
                            check_restarts(vm, stream, ppm, args)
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
        if stall is not None:
            stall.close()
        if vm.poll() is None:
            vm.terminate()  # Also release an optional import snapshot.
            vm.wait(timeout=15)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group()
    source.add_argument('--offline', action='store_true', help='test desktop with no NIC')
    source.add_argument('--wifi', action='store_true', help='use the image from smoke-wifi.sh')
    source.add_argument('--package', type=Path, help='directory containing the extracted ZIP')
    parser.add_argument('--import-exe', action='store_true', help='test read-only host import')
    parser.add_argument('--virtio', action='store_true', help='use VirtIO KMS instead of VESA')
    parser.add_argument('--dual', action='store_true', help='also provide a client Ethernet NIC')
    parser.add_argument('--usb', action='store_true', help='boot the ISO as a raw USB drive')
    parser.add_argument('--uefi', action='store_true', help='boot with OVMF instead of SeaBIOS')
    parser.add_argument('--secure-boot', action='store_true', help='require Secure Boot in OVMF')
    args = parser.parse_args()
    if args.import_exe and not args.offline:
        parser.error('--import-exe requires --offline')
    if args.secure_boot:
        args.uefi = True
    if args.virtio and (args.uefi or args.usb or args.wifi):
        parser.error('--virtio requires direct kernel or BIOS CD boot')
    if args.dual and not args.wifi:
        parser.error('--dual requires --wifi')
    if (args.usb or args.uefi) and not args.package:
        parser.error('--usb, --uefi and --secure-boot require --package')
    with TemporaryDirectory() as directory:
        try:
            smoke(directory, args)
        except Exception as exc:
            if os.environ.get('GITHUB_ACTIONS') == 'true':
                # Several boots share one check. Annotate the failing path,
                # never interpolate raw guest output into workflow commands.
                case = ', '.join(k for k, v in vars(args).items() if v) or 'Ethernet'
                tb = extract_tb(exc.__traceback__)
                frames = [f for f in tb if f.filename == tb[0].filename]
                trace = ' -> '.join(f'{f.name}:{f.lineno}' for f in frames)
                detail = str(exc).replace('\n', '|')[:1600]
                print(f'::error file={__file__},line={frames[-1].lineno}::'
                      f'QEMU ({case}): {type(exc).__name__} in {trace} | {detail}')
            raise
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
