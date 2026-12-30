#!/usr/bin/env python3
"""The other side of SYtem's remote access (README: Zdalny dostęp, apps/gui/core/remote.c).

    remote.py ADDRESS[:PORT] CODE ACTION [ACTION ...]

Actions run one after another on one connection:
    shot FILE.png            the screen (FILE.ppm without Pillow)
    move X Y                 the pointer
    click X Y [right|double|middle]
    drag X1 Y1 X2 Y2         with the left button held
    wheel X Y STEPS          positive scrolls down
    key NAME [ctrl] [shift] [alt] [win]
                             a letter, enter, esc, tab, backspace, up, down, left, right,
                             pageup, pagedown, home, end, delete, insert, f1..f12, start
    type TEXT                UTF-8 text into the window that has the keys
    run COMMAND              a line for SYtem's shell; prints what it printed
    break                    Ctrl+C for that shell
    get REMOTE LOCAL         copies a file from SYtem
    put LOCAL REMOTE         copies a file to SYtem
    wait SECONDS
"""
import socket
import sys
import time

KEYS = {"enter": 10, "esc": 27, "tab": 9, "backspace": 8, "space": 32, "up": 0x80, "down": 0x81,
        "left": 0x82, "right": 0x83, "pageup": 0x84, "pagedown": 0x85, "home": 0x86, "end": 0x87,
        "start": 0x88, "delete": 0x89, "insert": 0x8A}
KEYS.update({f"f{n}": 0x8B + n - 1 for n in range(1, 13)})
MODS = {"shift": 1, "ctrl": 2, "alt": 4, "win": 8}
BUTTONS = {"left": 1, "right": 2, "middle": 4}


class Remote:
    def __init__(self, address, code):
        host, _, port = address.partition(":")
        self.sock = socket.create_connection((host, int(port or 7070)), timeout=30)
        self.buffer = b""
        self.width = self.height = 0
        self.frame = None
        self.ask(f"AUTH {code}")

    def line(self):
        while b"\n" not in self.buffer:
            data = self.sock.recv(65536)
            if not data:
                raise ConnectionError("SYtem ended the connection")
            self.buffer += data
        line, _, self.buffer = self.buffer.partition(b"\n")
        return line.decode("utf-8", "replace")

    def exactly(self, count):
        while len(self.buffer) < count:
            data = self.sock.recv(1 << 20)
            if not data:
                raise ConnectionError("SYtem ended the connection")
            self.buffer += data
        data, self.buffer = self.buffer[:count], self.buffer[count:]
        return data

    def ask(self, request, payload=b""):
        self.sock.sendall(request.encode() + b"\n" + payload)
        answer = self.line()
        if not answer.startswith("OK"):
            raise RuntimeError(f"{request.split()[0]}: {answer}")
        return [int(word) for word in answer.split()[1:]]

    def shot(self, path):
        width, height, size = self.ask("SHOT FULL" if self.frame is None else "SHOT")
        runs = self.exactly(size)
        if self.frame is None or (width, height) != (self.width, self.height):
            self.frame = bytearray(width * height * 3)
        self.width, self.height = width, height
        frame, at, pixel = self.frame, 0, 0
        def number():
            nonlocal at
            value = shift = 0
            while True:
                byte = runs[at]
                at += 1
                value |= (byte & 0x7F) << shift
                shift += 7
                if not byte & 0x80:
                    return value
        while at < len(runs):
            pixel += number()
            changed = number()
            frame[pixel * 3:(pixel + changed) * 3] = runs[at:at + changed * 3]
            at += changed * 3
            pixel += changed
        try:
            from PIL import Image
            Image.frombytes("RGB", (width, height), bytes(frame)).save(path)
        except ImportError:
            with open(path, "wb") as out:
                out.write(b"P6\n%d %d\n255\n" % (width, height) + bytes(frame))
        print(f"{path}: {width}x{height}")

    def mouse(self, x, y, buttons=0, wheel=0):
        self.ask(f"MOUSE {x} {y} {buttons} {wheel}")

    def key(self, code, mods=0):
        self.ask(f"KEY {code} {mods}")

    def run(self, command):
        data = command.encode()
        unfinished, size = self.ask(f"RUN {len(data)}", data)
        text = self.exactly(size).decode("utf-8", "replace")
        sys.stdout.write(text)
        if unfinished:
            print("(still running after 120 s; 'break' stops it)")


def main(argv):
    if len(argv) < 4:
        print(__doc__)
        return 2
    remote = Remote(argv[1], argv[2])
    words = argv[3:]
    while words:
        action, words = words[0], words[1:]
        def take(count):
            nonlocal words
            if len(words) < count:
                raise SystemExit(f"{action}: needs {count} more")
            taken, words = words[:count], words[count:]
            return taken
        if action == "shot":
            remote.shot(take(1)[0])
        elif action == "move":
            x, y = map(int, take(2))
            remote.mouse(x, y)
        elif action == "click":
            x, y = map(int, take(2))
            kind = "left"
            if words and words[0] in ("right", "double", "middle"):
                kind, words = words[0], words[1:]
            button = BUTTONS["left" if kind == "double" else kind]
            remote.mouse(x, y)
            for _ in range(2 if kind == "double" else 1):
                remote.mouse(x, y, button)
                time.sleep(0.05)
                remote.mouse(x, y, 0)
                time.sleep(0.05)
        elif action == "drag":
            x1, y1, x2, y2 = map(int, take(4))
            remote.mouse(x1, y1)
            remote.mouse(x1, y1, 1)
            for step in range(1, 11):
                remote.mouse(x1 + (x2 - x1) * step // 10, y1 + (y2 - y1) * step // 10, 1)
                time.sleep(0.03)
            remote.mouse(x2, y2, 0)
        elif action == "wheel":
            x, y, steps = map(int, take(3))
            remote.mouse(x, y, 0, steps)
        elif action == "key":
            name = take(1)[0]
            mods = 0
            while words and words[0] in MODS:
                mods |= MODS[words[0]]
                words = words[1:]
            code = KEYS.get(name.lower(), ord(name) if len(name) == 1 else None)
            if code is None:
                raise SystemExit(f"key: {name}?")
            remote.key(code, mods)
        elif action == "type":
            data = take(1)[0].encode()
            remote.ask(f"TEXT {len(data)}", data)
        elif action == "run":
            remote.run(take(1)[0])
        elif action == "break":
            remote.ask("BREAK")
        elif action == "get":
            source, target = take(2)
            (size,) = remote.ask(f"GET {source}")
            data = remote.exactly(size)
            with open(target, "wb") as out:
                out.write(data)
            print(f"{target}: {size} bytes")
        elif action == "put":
            source, target = take(2)
            with open(source, "rb") as file:
                data = file.read()
            remote.ask(f"PUT {target} {len(data)}", data)
            print(f"{target}: {len(data)} bytes")
        elif action == "wait":
            time.sleep(float(take(1)[0]))
        else:
            raise SystemExit(f"{action}?")
    try:
        remote.ask("BYE")
    except (RuntimeError, ConnectionError, OSError):
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
