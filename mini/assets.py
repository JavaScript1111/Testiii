# SPDX-License-Identifier: GPL-2.0-only
"""Bake alpha masks on the build host, keeping fonts and Pillow out of the VM."""
from math import cos, pi, sin
from PIL import Image, ImageDraw, ImageFont


def mask(image, dx=0, dy=0, advance=0):
    w, h = image.size
    data = ''.join(f'\\x{a:02x}' for a in bytes(image))
    return f'{{{w},{h},{dx},{dy},{advance},"{data}"}}'


def font(name, size, bold=False):
    face = ImageFont.truetype('DejaVuSans-Bold.ttf' if bold else 'DejaVuSans.ttf', size)
    print(f'static const struct glyph {name}[0x452] = {{')
    for code in [*range(32, 127), *range(0x410, 0x450), 0x401, 0x451]:
        image, offset = face.getmask2(chr(code), mode='L')
        print(f'[{code}] = {mask(image, *offset, round(face.getlength(chr(code))))},')
    print('};')


def icon(name, image):
    size = image.width // 4, image.height // 4
    alpha = image.resize(size, Image.Resampling.LANCZOS)
    print(f'static const struct glyph {name} = {mask(alpha.im)};')


font('small', 14)
font('body', 16)
font('bold', 19, True)
font('title', 32, True)

# Draw at 4x for antialiased edges. Coordinates below are in quarter pixels.
image = Image.new('L', (144, 128))
draw = ImageDraw.Draw(image)
for x, y in [(0, 52), (43, 12), (86, 32)]:
    draw.polygon([(x, 114), (x + 28, y), (x + 57, y), (x + 29, 114)], 255)
icon('mark', image)

image = Image.new('L', (80, 80))
draw = ImageDraw.Draw(image)
draw.arc((7, 9, 72, 74), -54, 234, 255, 7)
draw.line((40, 3, 40, 40), 255, 7)
icon('power', image)

image = Image.new('L', (80, 80))
draw = ImageDraw.Draw(image)
draw.arc((7, 8, 71, 72), 15, 320, 255, 7)
draw.line([(67, 4), (67, 24), (47, 24)], 255, 7)
icon('refresh', image)

image = Image.new('L', (80, 80))
draw = ImageDraw.Draw(image)
for r in (23, 39, 55):
    draw.arc((40-r, 66-r, 40+r, 66+r), 226, 314, 255, 8)
draw.ellipse((34, 60, 46, 72), fill=255)
icon('wifi_icon', image)

image = Image.new('L', (80, 80))
draw = ImageDraw.Draw(image)
draw.ellipse((4, 4, 75, 75), outline=255, width=6)
draw.line([(39, 18), (39, 41), (52, 50)], 255, 6)
icon('clock_icon', image)

image = Image.new('L', (72, 72))
draw = ImageDraw.Draw(image)
draw.line([(36, 5), (36, 65)], 255, 7)
draw.line([(12, 38), (36, 63), (60, 38)], 255, 7)
icon('down', image)
icon('up', image.rotate(180))

image = Image.new('L', (68, 88))
ImageDraw.Draw(image).polygon([(3, 2), (61, 55), (32, 55), (10, 81)], 255)
icon('pointer', image)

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
icon('globe', image)
