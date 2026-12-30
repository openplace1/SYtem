"""Turns the SVG icons of icons/ into SYtem's colour icon files (.SIC) of the icon set Color.

    python3 tools/make_sic.py icons apps/gui/icons/COLOR

Each SVG is drawn with rsvg-convert at 16, 32 and 64 pixels (the desktop shrinks from the
nearest larger one). A .SIC file is:

    "SYIC", u16 count, then count times: u16 size, size*size pixels of u32 0xAARRGGBB
    (straight alpha, rows from the top), all little-endian.

The SVG's name is the program's name in its file (Settings.svg is the icon of the program
named Settings); names starting with "type-" are file kinds (type-folder.svg) and "logo" is
SYtem's sign. A .SIC file is named by the first 8 letters and digits of that name in upper
case (Glass Lab -> GLASSLAB.SIC), a file kind by T and its kind (type-folder -> TFOLDER.SIC);
apps/gui/lib/icons.c finds them the same way. The .SIC files are kept in git, so building
SYtem needs no rsvg-convert. tools/make_icon_svgs.py draws the SVGs.

"File Manager.svg" and "SYtem Logo.svg" are the drawings Files.svg and logo.svg are cut from."""
import struct
import subprocess
import sys
import zlib
from pathlib import Path

SIZES = (16, 32, 64)
SOURCES_ONLY = {"File Manager", "SYtem Logo"}


def short_name(stem):
    """The .SIC file of an icon (icons.c: color_icon_file)"""
    if stem.startswith("type-"):
        return ("T" + "".join(c for c in stem[5:] if c.isalnum()).upper())[:8]
    return "".join(c for c in stem if c.isalnum()).upper()[:8]


def png_pixels(data):
    """RGBA rows of an 8-bit RGBA PNG (what rsvg-convert writes)."""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    at, width, height, chunks = 8, 0, 0, b""
    while at < len(data):
        length, kind = struct.unpack(">I4s", data[at:at + 8])
        body = data[at + 8:at + 8 + length]
        if kind == b"IHDR":
            width, height, depth, color = struct.unpack(">IIBB", body[:10])
            if depth != 8 or color != 6:
                raise ValueError("PNG is not 8-bit RGBA")
        elif kind == b"IDAT":
            chunks += body
        at += 12 + length
    raw = zlib.decompress(chunks)
    stride = width * 4
    rows, previous, at = [], bytearray(stride), 0
    for _ in range(height):
        kind = raw[at]
        line = bytearray(raw[at + 1:at + 1 + stride])
        at += 1 + stride
        for i in range(stride):
            left = line[i - 4] if i >= 4 else 0
            up = previous[i]
            corner = previous[i - 4] if i >= 4 else 0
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
        rows.append(bytes(line))
        previous = line
    return width, height, rows


def render(svg, size):
    png = subprocess.run(["rsvg-convert", "-w", str(size), "-h", str(size), "-a", "-b", "none", str(svg)],
                         check=True, capture_output=True).stdout
    width, height, rows = png_pixels(png)
    # -a keeps the aspect: a wide drawing is centred in the square
    out = bytearray(size * size * 4)
    top, left = (size - height) // 2, (size - width) // 2
    for y, row in enumerate(rows):
        for x in range(width):
            r, g, b, a = row[4 * x:4 * x + 4]
            struct.pack_into("<I", out, ((top + y) * size + left + x) * 4, a << 24 | r << 16 | g << 8 | b)
    return bytes(out)


def main():
    source, target = Path(sys.argv[1]), Path(sys.argv[2])
    target.mkdir(parents=True, exist_ok=True)
    made = {}
    for svg in sorted(source.glob("*.svg")):
        if svg.stem in SOURCES_ONLY:
            continue
        name = short_name(svg.stem) + ".SIC"
        if name in made:
            raise SystemExit(f"{svg.name} and {made[name]} would both be {name}")
        made[name] = svg.name
        data = b"SYIC" + struct.pack("<H", len(SIZES))
        for size in SIZES:
            data += struct.pack("<H", size) + render(svg, size)
        (target / name).write_bytes(data)
        print(f"{svg.name} -> {name}")


if __name__ == "__main__":
    main()
