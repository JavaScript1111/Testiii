# SPDX-License-Identifier: GPL-2.0-only
"""Original Corex artwork. Run with Pillow to regenerate icons/*.png.

Draw in a 128-unit square with room for each silhouette's shadow. The PNGs,
not this designer tool, are the inputs to the regular build.
"""
from math import cos, pi, sin
from pathlib import Path

from PIL import Image, ImageColor, ImageDraw, ImageFilter, ImageOps


OUT = Path(__file__).with_name('icons')
S = 6
SIZE = (128 * S, 128 * S)


def xy(*values):
    return tuple(round(x * S) for x in values)


def mask():
    return Image.new('L', SIZE)


def rect(x, y, r, b, radius):
    alpha = mask()
    ImageDraw.Draw(alpha).rounded_rectangle(xy(x, y, r, b), round(radius * S), 255)
    return alpha


def disc(x, y, radius):
    alpha = mask()
    ImageDraw.Draw(alpha).ellipse(xy(x-radius, y-radius, x+radius, y+radius), 255)
    return alpha


def poly(*points):
    alpha = mask()
    ImageDraw.Draw(alpha).polygon([xy(*p) for p in points], 255)
    return alpha


def stroke(points, width):
    alpha = mask()
    pen = ImageDraw.Draw(alpha)
    pen.line([xy(*p) for p in points], 255, round(S * width), joint='curve')
    r = width / 2
    for x, y in points:
        pen.ellipse(xy(x-r, y-r, x+r, y+r), 255)
    return alpha


def paint(alpha, top, bottom=None, clip=None, opacity=255):
    if bottom:
        _, a, _, b = alpha.getbbox()
        ramp = Image.linear_gradient('L').resize((1, SIZE[1]))
        layer = ImageOps.colorize(ramp, '#' + top, '#' + bottom,
                                  blackpoint=a*255//SIZE[1], whitepoint=b*255//SIZE[1]).resize(SIZE)
    else:
        layer = Image.new('RGB', SIZE, ImageColor.getrgb('#' + top))
    if clip:
        alpha = Image.composite(alpha, mask(), clip)
    layer.putalpha(alpha.point(lambda a: a * opacity // 255))
    canvas.alpha_composite(layer)


def computer():
    paint(poly((51, 86), (77, 86), (84, 111), (44, 111)), '6c819f', 'f1fbff')
    paint(rect(34, 108, 94, 115, 3.5), 'ffffff', 'a2b7d1')
    paint(rect(6, 12, 122, 96, 12), 'ffffff', 'aec6e2')
    paint(rect(7, 13, 121, 86, 11), '496488', '172444')
    screen = rect(12, 18, 116, 81, 7)
    paint(screen, '1cdffa', '3143dc')
    paint(disc(113, 103, 67), '4c7cfe', '2a40db', screen)
    paint(disc(31, 123, 67), '1351cf', '30cdef', screen)
    for x, y in [(39, 49), (54, 33), (69, 41)]:
        paint(poly((x, 65), (x+10, y), (x+21, y), (x+11, 65)), 'ffffff')
    paint(disc(64, 91, 2.2), '6885af')


def files():
    paint(rect(9, 16, 62, 67, 10), '7db4ff', '2f6fe4')
    paint(rect(9, 27, 119, 110, 10), '5b9bff', '2b5fc7')
    paint(rect(18, 34, 103, 96, 6), 'bde2ff', '649deb')
    paint(rect(24, 40, 110, 93, 5), 'ffffff', 'cee6ff')
    paint(rect(9, 52, 119, 109, 10), '3565c0', '4a90e2')
    flap = rect(6, 48, 122, 111, 10)
    paint(flap, 'd7e9ff', '8fc0ff')
    paint(rect(6, 51, 122, 111, 10), '5b9bff', '2b7de9')
    paint(rect(78, 94, 107, 99, 2.5), 'cfe6ff')


def network():
    ring = mask()
    ImageDraw.Draw(ring).ellipse(xy(1, 44, 127, 87), outline=255, width=5*S)
    paint(ring.rotate(26), 'd5eaff')
    planet = disc(64, 62, 53)
    paint(planet, '7af9ff', '0873ec')
    ocean = disc(64, 62, 51)
    paint(ocean, '10dafa', '2044d9')
    lands = [((0, 44), (32, 11), (52, 12), (54, 26), (45, 31), (54, 39),
              (46, 49), (37, 48), (32, 58), (46, 67), (36, 66), (22, 55), (3, 55)),
             ((46, 63), (58, 66), (65, 74), (72, 76), (65, 86), (58, 91),
              (51, 105), (46, 98), (48, 85), (39, 74)),
             ((65, 9), (114, 19), (122, 64), (106, 66), (94, 53), (85, 50),
              (82, 41), (73, 46), (68, 42), (75, 27), (64, 22)),
             ((80, 51), (94, 56), (102, 67), (92, 88), (81, 88), (78, 73),
              (68, 70), (68, 59))]
    for points in lands:
        paint(poly(*points), 'baff78', '26c779', ocean)
    paint(disc(40, 21, 41), 'ffffff', clip=ocean, opacity=35)
    ring = mask()
    ImageDraw.Draw(ring).arc(xy(1, 44, 127, 87), 0, 180, 255, 5*S)
    paint(ring.rotate(26), 'ffffff')
    paint(disc(106, 67, 10), 'fffaa1', 'ff9912')


def appearance():
    paint(rect(6, 13, 122, 113, 14), 'ffffff', 'fae6ff')
    sky = rect(10, 17, 118, 109, 11)
    paint(sky, '9145ed', 'ffb356')
    paint(disc(80, 47, 17), 'fffbd8', 'ffb73a')
    paint(poly((11, 84), (47, 49), (98, 98), (119, 120), (0, 120)), 'ff97aa', 'db3464', sky)
    paint(poly((0, 97), (73, 68), (115, 48), (140, 115), (0, 118)), 'e92682', '8027b6', sky)
    paint(poly((0, 56), (45, 74), (107, 116), (0, 116)), '8030de', '4121af', sky)
    paint(poly((14, 110), (80, 92), (122, 71), (130, 124), (0, 125)), '5424b5', '191678', sky)
    for x, y in [(29, 37), (53, 28), (103, 34)]:
        paint(disc(x, y, 2), 'fff6fe')


def terminal():
    paint(rect(6, 13, 122, 113, 14), 'd1e7ff', '748396')
    paint(rect(8, 15, 120, 111, 12), '536581', '222945')
    paint(rect(8, 36, 120, 111, 11), '24324b', '0b101f')
    paint(rect(8, 35, 120, 49, 0), '24324b')
    for i, color in enumerate(['ff737b', 'ffd466', '62e0ad']):
        paint(disc(22 + i*13, 25, 4), color)
    paint(stroke([(31, 55), (51, 72), (31, 89)], 10), '81ffdc', '37dda6')
    paint(rect(62, 85, 96, 94, 4.5), 'ffffff')


def snake():
    board = rect(10, 9, 118, 117, 25)
    paint(board, '8468ff', '3a23b1')
    for x in range(6):
        for y in range(x % 2, 6, 2):
            paint(rect(10+18*x, 9+18*y, 28+18*x, 27+18*y, 0), '29136a', clip=board, opacity=32)
    body = [(34, 96), (84, 96), (92, 90), (92, 81), (84, 74), (43, 74),
            (33, 68), (33, 52), (44, 43), (61, 43)]
    paint(stroke(body, 21), '342379')
    paint(stroke(body, 17), '6dda34', '18b57d')
    paint(stroke([(34, 96), (83, 96)], 17), '8bf02f', '52d236')
    paint(rect(43, 27, 85, 64, 16), 'cbff56', '62db23')
    for x in (58, 75):
        paint(disc(x, 40, 8), 'ffffff')
        paint(disc(x+2, 41, 4.5), '1b2240')
    paint(stroke([(65, 55), (70, 57), (75, 54)], 3), '18494a')
    paint(poly((98, 38), (99, 29), (108, 25), (106, 34)), 'a3ef34')
    paint(disc(99, 46, 10), 'ff7947', 'f81b44')
    paint(disc(96, 43, 2.5), 'fffacf')


def studio():
    # Faceted isometric cube, with a small luminous core.
    a, b, c = (64, 7), (116, 34), (64, 62)
    d, e, f, g = (12, 34), (12, 88), (64, 117), (116, 88)
    paint(poly(a, b, c, d), 'bafcff', '56c7ff')
    paint(poly(d, c, f, e), '59b4ff', '3655ee')
    paint(poly(b, c, f, g), '9256ff', '4726c9')
    paint(stroke([a, b, g, f, e, d, a], 3), 'd3f9ff', '818dff')
    paint(stroke([d, c, b], 3), 'ffffff')
    paint(stroke([c, f], 3), 'c5e4ff')
    paint(poly((64, 23), (86, 35), (64, 47), (42, 35)), '254bc2', '593acf')
    paint(poly((64, 23), (86, 35), (64, 47)), '735dff')
    paint(poly((28, 58), (49, 69), (49, 92), (28, 80)), 'aaefff', '35c6fb')
    paint(poly((78, 69), (100, 58), (100, 80), (78, 92)), 'ffbf69', 'ff5382')


def importer():
    # A down arrow landing in a two-tone package.
    paint(rect(11, 51, 117, 113, 16), '65ffdb', '068aa6')
    paint(rect(17, 57, 111, 88, 11), '085078', '132f5f')
    paint(rect(11, 74, 117, 113, 15), '32eed6', '008cb2')
    paint(rect(32, 87, 96, 95, 4), '076084')
    arrow = poly((52, 10), (76, 10), (76, 46), (97, 46), (64, 78), (31, 46), (52, 46))
    paint(arrow, 'fffab2', 'ff9629')
    paint(stroke([(57, 16), (57, 50), (43, 50)], 4), 'fffeda')
    paint(disc(102, 103, 3), 'cafff0')


def document():
    paint(rect(19, 8, 109, 119, 13), '99caff', '4579ed')
    paint(rect(24, 13, 104, 114, 10), 'ffffff', 'e3edff')
    for y, w in [(33, 38), (53, 52), (71, 52), (89, 36)]:
        paint(rect(38, y, 38+w, y+7, 3.5), '366fec')


def browser():
    # A window frame with an address strip and a wireframe globe.
    paint(rect(8, 16, 120, 116, 14), 'f6f9ff', 'a9bcda')
    paint(rect(9, 17, 119, 46, 13), '5a74f6', '2f49c9')
    paint(rect(16, 24, 74, 39, 7), 'ffffff', 'dfe8ff')
    for x, colour in ((90, '7ce0a3'), (102, 'ffd76e'), (114, 'ff8f9e')):
        paint(disc(x, 31, 4), colour)
    paint(rect(15, 52, 113, 109, 9), '16233f', '27407e')
    paint(disc(64, 80, 24), '5ad7ff', '1f7ae0')
    paint(stroke([(40, 80), (88, 80)], 2.6), 'eaf7ff')
    paint(stroke([(64, 56), (64, 104)], 2.6), 'eaf7ff')
    pts = [(64 + 12 * sin(a / 50 * pi), 80 - 24 * cos(a / 50 * pi))
           for a in range(101)]
    paint(stroke(pts, 2.2), 'eaf7ff')
    for dy in (-12, 12):
        rx = (24 * 24 - dy * dy) ** 0.5
        pts = [(64 + rx * sin(a / 50 * pi), 80 + dy - 7 * cos(a / 50 * pi))
               for a in range(101)]
        paint(stroke(pts, 2.0), 'd7efff')


# Computer, Files and Importer keep their Papirus PNGs (GPL-3.0, see
# mini/PAPIRUS-LICENSE); the painters below would draw different art.
PAPIRUS = {'computer', 'files', 'importer'}


if __name__ == '__main__':
    OUT.mkdir(exist_ok=True)
    for painter in (computer, files, network, appearance, terminal, snake,
                    document, studio, importer, browser):
        if painter.__name__ in PAPIRUS:
            continue
        canvas = Image.new('RGBA', SIZE)
        painter()
        image = Image.new('RGBA', SIZE)
        shadow = canvas.getchannel('A').filter(ImageFilter.GaussianBlur(3*S))
        image.paste((4, 11, 44, 114), (0, 4*S, SIZE[0], SIZE[1]+4*S), shadow)
        image.alpha_composite(canvas)
        image.resize((192, 192), Image.Resampling.LANCZOS).save(OUT / (painter.__name__ + '.png'))
