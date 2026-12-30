#!/usr/bin/env python3
"""Makes WebP pictures of many kinds with Pillow (libwebp) and decodes each with the decoder of
apps/lib (build/tools/test_webp), which must give the same pixels as libwebp. Without Pillow
built with WebP the check is skipped.

check_webp.py TEST_WEBP WORK_FOLDER"""
import math, os, random, subprocess, sys

test_webp, work = sys.argv[1], sys.argv[2]
try:
    from PIL import Image, ImageDraw, features
    if not features.check("webp"):
        raise ImportError
except ImportError:
    print("SKIP WebP decoder: Pillow with WebP is not installed")
    sys.exit(0)
os.makedirs(work, exist_ok=True)
random.seed(7)


def scene(w, h, alpha=False):
    im = Image.new("RGBA", (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            a = 255 if not alpha else int(255 * x / max(1, w - 1))
            px[x, y] = (int(128 + 127 * math.sin(x / 9.0)), int(128 + 127 * math.cos(y / 13.0)), (x * y) & 255, a)
    d = ImageDraw.Draw(im)
    for _ in range(30):
        x0, y0 = random.randrange(w), random.randrange(h)
        color = (random.randrange(256), random.randrange(256), random.randrange(256),
                 255 if not alpha else random.randrange(256))
        d.ellipse([x0, y0, x0 + random.randrange(5, 60), y0 + random.randrange(5, 60)], fill=color)
    d.text((10, 10), "SYtem WebP", fill=(255, 255, 255, 255))
    return im


def check(name, save):
    path = os.path.join(work, name + ".webp")
    save(path)
    reference = os.path.join(work, name + ".rgba")
    with open(reference, "wb") as f:
        f.write(Image.open(path).convert("RGBA").tobytes())
    result = subprocess.run([test_webp, path, reference, "99"], capture_output=True, text=True)
    if result.returncode:
        print(result.stdout + result.stderr)
        print("FAIL webp " + name)
        sys.exit(1)
    print("PASS webp %s: %s" % (name, result.stdout.strip()))


def lossy(im, **options):
    return lambda path: im.save(path, "WEBP", **options)


palette = Image.new("RGBA", (99, 61), (255, 255, 255, 255))
ImageDraw.Draw(palette).rectangle([10, 10, 50, 40], fill=(200, 30, 30, 255))
ImageDraw.Draw(palette).line([0, 60, 98, 0], fill=(0, 0, 0, 255), width=3)
frames = [scene(64, 40), scene(64, 40).rotate(30)]
check("lossy_q90", lossy(scene(336, 188).convert("RGB"), quality=90))
check("lossy_q50_odd", lossy(scene(201, 133).convert("RGB"), quality=50))
check("lossy_q5", lossy(scene(160, 97).convert("RGB"), quality=5))
check("lossy_q100", lossy(scene(64, 48).convert("RGB"), quality=100))
check("lossy_big", lossy(scene(640, 360).convert("RGB"), quality=75, method=6))
check("lossy_alpha", lossy(scene(150, 90, True), quality=70))
check("lossy_alpha_raw", lossy(scene(150, 90, True), quality=70, alpha_quality=100, alpha_method=0))
check("lossless_photo", lossy(scene(173, 111), lossless=True))
check("lossless_alpha", lossy(scene(120, 77, True), lossless=True))
check("lossless_fast", lossy(scene(80, 50), lossless=True, quality=0))
check("lossless_palette4", lossy(palette, lossless=True))
check("lossless_palette12", lossy(scene(90, 70).quantize(12).convert("RGBA"), lossless=True))
check("lossless_palette200", lossy(scene(90, 70).quantize(200).convert("RGBA"), lossless=True))
check("animated", lambda path: frames[0].save(path, "WEBP", save_all=True, append_images=frames[1:],
                                               duration=100, lossless=True))
