#!/usr/bin/env python3
"""exfat_check.py IMAGE [PATH [OUT]]: checks an exFAT image against the specification (boot
checksum, up-case table, entry set checksums, name hashes, bitmap = clusters in use, chains)
and lists the tree; with PATH writes a file's content to OUT or stdout."""
import struct, sys
img = open(sys.argv[1], "rb").read()
b = img[:512]
assert b[3:11] == b"EXFAT   ", "no exFAT"
problems = []
def u16(d, o): return struct.unpack_from("<H", d, o)[0]
def u32(d, o): return struct.unpack_from("<I", d, o)[0]
def u64(d, o): return struct.unpack_from("<Q", d, o)[0]
fat_off, fat_len, heap, clusters, root = u32(b, 80), u32(b, 84), u32(b, 88), u32(b, 92), u32(b, 96)
shift = b[109]; spc = 1 << shift; cb = spc * 512
s = 0
for i in range(11 * 512):
    if i in (106, 107, 112): continue
    s = (((s & 1) << 31) | (s >> 1)) + img[i] & 0xffffffff
if any(u32(img, 11 * 512 + k) != s for k in range(0, 512, 4)): problems.append("boot checksum")
if u16(b, 106) & 2: problems.append("volume marked dirty")
fat = img[fat_off * 512:(fat_off + fat_len) * 512]
def cl(c): return img[(heap + (c - 2) * spc) * 512:(heap + (c - 1) * spc) * 512]
def chain(first, nofat, length):
    n = (length + cb - 1) // cb
    if nofat: return list(range(first, first + n))
    out, c = [], first
    while 2 <= c < clusters + 2 and (length == -1 or len(out) < n):
        out.append(c); c = u32(fat, c * 4)
        if c == 0xffffffff: break
    return out
def data(first, nofat, length):
    return b"".join(cl(c) for c in chain(first, nofat, length))[:length] if length >= 0 else b"".join(cl(c) for c in chain(first, nofat, -1))
used = {}
def use(cs, what):
    for c in cs:
        if c in used: problems.append(f"cluster {c} used by {used[c]} and {what}")
        used[c] = what
rootdata = data(root, False, -1); use(chain(root, False, -1), "/")
upcase = list(range(65536)); bitmap = None
for i in range(0, len(rootdata), 32):
    e = rootdata[i:i+32]
    if e[0] == 0x81:
        bm_first, bm_len = u32(e, 20), u64(e, 24); bitmap = data(bm_first, False, bm_len); use(chain(bm_first, False, bm_len), "bitmap")
    if e[0] == 0x82:
        up_first, up_len = u32(e, 20), u64(e, 24); t = data(up_first, False, up_len); use(chain(up_first, False, up_len), "upcase")
        ss = 0
        for x in t: ss = (((ss & 1) << 31) | (ss >> 1)) + x & 0xffffffff
        if ss != u32(e, 4): problems.append("up-case checksum")
        k, j, run = 0, 0, False
        while j + 1 < len(t) and k < 65536:
            v = u16(t, j); j += 2
            if run: k += v; run = False
            elif v == 0xffff: run = True
            else: upcase[k] = v; k += 1
def walk(raw, path, out):
    i = 0
    while i < len(raw):
        e = raw[i:i+32]
        if e[0] == 0: break
        if e[0] != 0x85: i += 32; continue
        n = e[1]; st = raw[i:i+32*(n+1)]
        cs = 0
        for k, x in enumerate(st):
            if k in (2, 3): continue
            cs = (((cs & 1) << 15) | (cs >> 1)) + x & 0xffff
        if cs != u16(e, 2): problems.append(f"set checksum in {path}")
        s2 = st[32:64]; nl = s2[3]
        name = b"".join(st[64 + 32*k + 2:64 + 32*k + 32] for k in range(n - 1)).decode("utf-16le")[:nl]
        h = 0
        for ch in name.encode("utf-16le") and [upcase[ord(c)] for c in name]:
            for byte in (ch & 0xff, ch >> 8): h = (((h & 1) << 15) | (h >> 1)) + byte & 0xffff
        if h != u16(s2, 4): problems.append(f"name hash of {path}/{name}")
        first, length, nofat, valid = u32(s2, 20), u64(s2, 24), bool(s2[1] & 2), u64(s2, 8)
        isdir = bool(u16(e, 4) & 0x10)
        full = path.rstrip("/") + "/" + name
        if first: use(chain(first, nofat, length), full)
        out.append((full, isdir, length, first, nofat))
        if isdir and first: walk(data(first, nofat, length), full, out)
        i += 32 * (n + 1)
entries = []
walk(rootdata, "/", entries)
for c in range(2, clusters + 2):
    bit = (bitmap[(c - 2) // 8] >> ((c - 2) % 8)) & 1
    if bit and c not in used: problems.append(f"cluster {c} marked but unused")
    if not bit and c in used: problems.append(f"cluster {c} used by {used[c]} but free in bitmap")
if len(sys.argv) > 2:
    for full, isdir, length, first, nofat in entries:
        if full.lower() == sys.argv[2].lower():
            content = data(first, nofat, length) if first else b""
            if len(sys.argv) > 3: open(sys.argv[3], "wb").write(content)
            else: sys.stdout.buffer.write(content)
            break
    else: sys.exit("not found")
else:
    for full, isdir, length, first, nofat in entries:
        print(("<DIR> " if isdir else "      ") + full, "" if isdir else length, "contig" if nofat else "chain")
    print("problems:", problems[:20] if problems else "none", len(problems))
