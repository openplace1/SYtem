#!/usr/bin/env python3
"""Turns Noto Color Emoji (a CBDT/CBLC font of PNG pictures) into /GUI/Fonts/EMOJI.DAT.

The pictures are halved (128 to 64 pixels high) and kept as PNG with their palettes; sequences (ZWJ, skin tones,
flags, keycaps) come from the font's GSUB ligatures. Variation selector 16 (U+FE0F) is left out
of the sequences: the Browser skips it when it matches text.

EMOJI.DAT, little endian:
  "EMJ1", u32 count, u32 strike (pixels per em of the pictures), u32 data offset
  count entries sorted by their code points:
    u8 length (code points), u8 0, i16 left bearing, i16 top bearing (above the baseline),
    i16 advance (all in pixels of the strike), u32 offset of the PNG from the data offset,
    u32 its size, u32 code points[length]
  then the PNG pictures
"""

import struct
import sys
import zlib

VS16 = 0xFE0F


def tables(data):
    count = struct.unpack(">H", data[4:6])[0]
    found = {}
    for i in range(count):
        tag, _, offset, length = struct.unpack(">4sIII", data[12 + 16 * i:28 + 16 * i])
        found[tag.decode("latin-1")] = (offset, length)
    return found


def read_cmap(data, offset):
    _, count = struct.unpack(">HH", data[offset:offset + 4])
    best = None
    for i in range(count):
        platform, encoding, sub = struct.unpack(">HHI", data[offset + 4 + 8 * i:offset + 12 + 8 * i])
        fmt = struct.unpack(">H", data[offset + sub:offset + sub + 2])[0]
        if fmt == 12:
            best = offset + sub
    mapping = {}
    groups = struct.unpack(">I", data[best + 12:best + 16])[0]
    for g in range(groups):
        start, end, glyph = struct.unpack(">III", data[best + 16 + 12 * g:best + 28 + 12 * g])
        for c in range(start, end + 1):
            mapping[c] = glyph + c - start
    return mapping


def read_ligatures(data, offset):
    """Every ligature of the font: (first glyph, rest of the glyphs) -> glyph"""
    lookup_list = offset + struct.unpack(">H", data[offset + 8:offset + 10])[0]
    lookups = struct.unpack(">H", data[lookup_list:lookup_list + 2])[0]
    rules = []
    for i in range(lookups):
        lookup = lookup_list + struct.unpack(">H", data[lookup_list + 2 + 2 * i:lookup_list + 4 + 2 * i])[0]
        kind, _, subs = struct.unpack(">HHH", data[lookup:lookup + 6])
        for s in range(subs):
            sub = lookup + struct.unpack(">H", data[lookup + 6 + 2 * s:lookup + 8 + 2 * s])[0]
            sub_kind = kind
            if kind == 7:
                sub_kind, extension = struct.unpack(">HI", data[sub + 2:sub + 8])
                sub += extension
            if sub_kind != 4:
                continue
            coverage = sub + struct.unpack(">H", data[sub + 2:sub + 4])[0]
            firsts = read_coverage(data, coverage)
            sets = struct.unpack(">H", data[sub + 4:sub + 6])[0]
            for k in range(sets):
                ligature_set = sub + struct.unpack(">H", data[sub + 6 + 2 * k:sub + 8 + 2 * k])[0]
                ligatures = struct.unpack(">H", data[ligature_set:ligature_set + 2])[0]
                for m in range(ligatures):
                    lig = ligature_set + struct.unpack(">H", data[ligature_set + 2 + 2 * m:ligature_set + 4 + 2 * m])[0]
                    glyph, components = struct.unpack(">HH", data[lig:lig + 4])
                    rest = struct.unpack(">%dH" % (components - 1), data[lig + 4:lig + 2 + 2 * components])
                    rules.append(((firsts[k],) + rest, glyph))
    return rules


def read_coverage(data, offset):
    fmt, count = struct.unpack(">HH", data[offset:offset + 4])
    if fmt == 1:
        return list(struct.unpack(">%dH" % count, data[offset + 4:offset + 4 + 2 * count]))
    glyphs = []
    for r in range(count):
        start, end, _ = struct.unpack(">HHH", data[offset + 4 + 6 * r:offset + 10 + 6 * r])
        glyphs.extend(range(start, end + 1))
    return glyphs


def read_pictures(data, cblc, cbdt):
    """glyph -> (left bearing, top bearing, PNG) of the first strike"""
    start, ppem = None, None
    table = cblc
    size_table = table + 8
    index_array, _, subtables = struct.unpack(">III", data[size_table:size_table + 12])
    ppem = data[size_table + 44]
    pictures = {}
    for i in range(subtables):
        entry = table + index_array + 8 * i
        first, last, extra = struct.unpack(">HHI", data[entry:entry + 8])
        sub = table + index_array + extra
        index_format, image_format, image_offset = struct.unpack(">HHI", data[sub:sub + 8])
        offsets = []
        if index_format == 1:
            for g in range(first, last + 2):
                offsets.append(struct.unpack(">I", data[sub + 8 + 4 * (g - first):sub + 12 + 4 * (g - first)])[0])
            glyphs = list(range(first, last + 1))
        elif index_format == 3:
            for g in range(first, last + 2):
                offsets.append(struct.unpack(">H", data[sub + 8 + 2 * (g - first):sub + 10 + 2 * (g - first)])[0])
            glyphs = list(range(first, last + 1))
        else:
            raise SystemExit(f"CBLC index format {index_format} is not known")
        for k, glyph in enumerate(glyphs):
            begin, end = offsets[k], offsets[k + 1]
            if begin == end:
                continue
            at = cbdt + image_offset + begin
            if image_format == 17:
                height, width, left, top, _ = struct.unpack(">BBbbB", data[at:at + 5])
                length = struct.unpack(">I", data[at + 5:at + 9])[0]
                png = data[at + 9:at + 9 + length]
            elif image_format == 18:
                height, width, left, top = struct.unpack(">BBbb", data[at:at + 4])
                length = struct.unpack(">I", data[at + 8:at + 12])[0]
                png = data[at + 12:at + 12 + length]
            else:
                raise SystemExit(f"CBDT image format {image_format} is not known")
            pictures[glyph] = (left, top, png)
    return ppem, pictures


def png_decode(png):
    """RGBA rows of a PNG of 8-bit samples, or of a palette of 1 to 8 bits"""
    pos, chunks, palette, alphas = 8, [], None, b""
    while pos < len(png):
        length, kind = struct.unpack(">I4s", png[pos:pos + 8])
        body = png[pos + 8:pos + 8 + length]
        if kind == b"IHDR":
            width, height, depth, color, _, _, interlace = struct.unpack(">IIBBBBB", body)
        elif kind == b"PLTE":
            palette = body
        elif kind == b"tRNS":
            alphas = body
        elif kind == b"IDAT":
            chunks.append(body)
        pos += 12 + length
    if interlace or (depth != 8 and color != 3):
        raise SystemExit("unexpected PNG in the emoji font")
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[color]
    raw = zlib.decompress(b"".join(chunks))
    stride = (width * channels * depth + 7) // 8
    rows, previous = [], bytearray(stride)
    pos = 0
    for _ in range(height):
        kind = raw[pos]
        line = bytearray(raw[pos + 1:pos + 1 + stride])
        pos += 1 + stride
        if kind == 1:
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 255
        elif kind == 2:
            for i in range(stride):
                line[i] = (line[i] + previous[i]) & 255
        elif kind == 3:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((left + previous[i]) >> 1)) & 255
        elif kind == 4:
            for i in range(stride):
                a = line[i - channels] if i >= channels else 0
                b = previous[i]
                c = previous[i - channels] if i >= channels else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(line)
        previous = line
    if depth < 8:
        per_byte, mask = 8 // depth, (1 << depth) - 1
        rows = [bytearray((line[x // per_byte] >> (8 - depth * (x % per_byte + 1))) & mask
                          for x in range(width)) for line in rows]
    if color == 3:
        return width, height, rows, palette, alphas
    rgba = []
    for line in rows:
        out = bytearray(width * 4)
        for x in range(width):
            if color == 6:
                out[4 * x:4 * x + 4] = line[4 * x:4 * x + 4]
            elif color == 3:
                index = line[x]
                out[4 * x:4 * x + 3] = palette[3 * index:3 * index + 3]
                out[4 * x + 3] = alphas[index] if index < len(alphas) else 255
            elif color == 2:
                out[4 * x:4 * x + 3] = line[3 * x:3 * x + 3]
                out[4 * x + 3] = 255
            elif color == 4:
                out[4 * x:4 * x + 3] = bytes((line[2 * x],) * 3)
                out[4 * x + 3] = line[2 * x + 1]
            else:
                out[4 * x:4 * x + 3] = bytes((line[x],) * 3)
                out[4 * x + 3] = 255
        rgba.append(out)
    return width, height, rgba, None, None


def halve(width, height, rows):
    """Each 2x2 block averaged, weighted by alpha"""
    w, h = (width + 1) // 2, (height + 1) // 2
    out = []
    for y in range(h):
        a_row = rows[2 * y]
        b_row = rows[min(2 * y + 1, height - 1)]
        line = bytearray(w * 4)
        for x in range(w):
            x0, x1 = 8 * x, 4 * min(2 * x + 1, width - 1)
            pixels = (a_row[x0:x0 + 4], a_row[x1:x1 + 4], b_row[x0:x0 + 4], b_row[x1:x1 + 4])
            alpha = sum(p[3] for p in pixels)
            if alpha:
                for c in range(3):
                    line[4 * x + c] = (sum(p[c] * p[3] for p in pixels) + alpha // 2) // alpha
                line[4 * x + 3] = (alpha + 2) // 4
        out.append(line)
    return w, h, out


def halve_palette(width, height, rows, palette, alphas):
    """Each 2x2 block becomes the one of its four pixels nearest to their average, so that the
    picture keeps its palette"""
    colors = []
    for i in range(len(palette) // 3):
        a = alphas[i] if i < len(alphas) else 255
        colors.append((palette[3 * i] * a, palette[3 * i + 1] * a, palette[3 * i + 2] * a, a * 255))
    w, h = (width + 1) // 2, (height + 1) // 2
    out = []
    for y in range(h):
        a_row = rows[2 * y]
        b_row = rows[min(2 * y + 1, height - 1)]
        line = bytearray(w)
        for x in range(w):
            x1 = min(2 * x + 1, width - 1)
            block = (a_row[2 * x], a_row[x1], b_row[2 * x], b_row[x1])
            if block[0] == block[1] == block[2] == block[3]:
                line[x] = block[0]
                continue
            mean = [sum(colors[i][c] for i in block) / 4 for c in range(4)]
            line[x] = min(block, key=lambda i: sum((colors[i][c] - mean[c]) ** 2 for c in range(4)))
        out.append(line)
    return w, h, out


def png_encode(width, height, rows, palette=None, alphas=None):
    channels = 1 if palette else 4
    raw = bytearray()
    previous = bytearray(width * channels)
    for line in rows:
        if palette:
            raw.append(0)
            raw.extend(line)
        else:
            raw.append(2)  # up
            raw.extend((line[i] - previous[i]) & 255 for i in range(len(line)))
        previous = line

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

    header = chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 3 if palette else 6, 0, 0, 0))
    if palette:
        header += chunk(b"PLTE", palette) + (chunk(b"tRNS", alphas) if alphas else b"")
    return (b"\x89PNG\r\n\x1a\n" + header + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) +
            chunk(b"IEND", b""))


# Groups of the emoji panel, in the order of emoji-test.txt, with the emoji on their tabs
GROUPS = {
    "Smileys & Emotion": ("Smileys", "\U0001F600"),
    "People & Body": ("People", "\U0001F44B"),
    "Animals & Nature": ("Nature", "\U0001F43B"),
    "Food & Drink": ("Food", "\U0001F354"),
    "Travel & Places": ("Travel", "\U0001F697"),
    "Activities": ("Activities", "\u26BD"),
    "Objects": ("Objects", "\U0001F4A1"),
    "Symbols": ("Symbols", "\U0001F523"),
    "Flags": ("Flags", "\U0001F3C1"),
}


def write_list(path, order_path, sequences):
    """EMOJI.TXT for the emoji panel: "#group" lines with the name and tab emoji of each group,
    then group, emoji and name on each line, in the order of Unicode's emoji-test.txt. Skin
    tones and emoji the font lacks are left out."""
    known = set(sequences)
    lines, groups = [], []
    group = None
    for line in open(order_path, encoding="utf-8"):
        if line.startswith("# group:"):
            group = GROUPS.get(line[8:].strip())
            if group:
                groups.append(group)
            continue
        if not group or line.startswith("#") or "; fully-qualified" not in line:
            continue
        codes = tuple(int(part, 16) for part in line.split(";")[0].split())
        if any(0x1F3FB <= c <= 0x1F3FF for c in codes):
            continue
        if tuple(c for c in codes if c != VS16) not in known:
            continue
        name = line.split("#", 1)[1].split(None, 2)[2].strip() if "#" in line else ""
        lines.append(f"{group[0]}\t{''.join(map(chr, codes))}\t{name}")
    with open(path, "w", encoding="utf-8", newline="\n") as out:
        out.write("# The emoji of the emoji panel (Win+.) from Unicode's emoji-test.txt, made by\n")
        out.write("# tools/make_emoji.py: #group lines name the groups and their tab emoji.\n")
        for name, emoji in groups:
            out.write(f"#group\t{name}\t{emoji}\n")
        for line in lines:
            out.write(line + "\n")
    print(f"{path}: {len(lines)} emoji")


def main():
    source, target = sys.argv[1], sys.argv[2]
    data = open(source, "rb").read()
    found = tables(data)
    cmap = read_cmap(data, found["cmap"][0])
    hmtx_offset = found["hmtx"][0]
    metrics = struct.unpack(">H", data[found["hhea"][0] + 34:found["hhea"][0] + 36])[0]
    units = struct.unpack(">H", data[found["head"][0] + 18:found["head"][0] + 20])[0]

    def advance(glyph):
        g = min(glyph, metrics - 1)
        return struct.unpack(">H", data[hmtx_offset + 4 * g:hmtx_offset + 4 * g + 2])[0]

    ppem, pictures = read_pictures(data, found["CBLC"][0], found["CBDT"][0])
    character_of = {}
    for c, glyph in sorted(cmap.items()):
        character_of.setdefault(glyph, c)
    sequences = {}
    for c, glyph in cmap.items():
        if c != VS16 and glyph in pictures and c >= 0x20:
            sequences[(c,)] = glyph
    # Ligatures may use the glyphs of other ligatures; those are spelled out.
    spelled = {glyph: (c,) for glyph, c in character_of.items()}
    rules = read_ligatures(data, found["GSUB"][0])
    for _ in range(4):
        for components, glyph in rules:
            if all(g in spelled for g in components):
                text = tuple(c for g in components for c in spelled[g] if c != VS16)
                if glyph not in spelled or len(text) > len(spelled[glyph]):
                    spelled.setdefault(glyph, text)
                if glyph in pictures and len(text) > 1:
                    sequences[text] = glyph
    entries = sorted(sequences.items())
    blobs, made, index = bytearray(), {}, bytearray()
    for text, glyph in entries:
        if glyph not in made:
            left, top, png = pictures[glyph]
            width, height, rows, palette, alphas = png_decode(png)
            if palette:
                picture = png_encode(*halve_palette(width, height, rows, palette, alphas), palette, alphas)
            else:
                picture = png_encode(*halve(width, height, rows))
            made[glyph] = (len(blobs), len(picture))
            blobs.extend(picture)
        offset, size = made[glyph]
        left, top, _ = pictures[glyph]
        index += struct.pack("<BBhhhII", len(text), 0, left, top,
                             (advance(glyph) * ppem + units // 2) // units, offset, size)
        index += struct.pack("<%dI" % len(text), *text)
    header = struct.pack("<4sIII", b"EMJ1", len(entries), ppem, 16 + len(index))
    open(target, "wb").write(header + index + blobs)
    print(f"{target}: {len(entries)} emoji, {len(made)} pictures, {16 + len(index) + len(blobs)} bytes")
    if len(sys.argv) > 4:
        write_list(sys.argv[3], sys.argv[4], [text for text, _ in entries])


if __name__ == "__main__":
    main()
