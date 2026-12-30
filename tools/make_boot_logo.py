#!/usr/bin/env python3
"""Draws the logo of the boot screen with Pillow and Inter SemiBold/Bold.

usage: make_boot_logo.py FONT.ttf OUT.h OUT.DAT
       make_boot_logo.py --dat HEADER.h OUT.DAT   (the build: the file from the header)

OUT.h is included by the kernel (src/drivers/bootscreen.c); OUT.DAT, the same pictures for
/System/BootLogo.dat, lets the compositor draw the very same screen when it takes over.
Both hold the word "SYtem" as 8-bit coverage at two sizes (normal and twice as large):
    "BLG1", then for each size: u16 width, u16 height, width*height coverage bytes.
The header in the repository was made by this tool, so a build needs no Pillow."""

import re
import struct
import sys


def draw(font_path, size):
    from PIL import Image, ImageDraw, ImageFont
    font = ImageFont.truetype(font_path, size)
    text = "SYtem"
    box = font.getbbox(text)
    width, height = box[2] - box[0] + 4, box[3] - box[1] + 4
    picture = Image.new("L", (width, height), 0)
    ImageDraw.Draw(picture).text((2 - box[0], 2 - box[1]), text, font=font, fill=255)
    return width, height, picture.tobytes()


def main():
    if sys.argv[1] == "--dat":
        text = open(sys.argv[2]).read()
        numbers = re.search(r"\{(.*)\}", text, re.S).group(1)
        with open(sys.argv[3], "wb") as out:
            out.write(bytes(int(n) for n in re.findall(r"\d+", numbers)))
        return
    font_path, header, data = sys.argv[1:4]
    sizes = [draw(font_path, 46), draw(font_path, 92)]
    blob = bytearray(b"BLG1")
    for width, height, pixels in sizes:
        blob += struct.pack("<HH", width, height) + pixels
    with open(data, "wb") as out:
        out.write(blob)
    with open(header, "w") as out:
        out.write("/* Made by tools/make_boot_logo.py: \"SYtem\" in Inter Bold, 8-bit coverage */\n")
        out.write(f"static const unsigned char boot_logo[{len(blob)}] = {{\n")
        for at in range(0, len(blob), 24):
            out.write("    " + ", ".join(str(b) for b in blob[at:at + 24]) + ",\n")
        out.write("};\n")


if __name__ == "__main__":
    main()
