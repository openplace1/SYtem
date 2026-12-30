#!/usr/bin/env python3
"""Draw the wallpapers of the demo disk into a folder as 24-bit BMP files.

usage: make_wallpapers.py FOLDER

The pictures are 1024 x 768 and drawn with Pillow; each one comes from a fixed seed, so every
build makes the same files. Without Pillow only the small HILLS.BMP is made."""

import math
import pathlib
import random
import struct
import sys

WIDTH, HEIGHT = 1024, 768


def hills(width=320, height=200):
    """A small landscape, drawn pixel by pixel, for trying the Center and Tile fits."""
    def mix(a, b, t):
        return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))

    sky_top, horizon = (0x1E, 0x3A, 0x5F), (0xF2, 0xA6, 0x5A)
    far, near = (0x3B, 0x5B, 0x7A), (0x1F, 0x3A, 0x48)
    sun_x, sun_y, sun_r = 228, 112, 22
    stride = (width * 3 + 3) & ~3
    rows = []
    for y in range(height - 1, -1, -1):
        row = bytearray()
        for x in range(width):
            far_top = 128 + 12 * math.sin(x / 23) + 6 * math.sin(x / 9 + 1)
            near_top = 150 + 15 * math.sin(x / 37 + 2) + 5 * math.sin(x / 11)
            color = mix(sky_top, horizon, min(1.0, y / 150))
            distance = math.hypot(x - sun_x, y - sun_y)
            if distance < sun_r + 10:
                glow = mix((0xFF, 0xC8, 0x7A), color, max(0.0, (distance - sun_r) / 10))
                color = mix(glow, (0xFF, 0xD8, 0x8A), min(1.0, max(0.0, sun_r + 0.5 - distance)))
            # Edges are blended by how much of the pixel each hill covers.
            far_part = min(1.0, max(0.0, y + 0.5 - far_top))
            color = mix(color, mix(far, near, max(0.0, y - far_top) / 40), far_part)
            near_part = min(1.0, max(0.0, y + 0.5 - near_top))
            ground = mix(near, (0x0D, 0x1B, 0x24), max(0.0, y - near_top) / (height - near_top + 1))
            color = mix(color, ground, near_part)
            row += bytes((color[2], color[1], color[0]))
        rows.append(bytes(row) + bytes(stride - len(row)))
    pixels = b"".join(rows)
    header = struct.pack("<2sIHHI", b"BM", 54 + len(pixels), 0, 0, 54)
    info = struct.pack("<IiiHHIIiiII", 40, width, height, 1, 24, 0, len(pixels), 2835, 2835, 0, 0)
    return header + info + pixels


def pictures():
    """The Pillow pictures, as name: function of a random generator."""
    from PIL import Image, ImageChops, ImageDraw, ImageFilter

    bicubic = Image.Resampling.BICUBIC
    W, H = WIDTH, HEIGHT

    def hex_color(value):
        return ((value >> 16) & 255, (value >> 8) & 255, value & 255)

    def ramp(stops):
        """A 256-color palette through (place 0..1, 0xRRGGBB) stops."""
        stops = [(place, hex_color(color)) for place, color in stops]
        out = []
        for i in range(256):
            t = i / 255
            for (p0, c0), (p1, c1) in zip(stops, stops[1:]):
                if p0 <= t <= p1:
                    u = (t - p0) / (p1 - p0) if p1 > p0 else 0.0
                    out += [round(c0[k] + (c1[k] - c0[k]) * u) for k in range(3)]
                    break
            else:
                out += list(stops[-1][1])
        return out

    def colorize(gray, stops):
        image = gray.copy()
        image.putpalette(ramp(stops))
        return image.convert("RGB")

    def vertical(stops, top=0, bottom=H, width=W, height=H):
        """A gradient from the top row to the bottom one; rows outside take the end colors."""
        column = Image.new("L", (1, height))
        span = max(1, bottom - top)
        column.putdata([max(0, min(255, round((y - top) * 255 / span))) for y in range(height)])
        return colorize(column.resize((width, height)), stops)

    def radial(stops, cx, cy, radius, width=W, height=H):
        gray = Image.radial_gradient("L").resize((radius * 2, radius * 2), bicubic)
        image = Image.new("L", (width, height), 255)
        image.paste(gray, (cx - radius, cy - radius))
        return colorize(image, stops)

    def noise(rnd, width, height):
        return Image.frombytes("L", (width, height), rnd.randbytes(width * height))

    def clouds(rnd, width, height, octaves=6, start=3):
        """Fractal noise: random grids of growing detail, smoothly enlarged and added."""
        total = Image.new("L", (width, height), 0)
        weight_sum = 0.0
        for octave in range(octaves):
            cells = start * 2 ** octave
            small = noise(rnd, cells + 1, max(2, cells * height // width + 1))
            layer = small.resize((width, height), bicubic)
            weight = 0.55 ** octave
            total = Image.blend(total, layer, weight / (weight_sum + weight))
            weight_sum += weight
        return stretch(total)

    def stretch(gray):
        low, high = gray.getextrema()
        span = max(1, high - low)
        return gray.point(lambda v: (v - low) * 255 // span)

    def dither(rnd, image, amount=2):
        """Breaks gradient bands with noise of a level or two."""
        spread = amount * 2 + 1
        jitter = noise(rnd, *image.size).point(lambda v: 128 - amount + v * spread // 256)
        return ImageChops.add(image, Image.merge("RGB", (jitter, jitter, jitter)), 1.0, -128)

    def ridge(rnd, points, roughness):
        """Midpoint displacement: heights from -1 to 1 along a mountain ridge."""
        values = [0.0] * points
        values[0], values[-1] = rnd.uniform(-1, 1), rnd.uniform(-1, 1)
        step, scale = points - 1, 1.0
        while step > 1:
            half = step // 2
            for i in range(half, points - 1, step):
                values[i] = (values[i - half] + values[i + half]) / 2 + rnd.uniform(-1, 1) * scale
            scale *= roughness
            step = half
        top = max(abs(v) for v in values) or 1.0
        return [v / top for v in values]

    def ridge_polygon(rnd, base, height, roughness=0.55, bottom=H):
        values = ridge(rnd, 1025, roughness)
        points = [(x, base - height * values[x * 1024 // (W - 1)]) for x in range(0, W, 2)]
        points.append((W, points[-1][1]))
        return points + [(W, bottom), (0, bottom)]

    def mask_of(polygon):
        mask = Image.new("L", (W, H), 0)
        ImageDraw.Draw(mask).polygon(polygon, fill=255)
        return mask

    def stars(rnd, image, count, top=0, bottom=H, glow=0):
        draw = ImageDraw.Draw(image)
        for _ in range(count):
            x, y = rnd.randrange(W), rnd.randrange(top, bottom)
            level = rnd.randint(90, 255)
            tint = rnd.choice(((255, 255, 255), (200, 220, 255), (255, 235, 210)))
            draw.point((x, y), fill=tuple(c * level // 255 for c in tint))
        if glow:
            layer = Image.new("RGB", image.size, 0)
            draw = ImageDraw.Draw(layer)
            for _ in range(glow):
                x, y, r = rnd.randrange(W), rnd.randrange(top, bottom), rnd.uniform(1.2, 2.2)
                draw.ellipse((x - r, y - r, x + r, y + r), fill=(255, 255, 255))
                draw.line((x - 7 * r, y, x + 7 * r, y), fill=(120, 130, 160))
                draw.line((x, y - 7 * r, x, y + 7 * r), fill=(120, 130, 160))
            image = ImageChops.screen(image, layer.filter(ImageFilter.GaussianBlur(1.2)))
            image = ImageChops.screen(image, layer)
        return image

    def aurora(rnd):
        sky = vertical([(0, 0x020611), (0.55, 0x0A1F3A), (0.8, 0x123E52), (1, 0x16485A)], 0, 600)
        sky = stars(rnd, sky, 900, 0, 560, glow=10)
        curtain = Image.new("L", (W, H), 0)
        draw = ImageDraw.Draw(curtain)
        for band, (base, size, phase) in enumerate(((330, 190, 0.0), (420, 120, 2.1), (270, 90, 4.0))):
            for x in range(W):
                y = base + 70 * math.sin(x / 210 + phase) + 25 * math.sin(x / 67 + phase * 2)
                level = 140 + 115 * math.sin(x / 9.0 + band) * math.sin(x / 37.0 + phase)
                length = size * (0.6 + 0.4 * math.sin(x / 120 + phase))
                draw.line((x, y - length, x, y), fill=max(0, int(level * (1 - band * 0.25))))
        soft = curtain.filter(ImageFilter.GaussianBlur(7))
        wide = curtain.filter(ImageFilter.GaussianBlur(40))
        light = ImageChops.lighter(soft, wide.point(lambda v: min(255, v * 2)))
        colors = vertical([(0, 0x7A4BFF), (0.45, 0x2CE0B0), (0.75, 0x6CFF9E), (1, 0x6CFF9E)], 120, 520)
        sky = Image.composite(colors, sky, light.point(lambda v: v * 220 // 255))
        mountains = mask_of(ridge_polygon(rnd, 590, 70, 0.5))
        sky = Image.composite(vertical([(0, 0x0B1A24), (1, 0x02060A)], 520, H), sky, mountains)
        front = mask_of(ridge_polygon(rnd, 680, 50, 0.6))
        sky = Image.composite(Image.new("RGB", (W, H), (2, 6, 9)), sky, front)
        return dither(rnd, sky)

    def bokeh(rnd):
        base = vertical([(0, 0x0D2B3E), (0.6, 0x14204A), (1, 0x2A1446)])
        base = Image.composite(radial([(0, 0x27577A), (1, 0x14204A)], 300, 250, 700), base,
                               Image.new("L", (W, H), 90)).convert("RGBA")
        palette = (0xFFD27A, 0xFF8FB1, 0x7AE3FF, 0xB79CFF, 0x9CFFD0, 0xFFFFFF)
        for index in range(70):
            r = rnd.randint(14, 120) if index < 50 else rnd.randint(6, 18)
            x, y = rnd.randrange(-60, W + 60), rnd.randrange(-60, H + 60)
            color = hex_color(rnd.choice(palette))
            alpha = rnd.randint(30, 90)
            pad = 24
            patch = Image.new("RGBA", (2 * r + 2 * pad, 2 * r + 2 * pad), color + (0,))
            ring = Image.new("L", patch.size, 0)
            draw = ImageDraw.Draw(ring)
            draw.ellipse((pad, pad, pad + 2 * r, pad + 2 * r), fill=alpha)
            draw.ellipse((pad, pad, pad + 2 * r, pad + 2 * r), outline=min(255, alpha + 40), width=2)
            blur = rnd.choice((0.8, 2, 4, 9)) if r > 30 else 1.2
            patch.putalpha(ring.filter(ImageFilter.GaussianBlur(blur)))
            left, top = x - r - pad, y - r - pad
            base.alpha_composite(patch, (max(0, left), max(0, top)), (max(0, -left), max(0, -top)))
        return dither(rnd, base.convert("RGB"))

    def city(rnd):
        horizon = 520
        sky = vertical([(0, 0x060A1E), (0.55, 0x1B1A4A), (0.85, 0x5B2A6E), (1, 0xD0646A)], 0, horizon)
        sky = stars(rnd, sky, 300, 0, 300)
        moon = Image.new("L", (W, H), 0)
        ImageDraw.Draw(moon).ellipse((760, 90, 830, 160), fill=255)
        glow = moon.filter(ImageFilter.GaussianBlur(30)).point(lambda v: min(255, v * 2))
        sky = Image.composite(Image.new("RGB", (W, H), (255, 236, 200)), sky, glow.point(lambda v: v // 3))
        sky = Image.composite(Image.new("RGB", (W, H), (250, 244, 228)), sky, moon)
        skyline = Image.new("RGB", (W, H), 0)
        mask = Image.new("L", (W, H), 0)
        lights = Image.new("RGB", (W, H), 0)
        for layer, (shade, low, high, lit) in enumerate(((0x2A2550, 140, 330, 0.10), (0x15142C, 70, 250, 0.22))):
            x = rnd.randrange(-40, 0)
            draw, mask_draw, light_draw = ImageDraw.Draw(skyline), ImageDraw.Draw(mask), ImageDraw.Draw(lights)
            while x < W:
                width = rnd.randint(34, 96)
                top = horizon - rnd.randint(low, high)
                draw.rectangle((x, top, x + width, horizon), fill=hex_color(shade))
                mask_draw.rectangle((x, top, x + width, horizon), fill=255)
                if rnd.random() < 0.3:
                    spire = (x + width // 2, top - rnd.randint(14, 40), x + width // 2, top)
                    draw.line(spire, fill=hex_color(shade), width=3)
                    mask_draw.line(spire, fill=255, width=3)
                for wy in range(top + 8, horizon - 6, 11):
                    for wx in range(x + 5, x + width - 6, 9):
                        if rnd.random() < lit:
                            warm = rnd.choice(((255, 214, 140), (255, 236, 190), (180, 220, 255)))
                            light_draw.rectangle((wx, wy, wx + 4, wy + 5), fill=warm)
                x += width + rnd.randint(-8, 6)
        town = ImageChops.add(skyline, lights)
        town = ImageChops.screen(town, lights.filter(ImageFilter.GaussianBlur(4)))
        picture = Image.composite(town, sky, mask)
        water = picture.crop((0, horizon - (H - horizon), W, horizon)).transpose(Image.Transpose.FLIP_TOP_BOTTOM)
        rippled = Image.new("RGB", water.size)
        for y in range(water.size[1]):
            shift = int(5 * math.sin(y * 0.9) * (0.3 + y / water.size[1]))
            row = water.crop((0, y, W, y + 1))
            rippled.paste(row, (shift, y))
            if shift > 0:
                rippled.paste(row.crop((0, 0, shift, 1)), (0, y))
        rippled = Image.blend(rippled, Image.new("RGB", water.size, (8, 10, 30)), 0.55)
        picture.paste(rippled, (0, horizon))
        ImageDraw.Draw(picture).line((0, horizon, W, horizon), fill=(120, 90, 130))
        return dither(rnd, picture)

    def dunes(rnd):
        sky = vertical([(0, 0xF3C99A), (0.55, 0xF6A96B), (1, 0xF7D2A0)], 0, 420)
        sun = radial([(0, 0xFFF6DA), (0.12, 0xFFE7B0), (0.4, 0xF8B474), (1, 0xF6A96B)], 700, 330, 360)
        sky = Image.composite(sun, sky, radial([(0, 0xFFFFFF), (1, 0x000000)], 700, 330, 360).convert("L"))
        layers = ((330, 0xE9A86E, 0xC9814E, 40), (390, 0xDB8F57, 0xB46A3C, 55),
                  (470, 0xC9763F, 0x9A522B, 70), (580, 0xB35F30, 0x7E3F20, 85), (690, 0x96481F, 0x5E2C13, 95))
        for base, light, dark, wave in layers:
            phase, length = rnd.uniform(0, 6.3), rnd.uniform(160, 260)
            crest = [(x, base + wave * 0.5 * math.sin(x / length + phase) +
                      wave * 0.18 * math.sin(x / (length / 2.7) + phase * 1.7)) for x in range(0, W + 8, 8)]
            shape = mask_of(crest + [(W, H), (0, H)])
            body = vertical([(0, light), (1, dark)], base - wave, base + 160)
            sky = Image.composite(body, sky, shape.filter(ImageFilter.GaussianBlur(0.7)))
            shade = [(x + length * 0.25, y + 18) for x, y in crest]
            shadow = ImageChops.multiply(shape, mask_of(shade + [(W, H), (0, H)]))
            sky = Image.composite(Image.blend(sky, Image.new("RGB", (W, H), hex_color(dark)), 0.35), sky,
                                  ImageChops.subtract(shape, shadow).filter(ImageFilter.GaussianBlur(6)))
        return dither(rnd, sky)

    def forest(rnd):
        picture = vertical([(0, 0xA7C4C9), (0.6, 0xDCE6DF), (1, 0xEEF1E8)], 0, 520)
        light = radial([(0, 0xFFF8E6), (1, 0xDCE6DF)], 260, 230, 420)
        picture = Image.composite(light, picture, Image.new("L", (W, H), 130))
        layers = ((300, 0x8FA9A6, 22), (360, 0x6F8E8A, 30), (430, 0x4E706B, 40),
                  (520, 0x2F4F4A, 54), (640, 0x16302C, 74))
        for base, color, size in layers:
            mask = Image.new("L", (W, H), 0)
            draw = ImageDraw.Draw(mask)
            draw.rectangle((0, base, W, H), fill=255)
            x = rnd.randrange(-size, 0)
            while x < W + size:
                tall = size * rnd.uniform(2.6, 4.2)
                foot = base + rnd.randint(-6, 10)
                tiers = 4
                for tier in range(tiers):
                    top = foot - tall + tier * tall / (tiers + 1)
                    spread = size * (0.45 + 0.55 * (tier + 1) / tiers)
                    bottom = top + tall / (tiers - 0.6)
                    draw.polygon(((x, top), (x - spread, bottom), (x + spread, bottom)), fill=255)
                draw.rectangle((x - size * 0.06, foot - 10, x + size * 0.06, foot + 4), fill=255)
                x += int(size * rnd.uniform(0.7, 1.5))
            fog = vertical([(0, color), (1, 0x0B1A17)], base - 60, H + 200)
            picture = Image.composite(fog, picture, mask.filter(ImageFilter.GaussianBlur(0.6)))
            haze = vertical([(0, 0xE6ECE4), (1, 0xE6ECE4)])
            band = Image.new("L", (W, H), 0)
            ImageDraw.Draw(band).rectangle((0, base - 30, W, base + 40), fill=70)
            picture = Image.composite(haze, picture, band.filter(ImageFilter.GaussianBlur(30)))
        return dither(rnd, picture)

    def lake(rnd):
        horizon = 470
        sky = vertical([(0, 0x27365F), (0.5, 0x7D5C8C), (0.8, 0xE79A84), (1, 0xFBD3A0)], 0, horizon)
        sun = Image.new("L", (W, H), 0)
        ImageDraw.Draw(sun).ellipse((560, 420, 640, 500), fill=255)
        sky = Image.composite(Image.new("RGB", (W, H), (255, 214, 160)), sky,
                              sun.filter(ImageFilter.GaussianBlur(45)).point(lambda v: min(255, v * 3) // 2))
        sky = Image.composite(Image.new("RGB", (W, H), (255, 240, 205)), sky, sun)
        back = mask_of(ridge_polygon(rnd, 400, 110, 0.52, horizon))
        sky = Image.composite(vertical([(0, 0x6E5A86), (1, 0x8F6F8E)], 280, horizon), sky, back)
        near = mask_of(ridge_polygon(rnd, 445, 70, 0.6, horizon))
        sky = Image.composite(vertical([(0, 0x3A3557), (1, 0x4E4166)], 360, horizon), sky, near)
        land = sky.crop((0, 0, W, horizon))
        water = land.crop((0, horizon - (H - horizon), W, horizon)).transpose(Image.Transpose.FLIP_TOP_BOTTOM)
        rippled = Image.new("RGB", water.size)
        for y in range(water.size[1]):
            shift = int(3 * math.sin(y * 0.7 + rnd.uniform(0, 0.4)) * (0.2 + y / water.size[1]))
            row = water.crop((0, y, W, y + 1))
            rippled.paste(row, (shift, y))
            if shift > 0:
                rippled.paste(row.crop((0, 0, shift, 1)), (0, y))
        rippled = Image.blend(rippled, vertical([(0, 0x3C4A78), (1, 0x101830)], 0, H - horizon, W, H - horizon), 0.35)
        sky.paste(rippled, (0, horizon))
        ImageDraw.Draw(sky).line((0, horizon, W, horizon), fill=(250, 214, 170))
        return dither(rnd, sky)

    def mosaic(rnd):
        size = 64
        columns, rows = W // size + 2, H // size + 2
        points = [[(x * size + (rnd.uniform(-0.38, 0.38) * size if 0 < x < columns - 1 else 0) - size // 2,
                    y * size + (rnd.uniform(-0.38, 0.38) * size if 0 < y < rows - 1 else 0) - size // 2)
                   for x in range(columns)] for y in range(rows)]
        turned = Image.linear_gradient("L").resize((2 * W, 2 * H), bicubic).rotate(35, resample=bicubic)
        field = colorize(turned.crop((W // 2, H // 2, W // 2 + W, H // 2 + H)),
                         [(0, 0x1D2B64), (0.4, 0x3A3F9E), (0.7, 0x7B4FB0), (1, 0xD06AA8)])
        picture = Image.new("RGB", (W, H))
        draw = ImageDraw.Draw(picture)
        for y in range(rows - 1):
            for x in range(columns - 1):
                a, b, c, d = points[y][x], points[y][x + 1], points[y + 1][x], points[y + 1][x + 1]
                pairs = ((a, b, d), (a, d, c)) if rnd.random() < 0.5 else ((a, b, c), (b, d, c))
                for triangle in pairs:
                    cx = min(W - 1, max(0, int(sum(p[0] for p in triangle) / 3)))
                    cy = min(H - 1, max(0, int(sum(p[1] for p in triangle) / 3)))
                    base = field.getpixel((cx, cy))
                    shade = rnd.uniform(0.86, 1.12)
                    color = tuple(min(255, int(v * shade)) for v in base)
                    draw.polygon(triangle, fill=color, outline=color)
        return picture

    def nebula(rnd):
        base = Image.new("RGB", (W, H), (3, 4, 12))
        dust = clouds(rnd, W, H)
        shape = clouds(rnd, W, H, octaves=3, start=2)
        shape = ImageChops.multiply(shape, radial([(0, 0xFFFFFF), (0.7, 0x808080), (1, 0x000000)],
                                                  W // 2, H // 2, 620).convert("L"))
        glow = ImageChops.multiply(dust, shape).point(lambda v: min(255, max(0, (v - 20) * 3)))
        pink = colorize(glow, [(0, 0x000000), (0.5, 0x8C1F6A), (0.8, 0xF2559B), (1, 0xFFD1E8)])
        second = clouds(rnd, W, H)
        cool = ImageChops.multiply(second, ImageChops.invert(shape)).point(lambda v: min(255, max(0, (v - 40) * 2)))
        blue = colorize(cool, [(0, 0x000000), (0.6, 0x1E4C8F), (1, 0x7FD3FF)])
        picture = ImageChops.screen(ImageChops.screen(base, blue), pink)
        dark = clouds(rnd, W, H, octaves=5, start=5).point(lambda v: 255 if v < 70 else max(0, 255 - (v - 70) * 4))
        picture = Image.composite(Image.blend(picture, base, 0.85), picture, dark.filter(ImageFilter.GaussianBlur(3)))
        return dither(rnd, stars(rnd, picture, 1400, glow=18))

    def ocean(rnd):
        horizon = 430
        sky = vertical([(0, 0x5C8FC4), (0.75, 0xB9D3E6), (1, 0xF4DCC0)], 0, horizon)
        sun = Image.new("L", (W, H), 0)
        ImageDraw.Draw(sun).ellipse((330, 370, 400, 440), fill=255)
        sky = Image.composite(Image.new("RGB", (W, H), (255, 236, 200)), sky,
                              sun.filter(ImageFilter.GaussianBlur(50)).point(lambda v: min(255, v * 3) * 2 // 3))
        sky = Image.composite(Image.new("RGB", (W, H), (255, 250, 236)), sky, sun)
        clouds_layer = clouds(rnd, W, horizon, octaves=5, start=4).resize((W, horizon))
        clouds_mask = clouds_layer.point(lambda v: max(0, min(255, (v - 150) * 3)) * 3 // 4)
        top = sky.crop((0, 0, W, horizon))
        top = Image.composite(Image.new("RGB", (W, horizon), (250, 246, 242)), top, clouds_mask)
        sky.paste(top, (0, 0))
        sea = vertical([(0, 0x6E9CC0), (0.3, 0x2F6A94), (1, 0x0A2740)], 0, H - horizon, W, H - horizon)
        streak = Image.new("L", sea.size, 0)
        draw = ImageDraw.Draw(streak)
        for _ in range(900):
            depth = rnd.random() ** 1.6
            y = int(depth * (H - horizon))
            spread = 20 + depth * 160
            x = 365 + rnd.gauss(0, spread * 0.45)
            length = 4 + depth * 46
            draw.line((x - length / 2, y, x + length / 2, y), fill=rnd.randint(120, 255), width=1 + int(depth * 2))
        sea = Image.composite(Image.new("RGB", sea.size, (255, 236, 205)), sea,
                              streak.filter(ImageFilter.GaussianBlur(0.8)))
        waves = Image.new("L", sea.size, 0)
        draw = ImageDraw.Draw(waves)
        for _ in range(500):
            depth = rnd.random() ** 1.3
            y = int(depth * (H - horizon))
            x = rnd.randrange(W)
            length = 8 + depth * 90
            draw.line((x, y, x + length, y), fill=rnd.randint(20, 70), width=1 + int(depth * 2))
        sea = Image.composite(Image.new("RGB", sea.size, (200, 225, 240)), sea, waves.filter(ImageFilter.GaussianBlur(1)))
        sky.paste(sea, (0, horizon))
        return dither(rnd, sky)

    def peaks(rnd):
        picture = vertical([(0, 0x4A78B5), (0.7, 0xA9C6E3), (1, 0xDCE8F2)], 0, 480)
        layers = ((300, 140, 0xA4B9D6, 0.55), (380, 120, 0x7F99BE, 0.55), (450, 110, 0x5B76A0, 0.58),
                  (540, 100, 0x3A5378, 0.6), (650, 90, 0x1E3048, 0.62))
        for index, (base, height, color, rough) in enumerate(layers):
            shape = mask_of(ridge_polygon(rnd, base, height, rough))
            body = vertical([(0, color), (1, max(0, color - 0x101010))], base - height, base + 240)
            picture = Image.composite(body, picture, shape)
            if index < len(layers) - 1:
                fog = Image.new("L", (W, H), 0)
                ImageDraw.Draw(fog).rectangle((0, base + 20, W, H), fill=110)
                picture = Image.composite(Image.new("RGB", (W, H), (214, 228, 242)), picture,
                                          fog.filter(ImageFilter.GaussianBlur(40)))
        return dither(rnd, picture)

    def retro(rnd):
        horizon = 470
        picture = vertical([(0, 0x0B0224), (0.55, 0x3B0A5C), (0.85, 0xB01C7A), (1, 0xFF5E7E)], 0, horizon)
        picture = stars(rnd, picture, 260, 0, 300)
        cx, cy, r = W // 2, 330, 170
        sun = vertical([(0, 0xFFE66B), (0.5, 0xFF9E5A), (1, 0xFF3D8B)], cy - r, cy + r)
        disc = Image.new("L", (W, H), 0)
        draw = ImageDraw.Draw(disc)
        draw.ellipse((cx - r, cy - r, cx + r, cy + r), fill=255)
        gap, y = 3, cy + 10
        while y < cy + r:
            draw.rectangle((0, y, W, y + gap), fill=0)
            y += 24
            gap += 2
        glow = disc.filter(ImageFilter.GaussianBlur(40)).point(lambda v: v * 3 // 5)
        picture = Image.composite(Image.new("RGB", (W, H), (255, 80, 150)), picture, glow)
        picture = Image.composite(sun, picture, disc)
        hills_mask = mask_of(ridge_polygon(rnd, horizon - 30, 50, 0.5, horizon))
        picture = Image.composite(Image.new("RGB", (W, H), (26, 6, 46)), picture, hills_mask)
        floor = vertical([(0, 0x1A0634), (1, 0x07010F)], horizon, H)
        grid = Image.new("L", (W, H), 0)
        draw = ImageDraw.Draw(grid)
        for i in range(-24, 25):
            draw.line((cx + i * 22, horizon, cx + i * 170, H), fill=255, width=2)
        z = 1.0
        while z < 40:
            y = horizon + (H - horizon) / z
            draw.line((0, y, W, y), fill=255, width=2)
            z *= 1.35
        floor_mask = Image.new("L", (W, H), 0)
        ImageDraw.Draw(floor_mask).rectangle((0, horizon, W, H), fill=255)
        grid = ImageChops.multiply(grid, floor_mask)
        picture = Image.composite(floor, picture, floor_mask)
        lines = Image.new("RGB", (W, H), (255, 64, 190))
        picture = Image.composite(lines, picture, grid.filter(ImageFilter.GaussianBlur(5)).point(lambda v: v * 2 // 3))
        picture = Image.composite(Image.new("RGB", (W, H), (255, 150, 230)), picture, grid)
        return dither(rnd, picture)

    def slate(rnd):
        texture = clouds(rnd, W, H, octaves=7, start=8).point(lambda v: 118 + v * 20 // 255)
        base = colorize(texture, [(0, 0x1E232B), (1, 0x343B46)])
        shade = radial([(0, 0xFFFFFF), (0.6, 0xE0E0E0), (1, 0x707070)], W // 2, H // 2, 720)
        return dither(rnd, ImageChops.multiply(base, shade))

    def waves(rnd):
        picture = vertical([(0, 0x0E1A3A), (1, 0x1C0F3C)])
        bands = ((250, 0x2B5CFF, 0x7A3CFF), (330, 0x1FA2FF, 0x3A5BFF), (410, 0x7A3CFF, 0xFF4FA0),
                 (490, 0x23D5E8, 0x2B6CFF), (570, 0xFF7A59, 0xC2309A))
        for index, (base, left, right) in enumerate(bands):
            phase = rnd.uniform(0, 6.3)
            top = [(x, base + 70 * math.sin(x / 260 + phase) + 22 * math.sin(x / 97 + phase * 1.3))
                   for x in range(0, W + 8, 8)]
            thickness = 90 + index * 12
            bottom = [(x, y + thickness + 30 * math.sin(x / 180 + phase + 1.4)) for x, y in reversed(top)]
            shape = mask_of(top + bottom)
            shadow = shape.transform((W, H), Image.Transform.AFFINE, (1, 0, 0, 0, 1, -14))
            shadow = shadow.filter(ImageFilter.GaussianBlur(18)).point(lambda v: v * 3 // 5)
            picture = Image.composite(Image.new("RGB", (W, H), (4, 4, 16)), picture, shadow)
            across = Image.linear_gradient("L").rotate(90, expand=True)
            fill = colorize(across.resize((W, H), bicubic), [(0, left), (1, right)])
            shine = vertical([(0, 0xFFFFFF), (1, 0x000000)], base - 60, base + thickness)
            fill = Image.composite(ImageChops.screen(fill, shine), fill, Image.new("L", (W, H), 60))
            picture = Image.composite(fill, picture, shape.filter(ImageFilter.GaussianBlur(1)))
        return dither(rnd, picture)

    def blobs(rnd, base, colors, light, strength):
        """Soft blobs of color that flow into each other over a calm base, and two ribbons of
        light curving across: the pictures of the welcome, one light and one dark."""
        picture = Image.new("RGB", (W, H), hex_color(base))
        places = [(0.12, 0.18), (0.82, 0.12), (0.7, 0.82), (0.08, 0.9), (0.98, 0.55), (0.42, 0.5)]
        for index, color in enumerate(colors):
            px, py = places[index % len(places)]
            cx = int(W * px + rnd.uniform(-50, 50))
            cy = int(H * py + rnd.uniform(-40, 40))
            radius = int(rnd.uniform(0.2, 0.3) * W)
            shape = Image.new("L", (W, H), 0)
            ImageDraw.Draw(shape).ellipse((cx - radius, cy - radius * 3 // 4, cx + radius, cy + radius * 3 // 4),
                                          fill=strength)
            shape = shape.filter(ImageFilter.GaussianBlur(radius * 2 // 3))
            picture = Image.composite(Image.new("RGB", (W, H), hex_color(color)), picture, shape)
        for ribbon in range(2):
            phase = rnd.uniform(0, 6.3)
            middle = H * (0.55 + 0.12 * ribbon)
            line = [(x, middle - x * 0.32 + 70 * math.sin(x / 210 + phase)) for x in range(-40, W + 41, 8)]
            mask = Image.new("L", (W, H), 0)
            ImageDraw.Draw(mask).line(line, fill=light[1], width=46 - ribbon * 18)
            mask = mask.filter(ImageFilter.GaussianBlur(26 - ribbon * 8))
            picture = Image.composite(Image.new("RGB", (W, H), hex_color(light[0])), picture, mask)
        return dither(rnd, picture)

    def glow(rnd):
        return blobs(rnd, 0xF4F6FB, [0x8AB8FF, 0xFFB3C9, 0xB9A5FF, 0x93E0C0, 0xFFD89A, 0x9FC2FF],
                     (0xFFFFFF, 150), 235)

    def dusk(rnd):
        return blobs(rnd, 0x070912, [0x1D3FA8, 0x6B21D6, 0x0B7895, 0xA0185A, 0x2A2A8C, 0x1F55E6],
                     (0x9FC2FF, 70), 170)

    return {"AURORA": aurora, "BOKEH": bokeh, "CITY": city, "DUNES": dunes, "FOREST": forest,
            "LAKE": lake, "MOSAIC": mosaic, "NEBULA": nebula, "OCEAN": ocean, "PEAKS": peaks,
            "RETRO": retro, "SLATE": slate, "WAVES": waves}, {"GLOW": glow, "DUSK": dusk}


def main(folder):
    folder = pathlib.Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "HILLS.BMP").write_bytes(hills())
    try:
        drawn, welcome = pictures()
    except ImportError:
        print("make_wallpapers.py: Pillow is not installed, so only HILLS.BMP is made.")
        return
    for seed, (name, draw) in enumerate(sorted(drawn.items())):
        picture = draw(random.Random(seed * 7919 + 17))
        picture.convert("RGB").save(folder / f"{name}.BMP", "BMP")
    # their own seeds, so that the others stay as they were
    for seed, (name, draw) in enumerate(sorted(welcome.items())):
        picture = draw(random.Random(1000 + seed))
        picture.convert("RGB").save(folder / f"{name}.BMP", "BMP")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: make_wallpapers.py FOLDER")
    main(sys.argv[1])
