#!/usr/bin/env python3
"""Draw pak/res/icon.png: an SD card with a plus, in the frame ssh-server's icon has."""
import math, pathlib, struct, zlib

SIZE = 256
DARK, FRAME, CARD, LIP = (0x15, 0x24, 0x0E), (0x7F, 0xB0, 0x69), (0x8F, 0xD2, 0x7E), (0x57, 0x84, 0x49)


def cover(d):
    return min(1.0, max(0.0, 0.5 - d))


def box(x, y, cx, cy, hx, hy, r):
    qx, qy = abs(x - cx) - (hx - r), abs(y - cy) - (hy - r)
    return math.hypot(max(qx, 0.0), max(qy, 0.0)) + min(max(qx, qy), 0.0) - r


def mix(a, b, t):
    return tuple(round(a[i] + (b[i] - a[i]) * t) for i in range(3))


rows = bytearray()
for y in range(SIZE):
    rows.append(0)
    for x in range(SIZE):
        px, py = x + 0.5, y + 0.5
        frame = box(px, py, 128, 128, 108, 108, 46)
        color = mix(FRAME, DARK, cover(frame + 7))
        # The card: its top right corner is cut
        card = max(box(px, py, 128, 128, 52, 66, 12), ((px - 180) - (py - 62) + 30) / math.sqrt(2))
        color = mix(color, CARD, cover(card))
        for i in range(4):
            color = mix(color, LIP, cover(box(px, py, 92 + 18 * i, 82, 5, 11, 3)))
        plus = min(box(px, py, 128, 144, 28, 7, 4), box(px, py, 128, 144, 7, 28, 4))
        color = mix(color, DARK, cover(plus))
        rows.extend((*color, round(255 * cover(frame))))


def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))


out = pathlib.Path(__file__).resolve().parent.parent / "pak/res/icon.png"
out.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", SIZE, SIZE, 8, 6, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(bytes(rows), 9)) + chunk(b"IEND", b""))
