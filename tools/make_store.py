#!/usr/bin/env python3
"""make_store.py OUT SOURCE ID=PROGRAM.BIN ... [--key KEY.TXT]

Builds the local SYStore repository: for each app, OUT/ID gets APP.CFG from SOURCE/ID, the
program under the name APP.CFG gives it, LOGO.BMP (128 x 128, from SOURCE/ID/LOGO.PNG, else drawn
here) and SHOT1.BMP...
from the PNG screenshots SOURCE/ID/SHOT*.PNG (24-bit BMP, which the desktop reads).

OUT/INDEX.TXT lists every app folder of OUT as a repository SYStore downloads over HTTPS
(/Store/REPOS.CFG, docs/STORE.TXT, format 2): @format 2, @serial (the time), then lines
ID PROGRAM.BIN SHA256 FILE:SHA256..., where SHA256 is the checksum of the program the kernel
checks at installation and FILE are the other files of the folder (APP.CFG too) with theirs.
With --key (tools/store_sign.py keygen) OUT/INDEX.SIG signs the index. Any web server that
serves OUT with TLS is such a repository."""

import hashlib
import math
import time
import pathlib
import re
import shutil
import struct
import sys
import zlib

LOGO = 128
SAMPLES = 4  # per side, for smooth edges


def bmp(width, height, rgb_rows):
    """24-bit bottom-up BMP from rows of (r, g, b) tuples."""
    stride = (width * 3 + 3) & ~3
    body = bytearray()
    for row in reversed(rgb_rows):
        line = bytearray()
        for r, g, b in row:
            line += bytes((b, g, r))
        line += b"\0" * (stride - len(line))
        body += line
    header = struct.pack("<2sIHHI", b"BM", 54 + len(body), 0, 0, 54)
    info = struct.pack("<IiiHHIIiiII", 40, width, height, 1, 24, 0, len(body), 2835, 2835, 0, 0)
    return header + info + bytes(body)


def png_rows(data):
    """Rows of (r, g, b) of an 8-bit RGB or RGBA PNG without interlacing."""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG file")
    at, idat, width = 8, b"", 0
    while at < len(data):
        length, kind = struct.unpack(">I4s", data[at:at + 8])
        chunk = data[at + 8:at + 8 + length]
        if kind == b"IHDR":
            width, height, depth, color, _, _, interlace = struct.unpack(">IIBBBBB", chunk)
            if depth != 8 or color not in (2, 6) or interlace:
                raise ValueError("only 8-bit RGB or RGBA PNG files without interlacing")
            channels = 3 if color == 2 else 4
        elif kind == b"IDAT":
            idat += chunk
        at += 12 + length
    raw = zlib.decompress(idat)
    stride = width * channels
    rows, previous = [], bytearray(stride)
    for y in range(height):
        kind = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            left = line[i - channels] if i >= channels else 0
            up = previous[i]
            corner = previous[i - channels] if i >= channels else 0
            if kind == 1:
                line[i] = (line[i] + left) & 255
            elif kind == 2:
                line[i] = (line[i] + up) & 255
            elif kind == 3:
                line[i] = (line[i] + (left + up) // 2) & 255
            elif kind == 4:
                p = left + up - corner
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - corner)
                line[i] = (line[i] + (left if pa <= pb and pa <= pc else up if pb <= pc else corner)) & 255
        rows.append([tuple(line[x * channels:x * channels + 3]) for x in range(width)])
        previous = line
    return width, height, rows


# Logos: each is a list of layers, (inside(x, y) -> bool, color(x, y) -> (r, g, b)), drawn in
# order over a transparent background that becomes white.

def rounded(x, y, left, top, right, bottom, radius):
    cx = min(max(x, left + radius), right - radius)
    cy = min(max(y, top + radius), bottom - radius)
    return (x - cx) ** 2 + (y - cy) ** 2 <= radius ** 2 and left <= x <= right and top <= y <= bottom


def mix(a, b, t):
    t = min(max(t, 0.0), 1.0)
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def hexcolor(value):
    return (value >> 16 & 255, value >> 8 & 255, value & 255)


def tile(top, bottom):
    return (lambda x, y: rounded(x, y, 4, 4, 124, 124, 26),
            lambda x, y: mix(hexcolor(top), hexcolor(bottom), y / 128))


def rotated(x, y, cx, cy, angle):
    c, s = math.cos(angle), math.sin(angle)
    dx, dy = x - cx, y - cy
    return cx + dx * c + dy * s, cy - dx * s + dy * c


def pairs_logo():
    layers = [tile(0x7C4DDB, 0x3B2A7A)]
    # the back card, turned left, and the open card, turned right, with a red diamond
    back = lambda x, y: rounded(*rotated(x, y, 50, 64, -0.22), 24, 30, 76, 98, 8)
    layers.append((back, lambda x, y: (0x8B, 0x6B, 0xE0)))
    layers.append((lambda x, y: rounded(*rotated(x, y, 50, 64, -0.22), 40, 52, 60, 76, 5),
                   lambda x, y: (0xB3, 0x9D, 0xF0)))
    front = lambda x, y: rounded(*rotated(x, y, 80, 64, 0.2), 54, 30, 106, 98, 8)
    layers.append((lambda x, y: front(x - 2, y - 3), lambda x, y: (0x2B, 0x1F, 0x5C)))
    layers.append((front, lambda x, y: (255, 255, 255)))
    diamond = lambda x, y: abs(rotated(x, y, 80, 64, 0.2)[0] - 80) + abs(rotated(x, y, 80, 64, 0.2)[1] - 64) <= 17
    layers.append((diamond, lambda x, y: hexcolor(0xE5534B)))
    return layers


def hexview_logo():
    layers = [tile(0x21262D, 0x0D1117)]
    # rows of bytes: an offset column, hex pairs and a text column
    colors = [0x3FB950, 0xE6EDF3, 0xE6EDF3, 0xF2CC60]
    for row in range(5):
        top = 26 + row * 16
        layers.append((lambda x, y, t=top: 18 <= x <= 30 and t <= y <= t + 8, lambda x, y: hexcolor(0x8B949E)))
        for column in range(3):
            left = 38 + column * 20
            hot = row == 2 and column == 1
            color = 0x1F6FEB if hot else colors[(row + column) % 3]
            layers.append((lambda x, y, l=left, t=top: rounded(x, y, l, t, l + 14, t + 8, 2),
                           lambda x, y, c=color: hexcolor(c)))
        layers.append((lambda x, y, t=top: 100 <= x <= 110 and t <= y <= t + 8, lambda x, y: hexcolor(0xF2CC60)))
    # a magnifier over the chosen byte
    ring = lambda x, y: 13 ** 2 <= (x - 72) ** 2 + (y - 63) ** 2 <= 17 ** 2
    handle = lambda x, y: abs((x - 84) - (y - 75)) <= 5 and 84 <= x <= 104 and 75 <= y <= 95
    layers.append((handle, lambda x, y: hexcolor(0xE6EDF3)))
    layers.append((ring, lambda x, y: hexcolor(0xE6EDF3)))
    return layers


def units_logo():
    layers = [tile(0xF6D77A, 0xD29922)]
    ruler = lambda x, y: rounded(x, y, 16, 34, 112, 70, 5)
    layers.append((lambda x, y: ruler(x - 2, y - 3), lambda x, y: hexcolor(0x8A6416)))
    layers.append((ruler, lambda x, y: hexcolor(0xFFF8E1)))
    for i in range(11):
        x0 = 22 + i * 8.4
        height = 18 if i % 5 == 0 else 10
        layers.append((lambda x, y, a=x0, h=height: a <= x <= a + 2.2 and 34 <= y <= 34 + h,
                       lambda x, y: hexcolor(0x5C4813)))
    # a double arrow below
    shaft = lambda x, y: 30 <= x <= 98 and 88 <= y <= 96
    left_head = lambda x, y: 18 <= x <= 36 and abs(y - 92) <= (x - 18) * 0.85
    right_head = lambda x, y: 92 <= x <= 110 and abs(y - 92) <= (110 - x) * 0.85
    for shape in (shaft, left_head, right_head):
        layers.append((shape, lambda x, y: hexcolor(0x0969DA)))
    return layers


def glasslab_logo():
    # diagonal stripes behind a capsule of glass that bends them, with a light top edge
    stripes = [0x8250DF, 0x2DA8D8]
    layers = [(lambda x, y: rounded(x, y, 4, 4, 124, 124, 26),
               lambda x, y: hexcolor(stripes[int((x + y) // 18) % 2]))]
    capsule = lambda x, y: rounded(x, y, 16, 40, 112, 88, 24)
    layers.append((lambda x, y: rounded(x, y, 16, 44, 112, 94, 24), lambda x, y: hexcolor(0x24323F)))
    # inside the glass the stripes are moved and lightened, more toward the edge
    def glass(x, y):
        dx = min(x - 16, 112 - x, y - 40, 88 - y)
        bend = max(0.0, 10 - dx) * 1.6
        base = hexcolor(stripes[int((x + y + bend) // 18) % 2])
        return mix(base, (255, 255, 255), 0.62 + (0.2 if dx < 3 else 0))
    layers.append((capsule, glass))
    layers.append((lambda x, y: 38 <= x <= 90 and 44 <= y <= 47 and capsule(x, y), lambda x, y: (255, 255, 255)))
    return layers


def archive_logo():
    # a box of amber with a zipper down its middle and its pull
    layers = [tile(0xE8B04B, 0x9A6B2F)]
    box = lambda x, y: rounded(x, y, 20, 26, 108, 104, 10)
    layers.append((lambda x, y: box(x - 2, y - 4), lambda x, y: hexcolor(0x5C3D17)))
    layers.append((box, lambda x, y: mix(hexcolor(0xC98F3A), hexcolor(0xA87326), (y - 26) / 78)))
    layers.append((lambda x, y: 20 <= x <= 108 and 44 <= y <= 49, lambda x, y: hexcolor(0x7A521F)))
    for i in range(9):
        top = 28 + i * 7
        layers.append((lambda x, y, t=top, k=i: (58 if k % 2 else 64) <= x <= (64 if k % 2 else 70) and t <= y <= t + 4,
                       lambda x, y: hexcolor(0x3A2A14)))
    pull = lambda x, y: rounded(x, y, 54, 88, 74, 104, 6)
    layers.append((pull, lambda x, y: hexcolor(0xFFF4DC)))
    layers.append((lambda x, y: rounded(x, y, 60, 94, 68, 98, 2), lambda x, y: hexcolor(0x9A6B2F)))
    return layers


LOGOS = {"PAIRS": pairs_logo, "HEXVIEW": hexview_logo, "UNITS": units_logo, "GLASSLAB": glasslab_logo,
         "ARCHIVE": archive_logo}


def draw_logo(layers):
    rows = []
    for y in range(LOGO):
        row = []
        for x in range(LOGO):
            total = [0, 0, 0]
            for sy in range(SAMPLES):
                for sx in range(SAMPLES):
                    px, py = x + (sx + 0.5) / SAMPLES, y + (sy + 0.5) / SAMPLES
                    color = (255, 255, 255)
                    for inside, paint in layers:
                        if inside(px, py):
                            color = paint(px, py)
                    for i in range(3):
                        total[i] += color[i]
            row.append(tuple(value // (SAMPLES * SAMPLES) for value in total))
        rows.append(row)
    return bmp(LOGO, LOGO, rows)


def program_of(config):
    for line in config.decode("utf-8").splitlines():
        if line.startswith("Program="):
            return line[len("Program="):].strip()
    raise ValueError("APP.CFG names no Program")


def main(out, source, items, key=None):
    out, source = pathlib.Path(out), pathlib.Path(source)
    # an app that is no longer listed (one renamed or removed) leaves the repository too
    listed = {item.split("=", 1)[0] for item in items}
    if out.is_dir():
        for folder in out.iterdir():
            if folder.is_dir() and (folder / "APP.CFG").is_file() and folder.name not in listed:
                shutil.rmtree(folder)
    for item in items:
        app, program_path = item.split("=", 1)
        if not re.fullmatch(r"[A-Za-z0-9_]{1,8}", app):
            raise SystemExit(f"make_store: the ID {app} is not 1 to 8 letters, digits or _ (docs/STORE.TXT)")
        folder = out / app
        if folder.exists():
            shutil.rmtree(folder)
        folder.mkdir(parents=True)
        config = (source / app / "APP.CFG").read_bytes()
        if not re.fullmatch(r"[A-Za-z0-9_]{1,8}\.BIN", program_of(config)):
            raise SystemExit(f"make_store: {app}'s program {program_of(config)} is not an 8.3 name ending in .BIN")
        (folder / "APP.CFG").write_bytes(config)
        shutil.copyfile(program_path, folder / program_of(config))
        if (source / app / "LOGO.PNG").is_file():
            # the app's colour icon (icons/NAME.svg, the squircle filling the picture)
            width, height, rows = png_rows((source / app / "LOGO.PNG").read_bytes())
            (folder / "LOGO.BMP").write_bytes(bmp(width, height, rows))
        elif app in LOGOS:
            (folder / "LOGO.BMP").write_bytes(draw_logo(LOGOS[app]()))
        for number, shot in enumerate(sorted((source / app).glob("SHOT*.PNG")), 1):
            width, height, rows = png_rows(shot.read_bytes())
            (folder / f"SHOT{number}.BMP").write_bytes(bmp(width, height, rows))
    write_index(out, key)


def write_index(out, key=None, serial=None):
    """INDEX.TXT of the repository OUT, from the app folders in it, and INDEX.SIG with a key"""
    lines = ["# SYStore repository index (docs/STORE.TXT): ID PROGRAM.BIN SHA256 FILE:SHA256...",
             "@format 2", f"@serial {int(time.time()) if serial is None else serial}"]
    for folder in sorted(path for path in out.iterdir() if (path / "APP.CFG").is_file()):
        program = program_of((folder / "APP.CFG").read_bytes())
        digest = hashlib.sha256((folder / program).read_bytes()).hexdigest()
        files = sorted(path.name for path in folder.iterdir() if path.name != program)
        lines.append(" ".join([folder.name, program, digest] +
                              [f"{name}:{hashlib.sha256((folder / name).read_bytes()).hexdigest()}" for name in files]))
    index = ("\r\n".join(lines) + "\r\n").encode()
    (out / "INDEX.TXT").write_bytes(index)
    if key:
        sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
        import store_sign
        (out / "INDEX.SIG").write_bytes(store_sign.sign(store_sign.read_key(key), index))


if __name__ == "__main__":
    arguments = sys.argv[1:]
    key = None
    if "--key" in arguments:
        at = arguments.index("--key")
        key = arguments[at + 1]
        del arguments[at:at + 2]
    if len(arguments) < 3:
        raise SystemExit(__doc__)
    main(arguments[0], arguments[1], arguments[2:], key)
