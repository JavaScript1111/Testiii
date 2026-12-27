# SPDX-License-Identifier: GPL-2.0-only
"""Regenerate the shipped artwork from the Papirus icon theme.

Every application icon in icons/ and every interface glyph mask in
glyphs/ is rasterized from a Papirus SVG, pinned to one upstream commit
so regeneration is reproducible. Papirus is GPL-3.0; see
PAPIRUS-LICENSE (also bundled into LICENSES.txt by iso.sh).

This is a developer tool only: the regular build consumes the PNGs
here (assets.py embeds them and build.sh copies icons/*.png into the
rootfs), so run this script, review the result, and commit the PNGs —
never fetch icons at build time.

Needs network access to api.github.com plus Pillow and resvg-py:

    pip install resvg-py Pillow

Glyph masks are the alpha channel of the rendered symbolic icon;
assets.py tints them like the masks it used to draw by hand. The
"hide" glyph is Papirus view-hidden with the conventional diagonal
slash drawn over the eye: upstream ships the same file as
view-visible, and the password toggle needs the two to differ.
The Corex mark and the mouse pointer have no Papirus equivalent and
stay drawn in assets.py.
"""
import io
import sys
import urllib.request
from pathlib import Path

from PIL import Image, ImageDraw

try:
    from resvg_py import svg_to_bytes
except ImportError:
    sys.exit('resvg-py is required: pip install resvg-py Pillow')

HERE = Path(__file__).parent
REF = 'e37bfc3183379430e26bf46769c7e8cd715a8c10'  # Papirus master, 2026-12-13
REPO = 'PapirusDevelopmentTeam/papirus-icon-theme'

APPS = {
    'computer': 'Papirus/48x48/devices/computer.svg',
    'files': 'Papirus/48x48/places/folder.svg',
    'network': 'Papirus/48x48/places/network-workgroup.svg',
    'appearance': 'Papirus/48x48/apps/preferences-desktop-wallpaper.svg',
    'terminal': 'Papirus/48x48/apps/utilities-terminal.svg',
    'snake': 'Papirus/48x48/devices/input-gaming.svg',
    'document': 'Papirus/48x48/mimetypes/text-x-generic.svg',
    'studio': 'Papirus/48x48/apps/Blender.svg',
    'importer': 'Papirus/48x48/apps/system-software-install.svg',
    'browser': 'Papirus/48x48/apps/web-browser.svg',
}

GLYPHS = {
    'power': 'Papirus/24x24/actions/system-shutdown.svg',
    'refresh': 'Papirus/24x24/actions/view-refresh.svg',
    'radio': 'Papirus/24x24/panel/network-wireless.svg',
    'ethernet': 'Papirus/24x24/panel/network-wired.svg',
    'timer': 'Papirus/24x24/panel/alarm-clock-panel.svg',
    'down': 'Papirus/24x24/actions/go-down.svg',
    'up': 'Papirus/24x24/actions/go-up.svg',
    'forward': 'Papirus/24x24/actions/go-next.svg',
    'back': 'Papirus/24x24/actions/go-previous.svg',
    'plus': 'Papirus/24x24/actions/list-add.svg',
    'eye': 'Papirus/24x24/actions/view-visible.svg',
    'hide': 'Papirus/24x24/actions/view-hidden.svg',
    'lock': 'Papirus/24x24/actions/lock.svg',
    'globe': 'Papirus/24x24/actions/globe.svg',
    'disconnected': 'Papirus/24x24/panel/network-disconnected.svg',
    'close': 'Papirus/24x24/actions/window-close.svg',
    'minimize': 'Papirus/24x24/actions/window-minimize.svg',
    'duplicate': 'Papirus/24x24/actions/edit-copy.svg',
    'cut': 'Papirus/24x24/actions/edit-cut.svg',
    'paste': 'Papirus/24x24/actions/edit-paste.svg',
}


def fetch(path):
    url = f'https://api.github.com/repos/{REPO}/contents/{path}?ref={REF}'
    request = urllib.request.Request(url, headers={
        'Accept': 'application/vnd.github.raw',
        'User-Agent': 'Corex-icons',
    })
    with urllib.request.urlopen(request) as reply:
        return reply.read().decode()


def render(svg, size):
    png = svg_to_bytes(svg_string=svg, width=size, height=size)
    return Image.open(io.BytesIO(png)).convert('RGBA')


if __name__ == '__main__':
    (HERE / 'icons').mkdir(exist_ok=True)
    (HERE / 'glyphs').mkdir(exist_ok=True)
    for name, path in APPS.items():
        image = render(fetch(path), 192)
        image.save(HERE / 'icons' / (name + '.png'))
        print('icons/' + name + '.png')
    for name, path in GLYPHS.items():
        mask = render(fetch(path), 96).getchannel('A')
        if name == 'hide':
            # Diagonal slash across the eye, as in classic view-hidden
            # artwork; upstream currently ships view-visible verbatim.
            ImageDraw.Draw(mask).line([(18, 74), (78, 22)], 255, 7)
        mask.save(HERE / 'glyphs' / (name + '.png'))
        print('glyphs/' + name + '.png')
