# SPDX-License-Identifier: GPL-2.0-only
"""Rasterize text at each display's native size, not by scaling the screen."""
from math import cos, pi, sin
from pathlib import Path
import sys

from PIL import Image, ImageDraw, ImageFont


WIDTHS = (800, 1024)
PALETTES = {
    'Ocean': (0x0e1c24, 0x15303d, 0x1e4b5c),
    'Sunset': (0x241528, 0x4a2a4e, 0x7a4632),
    'Graphite': (0x161616, 0x262626, 0x3a3a3a),
}
# The ISO can be browsed without booting. Export the same artwork that
# supplies the panel's compiled masks; no screenshots or mock windows.
PICTURES = Path(sys.argv[1]) if len(sys.argv) == 2 else None
EXTRA = 'Ёё«»—–…°©®№←↑→↓·•×'
CODES = [*range(32, 127), *range(0x410, 0x450), *map(ord, EXTRA)]


# Tighten the coverage ramp, not the outlines. Preserve antialiasing on
# diagonals while keeping stems solid and removing faint resampling halos.
def coverage(low, high):
    return bytes(min(255, max(0, round((a - low) * 255 / (high - low)))) for a in range(256))


TEXT = coverage(36, 188)
ART = coverage(22, 222)


def literal(data):
    return r'\x' + data.hex(' ').replace(' ', r'\x') if data else ''


def mask(image, lut, dx=0, dy=0, advance=0):
    w, h = image.size
    data = literal(bytes(image).translate(lut))
    return f'{{{w},{h},{dx},{dy},{advance},"{data}"}}'


def wallpaper(colors, width):
    # Same diagonal ramp and integer rounding as draw.c:gradient.
    height = width * 3 // 4
    span = width - 1 + (height - 1) // 2
    ramp = bytearray()
    for i in range(span + 1):
        segment, a = divmod(i * 510 // span, 255)
        if segment == 2:
            segment, a = 1, 255
        a += a >> 7
        for shift in (16, 8, 0):
            start, end = [(c >> shift) & 255 for c in colors[segment:segment + 2]]
            ramp.append((start * (256 - a) + end * a + 128) >> 8)
    rows = (3 * ((height - y - 1) // 2) for y in range(height))
    data = b''.join(ramp[x:x + 3 * width] for x in rows)
    return Image.frombytes('RGB', (width, height), data)


def font(name, size, variant=''):
    path = f'DejaVuSans{variant}.ttf'
    print(f'[{name}] = {{')
    for width in WIDTHS:
        face = ImageFont.truetype(path, round(size * width / 800),
                                  layout_engine=ImageFont.Layout.BASIC)
        _, top, _, bottom = face.getbbox('Нр')
        print('{')
        for code in CODES:
            image, (dx, dy) = face.getmask2(chr(code), mode='L')
            print(mask(image, TEXT, dx, dy - (top + bottom) // 2,
                       round(face.getlength(chr(code)))) + ',')
        print('},')
    print('},')


def icon(name, image, scale=1):
    print(f'[{name.upper()}] = {{')
    for width in WIDTHS:
        size = tuple(round(n * width * scale / 3200) for n in image.size)
        alpha = image.resize(size, Image.Resampling.LANCZOS)
        print(mask(alpha.im, ART) + ',')
        if PICTURES:
            rgba = Image.new('RGBA', size, 'white' if name == 'pointer_fill' else 'black')
            rgba.putalpha(alpha.point(list(ART)))
            rgba.save(PICTURES / str(width) / f'{name}.png')
    print('},')


if PICTURES:
    for width in WIDTHS:
        (PICTURES / str(width)).mkdir(parents=True)
        for title, colors in PALETTES.items():
            wallpaper(colors, width).save(PICTURES / str(width) / (title + '.png'))
print('static const uint32_t palettes[][3] = {')
for colors in PALETTES.values():
    print('{%s},' % ','.join(map(hex, colors)))
print('};')
print(f'static const wchar_t extras[] = L"{EXTRA}";')
print('static const struct glyph fonts[][2][%d] = {' % len(CODES))
font('DETAIL', 16)
font('CAPTION', 17, '-Bold')
font('MONO', 16.5, 'Mono')
font('SMALL', 18)
font('BODY', 20)
font('BOLD', 20, '-Bold')
font('TITLE', 32, '-Bold')
print('};')

# Draw at 4x for antialiased edges. Coordinates below are in quarter pixels.
print('static const struct glyph icons[][2] = {')
image = Image.new('L', (144, 128))
draw = ImageDraw.Draw(image)
for x, y in [(0, 52), (43, 12), (86, 32)]:
    draw.polygon([(x, 114), (x + 28, y), (x + 57, y), (x + 29, 114)], 255)
icon('mark', image)

image = Image.new('L', (96, 96))
draw = ImageDraw.Draw(image)
draw.arc((10, 13, 86, 89), -54, 234, 255, 9)
draw.line((48, 4, 48, 45), 255, 9)
icon('power', image)

image = Image.new('L', (96, 96))
draw = ImageDraw.Draw(image)
draw.arc((9, 9, 85, 85), 15, 320, 255, 9)
draw.line([(81, 4), (81, 30), (55, 30)], 255, 9)
icon('refresh', image)

image = Image.new('L', (128, 128))
draw = ImageDraw.Draw(image)
for r in (36, 59, 82):
    draw.arc((64-r, 105-r, 64+r, 105+r), 226, 314, 255, 12)
draw.ellipse((54, 95, 74, 115), fill=255)
icon('radio', image)

image = Image.new('L', (128, 128))
draw = ImageDraw.Draw(image)
draw.rounded_rectangle((9, 16, 119, 112), radius=16, outline=255, width=10)
draw.line([(33, 68), (33, 84), (95, 84), (95, 68)], 255, 9)
for x in range(34, 96, 20):
    draw.line((x, 39, x, 54), 255, 9)
icon('ethernet', image)

image = Image.new('L', (80, 80))
draw = ImageDraw.Draw(image)
draw.ellipse((4, 4, 75, 75), outline=255, width=7)
draw.line([(39, 18), (39, 41), (52, 50)], 255, 7)
icon('timer', image)

image = Image.new('L', (80, 80))
draw = ImageDraw.Draw(image)
draw.line([(40, 7), (40, 71)], 255, 8)
draw.line([(14, 44), (40, 70), (66, 44)], 255, 8)
icon('down', image)
icon('up', image.rotate(180))

image = Image.new('L', (88, 88))
draw = ImageDraw.Draw(image)
draw.line([(30, 12), (62, 44), (30, 76)], 255, 10, joint='curve')
icon('forward', image)
icon('back', image.rotate(180))

image = Image.new('L', (100, 100))
draw = ImageDraw.Draw(image)
draw.line([(50, 13), (50, 87)], 255, 10)
draw.line([(13, 50), (87, 50)], 255, 10)
icon('plus', image)

image = Image.new('L', (112, 112))
draw = ImageDraw.Draw(image)
for side in (-1, 1):
    draw.line([(x, 56 + side * (34 - (x - 56)**2 / 74)) for x in range(6, 107)],
              255, 9)
draw.ellipse((40, 40, 72, 72), outline=255, width=8)
icon('eye', image)
draw.line((13, 13, 99, 99), 0, 20)
draw.line((13, 13, 99, 99), 255, 9)
icon('hide', image)

# Two masks with a shared tip/hotspot: white arrow and a continuous black
# outline, including the notch and tail. Neither uses a shifted shadow.
image = Image.new('L', (80, 100))
ImageDraw.Draw(image).polygon([(0, 0), (76, 62), (45, 62), (57, 89),
                               (36, 99), (24, 70), (0, 92)], 255)
icon('pointer', image)
image = Image.new('L', image.size)
ImageDraw.Draw(image).polygon([(6, 12), (59, 56), (36, 56), (49, 86),
                               (39, 91), (26, 60), (6, 78)], 255)
icon('pointer_fill', image)

image = Image.new('L', (96, 96))
draw = ImageDraw.Draw(image)
draw.rounded_rectangle((26, 6, 70, 71), radius=21, outline=255, width=9)
draw.rounded_rectangle((11, 41, 85, 91), radius=10, fill=255)
draw.ellipse((41, 54, 55, 68), fill=0)
draw.rectangle((45, 60, 51, 78), fill=0)
icon('lock', image)

image = Image.new('L', (224, 224))
draw = ImageDraw.Draw(image)
draw.ellipse((7, 7, 217, 217), outline=255, width=14)
draw.ellipse((61, 8, 163, 216), outline=255, width=13)
for y in (78, 146):
    draw.line((20, y, 204, y), 255, 13)
draw.line((12, 12, 212, 212), 0, 45)
draw.line((9, 9, 215, 215), 255, 17)
icon('disconnected', image, 4 / 7)

image = Image.new('L', (88, 88))
draw = ImageDraw.Draw(image)
draw.line((16, 16, 72, 72), 255, 9)
draw.line((16, 72, 72, 16), 255, 9)
icon('close', image)

image = Image.new('L', (88, 88))
ImageDraw.Draw(image).line((12, 46, 76, 46), 255, 9)
icon('minimize', image)

# File clipboard tools.
image = Image.new('L', (96, 96))
draw = ImageDraw.Draw(image)
draw.rounded_rectangle((10, 9, 65, 65), radius=9, outline=255, width=8)
draw.rounded_rectangle((31, 30, 86, 87), radius=9, fill=0, outline=255, width=8)
icon('duplicate', image)

image = Image.new('L', (96, 96))
draw = ImageDraw.Draw(image)
for x, other in [(25, 71), (71, 25)]:
    draw.ellipse((x-15, 56, x+15, 86), outline=255, width=8)
    draw.line((x+5 if x == 25 else x-5, 59, other, 8), 255, 9)
icon('cut', image)

image = Image.new('L', (96, 96))
draw = ImageDraw.Draw(image)
draw.rounded_rectangle((14, 16, 82, 89), radius=11, outline=255, width=8)
draw.rounded_rectangle((28, 5, 68, 33), radius=8, fill=0, outline=255, width=8)
for y in (48, 65):
    draw.line((33, y, 63, y), 255, 7)
icon('paste', image)

# Start menu categories and shell glyphs.
image = Image.new('L', (96, 96))
draw = ImageDraw.Draw(image)
draw.rounded_rectangle((8, 28, 88, 84), radius=8, fill=255)
draw.rounded_rectangle((34, 10, 62, 34), radius=5, outline=255, width=8)
draw.rectangle((8, 50, 88, 58), fill=0)
draw.rectangle((42, 46, 54, 62), fill=0)
icon('tools', image)

image = Image.new('L', (96, 96))
draw = ImageDraw.Draw(image)
draw.polygon([(28, 16), (82, 48), (28, 80)], 255)
icon('play', image)

image = Image.new('L', (96, 96))
draw = ImageDraw.Draw(image)
for y in (22, 47, 72):
    draw.line((14, y, 82, y), 255, 9)
for x, y in [(34, 22), (62, 47), (44, 72)]:
    draw.rounded_rectangle((x - 8, y - 14, x + 8, y + 14), radius=5, fill=255)
icon('sliders', image)

image = Image.new('L', (96, 96))
draw = ImageDraw.Draw(image)
draw.rounded_rectangle((22, 22, 74, 74), radius=10, outline=255, width=8)
draw.rounded_rectangle((38, 38, 58, 58), radius=4, fill=255)
for p in (34, 62):
    draw.line((p, 8, p, 22), 255, 8)
    draw.line((p, 74, p, 88), 255, 8)
    draw.line((8, p, 22, p), 255, 8)
    draw.line((74, p, 88, p), 255, 8)
icon('chip', image)

image = Image.new('L', (128, 96))
draw = ImageDraw.Draw(image)
draw.rounded_rectangle((6, 18, 122, 82), radius=10, outline=255, width=8)
for y in (34, 52):
    for x in range(20, 112, 18):
        draw.rectangle((x, y, x + 10, y + 8), fill=255)
draw.rectangle((44, 68, 84, 76), fill=255)
icon('keyboard', image, 2 / 3)

image = Image.new('L', (128, 104))
draw = ImageDraw.Draw(image)
draw.rounded_rectangle((6, 22, 122, 92), radius=10, fill=255)
draw.rounded_rectangle((6, 6, 62, 34), radius=6, fill=255)
icon('folder_icon', image)

image = Image.new('L', (104, 96))
draw = ImageDraw.Draw(image)
draw.polygon([(52, 8), (100, 44), (90, 44), (90, 88), (14, 88), (14, 44), (4, 44)], 255)
draw.rectangle((42, 58, 62, 88), fill=0)
icon('home_icon', image)

# Tilted meridians, parallels and a satellite orbit.
image = Image.new('L', (1120, 800))
draw = ImageDraw.Draw(image)
draw.ellipse((245, 85, 875, 715), fill=30, outline=200, width=6)
for i in range(-3, 4):
    t = i * pi / 8
    draw.line([(560 + sin(t) * 315 * sin(a / 100), 400 + 315 * cos(a / 100))
               for a in range(315)], 124, 4)
    draw.line([(560 + cos(t) * 315 * cos(a / 100), 400 + 315 * sin(t)
                + cos(t) * 72 * sin(a / 100)) for a in range(315)], 124, 4)
image = image.rotate(-23)
draw = ImageDraw.Draw(image)
for a in range(-50, 365):
    x, y = 480 * cos(a / 100), 112 * sin(a / 100)
    x, y = 560 + x * .94 + y * .34, 400 - x * .34 + y * .94
    r = 18 if a in (53, 246) else 3
    draw.ellipse((x-r, y-r, x+r, y+r), fill=255)
for x, y in [(126, 225), (948, 606), (998, 132), (288, 706)]:
    draw.polygon([(x + (24 if i % 2 == 0 else 6) * cos(i*pi/4),
                   y + (24 if i % 2 == 0 else 6) * sin(i*pi/4)) for i in range(8)], 212)
icon('globe', image, .7)
print('};')

# Decode transparent PNGs only at build time. Pillow resamples RGBA in
# premultiplied form, so transparent edges do not get a dark fringe.
print('static const struct artwork_set sprites[] = {')
largest = 0
for name in ('computer', 'network', 'appearance', 'files', 'terminal', 'snake', 'document', 'studio',
             'importer', 'browser'):
    path = Path(__file__).parent / 'icons' / (name + '.png')
    with Image.open(path) as source:
        if source.mode != 'RGBA' or source.size != (192, 192):
            raise ValueError(f'Expected a 192x192 RGBA icon: {name}')
        # Key pre-rasterized sizes by the actual PNG, not a filename.
        png = path.read_bytes()
        largest = max(largest, len(png))
        print(f'[ART_{name.upper()}] = {{ .path = ICON_DIR "/{path.name}",')
        print(f'.bytes = {len(png)}, .png = "{literal(png)}", .icons = {{')
        for width in WIDTHS:
            print('{')
            # The desktop's large glyph sits ~10% smaller in its cell.
            for logical in (34, 65):
                side = round(logical * width / 800)
                image = source.resize((side, side), Image.Resampling.LANCZOS)
                data = literal(image.tobytes())
                print(f'{{{side},"{data}"}},')
            print('},')
        # One full-resolution preview, shared by both native modes in Files.
        print('}, .original = {%d,"%s"}},' % (source.width, literal(source.tobytes())))
print('};')
print(f'_Static_assert(MAX_PNG >= {largest}, "Icon exceeds preview limit");')
