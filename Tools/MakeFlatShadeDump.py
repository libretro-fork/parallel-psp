#!/usr/bin/env python3
"""Writes libretro/test/data/flatshade.ppdmp: a GE frame dump made here,
not recorded from a game. Flat shaded triangles with a different colour at each
vertex, as a list, a strip, a fan and an indexed list, with transformed
vertices so that the hardware transform path draws them: each triangle must
come out in the colour of its last vertex, whichever vertex the host API takes
a flat colour from. A smooth shaded list beside them shows that the colours
are the vertices' own.

    python3 Tools/MakeFlatShadeDump.py [--check]

Beside the dump it writes flatshade.pixels, the pixels to look at as
"x,y,rrggbb;...": what the test hosts take as LRGL_PIXELS, VKN_PIXELS and
D3D12HOST_PIXELS (libretro/test/expect.h), for a picture of 480x272 (the
core's ppsspp_cropto16x9 option disabled). --check fails when the checked-in
files are not what this script writes.
Needs the zstandard module.
"""
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / 'libretro' / 'test' / 'data' / 'flatshade.ppdmp'
PIXELS = OUT.with_suffix('.pixels')

RED, GREEN, BLUE, YELLOW, CYAN, MAGENTA, WHITE = (
    0xFF0000FF, 0xFF00FF00, 0xFFFF0000, 0xFF00FFFF, 0xFFFFFF00, 0xFFFF00FF, 0xFFFFFFFF)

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


def setup():
    identity3 = [1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0]
    identity4 = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]
    w = [
        cmd(0x9C, 0x000000), cmd(0x9D, 512),        # the framebuffer at the start of VRAM
        cmd(0x9E, 0x110000), cmd(0x9F, 512),        # depth
        cmd(0xD2, 3),                               # 8888
        cmd(0x15, 0), cmd(0x16, (271 << 10) | 479),  # region
        cmd(0xD4, 0), cmd(0xD5, (271 << 10) | 479),  # scissor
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
    def __init__(self):
        self.commands = []
        self.push = bytearray()
        self.expect = []

    def add(self, kind, data):
        self.commands.append((kind, len(data), len(self.push)))
        self.push += data
        while len(self.push) % 4:
            self.push.append(0)

    def registers(self, words):
        self.add(1, struct.pack('<%dI' % len(words), *words))

    def draw(self, prim, vertices, indices=None, smooth=False):
        self.add(2, b''.join(struct.pack('<Ifff', c, x, y, 0.0) for (x, y), c in vertices))
        vtype = (7 << 2) | (3 << 7)
        count = len(vertices)
        if indices is not None:
            self.add(3, struct.pack('<%dH' % len(indices), *indices))
            vtype |= 2 << 11
            count = len(indices)
        self.registers([cmd(0x50, 1 if smooth else 0), cmd(0x12, vtype), cmd(0x04, (prim << 16) | count)])

    def look(self, triangle, colour):
        x, y = inside(triangle, (1 / 3.0, 1 / 3.0, 1 / 3.0))
        self.expect.append((x, y, ((colour & 0xFF) << 16) | (colour & 0xFF00) | ((colour >> 16) & 0xFF)))


def build():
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


def serialize(d):
    import zstandard
    commands = b''.join(struct.pack('<BII', kind, size, ptr) for kind, size, ptr in d.commands)
    out = b'PPSSPPGE' + struct.pack('<I', 6) + b'FLATSHADE' + b'\0\0\0'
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


def main():
    d = build()
    pixels = ';'.join('%d,%d,%06x' % e for e in d.expect) + '\n'
    data = serialize(d)
    if '--check' in sys.argv:
        # (compared unpacked: the packed bytes depend on the zstd version)
        if (not OUT.exists() or unpack(OUT.read_bytes()) != unpack(data)
                or not PIXELS.exists() or PIXELS.read_text() != pixels):
            print('%s is not what Tools/MakeFlatShadeDump.py writes' % OUT)
            return 1
        return 0
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_bytes(data)
    PIXELS.write_text(pixels)
    return 0


if __name__ == '__main__':
    sys.exit(main())
