"""QEMU, the serial console, QMP, screenshots and the demo disk: what every smoke test uses."""

import base64
import gzip
import hashlib
import math
import http.server
import json
import os
import random
import re
import select
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent  # the repository

DESKTOP_ACCENT = 0x2F81F7
DESKTOP_MENU = 0x22272E
# The look of the smoke disk's SETUP.CFG (tools/smoke/SETUP.CFG), for tests that write their own
# settings and look at the dark blue gradient rather than the default Silk picture
BLUE_LOOK = b"THEME=BLUE\r\nWALLPAPER=GRADIENT\r\nACCENT=THEME\r\n"
QCODES = {" ": ["spc"], "\n": ["ret"], "/": ["slash"], ".": ["dot"], "-": ["minus"],
          ":": ["shift", "semicolon"], "?": ["shift", "slash"], "=": ["equal"],
          "+": ["shift", "equal"], "&": ["shift", "7"], "_": ["shift", "minus"],
          "(": ["shift", "9"], ")": ["shift", "0"], "'": ["apostrophe"], ",": ["comma"],
          ";": ["semicolon"], '"': ["shift", "apostrophe"], "*": ["shift", "8"]}


def read_until(process, marker, timeout=10):
    output = bytearray()
    deadline = time.monotonic() + timeout
    while marker not in output:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError(output.decode("latin1", errors="replace"))
        ready, _, _ = select.select([process.stdout], [], [], remaining)
        if not ready:
            continue
        chunk = os.read(process.stdout.fileno(), 4096)
        if not chunk:
            raise RuntimeError(output.decode("latin1", errors="replace"))
        output.extend(chunk)
    return output.decode("latin1", errors="replace")


# The system starts the desktop with its boot screen; the tests start it in text mode, at the
# prompt of the system shell, unless they look at the start of the desktop itself.
TEXT_BOOT = ["-fw_cfg", "name=opt/sytem/cmdline,string=text"]


def start_qemu(iso, disk, qmp_path=None, extra=(), desktop_boot=False, nic=("-nic", "user,model=e1000")):
    command = ["qemu-system-x86_64", "-cdrom", iso, "-m", "64M", "-boot", "d",
               "-display", "none", "-serial", "stdio", "-monitor", "none", "-no-reboot"] + list(nic)
    if not desktop_boot:
        command += TEXT_BOOT
    if disk:
        command += ["-drive", f"file={disk},format=raw,if=ide,index=0"]
    if qmp_path:
        command += ["-qmp", f"unix:{qmp_path},server=on,wait=off"]
    command += list(extra)
    return subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)


def put_settings(process):
    """/GUI/SETUP.CFG becomes /Docs/ReadMe.txt, which a test filled with its settings; cp does
    not overwrite, and the smoke disk has a SETUP.CFG of its own (the blue look)."""
    type_line(process, "rm /GUI/SETUP.CFG")
    return type_line(process, "cp /Docs/ReadMe.txt /GUI/SETUP.CFG")


def type_line(process, line, prompt="sytem:/> ", timeout=10):
    """Type one line and return the output up to the next prompt."""
    process.stdin.write((line + "\n").encode("ascii"))
    process.stdin.flush()
    try:
        return read_until(process, prompt.encode("ascii"), timeout)
    except TimeoutError as error:
        raise TimeoutError(f"after {line!r}, waiting for {prompt!r}: {error}") from error


def session(iso, disk, steps, initial_prompt="sytem:/> "):
    process = start_qemu(iso, disk)
    try:
        output = read_until(process, initial_prompt.encode("ascii"))
        for line, prompt in steps:
            output += type_line(process, line, prompt)
        return output
    finally:
        process.terminate()
        process.communicate(timeout=5)


def wait_output(process, output, marker, timeout=10):
    """Text a program prints after the prompt: return output once marker is in it."""
    return output if marker in output else output + read_until(process, marker.encode("ascii"), timeout)


def disk_file_clusters(image, path):
    """The first sectors of the clusters of a file on the FAT32 partition at LBA 2048, the
    sectors in a cluster, and the file's size."""
    with open(image, "rb") as disk:
        def read(sector, count=1):
            disk.seek(sector * 512)
            return disk.read(count * 512)

        boot = read(2048)
        per_cluster = boot[13]
        fat_start = 2048 + struct.unpack_from("<H", boot, 14)[0]
        fat_sectors = struct.unpack_from("<I", boot, 36)[0]
        data_start = fat_start + boot[16] * fat_sectors
        fat = read(fat_start, fat_sectors)

        def chain(cluster):
            sectors = []
            while 2 <= cluster < 0x0FFFFFF8 and len(sectors) < 1 << 20:
                sectors.append(data_start + (cluster - 2) * per_cluster)
                cluster = struct.unpack_from("<I", fat, cluster * 4)[0] & 0x0FFFFFFF
            return sectors

        def contents(cluster):
            return b"".join(read(sector, per_cluster) for sector in chain(cluster))

        cluster, size = struct.unpack_from("<I", boot, 44)[0], None
        for name in [part for part in path.upper().split("/") if part]:
            directory = contents(cluster)
            long_units = {}
            for offset in range(0, len(directory), 32):
                entry = directory[offset:offset + 32]
                if entry[0] in (0, 0xE5):
                    long_units = {}
                    continue
                if entry[11] == 0x0F:  # a slot of a long name: 13 UTF-16 units
                    long_units[entry[0] & 0x1F] = b"".join(entry[p:p + 2] for p in
                                                           (1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30))
                    continue
                stem, extension = entry[:8].decode("latin1").rstrip(), entry[8:11].decode("latin1").rstrip()
                long_name = b"".join(long_units[k] for k in sorted(long_units)).decode("utf-16-le", "replace")
                long_name = long_name.split("\0")[0]
                long_units = {}
                if name in (stem + ("." + extension if extension else ""), long_name.upper()):
                    cluster = struct.unpack_from("<H", entry, 20)[0] << 16 | struct.unpack_from("<H", entry, 26)[0]
                    size = struct.unpack_from("<I", entry, 28)[0]
                    break
            else:
                raise AssertionError(f"{path} is not on {image}")
        return chain(cluster), per_cluster, size


def read_disk_file(image, path):
    """A file of the FAT32 partition, read without mounting the image."""
    sectors, per_cluster, size = disk_file_clusters(image, path)
    with open(image, "rb") as disk:
        parts = []
        for sector in sectors:
            disk.seek(sector * 512)
            parts.append(disk.read(per_cluster * 512))
    return b"".join(parts)[:size]


def replace_disk_file(image, path, data):
    """Writes data of the same size over a file of the FAT32 partition."""
    sectors, per_cluster, size = disk_file_clusters(image, path)
    if len(data) != size:
        raise AssertionError(f"{path} has {size} bytes, not {len(data)}")
    with open(image, "r+b") as disk:
        for index, sector in enumerate(sectors):
            part = data[index * per_cluster * 512:(index + 1) * per_cluster * 512]
            if part:
                disk.seek(sector * 512)
                disk.write(part)


def set_boot_config(image, settings):
    """BOOT.CFG with these setting lines before its SHELL= line, padded with a comment to the
    size it has (replace_disk_file keeps the size)."""
    config = read_disk_file(image, "/BOOT.CFG")
    shell = [line for line in config.split(b"\r\n") if line.startswith(b"SHELL=")]
    body = b"".join(setting.encode() + b"\r\n" for setting in settings) + b"".join(line + b"\r\n" for line in shell)
    padding = len(config) - len(body) - 3
    if padding < 0:
        raise AssertionError(f"BOOT.CFG is too small for {settings}")
    replace_disk_file(image, "/BOOT.CFG", body + b"#" + b"-" * padding + b"\r\n")


def stress(iso, demo_disk):
    """Run STRESS.BIN on a copy of the demo disk: hundreds of processes, full inboxes, shared
    memory and files must give every page back; the stack guard stops only its program; other
    programs run and the clock keeps time during a long copy."""
    with tempfile.TemporaryDirectory() as temporary:
        disk = str(Path(temporary) / "stress.img")
        shutil.copyfile(demo_disk, disk)
        process = start_qemu(iso, disk)
        try:
            read_until(process, b"sytem:/> ")
            output = type_line(process, "Tests/STRESS.BIN", timeout=240)
        finally:
            process.terminate()
            process.communicate(timeout=5)
    print(output)
    if "FAIL" in output or "stress: all tests passed" not in output:
        raise SystemExit("STRESS.BIN failed")


class Qmp:
    """Minimal QMP client for keys, absolute mouse events and screen dumps."""

    def __init__(self, path):
        for _ in range(100):
            if os.path.exists(path):
                break
            time.sleep(0.05)
        self.connection = socket.socket(socket.AF_UNIX)
        self.connection.connect(path)
        self.stream = self.connection.makefile("rw")
        json.loads(self.stream.readline())
        self.command("qmp_capabilities")
        self.size = (800, 600)

    def command(self, execute, **arguments):
        self.stream.write(json.dumps({"execute": execute, "arguments": arguments}) + "\n")
        self.stream.flush()
        while True:
            reply = json.loads(self.stream.readline())
            if "error" in reply:
                raise RuntimeError(f"QMP {execute}: {reply['error']}")
            if "return" in reply:
                return reply["return"]

    def key(self, name):
        self.command("send-key", keys=[{"type": "qcode", "data": part} for part in name.split("+")])
        time.sleep(0.2)

    def hold(self, name, down):
        self.command("input-send-event", events=[
            {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": name}}}])
        time.sleep(0.1)

    def type(self, text):
        for character in text:
            keys = QCODES.get(character) or (
                ["shift", character.lower()] if character.isupper() else [character])
            self.command("send-key", keys=[{"type": "qcode", "data": key} for key in keys])
            time.sleep(0.03)

    def move(self, x, y):
        width, height = self.size
        self.command("input-send-event", events=[
            {"type": "abs", "data": {"axis": "x", "value": x * 32768 // width}},
            {"type": "abs", "data": {"axis": "y", "value": y * 32768 // height}}])
        time.sleep(0.03)

    def button(self, name, down):
        self.command("input-send-event",
                     events=[{"type": "btn", "data": {"down": down, "button": name}}])
        time.sleep(0.05)

    def click(self, x, y, times=1, button="left"):
        self.move(x, y)
        for _ in range(times):
            for down in (True, False):
                self.button(button, down)

    def drag(self, x1, y1, x2, y2, held=None):
        self.move(x1, y1)
        if held:
            self.hold(held, True)
        self.button("left", True)
        for step in range(1, 13):
            self.move(x1 + (x2 - x1) * step // 12, y1 + (y2 - y1) * step // 12)
        time.sleep(0.3)
        self.button("left", False)
        if held:
            self.hold(held, False)
        time.sleep(0.5)

    def screen(self, path):
        self.command("screendump", filename=path)
        _, size, _, pixels = Path(path).read_bytes().split(b"\n", 3)
        width, height = (int(value) for value in size.split())
        self.size = (width, height)
        return width, height, pixels


def pixel(screen, x, y):
    width, _, pixels = screen
    offset = (y * width + x) * 3
    return pixels[offset] << 16 | pixels[offset + 1] << 8 | pixels[offset + 2]


def wait_screen(qmp, path, condition, description, timeout=10):
    deadline = time.monotonic() + timeout
    while True:
        screen = qmp.screen(path)
        if condition(screen):
            return screen
        if time.monotonic() > deadline:
            # the screen of the failed check stays for a look (build/smoke-failed.ppm)
            try:
                shutil.copyfile(path, ROOT / "build" / "smoke-failed.ppm")
            except OSError:
                pass
            raise AssertionError(f"Desktop check failed: {description}")
        time.sleep(0.2)


def focused_frame(screen):
    """Left, top, right and bottom of the focused window, whose one pixel outline has the accent
    color. Windows have round corners, so the edges are measured where they are straight: the
    top in its middle, the sides below the corners and the bottom as far below the straight
    side as the top is above it (corners are alike). Selected rows and open menu titles are
    filled, so the row below an outline is not accent colored. A maximized window has no
    outline: then its top row spans the screen, with the capsule of its buttons at the right
    (where a program's own glass bar floats in the row, its shadow breaks the row, so the two
    top corners are compared instead)."""
    width, height, pixels = screen
    run = bytes.fromhex(f"{DESKTOP_ACCENT:06X}") * 120
    row_bytes = width * 3
    for y in range(height - 60):
        row = pixels[y * row_bytes:(y + 1) * row_bytes]
        at = row.find(run)
        while at >= 0 and at % 3:
            at = row.find(run, at + 1)
        if at < 0:
            continue
        start = at // 3
        if pixel(screen, start + 60, y + 1) == DESKTOP_ACCENT:
            continue
        end = start
        while end + 1 < width and pixel(screen, end + 1, y) == DESKTOP_ACCENT:
            end += 1
        side = y + 20
        left = next((x for x in range(start, max(start - 16, -1), -1)
                     if pixel(screen, x, side) == DESKTOP_ACCENT), None)
        if left is None or any(pixel(screen, left, side + down) != DESKTOP_ACCENT for down in range(20)):
            continue
        right = end + (start - left)
        straight = y
        while pixel(screen, left, straight) != DESKTOP_ACCENT:
            straight += 1
        bottom = side
        while bottom + 1 < height and pixel(screen, left, bottom + 1) == DESKTOP_ACCENT:
            bottom += 1
        return left, y, right, bottom + (straight - y)
    top = pixel(screen, 2, 2)
    corner = pixel(screen, 1, 1)
    if ((all(pixel(screen, x, 2) == top for x in range(0, width, 7)) and
            pixel(screen, width - 3, 15) == top and pixel(screen, width - 30, 15) != top and
            pixel(screen, width - 30, 15) != DESKTOP_ACCENT) or
            (pixel(screen, width - 2, 1) == corner and pixel(screen, width - 2, height // 2) == corner and
             pixel(screen, width - 30, 15) not in (corner, DESKTOP_ACCENT))):
        return 0, 0, width - 1, height - 1
    return None


def near(frame, other, slack=2):
    """Frames match when no edge is more than slack pixels away; the mouse is scaled."""
    return frame is not None and other is not None and all(
        abs(a - b) <= slack for a, b in zip(frame, other))


def icon_shown(screen, x, y):
    """A desktop icon drawn around (x, y): the desktop's window shows the wallpaper before its
    icons, and the taskbar may come first, so a click on an icon waits for it"""
    return screen[:2] == (800, 600) and any(
        max(pixel(screen, px, py) >> 16, pixel(screen, px, py) >> 8 & 255, pixel(screen, px, py) & 255) > 0xC0
        for py in range(y - 20, y + 6, 2) for px in range(x - 16, x + 16, 2))


def taskbar_shown(screen):
    """The sign of SYtem on the round Start button of the floating taskbar: its front square,
    in the accent color."""
    return pixel(screen, 36, screen[1] - 28) == DESKTOP_ACCENT


def store_button_row(screen, right, top):
    """The middle row of SYStore's Install button, the first accent colored one below the top
    of the page, which moves up when the tabs float in the window's top row; None while it is
    not drawn."""
    rows = [y for y in range(top + 40, min(top + 260, screen[1])) if pixel(screen, right - 140, y) == DESKTOP_ACCENT]
    return (rows[0] + rows[-1]) // 2 if rows and rows[-1] - rows[0] < 50 else None


def comment_button_row(screen, window):
    """The middle row of SYStore's "Write a comment" button at the end of a page: the column
    120 pixels from the right of the window meets only that button below the description (the
    similar apps stand on the left), so the lowest cluster of rows that differ from the page
    there is the button, however many similar apps make the page longer."""
    left, top, right, bottom = window
    x = right - 120
    page = pixel(screen, right - 60, bottom - 60)
    rows = [y for y in range(top + 60, bottom - 50) if pixel(screen, x, y) != page]
    if not rows:
        raise AssertionError("Desktop check failed: SYStore shows no Write a comment button")
    cluster = [rows[-1]]
    for y in reversed(rows[:-1]):
        if cluster[-1] - y > 6:
            break
        cluster.append(y)
    return (cluster[0] + cluster[-1]) // 2


START_BUTTON = (34, 570)  # the middle of the round Start button at 800x600
TASKBAR_MIDDLE = (600, 570)  # between the parts of the taskbar, where programs are pinned


def open_terminal(qmp):
    """The Terminal from the menu of the Start button, its second entry."""
    # the menu has to be there before the keys: wait for it to show above the button (it may
    # take long while other machines keep the host busy), then for its opening to settle
    with tempfile.TemporaryDirectory() as temporary:
        dump = str(Path(temporary) / "menu.ppm")
        area = (10, 300, 260, 545)
        before = qmp.screen(dump)
        qmp.click(*START_BUTTON, button="right")
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            time.sleep(0.2)
            if changed_pixels(before, qmp.screen(dump), area) > 150:
                break
    time.sleep(0.6)
    for key in ("down", "down", "ret"):
        qmp.key(key)


def start_shown(screen):
    """The glass Start panel at 800x600 over the blue desktop: its frosted body is light grey with
    TASKBARCOLORS=THEME (the default, light like Blue's windows) and dark with a dark taskbar."""
    color = pixel(screen, 300, 420)
    red, green, blue = color >> 16, color >> 8 & 255, color & 255
    light = min(red, green, blue) > 0xB0 and max(red, green, blue) < 0xEC and blue - red < 0x20
    return light or (blue < 0x40 and green < 0x2C)


def start_log_out(qmp, slow=False, dump=None):
    """Log out (or Exit to shell) from the Start panel: Up goes to the power button, Enter opens
    its menu, Up there picks its last entry. slow gives a desktop that draws slowly (GPUSIM=ALL)
    more time between the keys: Start and the power menu must be open before keys reach them;
    with dump it waits until the Start panel shows."""
    qmp.key("meta_l")
    if dump:
        wait_screen(qmp, dump, start_shown, "the Start panel opens to log out", 30)
    time.sleep(2.5 if slow else 1)
    qmp.key("up")
    qmp.key("ret")
    time.sleep(2 if slow else 0.8)
    qmp.key("up")
    qmp.key("ret")


def free_memory(output):
    return re.findall(r"Free memory: (\d+) of", output)[-1]


def boot_screen_shown(screen):
    """The boot screen at 800x600: dark around the word SYtem, the start of its bar white."""
    corner = pixel(screen, 4, 4)
    return screen[:2] == (800, 600) and max(corner >> 16, corner >> 8 & 255, corner & 255) < 0x30 and \
        min(pixel(screen, 314, 360) >> 16, pixel(screen, 314, 360) & 255) > 0xD0


GLASS_LIMIT_MS = 400  # average compositor frame with glass, under TCG (KVM: README, Wygląd szkła)


def changed_pixels(before, after, area):
    """How many pixels of area (left, top, right, bottom) differ between two screens"""
    left, top, right, bottom = area
    return sum(1 for y in range(top, bottom, 4) for x in range(left, right, 4)
               if pixel(before, x, y) != pixel(after, x, y))


def wait_stable(qmp, path, area, description, timeout=10):
    """A screen whose area stays the same over two looks, without a focused window"""
    deadline = time.monotonic() + timeout
    last = qmp.screen(path)
    while True:
        time.sleep(0.3)
        screen = qmp.screen(path)
        if focused_frame(screen) is None and changed_pixels(last, screen, area) == 0:
            return screen
        if time.monotonic() > deadline:
            raise AssertionError(f"Desktop check failed: {description}")
        last = screen


def fps_shown(screen):
    """The frame counter: a dark capsule with light text at the top right"""
    width = screen[0]
    colors = [pixel(screen, x, y) for y in range(12, 30) for x in range(width - 140, width - 20)]
    light = sum(1 for c in colors if min(c >> 16, c >> 8 & 255, c & 255) > 200)
    dark = sum(1 for c in colors if max(c >> 16, c >> 8 & 255, c & 255) < 70)
    return light > 10 and dark > 200


def color_icon_pixels(path, size):
    """The opaque pixels of one size of a .SIC file (tools/make_sic.py): {(x, y): 0xRRGGBB}"""
    data = Path(path).read_bytes()
    count, at = struct.unpack_from("<H", data, 4)[0], 6
    for _ in range(count):
        own = struct.unpack_from("<H", data, at)[0]
        if own == size:
            pixels = {}
            for i in range(size * size):
                value = struct.unpack_from("<I", data, at + 2 + i * 4)[0]
                if value >> 24 == 255:
                    pixels[(i % size, i // size)] = value & 0xFFFFFF
            return pixels
        at += 2 + own * own * 4
    raise AssertionError(f"{path} has no icon of {size} pixels")


def icon_found(screen, pixels, box):
    """Whether the opaque pixels of an icon are on the screen somewhere in box (left, top,
    right, bottom): 85% of them within 12 of their colour (a shortcut's arrow covers some)"""
    def near(a, b):
        return all(abs((a >> s & 255) - (b >> s & 255)) <= 12 for s in (0, 8, 16))
    sample = list(pixels.items())[::3]
    first = sample[0]
    for top in range(box[1], box[3]):
        for left in range(box[0], box[2]):
            if not near(pixel(screen, left + first[0][0], top + first[0][1]), first[1]):
                continue
            hits = sum(1 for (x, y), color in sample if near(pixel(screen, left + x, top + y), color))
            if hits >= len(sample) * 85 // 100:
                return True
    return False


def svr_frames(data):
    """The frames of a .svr recording (README: Nagrywanie ekranu) as lists of 0xRRGGBB pixels."""
    if data[:4] != b"SVR1":
        raise AssertionError("not a .svr file")
    width, height = struct.unpack_from("<HH", data, 4)
    count = struct.unpack_from("<I", data, 12)[0]
    frame = [0] * (width * height)
    frames, at = [], 32
    for _ in range(count):
        size, _ms = struct.unpack_from("<II", data, at)
        end, at, i = at + 8 + size, at + 8, 0
        while at < end:
            values = []
            for _ in range(2):
                value = shift = 0
                while True:
                    byte = data[at]
                    at += 1
                    value |= (byte & 0x7F) << shift
                    shift += 7
                    if not byte & 0x80:
                        break
                values.append(value)
            i += values[0]
            for _ in range(values[1]):
                frame[i] = data[at] << 16 | data[at + 1] << 8 | data[at + 2]
                i, at = i + 1, at + 3
        frames.append(list(frame))
    return width, height, frames


def tone_power(samples, rate, frequency):
    """The power of one frequency in samples (Goertzel)."""
    coefficient = 2 * math.cos(2 * math.pi * frequency / rate)
    before = previous = 0.0
    for value in samples:
        before, previous = previous, value + coefficient * previous - before
    return previous * previous + before * before - coefficient * previous * before


def inverted(screen):
    """A screen with every color turned around, as COLORFILTER=INVERT shows it"""
    width, height, pixels = screen
    return width, height, pixels.translate(bytes(255 - value for value in range(256)))


def check_start_grows(qmp, dump):
    """Slow animations: the glass of Start grows out of the button (README: Animacje)"""
    above_button = (12, 490, 60, 546)  # the floating Start button is at 12..56 x 548..592
    qmp.move(400, 300)
    time.sleep(1)
    desk = qmp.screen(dump)
    qmp.click(*START_BUTTON)
    early = None
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline and early is None:
        look = qmp.screen(dump)
        if changed_pixels(desk, look, above_button) > 20:
            early = look
    if early is None:
        raise AssertionError("slow animations: no glass grows above the Start button")
    card = wait_stable(qmp, dump, (12, 40, 400, 540), "Start stands in place", 20)
    rows = [y for y in range(40, 540, 4) if changed_pixels(desk, card, (20, y, 300, y + 1)) > 20]
    if not rows:
        raise AssertionError("slow animations: Start did not open")
    top_band = (20, rows[0], 300, rows[0] + 24)
    if changed_pixels(desk, early, top_band) > 20:
        raise AssertionError(f"slow animations: the card was all there at once (top at {rows[0]})")
    qmp.key("esc")
    shrinking = None
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline and shrinking is None:
        look = qmp.screen(dump)
        if changed_pixels(desk, look, top_band) <= 20:
            shrinking = look
    if shrinking is None or changed_pixels(desk, shrinking, above_button) <= 20:
        raise AssertionError("slow animations: Start does not shrink back into its button")
    wait_stable(qmp, dump, (12, 40, 400, 540), "Start closed", 20)


def check_menu_grows(qmp, dump):
    """Slow animations: a menu grows out of the point it was opened at, shrinks back there and
    leaves nothing behind (README: Menu)"""
    point, far, area = (400, 200), (440, 330, 500, 420), (370, 170, 620, 540)  # above the taskbar
    qmp.move(700, 100)
    time.sleep(1)
    desk = qmp.screen(dump)
    qmp.click(*point, button="right")
    early = None
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline and early is None:
        look = qmp.screen(dump)
        if changed_pixels(desk, look, (point[0], point[1], point[0] + 24, point[1] + 24)) > 6:
            early = look
    if early is None:
        raise AssertionError("slow animations: the desktop menu does not open")
    if changed_pixels(desk, early, far) > 20:
        raise AssertionError("slow animations: the menu was all there at once, not grown from the click")
    menu = wait_screen(qmp, dump, lambda s: changed_pixels(desk, s, far) > 100, "the menu grows to its card", 15)
    qmp.move(700, 100)
    time.sleep(0.5)
    qmp.key("esc")
    after = wait_stable(qmp, dump, area, "the menu closed", 20)
    left = changed_pixels(desk, after, area)
    # a busy host may hold the last frames of the shrink longer than wait_stable looks: what
    # is left behind stays, what is still shrinking goes
    deadline = time.monotonic() + 5
    while left and time.monotonic() < deadline:
        time.sleep(0.5)
        left = changed_pixels(desk, qmp.screen(dump), area)
    if left > 0 or changed_pixels(desk, menu, far) <= 100:
        raise AssertionError(f"slow animations: the closed menu left {left} pixels behind")


def check_desktop_menu_settings(qmp, dump):
    """The last entry of the desktop's menu, Settings..., opens Settings and leaves the
    picture wallpaper as it is (with a picture it used to show the next one)"""
    qmp.move(700, 100)
    time.sleep(1)
    desk = qmp.screen(dump)
    qmp.click(300, 120, button="right")
    wait_screen(qmp, dump, lambda s: changed_pixels(desk, s, (300, 120, 420, 200)) > 20, "the desktop menu opens", 15)
    qmp.key("up")  # from nothing chosen, Up chooses the last entry
    time.sleep(0.3)
    qmp.key("ret")
    middle = (300, 250, 500, 350)
    wait_screen(qmp, dump, lambda s: changed_pixels(desk, s, middle) > 200, "Settings opens from the desktop menu", 30)
    time.sleep(2)  # Settings settles (it is no focused frame that wait_stable knows)
    shown = qmp.screen(dump)
    # Settings opens on its Desktop page, and the wallpaper beside it stays as it was
    # Another picture changes nearly all of it; the window's shadow, where the window opens
    # lower, only its top rows
    free = (700, 480, 790, 530)  # right of the window, above the taskbar
    samples = len(range(480, 530, 4)) * len(range(700, 790, 4))
    if changed_pixels(desk, shown, free) > samples // 2:
        raise AssertionError("desktop menu: Settings... changed the wallpaper")
    qmp.key("alt+f4")
    wait_screen(qmp, dump, lambda s: changed_pixels(desk, s, middle) < 20, "Settings closes", 15)


def check_terminal_drag(qmp, dump):
    """The Terminal moves when dragged by the middle of its top row"""
    open_terminal(qmp)
    frame = wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "Terminal opens", 15)
    left, top, right, bottom = focused_frame(frame)
    x, y = (left + right) // 2, top + 10
    qmp.move(x, y)
    qmp.button("left", True)
    for step in range(1, 11):
        qmp.move(x - 4 * step, y + 4 * step)
    qmp.button("left", False)
    time.sleep(1)
    moved = focused_frame(qmp.screen(dump))
    if moved is None or moved[0] > left - 30 or moved[1] < top + 30:
        raise AssertionError(f"the Terminal does not move by the middle of its top row: {(left, top)} -> {moved}")
    qmp.key("alt+f4")
    time.sleep(1)


def network_memory(output):
    return int(re.findall(r"(\d+) KiB /Drivers/E1000\.DRV", output)[-1])


def color_area(screen, color):
    """Left, top, right and bottom of the pixels of one color, or None."""
    width, _, pixels = screen
    wanted = color.to_bytes(3, "big")
    places = [i // 3 for i in range(0, len(pixels), 3) if pixels[i:i + 3] == wanted]
    if not places:
        return None
    xs = [place % width for place in places]
    return min(xs), places[0] // width, max(xs), places[-1] // width


def replace_program(image, name, other):
    """Point the directory entry of one 8.3 name at the data of another file."""
    with open(image, "r+b") as disk:
        data = disk.read()
        entries = [data.find(item.encode("ascii")) for item in (name, other)]
        if any(position < 0 or position % 32 for position in entries):
            raise AssertionError(f"Directory entries {name!r} or {other!r} missing")
        source = data[entries[1]:entries[1] + 32]
        for start, end in ((20, 22), (26, 32)):
            disk.seek(entries[0] + start)
            disk.write(source[start:end])


def require(output, phrases):
    for phrase in phrases:
        if phrase not in output:
            raise AssertionError(f"Missing {phrase!r} in QEMU output:\n{output}")


def check_filesystem(image):
    if not shutil.which("fsck.vfat"):
        return
    with tempfile.TemporaryDirectory() as temporary:
        partition = Path(temporary) / "partition.img"
        with open(image, "rb") as source, partition.open("wb") as target:
            source.seek(2048 * 512)
            shutil.copyfileobj(source, target)
        result = subprocess.run(["fsck.vfat", "-n", str(partition)], capture_output=True,
                                text=True, check=False)
        if result.returncode != 0:
            raise AssertionError(result.stdout + result.stderr)


def hide_boot_config(image):
    """Rename BOOT.CFG in the demo root to exercise the default shell path."""
    with open(image, "r+b") as disk:
        disk.seek(2048 * 512)
        boot = disk.read(512)
        reserved = struct.unpack_from("<H", boot, 14)[0]
        fat_count = boot[16]
        fat_sectors = struct.unpack_from("<I", boot, 36)[0]
        root_cluster = struct.unpack_from("<I", boot, 44)[0]
        sectors_per_cluster = boot[13]
        root_lba = 2048 + reserved + fat_count * fat_sectors + (root_cluster - 2) * sectors_per_cluster
        disk.seek(root_lba * 512)
        entries = disk.read(sectors_per_cluster * 512)
        position = entries.find(b"BOOT    CFG")
        if position < 0 or position % 32:
            raise AssertionError("BOOT.CFG directory entry missing")
        disk.seek(root_lba * 512 + position)
        disk.write(b"OLDT")


def replace_driver_config(image, text):
    """Write another DRIVERS.CFG over the demo one, padded with a comment to the same size."""
    original = (ROOT / "apps/drivers/DRIVERS.CFG").read_bytes()
    with open(image, "r+b") as disk:
        data = disk.read()
        position = data.find(original)
        if position < 0 or position % 512 or len(text) + 2 > len(original):
            raise AssertionError("DRIVERS.CFG data missing, or the new one is too long")
        disk.seek(position)
        disk.write(text + b"#" + b"-" * (len(original) - len(text) - 2) + b"\n")


def hide_driver_config(image):
    with open(image, "r+b") as disk:
        data = disk.read()
        position = data.find(b"DRIVERS CFG")
        if position < 0 or position % 32:
            raise AssertionError("DRIVERS.CFG directory entry missing")
        disk.seek(position)
        disk.write(b"OLDDRV")


def driver_config_sessions(iso, demo_disk, temporary):
    """Lines of DRIVERS.CFG that break the rules start no driver and say why; without the
    file no driver starts and the kernel reads the clock itself."""
    disk = str(Path(temporary) / "driver-rules.img")
    shutil.copyfile(demo_disk, disk)
    replace_driver_config(disk, b"""RTC=/Drivers/RTC.DRV PORTS=70-71 IRQ=8 ROLE=CLOCK
DRVTEST=/Drivers/DRVTEST.DRV PORTS=80 MANUAL
CLOCK2=/Drivers/DRVTEST.DRV PORTS=72 ROLE=CLOCK
KBD=/Drivers/DRVTEST.DRV PORTS=60
STEAL=/Drivers/DRVTEST.DRV PORTS=71
TWICE=/Drivers/DRVTEST.DRV PORTS=7F-80
SHARE=/Drivers/DRVTEST.DRV PORTS=2F8 IRQ=8
DISK=/Drivers/DRVTEST.DRV PORTS=2F8 IRQ=14
OUT=/Tests/HELLO.BIN PORTS=2F8
BAD=/Drivers/DRVTEST.DRV COLOR=RED
GONE=/Drivers/NONE.DRV PORTS=2F8
""")
    rules = session(iso, disk, [("driver", "sytem:/> ")])
    require(rules, ["Driver CLOCK2: driver RTC already has its role.",
                    "Driver KBD: ports 60 belong to the keyboard controller.",
                    "Driver STEAL: ports 70-71 belong to the real-time clock.",
                    "Driver TWICE: ports 7F-80 already belong to driver DRVTEST.",
                    "Driver SHARE: its IRQ already belongs to driver RTC.",
                    "Driver DISK: IRQ 14 belongs to the disk controller.",
                    "DRIVERS.CFG line 9: drivers are files in /Drivers.",
                    "DRIVERS.CFG line 10: unknown setting.",
                    "Starting drivers: RTC, GONE", "Driver GONE cannot start: Program not found.",
                    "GONE      failed        - -             0  2F8"])
    if len(re.findall(r"^[A-Z0-9]+ +(running|stopped|failed)", rules, re.M)) != 3:
        raise AssertionError(f"Only RTC, DRVTEST and GONE should be listed:\n{rules}")
    shutil.copyfile(demo_disk, disk)
    hide_driver_config(disk)
    none = session(iso, disk, [("driver", "sytem:/> "), ("Tests/PROCTEST.BIN clock", "sytem:/> ")])
    require(none, ["No drivers; /Drivers/DRIVERS.CFG names them.", " ok\r\n"])
    if "Starting drivers" in none:
        raise AssertionError(f"Drivers started without DRIVERS.CFG:\n{none}")
    return rules + none


USB_DEVICES = ["-usb", "-device", "usb-kbd", "-device", "usb-tablet,id=tablet", "-device", "usb-mouse"]


EHCI_OPTIONS = ["-device", "ich9-usb-ehci1,id=ehci,addr=1d.7,multifunction=on",
                "-device", "ich9-usb-uhci1,masterbus=ehci.0,firstport=0,addr=1d.0,multifunction=on",
                "-device", "ich9-usb-uhci2,masterbus=ehci.0,firstport=2,addr=1d.1,multifunction=on",
                "-device", "ich9-usb-uhci3,masterbus=ehci.0,firstport=4,addr=1d.2,multifunction=on"]


def qmp_connect(path):
    for _ in range(50):
        try:
            return Qmp(path)
        except OSError:
            time.sleep(0.1)
    return Qmp(path)


def wait_status(qmp, status, timeout=10):
    deadline = time.monotonic() + timeout
    while qmp.command("query-status")["status"] != status:
        if time.monotonic() > deadline:
            raise AssertionError(f"QEMU did not become {status!r}")
        time.sleep(0.2)
