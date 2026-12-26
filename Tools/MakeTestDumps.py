#!/usr/bin/env python3
"""Writes the GE frame dumps under libretro/test/data: made here, not recorded
from a game, each with a list of pixels whose colour is known.

flatshade: flat shaded triangles with a different colour at each vertex, as a
list, a strip, a fan and indexed ones, with transformed vertices so that the
hardware transform path draws them. Each triangle must come out in the colour
of its last vertex, whichever vertex the host API takes a flat colour from. A
smooth shaded list beside them shows that the colours are the vertices' own.

renderstate: a cell for each of blending (every equation), the alpha test, the
depth test and depth writes, the stencil test, the colour mask, culling, the
logic operations and the scissor, each drawn so that the state decides the
colour of the cell.

shading: the texture functions with and without the texture's alpha, the 16
bit texture formats, colour doubling, scaled and moved texture coordinates
repeating and clamped, lights and materials, fog, and the colour and alpha
tests.

widestate: renderstate in the left of a framebuffer 1000 pixels wide, which a device may
have no texture for at the scale of the others.

stencilload: what alpha there is in memory where the first picture is drawn
becomes the stencil, to the pixel.

    python3 Tools/MakeTestDumps.py [--check] [shading=frame.ppm]

Beside each dump it writes <name>.pixels, the pixels to look at as
"x,y,rrggbb;...": what the test hosts take as LRGL_PIXELS, VKN_PIXELS and
D3D12HOST_PIXELS (libretro/test/expect.h), for a picture of 480x272 (the
core's ppsspp_cropto16x9 option disabled). --check fails when the checked-in
files are not what this script writes. Needs the zstandard module.

The colours of flatshade and renderstate are worked out here. Those of shading
are what the software renderer shows: after a change to that scene, run its
dump through the software renderer (ppsspp_software_rendering=enabled) and
give the frame as shading=frame.ppm. The hardware renderers are held to them.
"""
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DATA = ROOT / 'libretro' / 'test' / 'data'

RED, GREEN, BLUE, YELLOW, CYAN, MAGENTA, WHITE = (
    0xFF0000FF, 0xFF00FF00, 0xFFFF0000, 0xFF00FFFF, 0xFFFFFF00, 0xFFFF00FF, 0xFFFFFFFF)

# Which quads culling leaves, [face][left, right], as the software renderer has it: the left
# one winds clockwise on the screen.
CULL_SHOWN = ((False, True), (True, False))

# The saved context's command ranges: GPU/GPUState.cpp, contextCmdRanges.
CONTEXT_RANGES = [(0x00, 0x02), (0x10, 0x10), (0x12, 0x28), (0x2c, 0x33), (0x36, 0x38), (0x42, 0x4D),
                  (0x50, 0x51), (0x53, 0x58), (0x5B, 0xB5), (0xB8, 0xC3), (0xC5, 0xD0), (0xD2, 0xE9),
                  (0xEB, 0xEC), (0xEE, 0xEE), (0xF0, 0xF6), (0xF8, 0xF9)]


def cmd(op, value=0):
    return (op << 24) | (value & 0xFFFFFF)


def float24(op, f):
    return (op << 24) | (struct.unpack('<I', struct.pack('<f', f))[0] >> 8)


def init_state():
    """An empty context, version 1: every command with no argument, no matrices."""
    words = [0] * 17
    for start, end in CONTEXT_RANGES:
        words += [cmd(n) for n in range(start, end + 1)]
    for number, data, count in ((0x2A, 0x2B, 96), (0x3A, 0x3B, 12), (0x3C, 0x3D, 12), (0x3E, 0x3F, 16), (0x40, 0x41, 12)):
        words += [cmd(number)] + [cmd(data)] * count
    words += [cmd(0x2A), cmd(0x3A), cmd(0x3C), cmd(0x3E), cmd(0x40), cmd(0x0C)]
    words += [0] * (512 - len(words))
    return struct.pack('<512I', *words)


def setup(stride=512, width=480):
    identity3 = [1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0]
    identity4 = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]
    w = [
        cmd(0x9C, 0x000000), cmd(0x9D, stride),        # the framebuffer at the start of VRAM
        cmd(0x9E, 0x110000), cmd(0x9F, stride),        # depth
        cmd(0xD2, 3),                               # 8888
        cmd(0x15, 0), cmd(0x16, (271 << 10) | (width - 1)),  # region
        cmd(0xD4, 0), cmd(0xD5, (271 << 10) | (width - 1)),  # scissor
        cmd(0x4C, (2048 - 240) << 4), cmd(0x4D, (2048 - 136) << 4),
        float24(0x42, 240.0), float24(0x43, -136.0), float24(0x44, 32767.0),
        float24(0x45, 2048.0), float24(0x46, 2048.0), float24(0x47, 32767.0),
        cmd(0xD6, 0), cmd(0xD7, 65535),
        cmd(0x17, 0), cmd(0x1C, 1), cmd(0x1D, 0), cmd(0x1E, 0), cmd(0x1F, 0), cmd(0x20, 0),
        cmd(0x21, 0), cmd(0x22, 0), cmd(0x23, 0), cmd(0x24, 0), cmd(0x25, 0), cmd(0x26, 0),
        cmd(0x27, 0), cmd(0x28, 0), cmd(0xD3, 0), cmd(0xE8, 0), cmd(0xE9, 0),  # nothing masked
        cmd(0x3A, 0)] + [float24(0x3B, v) for v in identity3] + [
        cmd(0x3C, 0)] + [float24(0x3D, v) for v in identity3] + [
        cmd(0x3E, 0)] + [float24(0x3F, v) for v in identity4]
    return w


# A cell of the picture: a square in clip space, corners a (top left), b (top right),
# c (bottom left), d (bottom right).
def cell(column, row):
    x0 = -0.9 + column * 0.6
    y0 = 0.8 - row * 0.9
    return (x0, y0), (x0 + 0.5, y0), (x0, y0 - 0.7), (x0 + 0.5, y0 - 0.7)


def to_pixel(x, y):
    return int(round(240 * x + 240)), int(round(-136 * y + 136))


def inside(points, weights):
    x = sum(p[0] * w for p, w in zip(points, weights))
    y = sum(p[1] * w for p, w in zip(points, weights))
    return to_pixel(x, y)


class Dump:
    def __init__(self, game_id=b'FLATSHADE'):
        assert len(game_id) == 9
        self.game_id = game_id
        self.commands = []
        self.push = bytearray()
        self.expect = []

    def add(self, kind, data):
        # (sixteen bytes apart, as the recorder leaves them: the replay maps them so)
        while len(self.push) % 16:
            self.push.append(0)
        self.commands.append((kind, len(data), len(self.push)))
        self.push += data

    def registers(self, words):
        self.add(1, struct.pack('<%dI' % len(words), *words))

    def draw(self, prim, vertices, indices=None, smooth=False, z=0.0, through=False):
        self.add(2, b''.join(struct.pack('<Ifff', c, x, y, z) for (x, y), c in vertices))
        vtype = (7 << 2) | (3 << 7) | ((1 << 23) if through else 0)
        count = len(vertices)
        if indices is not None:
            self.add(3, struct.pack('<%dH' % len(indices), *indices))
            vtype |= 2 << 11
            count = len(indices)
        self.registers([cmd(0x50, 1 if smooth else 0), cmd(0x12, vtype), cmd(0x04, (prim << 16) | count)])

    # Vertices of any layout: (position, colour, texture coordinates or None, normal or None).
    def draw_full(self, prim, vertices, smooth=True):
        has_uv = vertices[0][2] is not None
        has_normal = vertices[0][3] is not None
        data = b''
        for position, colour, uv, normal in vertices:
            if has_uv:
                data += struct.pack('<ff', *uv)
            data += struct.pack('<I', colour)
            if has_normal:
                data += struct.pack('<fff', *normal)
            data += struct.pack('<fff', *position)
        self.add(2, data)
        vtype = (3 if has_uv else 0) | (7 << 2) | ((3 << 5) if has_normal else 0) | (3 << 7)
        self.registers([cmd(0x50, 1 if smooth else 0), cmd(0x12, vtype), cmd(0x04, (prim << 16) | len(vertices))])

    def look(self, triangle, colour):
        x, y = inside(triangle, (1 / 3.0, 1 / 3.0, 1 / 3.0))
        self.expect.append((x, y, ((colour & 0xFF) << 16) | (colour & 0xFF00) | ((colour >> 16) & 0xFF)))


def flatshade():
    d = Dump()
    d.add(0, init_state())
    d.registers(setup())

    # A list: two triangles, each in the colour of its last vertex.
    a, b, c, e = cell(0, 0)
    d.draw(3, [(a, RED), (b, GREEN), (c, BLUE), (b, YELLOW), (e, CYAN), (c, MAGENTA)])
    d.look((a, b, c), BLUE)
    d.look((b, e, c), MAGENTA)

    # A strip: (a, b, c) then (b, c, e).
    a, b, c, e = cell(1, 0)
    d.draw(4, [(a, RED), (b, GREEN), (c, BLUE), (e, YELLOW)])
    d.look((a, b, c), BLUE)
    d.look((b, c, e), YELLOW)

    # A fan around a: (a, b, e) then (a, e, c).
    a, b, c, e = cell(2, 0)
    d.draw(5, [(a, RED), (b, GREEN), (e, BLUE), (c, YELLOW)])
    d.look((a, b, e), BLUE)
    d.look((a, e, c), YELLOW)

    # An indexed list over four vertices.
    a, b, c, e = cell(0, 1)
    d.draw(3, [(a, RED), (b, GREEN), (c, BLUE), (e, YELLOW)], indices=[0, 1, 2, 2, 1, 3])
    d.look((a, b, c), BLUE)
    d.look((c, b, e), YELLOW)

    # An indexed strip.
    a, b, c, e = cell(1, 1)
    d.draw(4, [(a, CYAN), (b, MAGENTA), (c, WHITE), (e, GREEN)], indices=[0, 1, 2, 3])
    d.look((a, b, c), WHITE)
    d.look((b, c, e), GREEN)

    # Smooth, one colour a triangle: the colours are the vertices' own.
    a, b, c, e = cell(2, 1)
    d.draw(3, [(a, RED), (b, RED), (c, RED), (b, GREEN), (e, GREEN), (c, GREEN)], smooth=True)
    d.look((a, b, c), RED)
    d.look((b, e, c), GREEN)

    d.add(9, struct.pack('<Iii', 0x04000000, 512, 3))
    return d


def rgba(r, g, b, a=255):
    return (a << 24) | (b << 16) | (g << 8) | r


# A cell of the render state picture, or its left or right half: x0, y0, x1, y1 in clip space.
def state_cell(index, part='all'):
    x0 = -0.96 + (index % 6) * 0.32
    y0 = 0.9 - (index // 6) * 0.62
    x1 = x0 + 0.28
    if part == 'left':
        x1 = x0 + 0.14
    elif part == 'right':
        x0 += 0.14
    return x0, y0, x1, y0 - 0.5


# Everything a cell may have changed, back to off.
STATE_OFF = [cmd(0x1D, 0), cmd(0x21, 0), cmd(0x22, 0), cmd(0x23, 0), cmd(0x24, 0), cmd(0x28, 0),
             cmd(0xE7, 0), cmd(0xE8, 0), cmd(0xE9, 0), cmd(0xD4, 0), cmd(0xD5, (271 << 10) | 479)]


def renderstate(stride=512, width=480):
    d = Dump(b'RENDSTATE')
    d.add(0, init_state())
    d.registers(setup(stride, width))
    off = STATE_OFF[:-1] + [cmd(0xD5, (271 << 10) | (width - 1))]

    def quad(r, colour, z=0.0, state=(), other_way=False):
        x0, y0, x1, y1 = r
        a, b, c, e = (x0, y0), (x1, y0), (x0, y1), (x1, y1)
        if state:
            d.registers(list(state))
        order = [a, c, b, b, c, e] if other_way else [a, b, c, b, e, c]
        d.draw(3, [(v, colour) for v in order], smooth=True, z=z)

    def look(r, r8, g8, b8):
        x, y = to_pixel((r[0] + r[2]) / 2, (r[1] + r[3]) / 2)
        d.expect.append((x, y, (r8 << 16) | (g8 << 8) | b8))

    def blend(src, dst, equation):
        return [cmd(0x21, 1), cmd(0xDF, src | (dst << 4) | (equation << 8)), cmd(0xE0, 0xFFFFFF), cmd(0xE1, 0xFFFFFF)]

    # Colour, alpha (the stencil) and depth cleared to nothing.
    d.registers([cmd(0xD3, (7 << 8) | 1)])
    d.draw(6, [((0.0, 0.0), 0), ((480.0, 272.0), 0)], smooth=True, through=True)
    d.registers([cmd(0xD3, 0)])

    # 0: source alpha over the target.
    r = state_cell(0)
    quad(r, rgba(0, 0, 255))
    quad(r, rgba(255, 0, 0, 128), state=blend(2, 3, 0))
    look(r, 128, 0, 127)
    d.registers(off)

    # 1 to 5: the equations with both factors fixed at one - add, target minus source, the
    # lesser, the greater and the difference.
    for index, equation, want in ((1, 0, (250, 150, 100)), (2, 2, (150, 50, 100)), (3, 3, (50, 50, 0)),
                                  (4, 4, (200, 100, 100)), (5, 5, (150, 50, 100))):
        r = state_cell(index)
        quad(r, rgba(200, 100, 100))
        quad(r, rgba(50, 50, 0), state=blend(10, 10, equation))
        look(r, *want)
        d.registers(off)

    # 6: the alpha test, greater than 128 - 100 is not drawn, 200 is.
    alpha_test = [cmd(0x22, 1), cmd(0xDB, 6 | (128 << 8) | (0xFF << 16))]
    quad(state_cell(6), rgba(0, 0, 255))
    quad(state_cell(6, 'left'), rgba(255, 0, 0, 100), state=alpha_test)
    quad(state_cell(6, 'right'), rgba(0, 255, 0, 200), state=alpha_test)
    look(state_cell(6, 'left'), 0, 0, 255)
    look(state_cell(6, 'right'), 0, 255, 0)
    d.registers(off)

    # 7 and 8: the depth test, greater or equal then less - on the left the second quad is
    # behind the first, on the right before it.
    for index, func, left, right in ((7, 7, (255, 0, 0), (0, 255, 0)), (8, 4, (0, 255, 0), (255, 0, 0))):
        depth = [cmd(0x23, 1), cmd(0xDE, 1)]
        quad(state_cell(index, 'left'), rgba(255, 0, 0), z=0.5, state=depth)
        quad(state_cell(index, 'right'), rgba(255, 0, 0), z=-0.5, state=depth)
        d.registers([cmd(0xDE, func)])
        quad(state_cell(index, 'left'), rgba(0, 255, 0), z=-0.5)
        quad(state_cell(index, 'right'), rgba(0, 255, 0), z=0.5)
        look(state_cell(index, 'left'), *left)
        look(state_cell(index, 'right'), *right)
        d.registers(off)

    # 9: depth writes disabled - the first quad leaves no depth for the second to fail on.
    r = state_cell(9)
    quad(r, rgba(255, 0, 0), z=0.5, state=[cmd(0x23, 1), cmd(0xDE, 1), cmd(0xE7, 1)])
    quad(r, rgba(0, 255, 0), z=-0.5, state=[cmd(0xDE, 7), cmd(0xE7, 0)])
    look(r, 0, 255, 0)
    d.registers(off)

    # 10: the stencil - the left half is written 0x80, then only where it is 0x80 is drawn.
    quad(state_cell(10, 'left'), rgba(0, 0, 255),
         state=[cmd(0x24, 1), cmd(0xDC, 1 | (0x80 << 8) | (0xFF << 16)), cmd(0xDD, 0 | (0 << 8) | (2 << 16))])
    quad(state_cell(10), rgba(0, 255, 0), state=[cmd(0xDC, 2 | (0x80 << 8) | (0xFF << 16)), cmd(0xDD, 0)])
    look(state_cell(10, 'left'), 0, 255, 0)
    look(state_cell(10, 'right'), 0, 0, 0)
    d.registers(off)

    # 11: green masked out of a white quad.
    r = state_cell(11)
    quad(r, rgba(255, 255, 255), state=[cmd(0xE8, 0x00FF00)])
    look(r, 255, 0, 255)
    d.registers(off)

    # 12 and 13: culling, either face - the left quad winds one way, the right the other.
    for index, face, left, right in ((12, 0, CULL_SHOWN[0][0], CULL_SHOWN[0][1]), (13, 1, CULL_SHOWN[1][0], CULL_SHOWN[1][1])):
        cull = [cmd(0x1D, 1), cmd(0x9B, face)]
        quad(state_cell(index, 'left'), rgba(255, 255, 0), state=cull)
        quad(state_cell(index, 'right'), rgba(255, 255, 0), other_way=True)
        look(state_cell(index, 'left'), *((255, 255, 0) if left else (0, 0, 0)))
        look(state_cell(index, 'right'), *((255, 255, 0) if right else (0, 0, 0)))
        d.registers(off)

    # 14 and 15: logic operations, exclusive or and and.
    for index, op, want in ((14, 6, (0x0F, 0xF0, 0xAA)), (15, 1, (0xF0, 0x0F, 0x00))):
        r = state_cell(index)
        quad(r, rgba(0xF0, 0x0F, 0xAA))
        quad(r, rgba(0xFF, 0xFF, 0x00), state=[cmd(0x28, 1), cmd(0xE6, op)])
        look(r, *want)
        d.registers(off)

    # 16: the scissor around the left half.
    r = state_cell(16)
    left = state_cell(16, 'left')
    x0, y0 = to_pixel(left[0], left[1])
    x1, y1 = to_pixel(left[2], left[3])
    quad(r, rgba(0, 255, 255), state=[cmd(0xD4, (y0 << 10) | x0), cmd(0xD5, ((y1 - 1) << 10) | (x1 - 1))])
    look(left, 0, 255, 255)
    look(state_cell(16, 'right'), 0, 0, 0)
    d.registers(off)

    # 17: a rectangle in screen coordinates.
    r = state_cell(17)
    x0, y0 = to_pixel(r[0], r[1])
    x1, y1 = to_pixel(r[2], r[3])
    d.draw(6, [((float(x0), float(y0)), rgba(255, 128, 0)), ((float(x1), float(y1)), rgba(255, 128, 0))], smooth=True, through=True)
    look(r, 255, 128, 0)

    d.add(9, struct.pack('<Iii', 0x04000000, stride, 3))
    return d


def widestate():
    return renderstate(1024, 1000)


def stencilload():
    d = Dump(b'STENCLOAD')
    d.add(0, init_state())
    # What is in VRAM before anything is drawn there: black, and 0x80 for alpha in four
    # rectangles. The renderer makes its stencil of that, and must have it at every edge.
    rectangles = ((40, 30, 41, 31), (100, 50, 203, 121), (240, 136, 480, 200), (0, 201, 77, 272))
    memory = bytearray(512 * 272 * 4)
    for x0, y0, x1, y1 in rectangles:
        for y in range(y0, y1):
            memory[(y * 512 + x0) * 4:(y * 512 + x1) * 4] = b'\0\0\0\x80' * (x1 - x0)
    d.add(7, struct.pack('<I', 0x04000000))
    d.add(8, bytes(memory))
    d.registers(setup())
    d.registers([cmd(0x24, 1), cmd(0xDC, 2 | (0x80 << 8) | (0xFF << 16)), cmd(0xDD, 0)])
    d.draw(6, [((0.0, 0.0), rgba(0, 255, 0)), ((480.0, 272.0), rgba(0, 255, 0))], smooth=True, through=True)
    d.registers(STATE_OFF)

    def look(x, y):
        if 0 <= x < 480 and 0 <= y < 272:
            within = any(x0 <= x < x1 and y0 <= y < y1 for x0, y0, x1, y1 in rectangles)
            d.expect.append((x, y, 0x00FF00 if within else 0))

    for x0, y0, x1, y1 in rectangles:
        x, y = (x0 + x1) // 2, (y0 + y1) // 2
        for at in ((x0 - 1, y), (x0, y), (x1 - 1, y), (x1, y), (x, y0 - 1), (x, y0), (x, y1 - 1), (x, y1)):
            if at not in [e[:2] for e in d.expect]:
                look(*at)
    d.add(9, struct.pack('<Iii', 0x04000000, 512, 3))
    return d


def shading_cell(index):
    x0 = -0.97 + (index % 8) * 0.245
    y0 = 0.94 - (index // 8) * 0.48
    return x0, y0, x0 + 0.22, y0 - 0.42


def texture_8888():
    # Four quadrants of an 8x8 texture: red, green, half transparent blue, transparent white.
    rows = []
    for y in range(8):
        for x in range(8):
            rows.append(((rgba(255, 0, 0), rgba(0, 255, 0)), (rgba(0, 0, 255, 128), rgba(255, 255, 255, 0)))[y // 4][x // 4])
    return rows


def pack_texture(texels, fmt):
    def to16(c, kind):
        r, g, b, a = c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF, (c >> 24) & 0xFF
        if kind == 0:
            return (r >> 3) | ((g >> 2) << 5) | ((b >> 3) << 11)
        if kind == 1:
            return (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | ((a >> 7) << 15)
        return (r >> 4) | ((g >> 4) << 4) | ((b >> 4) << 8) | ((a >> 4) << 12)
    if fmt == 3:
        return struct.pack('<%dI' % len(texels), *texels)
    return struct.pack('<%dH' % len(texels), *[to16(c, fmt) for c in texels])


def shading():
    d = Dump(b'SHADINGTS')
    d.add(0, init_state())
    d.registers(setup())

    def quad(r, colour, uv=None, normal=None, z=0.0, state=()):
        x0, y0, x1, y1 = r
        corners = [(x0, y0), (x1, y0), (x0, y1), (x1, y1)]
        uvs = uv if uv else [None] * 4
        if state:
            d.registers(list(state))
        d.draw_full(4, [((x, y, z), colour, uvs[i], normal) for i, (x, y) in enumerate(corners)])

    def look(r, fx, fy):
        x, y = to_pixel(r[0] + (r[2] - r[0]) * fx, r[1] + (r[3] - r[1]) * fy)
        # (what the software renderer shows there: --record)
        d.expect.append((x, y, None))

    def look_quadrants(r):
        for fy in (0.25, 0.75):
            for fx in (0.25, 0.75):
                look(r, fx, fy)

    unit = [(0.0, 0.0), (1.0, 0.0), (0.0, 1.0), (1.0, 1.0)]
    over = [cmd(0x21, 1), cmd(0xDF, 2 | (3 << 4)), cmd(0xE0, 0xFFFFFF), cmd(0xE1, 0xFFFFFF)]
    off = STATE_OFF + [cmd(0x1E, 0), cmd(0x17, 0), cmd(0x1F, 0), cmd(0x27, 0)]

    def texture(texels, fmt, size_log2=3, extra=()):
        d.add(0x10, pack_texture(texels, fmt))
        size = 1 << size_log2
        d.registers([cmd(0x1E, 1), cmd(0xA8, size), cmd(0xB8, size_log2 | (size_log2 << 8)), cmd(0xC3, fmt),
                     cmd(0xC2, 0), cmd(0xC6, 0), cmd(0xC7, 0), cmd(0xC0, 0), cmd(0xCA, rgba(50, 100, 150) & 0xFFFFFF),
                     float24(0x48, 1.0), float24(0x49, 1.0), float24(0x4A, 0.0), float24(0x4B, 0.0), cmd(0xCB)] + list(extra))

    d.registers([cmd(0xD3, (7 << 8) | 1)])
    d.draw(6, [((0.0, 0.0), 0), ((480.0, 272.0), 0)], smooth=True, through=True)
    d.registers([cmd(0xD3, 0)])

    # 0 to 9: the five texture functions, without and with the texture's alpha, blended over grey.
    index = 0
    for function in range(5):
        for alpha in (0, 1):
            r = shading_cell(index)
            quad(r, rgba(64, 64, 64))
            texture(texture_8888(), 3, extra=[cmd(0xC9, function | (alpha << 8))])
            quad(r, rgba(200, 150, 100, 200), uv=unit, state=over)
            look_quadrants(r)
            d.registers(off)
            index += 1

    # 10 to 12: the 16 bit formats, replacing, blended by their own alpha.
    for fmt in (0, 1, 2):
        r = shading_cell(index)
        quad(r, rgba(64, 64, 64))
        texture(texture_8888(), fmt, extra=[cmd(0xC9, 3 | (1 << 8))])
        quad(r, rgba(255, 255, 255), uv=unit, state=over)
        look_quadrants(r)
        d.registers(off)
        index += 1

    # 13: colour doubling.
    r = shading_cell(index)
    texture([rgba(100, 60, 20)] * 64, 3, extra=[cmd(0xC9, 0 | (1 << 16))])
    quad(r, rgba(200, 200, 200), uv=unit)
    look(r, 0.5, 0.5)
    d.registers(off)
    index += 1

    # 14 and 15: texture coordinates scaled by two and moved, repeating then clamped.
    for wrap in (0, 0x0101):
        r = shading_cell(index)
        texture(texture_8888(), 3, extra=[cmd(0xC9, 3), cmd(0xC7, wrap), float24(0x48, 2.0), float24(0x49, 2.0),
                                          float24(0x4A, 0.5), float24(0x4B, 0.0)])
        quad(r, rgba(255, 255, 255), uv=unit)
        for fx, fy in ((0.125, 0.125), (0.375, 0.125), (0.625, 0.375), (0.875, 0.875), (0.125, 0.625)):
            look(r, fx, fy)
        d.registers(off)
        index += 1

    # 16 to 22: lighting.
    def light(kind, position, diffuse, ambient=0, specular=0, attenuation=(1.0, 0.0, 0.0)):
        return [cmd(0x17, 1), cmd(0x18, 1), cmd(0x5F, kind), float24(0x63, position[0]), float24(0x64, position[1]),
                float24(0x65, position[2]), float24(0x7B, attenuation[0]), float24(0x7C, attenuation[1]),
                float24(0x7D, attenuation[2]), cmd(0x8F, ambient), cmd(0x90, diffuse), cmd(0x91, specular)]

    def material(ambient, diffuse, specular=0, emissive=0, update=0, coefficient=8.0, scene=0):
        return [cmd(0x54, emissive), cmd(0x55, ambient), cmd(0x56, diffuse), cmd(0x57, specular), cmd(0x58, 255),
                float24(0x5B, coefficient), cmd(0x5C, scene), cmd(0x5D, 255), cmd(0x53, update), cmd(0x5E, 0)]

    white = 0xFFFFFF
    lit = (
        # straight on, a coloured light on a white material
        (light(0, (0.0, 0.0, 1.0), 0x4080FF) + material(0, white), (0.0, 0.0, 1.0), rgba(10, 20, 30)),
        # the normal turned away by its x
        (light(0, (0.0, 0.0, 1.0), 0x4080FF) + material(0, white), (0.8, 0.0, 0.6), rgba(10, 20, 30)),
        # the scene's ambient light and the light's own on a coloured material
        (light(0, (0.0, 0.0, 1.0), 0, ambient=0x404040) + material(0x0080FF, 0, scene=0x202020), (0.0, 0.0, 1.0), rgba(10, 20, 30)),
        # diffuse and specular
        (light(1, (0.3, 0.2, 1.0), 0x404040, specular=0xC0C0C0) + material(0, white, specular=white, coefficient=4.0),
         (0.0, 0.0, 1.0), rgba(10, 20, 30)),
        # a point light, attenuated
        (light(1 << 8, (0.0, 0.0, 2.0), 0xFFFFFF, attenuation=(0.0, 1.0, 0.0)) + material(0, white), (0.0, 0.0, 1.0), rgba(10, 20, 30)),
        # the vertex colour as the diffuse material
        (light(0, (0.0, 0.0, 1.0), white) + material(0, 0, update=2), (0.0, 0.0, 1.0), rgba(30, 120, 210)),
        # emissive alone
        (light(0, (0.0, 0.0, 1.0), 0) + material(0, 0, emissive=0x6040A0), (0.0, 0.0, 1.0), rgba(10, 20, 30)),
    )
    for state, normal, colour in lit:
        r = shading_cell(index)
        quad(r, colour, normal=normal, state=state)
        look(r, 0.5, 0.5)
        d.registers(off + [cmd(0x18, 0)])
        index += 1

    # 23: lit and textured, the texture modulating.
    r = shading_cell(index)
    texture(texture_8888(), 3, extra=[cmd(0xC9, 0)])
    quad(r, rgba(10, 20, 30), uv=unit, normal=(0.0, 0.6, 0.8), state=light(0, (0.0, 0.0, 1.0), white) + material(0, 0xC0C0C0))
    look_quadrants(r)
    d.registers(off + [cmd(0x18, 0)])
    index += 1

    # 24: fog, nearer to farther.
    r = shading_cell(index)
    fog = [cmd(0x1F, 1), cmd(0xCF, 0x00FF00), float24(0xCD, 1.0), float24(0xCE, 0.5)]
    third = (r[2] - r[0]) / 3
    for i, z in enumerate((-0.6, 0.0, 0.6)):
        part = (r[0] + third * i, r[1], r[0] + third * (i + 1), r[3])
        quad(part, rgba(255, 0, 255), z=z, state=fog)
        look(part, 0.5, 0.5)
    d.registers(off)
    index += 1

    # 25: the colour test - only what is not the reference colour is drawn.
    r = shading_cell(index)
    half = (r[2] - r[0]) / 2
    test = [cmd(0x27, 1), cmd(0xD8, 3), cmd(0xD9, rgba(255, 0, 0) & 0xFFFFFF), cmd(0xDA, 0xFFFFFF)]
    quad(r, rgba(0, 0, 255))
    quad((r[0], r[1], r[0] + half, r[3]), rgba(255, 0, 0), state=test)
    quad((r[0] + half, r[1], r[2], r[3]), rgba(255, 8, 0))
    look((r[0], r[1], r[0] + half, r[3]), 0.5, 0.5)
    look((r[0] + half, r[1], r[2], r[3]), 0.5, 0.5)
    d.registers(off)
    index += 1

    # 26: the alpha test with a mask, equal.
    r = shading_cell(index)
    test = [cmd(0x22, 1), cmd(0xDB, 2 | (0x40 << 8) | (0xF0 << 16))]
    quad(r, rgba(0, 0, 255))
    quad((r[0], r[1], r[0] + half, r[3]), rgba(255, 255, 0, 0x4F), state=test)
    quad((r[0] + half, r[1], r[2], r[3]), rgba(255, 255, 0, 0x50))
    look((r[0], r[1], r[0] + half, r[3]), 0.5, 0.5)
    look((r[0] + half, r[1], r[2], r[3]), 0.5, 0.5)
    d.registers(off)

    d.add(9, struct.pack('<Iii', 0x04000000, 512, 3))
    return d


def serialize(d):
    import zstandard
    commands = b''.join(struct.pack('<BII', kind, size, ptr) for kind, size, ptr in d.commands)
    out = b'PPSSPPGE' + struct.pack('<I', 6) + d.game_id + b'\0\0\0'
    out += struct.pack('<II', len(d.commands), len(d.push))
    for blob in (commands, bytes(d.push)):
        packed = zstandard.ZstdCompressor(level=6).compress(blob)
        out += struct.pack('<I', len(packed)) + packed
    return out


def unpack(data):
    import zstandard
    parts = [data[:32]]
    at = 32
    while at < len(data):
        size = struct.unpack_from('<I', data, at)[0]
        parts.append(zstandard.ZstdDecompressor().decompress(data[at + 4:at + 4 + size], max_output_size=1 << 24))
        at += 4 + size
    return parts


def read_ppm(path):
    data = Path(path).read_bytes()
    fields = data.split(None, 4)
    if fields[0] != b'P6' or int(fields[3]) != 255:
        raise SystemExit('%s is not a PPM of bytes' % path)
    return int(fields[1]), int(fields[2]), fields[4]


def main():
    status = 0
    recorded = dict(a.split('=', 1) for a in sys.argv[1:] if '=' in a)
    for name, scene in (('flatshade', flatshade), ('renderstate', renderstate), ('shading', shading), ('stencilload', stencilload),
                        ('widestate', widestate)):
        d = scene()
        out = DATA / (name + '.ppdmp')
        listed = out.with_suffix('.pixels')
        kept = []
        if listed.exists():
            kept = [tuple(int(v, 16 if i == 2 else 10) for i, v in enumerate(e.split(',')))
                    for e in listed.read_text().strip().split(';')]
        expect = []
        for i, (x, y, colour) in enumerate(d.expect):
            if colour is None and name in recorded:
                width, height, rgb = read_ppm(recorded[name])
                if (width, height) != (480, 272):
                    raise SystemExit('%s is %dx%d, not 480x272' % (recorded[name], width, height))
                at = (y * width + x) * 3
                colour = (rgb[at] << 16) | (rgb[at + 1] << 8) | rgb[at + 2]
            elif colour is None and i < len(kept) and len(kept) == len(d.expect) and kept[i][:2] == (x, y):
                colour = kept[i][2]
            elif colour is None:
                raise SystemExit('%s: its pixels moved, record them again (%s=frame.ppm)' % (name, name))
            expect.append((x, y, colour))
        pixels = ';'.join('%d,%d,%06x' % e for e in expect) + '\n'
        data = serialize(d)
        if '--check' in sys.argv:
            # (compared unpacked: the packed bytes depend on the zstd version)
            if (not out.exists() or unpack(out.read_bytes()) != unpack(data)
                    or not listed.exists() or listed.read_text() != pixels):
                print('%s is not what Tools/MakeTestDumps.py writes' % out)
                status = 1
            continue
        DATA.mkdir(parents=True, exist_ok=True)
        out.write_bytes(data)
        listed.write_text(pixels)
    return status


if __name__ == '__main__':
    sys.exit(main())
