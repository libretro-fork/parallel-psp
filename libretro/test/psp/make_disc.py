#!/usr/bin/env python3
"""make_disc.py <program.elf> <out.iso> <out.cso>: a PSP disc with the program, and a file whose 32-bit words
each have their place in it, for disc.sh."""
import struct
import sys
import zlib

SECTOR = 2048
WORDS = (2 << 20) // 4


def sfo(values):
    keys = data = index = b''
    for key, value in sorted(values.items()):
        text = value.encode() + b'\0'
        room = (len(text) + 3) & ~3
        index += struct.pack('<HHIII', len(keys), 0x0204, len(text), room, len(data))
        keys += key.encode() + b'\0'
        data += text.ljust(room, b'\0')
    keys = keys.ljust((len(keys) + 3) & ~3, b'\0')
    start = 20 + len(index)
    return struct.pack('<4sIIII', b'\0PSF', 0x101, start, start + len(keys), len(values)) + index + keys + data


def record(name, sector, size, directory):
    length = (33 + len(name) + 1) & ~1
    return (struct.pack('<BBI', length, 0, sector) + struct.pack('>I', sector) + struct.pack('<I', size) + struct.pack('>I', size)
            + bytes(7) + struct.pack('<BBBHHB', 2 if directory else 0, 0, 0, 1, 0x100, len(name)) + name).ljust(length, b'\0')


def main():
    program = open(sys.argv[1], 'rb').read()
    words = struct.pack('<%dI' % WORDS, *((i * 2654435761) & 0xFFFF for i in range(WORDS)))
    info = sfo({'CATEGORY': 'UG', 'DISC_ID': 'ULUS99998', 'DISC_VERSION': '1.00', 'PSP_SYSTEM_VER': '1.00', 'TITLE': 'Disc reads'})
    tree = {'PSP_GAME': {'PARAM.SFO': info, 'SYSDIR': {'EBOOT.BIN': program, 'BOOT.BIN': program}, 'USRDIR': {'DATA.BIN': words}},
            'UMD_DATA.BIN': b'ULUS-99998|0000000000000001|0001|G'}
    image = bytearray(20 * SECTOR)

    def add(data):
        at = len(image) // SECTOR
        image.extend(data.ljust((len(data) + SECTOR - 1) // SECTOR * SECTOR, b'\0'))
        return at

    def add_dir(entries, parent):
        here = add(bytes(SECTOR))
        out = record(b'\0', here, SECTOR, True) + record(b'\1', parent or here, SECTOR, True)
        for name, value in sorted(entries.items()):
            if isinstance(value, dict):
                out += record(name.encode(), add_dir(value, here), SECTOR, True)
            else:
                out += record((name + ';1').encode(), add(value), len(value), False)
        image[here * SECTOR:here * SECTOR + len(out)] = out
        return here

    root = add_dir(tree, 0)
    count = len(image) // SECTOR
    volume = bytearray(SECTOR)
    volume[0:7] = b'\1CD001\1'
    volume[8:40] = b'PSP GAME'.ljust(32)
    volume[40:72] = b'DISC'.ljust(32)
    volume[80:88] = struct.pack('<I', count) + struct.pack('>I', count)
    volume[128:132] = struct.pack('<H', SECTOR) + struct.pack('>H', SECTOR)
    volume[156:190] = record(b'\0', root, SECTOR, True)
    image[16 * SECTOR:17 * SECTOR] = volume
    image[17 * SECTOR:17 * SECTOR + 7] = b'\xffCD001\1'
    open(sys.argv[2], 'wb').write(image)

    index = []
    body = b''
    start = 24 + (count + 1) * 4
    for i in range(count):
        sector = bytes(image[i * SECTOR:(i + 1) * SECTOR])
        squeeze = zlib.compressobj(9, zlib.DEFLATED, -15)
        packed = squeeze.compress(sector) + squeeze.flush()
        index.append((start + len(body)) | (0 if len(packed) < SECTOR else 0x80000000))
        body += packed if len(packed) < SECTOR else sector
    index.append(start + len(body))
    with open(sys.argv[3], 'wb') as out:
        out.write(struct.pack('<4sIQIBBH', b'CISO', 24, len(image), SECTOR, 1, 0, 0) + struct.pack('<%dI' % len(index), *index) + body)


main()
