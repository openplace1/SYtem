#!/usr/bin/env python3
"""make_seeds.py OUT BUILD: the first inputs of the fuzz targets (tools/fuzz/README.TXT), one
folder for each in OUT. Pictures come from Pillow when it is there (PNG and GIF are also
written by hand without it), file systems from build/tools/mkfs_image, ELF programs and ACPI
tables from the build, the rest is written here. The fuzzers change these inputs; they need
not be large, only of every kind the parsers know."""
import base64
import io
import shutil
import struct
import subprocess
import sys
import zlib
from pathlib import Path

OUT = Path(sys.argv[1])
BUILD = Path(sys.argv[2])
ROOT = Path(__file__).resolve().parents[2]


def put(target, name, data):
    folder = OUT / target
    folder.mkdir(parents=True, exist_ok=True)
    (folder / name).write_bytes(data if isinstance(data, bytes) else data.encode())


def png_by_hand(width, height, color_type, depth, rows):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    header = struct.pack(">IIBBBBB", width, height, depth, color_type, 0, 0, 0)
    raw = b"".join(b"\0" + row for row in rows)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")


def gif_by_hand():
    # 2x2, a palette of two colors, LZW with a minimum code size of 2
    return (b"GIF89a" + struct.pack("<HH", 2, 2) + b"\x80\x00\x00" + b"\xff\x00\x00\x00\x00\xff" +
            b"\x2c" + struct.pack("<HHHH", 0, 0, 2, 2) + b"\x00" + b"\x02\x02\x44\x01\x00" + b";")


def pictures():
    put("picture", "gray.png", png_by_hand(4, 3, 0, 8, [bytes([i * 40 + j for j in range(4)]) for i in range(3)]))
    put("picture", "rgba.png", png_by_hand(2, 2, 6, 8, [b"\xff\0\0\xff\0\xff\0\x80", b"\0\0\xff\x40\xff\xff\xff\0"]))
    put("picture", "two.gif", gif_by_hand())
    try:
        from PIL import Image, ImageDraw
    except ImportError:
        print("make_seeds: no Pillow; JPEG and WebP seeds left out")
        return
    image = Image.new("RGBA", (24, 17), (20, 40, 200, 255))
    draw = ImageDraw.Draw(image)
    draw.ellipse((3, 2, 20, 15), fill=(250, 200, 30, 160))
    draw.line((0, 16, 23, 0), fill=(0, 0, 0, 255), width=2)
    def save(name, picture, **options):
        data = io.BytesIO()
        picture.save(data, **options)
        put("picture", name, data.getvalue())
    rgb = image.convert("RGB")
    save("baseline.jpg", rgb, format="JPEG", quality=70)
    save("progressive.jpg", rgb, format="JPEG", quality=50, progressive=True)
    save("gray.jpg", rgb.convert("L"), format="JPEG")
    save("subsampled.jpg", rgb, format="JPEG", subsampling=2, restart_marker_blocks=1)
    save("interlaced.png", image, format="PNG", interlace=1)
    save("palette.png", rgb.convert("P", palette=Image.ADAPTIVE, colors=7), format="PNG", transparency=0)
    save("deep.png", image.convert("I;16"), format="PNG")
    save("frames.gif", rgb.convert("P"), format="GIF", save_all=True,
         append_images=[rgb.rotate(90).convert("P")], duration=50, loop=0, transparency=1)
    try:
        save("lossy.webp", image, format="WEBP", quality=60)
        save("lossless.webp", image, format="WEBP", lossless=True)
        save("opaque.webp", rgb, format="WEBP", quality=30)
        save("animated.webp", image, format="WEBP", save_all=True, append_images=[image.rotate(180)], duration=40)
    except (KeyError, OSError, ValueError):
        print("make_seeds: Pillow without WebP; WebP seeds left out")


def video():
    for name in ("smoke-video.mp4", "smoke-mse.mp4"):
        put("h264", name, (ROOT / "tools" / "smoke" / name).read_bytes())
    # The same stream as Annex B: the parameter sets and slices of the first file after start codes
    data = (ROOT / "tools" / "smoke" / "smoke-video.mp4").read_bytes()
    at = data.find(b"avcC")
    if at > 0:
        record = data[at + 4:]
        sps_length = struct.unpack(">H", record[6:8])[0]
        sps = record[8:8 + sps_length]
        pps_length = struct.unpack(">H", record[9 + sps_length:11 + sps_length])[0]
        pps = record[11 + sps_length:11 + sps_length + pps_length]
        mdat = data.find(b"mdat")
        stream = b"\0\0\0\1" + sps + b"\0\0\0\1" + pps
        if mdat > 0:
            body = data[mdat + 4:]
            at = 0
            while at + 4 <= len(body) and len(stream) < 6000:
                length = struct.unpack(">I", body[at:at + 4])[0]
                if not length or at + 4 + length > len(body):
                    break
                stream += b"\0\0\1" + body[at + 4:at + 4 + length]
                at += 4 + length
        put("h264", "annexb.264", stream)


SCRIPTS = {
    "basics.js": """
let a = [3, 1, 2].sort((x, y) => x - y), o = {x: 1, ...{y: 2}}, s = `t${a.length}`;
class P { #p = 1; static q = 2; get p() { return this.#p; } } const p = new P();
function* g() { yield* [1, 2]; } for (const v of g()) s += v;
try { null.x } catch (e) { s += e.message } finally { s += '!' }
const m = new Map([[1, 'a']]), w = new WeakMap(), set = new Set('abc');
label: for (let i = 0; i < 3; i++) { for (;;) { break label; } }
s.replace(/(\\d+)/gu, (x) => x * 2).split('').reverse().join();
JSON.parse(JSON.stringify({a: [1, {b: null}], c: '\\u00e9'}));
""",
    "async.js": """
async function f(x) { await null; return x ?? 0; }
Promise.all([f(1), f(), Promise.reject(new Error('e')).catch(e => e)]).then(v => v);
const p = new Proxy({}, {get: (t, k) => k}); p.anything;
Reflect.ownKeys({b: 1, [Symbol.iterator]: 2});
new Uint8Array([1, 2, 3]).map(x => x * 300); new DataView(new ArrayBuffer(8)).setFloat64(0, Math.PI);
BigInt(2) ** 70n % 17n; (123.456).toFixed(2); Number.parseFloat('1e-7').toString(36);
new Date(2026, 10, 25).toISOString(); 'ß'.toUpperCase().normalize('NFD');
""",
    "regexp.js": """
/(?<year>\\d{4})-(?<m>\\d\\d)/.exec('2026-11').groups.year;
'aBc'.match(/b/i); /^(a+)+$/.test('aaaa'); /\\p{L}+/u.test('żółw'); 'x'.padStart(5, 'ab');
[...'a,b,,c'.matchAll(/([^,]*)(,|$)/g)].length; /(?=a)(?!b)[\\w--]/v;
""",
}

PAGES = {
    "page.html": """<!DOCTYPE html><html lang="pl"><head><meta charset="utf-8"><title>Test &amp; więcej</title>
<style>body{margin:0;font:14px/1.4 sans-serif;color:#333}
.a > p:first-child::before{content:"» ";color:rgb(10 20 30 / 50%)}
@media (max-width:600px){#x{display:none}} @supports (display:grid){.g{display:grid;grid-template-columns:repeat(3,1fr)}}
@keyframes spin{from{transform:rotate(0)}to{transform:rotate(1turn)}}
:root{--c:calc(10px + 2em)} li:nth-child(2n+1 of .k){width:var(--c,5px)}</style></head>
<body><div class="a g" id="x"><p>Tekst <b>pogrubiony<i>i pochyły</b> źle</i> zagnieżdżony
<table><tr><td>1<td>2</table><ul><li class=k>x<li>y</ul><select><option selected>o</select>
<svg viewBox="0 0 10 10"><path d="M0 0L10 10"/></svg><img src=a.png alt="obraz"><br/>
<script>if (a < b && c) {}</script><textarea>&lt;raw&gt;</textarea><!-- komentarz --></body></html>
""",
    "broken.html": "<p><table><tr><td><p>x</table></b><a href='x'><div>y</a>&#x110000;&notanentity<frameset><plaintext><",
    "sheet.css": """@import url(other.css) screen; @charset "utf-8";
@font-face{font-family:F;src:url(f.woff2) format("woff2")}
a:not(.b, [c~="d" i]):is(:hover, :focus-visible)::after{content:attr(title) "\\201C";}
.x{background:linear-gradient(to right,red 10%,#0f08 50%) no-repeat, url("i.png");transition:all .3s cubic-bezier(.1,.7,1,.1)}
@media screen and (min-width:100px) and (prefers-color-scheme:dark){html{color-scheme:dark}}
@layer base{h1{font-size:clamp(1rem,2vw + 1px,3rem) !important}}
div{margin:1px 2px 3px;inset:auto;aspect-ratio:16/9;animation:spin 2s infinite steps(4,end)}
""",
}


def texts():
    for name, text in SCRIPTS.items():
        put("js", name, text)
    for name, text in PAGES.items():
        put("html", name, text)


def certificates():
    pem = (ROOT / "apps" / "drivers" / "ROOTS.PEM").read_text(errors="replace")
    blocks = pem.split("-----BEGIN CERTIFICATE-----")[1:]
    ders = [base64.b64decode("".join(b.split("-----END")[0].split())) for b in blocks]
    for index, der in enumerate(ders[:6]):
        put("tls", f"root{index}.der", der)
    if len(ders) >= 2:
        put("tls", "chain.der", ders[0] + ders[1])
    # What a server of TLS 1.3 sends first: a ServerHello with x25519, then an encrypted record
    hello_body = (b"\x03\x03" + bytes(range(32)) + b"\x20" + bytes(32) + b"\x13\x01\x00" +
                  struct.pack(">H", 46) + b"\x00\x2b\x00\x02\x03\x04" +
                  b"\x00\x33\x00\x24\x00\x1d\x00\x20" + bytes(range(1, 33)))
    hello = b"\x02" + struct.pack(">I", len(hello_body))[1:] + hello_body
    record = b"\x16\x03\x03" + struct.pack(">H", len(hello)) + hello
    put("tls", "server_hello.bin", record + b"\x14\x03\x03\x00\x01\x01" + b"\x17\x03\x03\x00\x20" + bytes(32))
    put("tls", "alert.bin", b"\x15\x03\x03\x00\x02\x02\x28")


def minimal_elf():
    # One loaded segment with the entry in it: what elf_check_segments accepts
    code = b"\x48\x31\xc0\xc3"
    header = struct.pack("<4sBBBBB7sHHIQQQIHHHHHH", b"\x7fELF", 2, 1, 1, 0, 0, bytes(7), 2, 62, 1,
                         0x400078, 64, 0, 0, 64, 56, 1, 64, 0, 0)
    segment = struct.pack("<IIQQQQQQ", 1, 5, 0, 0x400000, 0x400000, 0x78 + len(code), 0x2000, 0x1000)
    return header + segment + code


def programs():
    put("elf", "minimal.elf", minimal_elf())
    for name in ("hello.bin", "elftest.elf", "elf32.elf", "elfdyn.elf", "elftls.elf"):
        path = BUILD / "tests" / name
        if path.exists():
            put("elf", name, path.read_bytes())


def file_systems():
    mkfs = BUILD / "tools" / "mkfs_image"
    if not mkfs.exists():
        print("make_seeds: no build/tools/mkfs_image; file system seeds left out")
        return
    for kind, sectors in (("fat12", 4096), ("fat16", 40960), ("fat32", 131072), ("exfat", 65536), ("ext4", 65536)):
        image = OUT / f"{kind}.tmp"
        image.write_bytes(bytes(sectors * 512))
        subprocess.run([str(mkfs), str(image), kind, "0", str(sectors), "SEED"], check=True, stdout=subprocess.DEVNULL)
        data = image.read_bytes()
        image.unlink()
        put("fs", f"{kind}.img", sparse(data))


def sparse(image):
    """The sparse form of fuzz_fs.c: "SPRS", then runs of sectors that are not all zero, each as
    a sector number (4 bytes), a count (2 bytes) and the bytes."""
    out = bytearray(b"SPRS")
    sector, total = 0, len(image) // 512
    while sector < total:
        if not any(image[sector * 512:(sector + 1) * 512]):
            sector += 1
            continue
        start = sector
        while sector < total and sector - start < 64 and any(image[sector * 512:(sector + 1) * 512]):
            sector += 1
        out += struct.pack("<IH", start, sector - start) + image[start * 512:sector * 512]
    return bytes(out)


def fonts():
    # a whole font; tools/fuzz/regress/font holds a tiny one with a composite glyph and format 12
    path = ROOT / "fonts" / "Inter-Regular.ttf"
    if path.exists():
        put("font", "Inter-Regular.ttf", path.read_bytes())


def sounds():
    # MP3 frames by hand: an empty ID3 tag, then MPEG-1 Layer III headers with silent frames;
    # real MP3 and ADTS AAC streams are in tools/fuzz/regress/audio
    frame = bytes([0xFF, 0xFB, 0x50, 0xC4]) + bytes(32) + bytes(4) * ((208 - 36) // 4)
    put("audio", "silent.mp3", b"ID3\x03\x00\x00\x00\x00\x00\x00" + frame * 4)


def tables():
    for name in ("aml_test.aml", "aml_bad.aml", "aml_rev1.aml", "battery.aml"):
        path = BUILD / "acpi" / name
        if path.exists():
            put("aml", name, path.read_bytes())


if __name__ == "__main__":
    if OUT.exists():
        shutil.rmtree(OUT)
    OUT.mkdir(parents=True)
    pictures()
    video()
    texts()
    certificates()
    programs()
    file_systems()
    tables()
    fonts()
    sounds()
    for folder in sorted(OUT.iterdir()):
        print(f"make_seeds: {folder.name}: {len(list(folder.iterdir()))} inputs")
