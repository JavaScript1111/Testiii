# SPDX-License-Identifier: GPL-2.0-only
"""Rasterize text at each display's native size, not by scaling the screen."""
from math import cos, pi, sin
from PIL import Image, ImageDraw, ImageFont


WIDTHS = (800, 1024)
CODES = [*range(32, 127), *range(0x410, 0x450), 0x401, 0x451]


def mask(image, dx=0, dy=0, advance=0):
    w, h = image.size
    data = ''.join(f'\\x{a:02x}' for a in bytes(image))
    return f'{{{w},{h},{dx},{dy},{advance},"{data}"}}'


def font(name, size, bold=False):
    path = 'DejaVuSans-Bold.ttf' if bold else 'DejaVuSans.ttf'
    print(f'[{name}] = {{')
    for width in WIDTHS:
        face = ImageFont.truetype(path, round(size * width / 800),
                                  layout_engine=ImageFont.Layout.BASIC)
        _, top, _, bottom = face.getbbox('Нр')
        print('{')
        for code in CODES:
            image, (dx, dy) = face.getmask2(chr(code), mode='L')
            print(mask(image, dx, dy - (top + bottom) // 2,
                       round(face.getlength(chr(code)))) + ',')
        print('},')
    print('},')


def icon(name, image):
    print(f'[{name.upper()}] = {{')
    for width in WIDTHS:
        size = tuple(round(n * width / 3200) for n in image.size)
        alpha = image.resize(size, Image.Resampling.LANCZOS)
        print(mask(alpha.im) + ',')
    print('},')


print('static const struct glyph fonts[][2][%d] = {' % len(CODES))
font('SMALL', 16)
font('BODY', 19)
font('BOLD', 20, True)
font('TITLE', 31, True)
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
draw.line([(56, 10), (102, 61), (76, 61), (76, 95), (36, 95), (36, 61),
           (10, 61), (56, 10)], 255, 8, joint='curve')
icon('shift', image)

image = Image.new('L', (112, 112))
draw = ImageDraw.Draw(image)
draw.line([(7, 56), (35, 20), (103, 20), (103, 92), (35, 92), (7, 56)],
          255, 8, joint='curve')
draw.line((51, 39, 85, 73), 255, 8)
draw.line((51, 73, 85, 39), 255, 8)
icon('erase', image)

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
print('};')
