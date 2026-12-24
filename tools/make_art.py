"""Draws the mod's three pictures, so that they can always be made again: logo.png, a red dot, and in resources/ the two signs
on the record buttons, a red dot for start and a white rounded square for stop.
usage: make_art.py [<project folder>]"""
import os
import struct
import sys
import zlib

RED = (255, 56, 56)
LOGO_RED = (229, 57, 53)
WHITE = (255, 255, 255)
SMOOTH = 8  # an edge pixel is looked at in 8 by 8 places


def dot(middle, radius):
    return lambda x, y: (x - middle) ** 2 + (y - middle) ** 2 <= radius**2


def rounded_square(middle, half, corner):
    def inside(x, y):
        dx = max(abs(x - middle) - (half - corner), 0)
        dy = max(abs(y - middle) - (half - corner), 0)
        return dx * dx + dy * dy <= corner * corner

    return inside


def draw(path, size, inside, colour):
    """Writes a square PNG: the shape in one colour, everything else see-through."""
    places = [(i + 0.5) / SMOOTH for i in range(SMOOTH)]
    rows = bytearray()
    for y in range(size):
        rows.append(0)  # PNG: this row is stored as it is
        for x in range(size):
            hits = sum(inside(x + dx, y + dy) for dx in places for dy in places)
            rows += bytes((*colour, round(255 * hits / SMOOTH**2)))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    header = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)  # 8 bits each for red, green, blue and alpha
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as file:
        file.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(bytes(rows), 9)) + chunk(b"IEND", b""))
    print(path)


root = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), ".."))
draw(os.path.join(root, "logo.png"), 336, dot(168, 150), LOGO_RED)
draw(os.path.join(root, "resources", "rec-dot.png"), 96, dot(48, 44), RED)
draw(os.path.join(root, "resources", "rec-stop.png"), 96, rounded_square(48, 34, 10), WHITE)
