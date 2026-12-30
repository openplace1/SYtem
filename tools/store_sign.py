#!/usr/bin/env python3
"""Keys and signatures of SYStore repositories (README: SYStore, docs/STORE.TXT): ECDSA on
P-256 with SHA-256, the deterministic nonce of RFC 6979, in plain Python.

    store_sign.py keygen KEY.TXT              a new key: KEY.TXT holds the private key (keep it
                                              secret) and prints the public key for REPOS.CFG
    store_sign.py public KEY.TXT              prints the public key again
    store_sign.py sign KEY.TXT INDEX.TXT SIG  SIG: the DER signature of INDEX.TXT
    store_sign.py verify PUBLIC-HEX FILE SIG  exit 0 when SIG signs FILE

The public key is the uncompressed point 04 || X || Y in 130 hexadecimal digits, the form
REPOS.CFG takes after key=. A key file has one line: private=<64 hex digits>."""

import hashlib
import hmac
import os
import sys

P = 0xFFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF
A = P - 3
B = 0x5AC635D8AA3A93E7B3EBBD55769886BC651D06B0CC53B0F63BCE3C3E27D2604B
N = 0xFFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551
G = (0x6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296,
     0x4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5)


def add(p, q):
    if p is None:
        return q
    if q is None:
        return p
    if p[0] == q[0] and (p[1] + q[1]) % P == 0:
        return None
    if p == q:
        slope = (3 * p[0] * p[0] + A) * pow(2 * p[1], -1, P) % P
    else:
        slope = (q[1] - p[1]) * pow(q[0] - p[0], -1, P) % P
    x = (slope * slope - p[0] - q[0]) % P
    return x, (slope * (p[0] - x) - p[1]) % P


def multiply(k, point):
    result = None
    while k:
        if k & 1:
            result = add(result, point)
        point = add(point, point)
        k >>= 1
    return result


def on_curve(point):
    x, y = point
    return 0 <= x < P and 0 <= y < P and (y * y - (x * x * x + A * x + B)) % P == 0


def public_hex(private):
    x, y = multiply(private, G)
    return "04" + f"{x:064x}" + f"{y:064x}"


def parse_public(text):
    text = text.strip().lower()
    if len(text) != 130 or not text.startswith("04"):
        raise ValueError("a public key is 04 and 128 hexadecimal digits")
    point = (int(text[2:66], 16), int(text[66:], 16))
    if not on_curve(point):
        raise ValueError("the public key is not on P-256")
    return point


def nonce(private, digest):
    """RFC 6979 section 3.2 with HMAC-SHA-256"""
    x = private.to_bytes(32, "big")
    h = (int.from_bytes(digest, "big") % N).to_bytes(32, "big")
    v, k = b"\x01" * 32, b"\x00" * 32
    k = hmac.new(k, v + b"\x00" + x + h, hashlib.sha256).digest()
    v = hmac.new(k, v, hashlib.sha256).digest()
    k = hmac.new(k, v + b"\x01" + x + h, hashlib.sha256).digest()
    v = hmac.new(k, v, hashlib.sha256).digest()
    while True:
        v = hmac.new(k, v, hashlib.sha256).digest()
        candidate = int.from_bytes(v, "big")
        if 1 <= candidate < N:
            return candidate
        k = hmac.new(k, v + b"\x00", hashlib.sha256).digest()
        v = hmac.new(k, v, hashlib.sha256).digest()


def der_integer(value):
    body = value.to_bytes((value.bit_length() + 8) // 8, "big")  # a leading 0 keeps it positive
    return b"\x02" + bytes([len(body)]) + body


def sign(private, data):
    digest = hashlib.sha256(data).digest()
    e = int.from_bytes(digest, "big")
    while True:
        k = nonce(private, digest)
        r = multiply(k, G)[0] % N
        s = pow(k, -1, N) * (e + r * private) % N
        if r and s:
            break
    if s > N // 2:  # the low s, as is usual
        s = N - s
    body = der_integer(r) + der_integer(s)
    return b"\x30" + bytes([len(body)]) + body


def parse_der(signature):
    if len(signature) < 8 or signature[0] != 0x30 or signature[1] != len(signature) - 2:
        raise ValueError("not a DER signature")
    at, values = 2, []
    for _ in range(2):
        if signature[at] != 2:
            raise ValueError("not a DER signature")
        length = signature[at + 1]
        values.append(int.from_bytes(signature[at + 2:at + 2 + length], "big"))
        at += 2 + length
    if at != len(signature):
        raise ValueError("not a DER signature")
    return values


def verify(public, data, signature):
    r, s = parse_der(signature)
    if not (1 <= r < N and 1 <= s < N):
        return False
    e = int.from_bytes(hashlib.sha256(data).digest(), "big")
    w = pow(s, -1, N)
    point = add(multiply(e * w % N, G), multiply(r * w % N, public))
    return point is not None and point[0] % N == r


def read_key(path):
    for line in open(path):
        if line.startswith("private="):
            value = int(line[8:].strip(), 16)
            if 1 <= value < N:
                return value
    raise SystemExit(f"store_sign: {path} has no private= line")


def main(argv):
    if len(argv) >= 3 and argv[1] == "keygen":
        if os.path.exists(argv[2]):
            raise SystemExit(f"store_sign: {argv[2]} exists; a key is never overwritten")
        private = int.from_bytes(os.urandom(32), "big") % (N - 1) + 1
        fd = os.open(argv[2], os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "w") as f:
            f.write(f"private={private:064x}\n")
        print(public_hex(private))
        return 0
    if len(argv) == 3 and argv[1] == "public":
        print(public_hex(read_key(argv[2])))
        return 0
    if len(argv) == 5 and argv[1] == "sign":
        private = read_key(argv[2])
        with open(argv[3], "rb") as f:
            signature = sign(private, f.read())
        with open(argv[4], "wb") as f:
            f.write(signature)
        return 0
    if len(argv) == 5 and argv[1] == "verify":
        with open(argv[3], "rb") as f, open(argv[4], "rb") as g:
            ok = verify(parse_public(argv[2]), f.read(), g.read())
        print("good signature" if ok else "BAD signature")
        return 0 if ok else 1
    raise SystemExit(__doc__)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
