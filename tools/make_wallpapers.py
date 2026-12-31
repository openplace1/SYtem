#!/usr/bin/env python3
"""Draw the wallpapers of the demo disk into a folder (README: Pulpit i ikony).

usage: make_wallpapers.py FOLDER [NAME...]

Ten pictures of 1920 x 1080, drawn with numpy and saved as JPEG by Pillow: landscapes, space
and abstract silk, each from its own fixed seed, so every build makes the same files. They are
made at their size from layers of noise, light and silhouettes, with fine detail (stars,
windows, ripples, rock and snow) and a little grain so that the gradients do not band. NAME
draws only those (for a look at one). HILLS.BMP, a small landscape for the Center and Tile
fits, is drawn pixel by pixel and made even without Pillow and numpy."""

import math
import pathlib
import struct
import sys

WIDTH, HEIGHT = 1920, 1080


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
    """The pictures, as name: function of a numpy random generator, returning an RGB array of
    floats from 0 to 1 (H x W x 3)."""
    import numpy as np
    from PIL import Image

    W, H = WIDTH, HEIGHT
    Y, X = np.mgrid[0:H, 0:W].astype(np.float32)

    # ---------------------------------------------------------------- noise and colour

    def grid(rnd, cells_x, cells_y, width=W, height=H):
        """Smooth noise from 0 to 1: a random grid of cells_x x cells_y, bicubic to the size"""
        small = rnd.random((cells_y + 1, cells_x + 1)).astype(np.float32)
        return np.asarray(Image.fromarray(small, "F").resize((width, height), Image.BICUBIC), np.float32)

    def fbm(rnd, scale=3, octaves=8, gain=0.5, width=W, height=H, stretch=1.0):
        """Fractal noise: octaves of grid noise, each twice as fine; stretch > 1 makes it wider
        than high. From 0 to 1."""
        total = np.zeros((height, width), np.float32)
        amplitude, weight = 1.0, 0.0
        for octave in range(octaves):
            cells_x = max(1, int(scale * 2 ** octave))
            cells_y = max(1, int(cells_x * height / width * stretch))
            if cells_x > max(width, height) // 2:
                break
            total += amplitude * grid(rnd, cells_x, cells_y, width, height)
            weight += amplitude
            amplitude *= gain
        total /= weight
        low, high = np.percentile(total, 0.5), np.percentile(total, 99.5)
        return np.clip((total - low) / (high - low + 1e-6), 0, 1)

    def line(rnd, scale=4, octaves=8, gain=0.5, width=W):
        """One-dimensional fractal noise along x, from 0 to 1"""
        return fbm(rnd, scale, octaves, gain, width, 1)[0]

    def warp(image, dx, dy):
        """image read at (x + dx, y + dy), bilinear; image is H x W or H x W x C"""
        xs = np.clip(X + dx, 0, W - 1.001)
        ys = np.clip(Y + dy, 0, H - 1.001)
        x0, y0 = xs.astype(np.int32), ys.astype(np.int32)
        fx, fy = xs - x0, ys - y0
        if image.ndim == 3:
            fx, fy = fx[..., None], fy[..., None]
        top = image[y0, x0] * (1 - fx) + image[y0, x0 + 1] * fx
        bottom = image[y0 + 1, x0] * (1 - fx) + image[y0 + 1, x0 + 1] * fx
        return top * (1 - fy) + bottom * fy

    def color(value):
        return np.array([(value >> 16) & 255, (value >> 8) & 255, value & 255], np.float32) / 255

    def ramp(t, stops):
        """Colours along t: stops are (position, 0xRRGGBB)"""
        positions = [p for p, _ in stops]
        colors = np.array([color(c) for _, c in stops])
        return np.stack([np.interp(t, positions, colors[:, i]) for i in range(3)], -1).astype(np.float32)

    def blend(base, top, alpha):
        alpha = alpha[..., None] if alpha.ndim == 2 else alpha
        return base * (1 - alpha) + top * alpha

    def smooth(a, b, t):
        t = np.clip((t - a) / (b - a), 0, 1)
        return t * t * (3 - 2 * t)

    def blur(image, radius):
        """A soft copy: three box blurs along each axis, close to a Gaussian of that radius"""
        size = max(1, int(radius * 1.15))

        def box(values, axis):
            pad = [(0, 0)] * values.ndim
            pad[axis] = (size + 1, size)
            total = np.cumsum(np.pad(values, pad, mode="edge"), axis=axis, dtype=np.float64)
            upper = np.take(total, np.arange(2 * size + 1, total.shape[axis]), axis=axis)
            lower = np.take(total, np.arange(0, total.shape[axis] - 2 * size - 1), axis=axis)
            return ((upper - lower) / (2 * size + 1)).astype(np.float32)
        out = image
        for _ in range(3):
            out = box(box(out, 0), 1)
        return out

    def stars(rnd, image, count, mask=None, warm=0.3, bright=1.0):
        """Stars of many sizes: most are single soft points, a few glow, the brightest have
        four spikes. mask (H x W, 0 to 1) dims them, e.g. towards the horizon."""
        xs = rnd.random(count) * W
        ys = rnd.random(count) * H
        size = rnd.pareto(2.6, count) * 0.35 + 0.25
        tints = rnd.random(count)
        for x, y, s, tint in zip(xs, ys, size, tints):
            ix, iy = int(x), int(y)
            dim = 1.0 if mask is None else float(mask[min(iy, H - 1), min(ix, W - 1)])
            if dim < 0.02:
                continue
            hue = color(0xFFD9B0) if tint < warm else color(0xBFD4FF) if tint > 0.8 else color(0xFFFFFF)
            strength = min(1.0, s) * dim * bright
            r = int(2 + min(s, 6) * 2.5)
            x0, x1, y0, y1 = max(ix - r, 0), min(ix + r + 1, W), max(iy - r, 0), min(iy + r + 1, H)
            if x1 <= x0 or y1 <= y0:
                continue
            gy, gx = np.mgrid[y0:y1, x0:x1].astype(np.float32)
            d2 = (gx - x) ** 2 + (gy - y) ** 2
            core = np.exp(-d2 / (0.35 + 0.25 * min(s, 3)))
            halo = np.exp(-d2 / (2 + 6 * min(s, 4))) * 0.25 * min(s / 2, 1)
            light = (core + halo) * strength
            if s > 3.2:  # spikes
                spike = (np.exp(-((gx - x) ** 2) / 0.6) + np.exp(-((gy - y) ** 2) / 0.6)) * np.exp(-np.sqrt(d2) / (r * 0.45))
                light = light + spike * 0.6 * dim * bright
            image[y0:y1, x0:x1] += light[..., None] * hue
        return image

    def coverage(edge):
        """How much of each pixel is below the line edge (one height per column)"""
        return np.clip(Y - edge[None, :] + 0.5, 0, 1)

    def finish(rnd, image, grain=0.012):
        """The picture's grain (against banding) and its range"""
        image = image + rnd.normal(0, grain, image.shape).astype(np.float32)
        return np.clip(image, 0, 1)

    # ---------------------------------------------------------------- the pictures

    def aurora(rnd):
        """Northern lights over dark mountains and a still lake that mirrors them"""
        horizon = H * 0.64
        sky = ramp(Y / horizon, [(0, 0x02040C), (0.55, 0x061527), (1.0, 0x0E2A3A)])
        band = fbm(rnd, 5, 8) * smooth(0.15, 0.9, 1 - np.abs((X / W - 0.35) - (Y / H) * 0.6) * 2.2)
        sky += band[..., None] * color(0x1B2A44) * 0.5
        sky = stars(rnd, sky, 5200, mask=smooth(horizon, horizon * 0.35, Y), warm=0.25)
        # curtains: each hangs up from a wavy lower edge, made of fine vertical rays
        for curtain in range(3):
            base = H * (0.30 + 0.09 * curtain) + (line(rnd, 2.5, 6) - 0.5) * H * 0.22
            sway = (line(rnd, 3, 5) - 0.5) * 140
            rays = grid(rnd, 160 + 60 * curtain, 3) * 0.55 + grid(rnd, 520, 2) * 0.45
            rays = 0.35 + 0.65 * np.clip((rays - 0.3) * 1.8, 0, 1)
            rays *= smooth(0.25, 0.75, line(rnd, 3, 5))[None, :]
            above = (base[None, :] - Y) / (H * (0.24 - 0.04 * curtain))
            shape = np.where(above > 0, np.exp(-above * 2.2), np.exp(above * 14))
            fold = 0.55 + 0.45 * np.sin(X / W * (9 + 3 * curtain) + sway[None, :] / 60 + curtain)
            light = shape * rays * fold * (0.9 - 0.2 * curtain)
            hue = ramp(np.clip(above, 0, 1), [(0, 0x5CFFB0), (0.35, 0x2BD98A), (0.7, 0x2A7FD4), (1.0, 0x8A3CD8)])
            sky += light[..., None] * hue * 0.85
        glow = blur(np.clip(sky - 0.15, 0, 1), 18)
        sky += glow * 0.6
        # mountains: far blue range, near black range with a lit rim
        far = horizon - 40 - line(rnd, 3, 9, 0.55) * 170
        near = horizon + 6 - line(rnd, 2, 9, 0.6) * 120
        land = sky.copy()
        far_part = coverage(far)
        far_fill = ramp((Y - far[None, :]) / 200, [(0, 0x1A3550), (1, 0x08131F)])
        far_fill *= (0.85 + 0.3 * fbm(rnd, 40, 6))[..., None]
        land = blend(land, far_fill, far_part)
        near_part = coverage(near)
        land = blend(land, ramp((Y - near[None, :]) / 140, [(0, 0x0A1620), (1, 0x020508)]), near_part)
        rim = np.exp(-np.maximum(Y - near[None, :], 0) / 2.5) * near_part
        land += rim[..., None] * color(0x2E8F78) * 0.35
        # pines along the near ridge
        trees = np.zeros(W, np.float32)
        x = 0.0
        while x < W:
            height = 10 + rnd.random() * 26
            width = height * (0.28 + rnd.random() * 0.12)
            columns = np.arange(max(int(x - width), 0), min(int(x + width) + 1, W))
            trees[columns] = np.maximum(trees[columns], height * (1 - np.abs(columns - x) / width))
            x += 3 + rnd.random() * 9
        tree_part = coverage(near - trees + 2) * (Y < horizon + 20)
        land = blend(land, color(0x020508)[None, None, :] * np.ones_like(land), tree_part)
        # the lake: the sky upside down, rippled and darker, below the shore
        shore = horizon + 18
        mirror_y = 2 * shore - Y
        ripple = (grid(rnd, 6, 140) - 0.5) * 10 * smooth(shore, H, Y)
        reflected = warp(land, ripple, mirror_y - Y)
        water = reflected * 0.55 + color(0x02070D) * 0.45
        streaks = grid(rnd, 3, 420) * smooth(shore, H, Y)
        water += (streaks[..., None] - 0.5) * 0.04
        image = np.where((Y >= shore)[..., None], water, land)
        edge = np.exp(-np.abs(Y - shore) / 1.5)[..., None] * color(0x1E4E57) * 0.25
        return finish(rnd, image + edge)

    def alpine(rnd):
        """Morning in the high mountains: layers of ridges in haze, sunlit snow and rock with
        gullies in front, and a still lake with a mist band"""
        sky = ramp(Y / H, [(0, 0x5F8FC8), (0.32, 0x9DBFE2), (0.5, 0xF1D9C6), (0.58, 0xFBE6D0)])
        sun_x, sun_y = W * 0.70, H * 0.40
        d = np.hypot(X - sun_x, Y - sun_y)
        sky += (np.exp(-d / 55) * 0.7 + np.exp(-d / 380) * 0.22)[..., None] * color(0xFFE6BD)
        clouds = smooth(0.58, 0.85, fbm(rnd, 4, 8, stretch=0.3)) * smooth(H * 0.46, H * 0.08, Y)
        image = blend(sky, color(0xFFF6EE) * np.ones_like(sky), clouds * 0.6)
        layers = [(0.47, 0.13, 0xA6BCD8, 0.15), (0.53, 0.19, 0x86A2C6, 0.35), (0.61, 0.27, 0x64819F, 0.6),
                  (0.72, 0.36, 0x4B5F78, 1.0)]
        for index, (base, height, tint, detail) in enumerate(layers):
            profile = line(rnd, 2.0 + index * 0.8, 9, 0.5)
            peaks = 1 - np.abs(line(rnd, 3.0 + index, 7, 0.45) - 0.5) * 2
            top = H * base - (profile * 0.6 + peaks * 0.4) * H * height
            part = coverage(top)
            depth = np.clip((Y - top[None, :]) / (H * height), 0, 1.5)
            # relief: ridges and gullies that run down the slopes, lit from the sun's side
            relief = blur(fbm(rnd, 7 + 4 * index, 7, 0.5, stretch=0.45), 1.5)
            relief = warp(relief, 0, -(top[None, :] - top.min()) * 0.8)
            slope = np.gradient(relief, axis=1) * W / (7 + 4 * index) * 1.4
            lit = np.clip(0.55 + np.tanh(slope * 2.5) * 0.45, 0, 1)
            rock = color(tint) * (0.55 + 0.6 * lit[..., None])
            rock *= (0.92 + 0.16 * fbm(rnd, 90, 4))[..., None]
            snow_line = 0.22 + 0.3 * blur(relief, 4) - 0.12 * (1 - lit)
            snow = smooth(snow_line + 0.06, snow_line - 0.06, depth) * (0.35 + 0.65 * detail)
            snow_color = ramp(lit, [(0, 0x9FB4D6), (1, 0xFFFAF4)])
            fill = blend(rock, snow_color, snow)
            fill *= (1 - 0.25 * smooth(0.3, 1.2, depth))[..., None]
            haze = 0.55 * (1 - index / len(layers)) ** 1.3
            fill = blend(fill, color(0xC9D8EC) * np.ones_like(fill), np.full((H, W), haze, np.float32))
            image = blend(image, fill, part)
            mist = np.exp(-np.abs(Y - (H * base + 6)) / 22) * (0.25 + 0.5 * fbm(rnd, 6, 6, stretch=0.25))
            image = blend(image, color(0xEEF2F8) * np.ones_like(image), mist * 0.6)
        # the lake: a mirror, a little darker, with long fine ripples and the sun's glitter
        shore = H * 0.80 + (line(rnd, 5, 6) - 0.5) * 8
        ripple = (grid(rnd, 8, 260) - 0.5) * 6 * smooth(H * 0.8, H, Y)
        mirror = warp(image, ripple, 2 * shore[None, :] - 2 * Y)
        water = mirror * 0.7 + color(0x2E4C70) * 0.3
        glitter = np.clip(grid(rnd, 900, 500) - 0.86, 0, 1) * 7 * np.exp(-np.abs(X - sun_x) / 160)
        water += glitter[..., None] * color(0xFFF1D6) * 0.8
        image = np.where((Y > shore[None, :])[..., None], water, image)
        image = blend(image, color(0xF4F6FA) * np.ones_like(image), np.exp(-np.abs(Y - shore[None, :]) / 3) * 0.5)
        return finish(rnd, image, 0.008)

    def nebula(rnd):
        """Deep space: glowing gas in three colours, dark dust lanes and a dense field of stars"""
        a, b, c = fbm(rnd, 2, 9), fbm(rnd, 3, 9), fbm(rnd, 2, 9)
        dx, dy = (a - 0.5) * 320, (b - 0.5) * 320
        gas = warp(fbm(rnd, 3, 9, 0.55), dx, dy)
        gas2 = warp(fbm(rnd, 4, 9, 0.55), -dy, dx)
        shape = smooth(0.15, 0.95, 1 - np.hypot((X / W - 0.55) * 1.3, (Y / H - 0.5) * 1.6) * 1.2)
        image = np.zeros((H, W, 3), np.float32) + color(0x02030A)
        image += (smooth(0.35, 1.0, gas) * shape)[..., None] * color(0xD6336C) * 0.9
        image += (smooth(0.4, 1.0, gas2) * shape)[..., None] * color(0x2F7FD8) * 0.8
        core = np.exp(-np.hypot(X - W * 0.58, Y - H * 0.47) / 230) * smooth(0.3, 0.9, gas)
        image += core[..., None] * color(0xFFB86B) * 0.9
        dust = smooth(0.45, 0.75, warp(fbm(rnd, 5, 9, 0.6), dx * 0.6, dy * 0.6))
        lanes = 1 - (1 - np.abs(c - 0.5) * 2) ** 6 * 0.0
        image *= (1 - dust * 0.75)[..., None] * lanes[..., None] if False else (1 - dust * 0.75)[..., None]
        fine = fbm(rnd, 40, 6)
        image *= (0.85 + 0.3 * fine)[..., None]
        image += blur(image, 22) * 0.45
        image = stars(rnd, image, 9000, warm=0.35, bright=0.9)
        image = stars(rnd, image, 60, warm=0.5, bright=1.6)
        return finish(rnd, image, 0.01)

    def dunes(rnd):
        """Desert dunes in the evening sun, seen across the sand to the horizon: sharp crests,
        lit and shaded faces and fine ripples, all in perspective"""
        horizon = H * 0.36
        sky = ramp(Y / horizon, [(0, 0x3E6EA6), (0.55, 0xE3A26C), (1.0, 0xF8CE92)])
        sun_x, sun_y = W * 0.26, horizon - 46
        d = np.hypot(X - sun_x, Y - sun_y)
        sky += (smooth(30, 26, d) * 0.9 + np.exp(-d / 260) * 0.35)[..., None] * color(0xFFE3AE)
        # the ground: each row below the horizon is a distance; x spreads with it
        below = np.maximum(Y - horizon, 1.0)
        z = 900.0 / below
        wx = (X - W / 2) * z / 900.0 * 2.2
        wz = z
        bend = (grid(rnd, 4, 4) - 0.5) * 2.0
        phase = wx * 0.9 + wz * 0.55 + bend * 1.4 + np.sin(wz * 0.31) * 0.8
        saw = (phase / 3.2) % 1.0
        dune = np.where(saw < 0.72, saw / 0.72, (1 - saw) / 0.28)  # long lit face, short steep one
        height = dune ** 1.6 * 1.0 + (grid(rnd, 6, 6) - 0.5) * 0.25
        gx = np.gradient(height, axis=1) / np.maximum(np.gradient(wx, axis=1), 1e-4)
        lit = np.clip(0.5 - np.tanh(gx * 0.9) * 0.55 + 0.15, 0, 1)
        sand = ramp(lit, [(0, 0xB8622F), (0.5, 0xE08A45), (1, 0xF9BE7A)])
        ripples = np.sin((wx * 9 + wz * 14 + fbm(rnd, 8, 5) * 6) * 2.2) * 0.5 + 0.5
        near = smooth(0, H * 0.5, Y - horizon)
        sand *= (0.95 + 0.06 * ripples * near)[..., None]
        sand *= (0.96 + 0.08 * fbm(rnd, 140, 4))[..., None]
        crest = np.exp(-np.abs(saw - 0.72) / 0.012) * near
        sand += crest[..., None] * color(0xFFE0B0) * 0.25
        haze = np.exp(-(Y - horizon) / (H * 0.12))
        sand = blend(sand, color(0xF6C690) * np.ones_like(sand), haze * 0.85)
        image = np.where((Y > horizon)[..., None], sand, sky)
        return finish(rnd, image, 0.01)

    def city(rnd):
        """A city at night by a river: three rows of towers with thousands of windows, haze,
        a moon and the lights mirrored in the water"""
        river = H * 0.78
        sky = ramp(Y / river, [(0, 0x03050D), (0.7, 0x0D1530), (1.0, 0x2A2140)])
        sky = stars(rnd, sky, 900, mask=smooth(river * 0.8, 0, Y) * 0.6, bright=0.7)
        moon = np.hypot(X - W * 0.18, Y - H * 0.16)
        sky += (smooth(36, 33, moon) * 0.85 + np.exp(-moon / 120) * 0.12)[..., None] * color(0xF1EBDD)
        sky += smooth(river - 300, river, Y)[..., None] * color(0x40306A) * 0.25
        image = sky
        for row, (top_low, top_high, shade, density) in enumerate(((0.36, 0.62, 0.10, 0.18), (0.30, 0.55, 0.06, 0.28),
                                                                   (0.22, 0.48, 0.03, 0.38))):
            x = -rnd.random() * 40
            heights = np.zeros(W, np.float32) + H
            lights = np.zeros((H, W), np.float32)
            body = np.zeros((H, W, 3), np.float32)
            while x < W:
                width = int(40 + rnd.random() * (90 + row * 30))
                top = int(H * (top_low + rnd.random() * (top_high - top_low)))
                if rnd.random() < 0.08:
                    top = int(H * top_low * 0.7)
                x0, x1 = max(int(x), 0), min(int(x) + width, W)
                if x1 > x0:
                    heights[x0:x1] = np.minimum(heights[x0:x1], top)
                    tone = shade * (0.7 + 0.6 * rnd.random())
                    body[top:int(river), x0:x1] = color(0x1A2440) * tone * 6
                    # windows: a grid with lit cells
                    cell_w, cell_h = 6 + int(rnd.random() * 4), 9 + int(rnd.random() * 4)
                    on = density * (0.5 + rnd.random())
                    for wy in range(top + 8, int(river) - 6, cell_h):
                        for wx in range(x0 + 4, x1 - 6, cell_w):
                            if rnd.random() < on:
                                lights[wy:wy + cell_h - 4, wx:wx + cell_w - 3] = 0.4 + rnd.random() * 0.6
                    if rnd.random() < 0.15:  # a red light on the roof
                        cx = (x0 + x1) // 2
                        lights[max(top - 3, 0):top, cx:cx + 3] = -1
                x += width + rnd.random() * 6
            part = (Y >= heights[None, :]) & (Y < river)
            warm = rnd.random((H, W)) < 0.7
            window = np.where(warm[..., None], color(0xFFCF8A), color(0xBFE3FF))
            glow = np.clip(lights, 0, 1)[..., None] * window * (0.55 + 0.25 * row)
            glow += (lights < 0)[..., None] * color(0xFF3B30)
            layer = body + glow
            haze = 0.42 - row * 0.16
            layer = blend(layer, color(0x2E2A55) * np.ones_like(layer), np.full((H, W), haze, np.float32))
            image = np.where(part[..., None], layer, image)
        image += blur(np.clip(image - 0.35, 0, 1), 10) * 0.8
        # the river
        ripple = (grid(rnd, 5, 260) - 0.5) * 14
        reflected = warp(image, ripple, 2 * river - 2 * Y)
        water = reflected * 0.5 + color(0x04060E) * 0.5
        water *= (0.85 + 0.3 * grid(rnd, 4, 300))[..., None]
        image = np.where((Y >= river)[..., None], water, image)
        return finish(rnd, image, 0.012)

    def forest(rnd):
        """A misty pine forest with rays of morning light between the trees"""
        sky = ramp(Y / H, [(0, 0xCFE3D6), (0.45, 0xE9EFD8), (1.0, 0x9FB79E)])
        image = sky
        sun_x, sun_y = W * 0.68, -H * 0.1
        angle = np.arctan2(Y - sun_y, X - sun_x)
        rays_line = grid(rnd, 260, 1, W, 1)[0]
        rays = np.interp((angle + math.pi) / (2 * math.pi) * (W - 1), np.arange(W), rays_line)
        rays = smooth(0.45, 0.9, rays) * smooth(0, H * 0.9, Y) * smooth(H * 1.2, H * 0.4, Y)
        layers = 6
        for index in range(layers):
            t = index / (layers - 1)
            ground = H * (0.62 + 0.07 * index) + (line(rnd, 3, 6) - 0.5) * 30
            heights = np.zeros(W, np.float32)
            x = -20.0
            while x < W + 20:
                tall = H * (0.18 + 0.22 * t) * (0.6 + rnd.random() * 0.6)
                width = tall * (0.16 + rnd.random() * 0.05)
                columns = np.arange(max(int(x - width), 0), min(int(x + width) + 1, W))
                if columns.size:
                    rel = np.abs(columns - x) / width
                    # a pine: tiers of branches make a jagged edge
                    jag = 1 - rel - 0.08 * np.abs(np.sin(rel * 40 + x))
                    heights[columns] = np.maximum(heights[columns], tall * np.clip(jag, 0, 1))
                x += width * (0.5 + rnd.random() * 0.9)
            top = ground - heights
            part = coverage(top)
            tone = ramp(np.full((H, W), t, np.float32), [(0, 0xA9C2AE), (0.5, 0x5E8064), (1, 0x1D3524)])
            tone *= (0.92 + 0.16 * fbm(rnd, 60 + 20 * index, 5))[..., None]
            image = blend(image, tone, part)
            fog = smooth(ground[None, :] - 120, ground[None, :] + 10, Y) * (0.25 + 0.35 * fbm(rnd, 5, 6, stretch=0.3))
            image = blend(image, color(0xEEF2E6) * np.ones_like(image), fog * (1 - t * 0.6))
        image += rays[..., None] * color(0xFFF6D8) * 0.32
        return finish(rnd, image, 0.01)

    def silk(rnd, dark=False):
        """Folds of silk in soft light: a few long waves, gently bent, lit from the upper left"""
        bend = (fbm(rnd, 1.5, 3) - 0.5) * 0.9
        u, v = X / W, Y / H
        folds = v * 2.6 + u * 1.1 + bend + np.sin(u * 4.2 + 0.8) * 0.35
        height = np.sin(folds * 5.0) * 0.55 + np.sin(folds * 11.0 + u * 3.0) * 0.12 + np.sin(u * 2.5 - v * 1.7) * 0.4
        height = blur(height, 3)
        gy, gx = np.gradient(height * 380)
        normal = np.stack([-gx, -gy, np.ones_like(gx)], -1)
        normal /= np.linalg.norm(normal, axis=-1, keepdims=True)
        light = np.array([-0.45, -0.55, 0.7], np.float32)
        light /= np.linalg.norm(light)
        diffuse = np.clip((normal * light).sum(-1), 0, 1)
        half = light + np.array([0, 0, 1], np.float32)
        half /= np.linalg.norm(half)
        sheen = np.clip((normal * half).sum(-1), 0, 1)
        shine = sheen ** 90 * 0.8 + sheen ** 12 * 0.15
        t = np.clip(u * 0.65 + v * 0.35 + (height * 0.06), 0, 1)
        if dark:
            base = ramp(t, [(0, 0x24124A), (0.45, 0x3A1F7A), (0.75, 0x1C2E78), (1, 0x0A1A40)])
            image = base * (0.25 + 1.0 * diffuse[..., None] ** 1.5) + shine[..., None] * color(0xC6B4FF) * 0.7
        else:
            base = ramp(t, [(0, 0xF4B6D2), (0.4, 0xC9B9F6), (0.75, 0xA9CDF2), (1, 0x9EDFDC)])
            image = base * (0.62 + 0.45 * diffuse[..., None]) + shine[..., None] * color(0xFFFFFF) * 0.5
        return finish(rnd, image, 0.007)

    def rings(rnd):
        """A ringed planet over the dark rim of its moon, with stars behind"""
        image = np.zeros((H, W, 3), np.float32) + color(0x01020A)
        image = stars(rnd, image, 6000, warm=0.3, bright=0.8)
        cx, cy, radius = W * 0.6, H * 0.43, H * 0.27
        dx, dy = (X - cx) / radius, (Y - cy) / radius
        d = np.hypot(dx, dy)
        inside = smooth(1.0, 0.996, d)
        z = np.sqrt(np.clip(1 - d * d, 0, 1))
        lat = np.arcsin(np.clip(dy * np.cos(0.35) - z * np.sin(0.35) * 0, -1, 1))
        bands = fbm(rnd, 1, 8, width=1, height=512)[:, 0]
        band = np.interp((lat / math.pi + 0.5) * 511, np.arange(512), bands)
        turbulence = warp(fbm(rnd, 6, 7), (fbm(rnd, 3, 5) - 0.5) * 40, 0)
        surface = ramp(np.clip(band * 0.8 + turbulence * 0.2, 0, 1),
                       [(0, 0x8A5A3C), (0.35, 0xD8B48A), (0.6, 0xF1DDBE), (0.8, 0xB9825A), (1, 0xE7C9A0)])
        light = np.clip(-dx * 0.55 - dy * 0.35 + z * 0.75, 0, 1)
        planet = surface * (0.08 + 0.95 * light[..., None] ** 1.2)
        limb = np.exp(-(1 - d) * 18) * inside
        planet += limb[..., None] * color(0xFFD8A8) * 0.15 * light[..., None]
        image = blend(image, planet, inside)
        # the rings: an ellipse, tilted, with many bands; the planet hides the back half
        tilt = -0.22
        rx = (X - cx) * math.cos(tilt) + (Y - cy) * math.sin(tilt)
        ry = -(X - cx) * math.sin(tilt) + (Y - cy) * math.cos(tilt)
        r = np.hypot(rx / (radius * 2.25), ry / (radius * 0.42))
        ring_line = fbm(rnd, 40, 6, width=2048, height=1)[0]
        density = np.interp(np.clip((r - 0.55) / 0.45, 0, 1) * 2047, np.arange(2048), ring_line)
        density = smooth(0.25, 0.75, density) * smooth(0.55, 0.6, r) * smooth(1.0, 0.95, r)
        gap = 1 - np.exp(-((r - 0.8) / 0.012) ** 2) * 0.9
        density *= gap
        front = ry > 0
        visible = np.where(front, 1.0, 1 - inside)
        ring_color = ramp(np.clip((r - 0.55) / 0.45, 0, 1), [(0, 0xB49A7A), (0.5, 0xE8D7BC), (1, 0xA88E70)])
        lit = 0.35 + 0.65 * np.clip(0.5 - rx / (radius * 4), 0, 1)
        image = blend(image, ring_color * lit[..., None], density * visible * 0.92)
        shadow = (ry < 0) & (d < 1.0) & (np.abs(ry / radius + 0.05) < 0.08)
        image = np.where(shadow[..., None], image * 0.45, image)
        # the moon's rim at the bottom, with a thin line of light
        rim = H * 0.84 + ((X[0] - W * 0.38) / W) ** 2 * H * 0.42
        ground = coverage(rim)
        surface = ramp((Y - rim[None, :]) / 200, [(0, 0x1C1A24), (1, 0x050509)])
        surface *= (0.85 + 0.3 * fbm(rnd, 50, 7))[..., None]
        image = blend(image, surface, ground)
        image += np.exp(-np.abs(Y - rim[None, :]) / 1.8)[..., None] * color(0xC7B8FF) * 0.35 * ground[..., None]
        image += blur(np.clip(image - 0.6, 0, 1), 14) * 0.4
        return finish(rnd, image, 0.01)

    def lagoon(rnd):
        """A tropical lagoon seen from above: sand, a reef and turquoise water with caustics and
        a line of foam"""
        shore_noise = warp(fbm(rnd, 2.5, 7, 0.5), (fbm(rnd, 2, 5) - 0.5) * 200, 0)
        depth = (X / W) * 0.9 + (Y / H) * 0.35 + (shore_noise - 0.5) * 0.55 - 0.32
        sand = ramp(np.clip(-depth * 3, 0, 1), [(0, 0xF3E3C2), (1, 0xE7CFA0)])
        sand *= (0.95 + 0.06 * fbm(rnd, 30, 3) + 0.06 * (rnd.random((H, W)) - 0.5))[..., None]
        water = ramp(np.clip(depth, 0, 1), [(0, 0x9BEFE0), (0.12, 0x4FD6CF), (0.35, 0x17A9C4), (0.7, 0x0B6FA8),
                                             (1, 0x074A80)])
        cells = fbm(rnd, 40, 3, 0.5)
        caustic = blur((1 - np.abs(cells - 0.5) * 2) ** 14, 1.2) * smooth(0.4, 0.0, depth)
        water += caustic[..., None] * color(0xE8FFFA) * 0.3
        reef = smooth(0.62, 0.72, fbm(rnd, 10, 8)) * smooth(0.2, 0.32, depth) * smooth(0.6, 0.45, depth)
        water = blend(water, water * color(0x3C7C84) * 1.3, reef * 0.45)
        wet = smooth(-0.025, 0.0, depth) * smooth(0.02, 0.0, depth)
        image = np.where((depth > 0)[..., None], water, sand)
        image = blend(image, sand * 0.82, wet * (depth <= 0))
        foam = np.exp(-np.abs(depth - 0.012) / 0.004) * (0.5 + 0.5 * fbm(rnd, 90, 5))
        foam += np.exp(-np.abs(depth - 0.05) / 0.006) * 0.35 * smooth(0.55, 0.8, fbm(rnd, 60, 5))
        image = blend(image, color(0xFFFFFF) * np.ones_like(image), np.clip(foam, 0, 1))
        return finish(rnd, image, 0.008)

    return {"AURORA": aurora, "ALPINE": alpine, "NEBULA": nebula, "DUNES": dunes, "CITY": city,
            "FOREST": forest, "SILK": silk, "DUSK": lambda rnd: silk(rnd, True), "RINGS": rings,
            "LAGOON": lagoon}


# Each picture's own seed: changing one leaves the others as they are
SEEDS = {"ALPINE": 11, "AURORA": 23, "CITY": 37, "DUNES": 41, "DUSK": 53, "FOREST": 67, "LAGOON": 79,
         "NEBULA": 83, "RINGS": 97, "SILK": 101}


def main(folder, only=()):
    folder = pathlib.Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "HILLS.BMP").write_bytes(hills())
    try:
        import numpy as np
        from PIL import Image
        drawn = pictures()
    except ImportError:
        print("make_wallpapers.py: Pillow or numpy is not installed, so only HILLS.BMP is made.")
        return
    for name, draw in sorted(drawn.items()):
        if only and name not in only:
            continue
        image = draw(np.random.default_rng(SEEDS[name]))
        pixels = (image * 255 + 0.5).astype(np.uint8)
        # baseline JPEG with full colour: SYtem's decoder reads it, and stars keep their colour
        Image.fromarray(pixels, "RGB").save(folder / f"{name}.JPG", "JPEG", quality=90, subsampling=0)


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit("usage: make_wallpapers.py FOLDER [NAME...]")
    main(sys.argv[1], sys.argv[2:])
