#!/usr/bin/env python3
"""check_accounts.py ISO DEMO_DISK WORK_DIR: user accounts on a copy of the demo disk.

Without accounts everything works as before; user add makes an administrator and a user,
logout asks for a login (a wrong password is refused), the user cannot read the other home
folder, the accounts file or change /BIN, nor manage accounts, but changes its own password;
the user installs and removes programs with SYStore but not by copying to /GUI/Apps, not into
/Store and not with a copy of SYStore; the administrator reads the other home and removes the
user; after a restart the system asks for a login before the shell runs /ATSTART.TXT. The accounts file is checked on the
host: PBKDF2-HMAC-SHA-256 of the passwords with the stored salt and rounds. A key from an
older system (4096 rounds, no ":r") still logs in and is stored again with today's rounds;
wrong passwords wait longer each time."""
import hashlib
import os
import shutil
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from smoke import (DESKTOP_ACCENT, Qmp, changed_pixels, start_log_out, focused_frame, near, store_button_row, open_terminal, taskbar_shown,  # noqa: E402
                   pixel, read_disk_file, read_until, replace_disk_file, start_qemu, wait_screen)

ROUNDS = 600000        # ACCOUNT_ROUNDS in src/include/accounts.h
LEGACY_ROUNDS = 4096   # lines without ":r"


KEPT = []  # the folder of the check, where the screen of a failed look is kept


def fail(message, dump=None):
    if dump and KEPT and Path(dump).exists():
        shutil.copy(dump, KEPT[0] / "failure.ppm")
        message += f" (the screen: {KEPT[0] / 'failure.ppm'})"
    raise SystemExit(f"accounts check failed: {message}")


class Console:
    def __init__(self, iso, disk, qmp_path=None, desktop_boot=False):
        self.process = start_qemu(iso, disk, qmp_path, desktop_boot=desktop_boot)

    def wait(self, marker, timeout=20):
        try:
            return read_until(self.process, marker.encode(), timeout)
        except TimeoutError as error:
            fail(f"waiting for {marker!r}: {error}")

    def send(self, text):
        self.process.stdin.write((text + "\n").encode("ascii"))
        self.process.stdin.flush()

    def run(self, line, prompt, timeout=20):
        self.send(line)
        text = self.wait(prompt, timeout)
        if os.environ.get("ACCOUNTS_DEBUG"):
            print(text)
        return text

    def stop(self):
        self.process.kill()
        self.process.wait()


def require(text, phrase, what):
    if phrase not in text:
        fail(f"{what}: {phrase!r} missing in:\n{text}")


def refuse(text, phrase, what):
    if phrase in text:
        fail(f"{what}: {phrase!r} should not be in:\n{text}")


def login(console, name, password, prompt):
    console.wait("login: ")
    console.send(name)
    console.wait("password: ")
    console.send(password)
    return console.wait(prompt, 40)


def add(console, words, password, prompt="sytem:/> "):
    console.send(words)
    console.wait("New password: ")
    console.send(password)
    console.wait("Again: ")
    console.send(password)
    return console.wait(prompt, 40)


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
        fail("SYStore shows no Write a comment button")
    cluster = [rows[-1]]
    for y in reversed(rows[:-1]):
        if cluster[-1] - y > 6:
            break
        cluster.append(y)
    return (cluster[0] + cluster[-1]) // 2


def store_as_user(console, qmp_path, dump, prompt):
    """bob on the desktop: SYStore installs Pairs and adds his comment, a copy of SYStore in his
    home cannot install Units, the Terminal cannot copy into /GUI/Apps or /Store nor remove
    Pairs; SYStore removes Pairs."""
    console.send("desktop")
    qmp = Qmp(qmp_path)
    wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s),
                "the desktop starts for bob", 30)

    def frame(description, condition=lambda found: True, timeout=15):
        qmp.move(qmp.size[0] - 10, qmp.size[1] // 2)
        found = []

        def check(screen):
            found[:] = [focused_frame(screen)]
            return found[0] is not None and condition(found[0])
        try:
            wait_screen(qmp, dump, check, description, timeout)
        except AssertionError as error:
            fail(str(error))
        return found[0]

    def screen(condition, description, timeout=15):
        qmp.move(qmp.size[0] - 10, qmp.size[1] // 2)
        try:
            wait_screen(qmp, dump, condition, description, timeout)
        except AssertionError as error:
            fail(str(error), dump)

    def terminal(line):
        qmp.type(line + "\n")
        return console.wait(prompt, 20)

    open_terminal(qmp)
    console.wait(prompt, 20)
    terminal_frame = frame("the Terminal opens for bob")

    def store(program, app):
        qmp.type(f"{program} {app}\n")
        found = frame(f"{program} opens on {app}", lambda f: not near(f, terminal_frame), 20)
        left, top, right, bottom = found
        screen(lambda s: store_button_row(s, right, top) is not None, f"{program} shows Install for {app}")
        button = store_button_row(qmp.screen(dump), right, top)
        install, remove = (right - 140, button), (right - 219, button)
        return found, install, remove, pixel(qmp.screen(dump), *remove)

    def leave():
        for key in ("esc", "esc"):
            qmp.key(key)
            time.sleep(0.5)
        return console.wait(prompt, 20)

    window, install, remove, empty = store("/GUI/Apps/Store.bin", "PAIRS")
    qmp.click(*install)
    screen(lambda s: pixel(s, *remove) != empty, "bob installs Pairs with SYStore")
    qmp.key("end")
    time.sleep(0.5)
    qmp.click(window[2] - 120, comment_button_row(qmp.screen(dump), window))
    time.sleep(1)
    qmp.type("Nice game\n")
    time.sleep(1)
    leave()
    text = terminal("ls /GUI/Apps")
    require(text, "PAIRS.BIN", "SYStore installs for bob")
    text = terminal("cat /HOME/BOB/SYSTORE/PAIRS.TXT")
    require(text, "|bob|Nice game", "the comment of bob in his home")
    terminal("cp /Store/UNITS/UNITS.BIN /GUI/Apps/UNITS.BIN")
    terminal("cp /Docs/Guide.txt /Store/GUIDE.TXT")
    terminal("rm /GUI/Apps/PAIRS.BIN")
    terminal("cp /GUI/Apps/Store.bin /HOME/BOB/S.BIN")
    window, install, remove, empty = store("/HOME/BOB/S.BIN", "UNITS")
    qmp.click(*install)
    time.sleep(1.5)
    qmp.key("ret")  # the alert
    time.sleep(0.5)
    leave()
    text = terminal("ls /GUI/Apps")
    require(text, "PAIRS.BIN", "bob removed Pairs without SYStore")
    refuse(text, "UNITS.BIN", "bob installed Units without SYStore")
    text = terminal("ls /Store")
    refuse(text, "GUIDE.TXT", "bob wrote into /Store")
    qmp.type("/GUI/Apps/Store.bin PAIRS\n")
    found = frame("SYStore opens on Pairs again", lambda f: not near(f, terminal_frame), 20)
    # the window may open elsewhere than the last one: find Remove again, once it is drawn
    right, top = found[2], found[1]
    screen(lambda s: store_button_row(s, right, top) is not None and
           pixel(s, right - 219, store_button_row(s, right, top)) != empty, "SYStore shows Remove for Pairs")
    button = store_button_row(qmp.screen(dump), right, top)
    install, remove = (right - 140, button), (right - 219, button)
    time.sleep(0.5)
    before = qmp.screen(dump)
    remove_face = pixel(before, *remove)  # the Remove button, which goes when Pairs is removed
    qmp.click(*remove)
    # Enter only once the question is there; before it, Enter goes to the page
    middle = (found[0] + 120, found[1] + 140, found[2] - 120, found[3] - 80)
    screen(lambda s: changed_pixels(before, s, middle) > 150, "SYStore asks before removing Pairs")
    time.sleep(0.5)
    qmp.key("ret")
    time.sleep(1.5)  # the pointer stays still while the question closes and the page changes
    # in make check the host disk is still busy with the install check: writes can be slow
    screen(lambda s: pixel(s, *install) == DESKTOP_ACCENT and pixel(s, *remove) != remove_face,
           "bob removes Pairs with SYStore", 60)
    leave()
    text = terminal("ls /GUI/Apps")
    refuse(text, "PAIRS.BIN", "SYStore removes for bob")
    qmp.type("exit\n")
    time.sleep(1)
    start_log_out(qmp)
    console.wait(prompt, 30)


def check_file(image, passwords, rounds=ROUNDS):
    """name -> role (":auto" added); every key must be PBKDF2 with rounds rounds."""
    data = read_disk_file(image, "/ACCOUNTS.CFG")
    if data is None:
        fail("no /ACCOUNTS.CFG on the disk")
    lines = data.decode("ascii").split()
    names = {}
    for line in lines:
        fields = line.split(":")
        name, number, role, salt, key = fields[:5]
        extras = fields[5:]
        names[name] = role + (":auto" if "auto" in extras else "")
        stored = [int(extra[1:]) for extra in extras if extra.startswith("r")]
        used = stored[0] if stored else LEGACY_ROUNDS
        if used != rounds:
            fail(f"the key of {name} has {used} rounds, not {rounds}: {line}")
        derived = hashlib.pbkdf2_hmac("sha256", passwords[name].encode(), bytes.fromhex(salt), used)
        if derived.hex() != key:
            fail(f"the key of {name} is not PBKDF2 of its password")
        if passwords[name].encode().hex() in line or passwords[name] in line:
            fail("a password is in the file")
    return names


def make_legacy(image, name, password):
    """Writes the line of name again as an older system did: 4096 rounds and no ":r", padded
    with line ends to the same length, in place on the disk. Returns the salt."""
    data = read_disk_file(image, "/ACCOUNTS.CFG")
    salt = "0123456789abcdef0123456789abcdef"
    lines = data.decode("ascii").split("\n")
    out = []
    for line in lines:
        fields = line.split(":")
        if fields[0] == name:
            key = hashlib.pbkdf2_hmac("sha256", password.encode(), bytes.fromhex(salt), LEGACY_ROUNDS).hex()
            line = ":".join(fields[:3] + [salt, key] + [f for f in fields[5:] if f == "auto"])
        out.append(line)
    legacy = "\n".join(out).encode("ascii")
    legacy += b"\n" * (len(data) - len(legacy))
    replace_disk_file(image, "/ACCOUNTS.CFG", legacy)
    return salt


def main():
    iso, disk, work = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    KEPT.append(work)
    image = work / "accounts.img"
    shutil.copy(disk, image)

    temporary = tempfile.TemporaryDirectory()
    qmp_path = str(Path(temporary.name) / "qmp.sock")
    dump = str(Path(temporary.name) / "screen.ppm")
    console = Console(iso, str(image), qmp_path)
    try:
        console.wait("sytem:/> ", 60)
        text = console.run("whoami", "sytem:/> ")
        require(text, "system (no accounts", "whoami without accounts")
        text = add(console, "user add alice admin", "Secret-1")
        require(text, "The account was added.", "user add alice")
        refuse(text, "Secret-1", "the password is shown")
        text = add(console, "user add bob", "pw2")
        require(text, "The account was added.", "user add bob")
        text = console.run("user", "sytem:/> ")
        require(text, "alice     1000  administrator  /HOME/ALICE", "user list")
        require(text, "bob       1001  user           /HOME/BOB", "user list")
        text = console.run("cat /ACCOUNTS.CFG", "sytem:/> ")
        refuse(text, ":admin:", "the system shell read the accounts file")
        check_file(image, {"alice": "Secret-1", "bob": "pw2"})

        console.send("logout")
        console.wait("Logged out.")
        console.wait("login: ")
        console.send("bob")
        console.wait("password: ")
        console.send("wrong")
        console.wait("Wrong name or password.", 20)
        text = login(console, "bob", "pw2", "sytem:/HOME/BOB> ")
        require(text, "Welcome, bob.", "login of bob")
        bob = "sytem:/HOME/BOB> "
        text = console.run("whoami", bob)
        require(text, "bob", "whoami of bob")
        refuse(text, "administrator", "bob is no administrator")
        text = console.run("mkdir NOTES", bob)
        text = console.run("ls", bob)
        require(text, "NOTES", "bob writes in his home")
        text = console.run("ls /HOME/ALICE", bob)
        refuse(text, "<DIR>", "bob lists the home of alice")
        text = console.run("cat /ACCOUNTS.CFG", bob)
        refuse(text, ":user:", "bob reads the accounts file")
        text = console.run("mkdir /BIN/BOBDIR", bob)
        text = console.run("ls /BIN/BOBDIR", bob)
        require(text.lower(), "not found", "bob made a folder in /BIN")
        text = console.run("cp /Docs/Guide.txt /HOME/ALICE/G.TXT", bob)
        # FIRSTRUN.TXT would start the welcome, which makes an administrator
        console.run("touch /System/FIRSTRUN.TXT", bob)
        text = console.run("ls /System", bob)
        refuse(text, "FIRSTRUN.TXT", "bob wrote into /System")
        text = add(console, "user add eve", "x", bob)
        require(text, "only an administrator", "bob added an account")
        console.send("user password")
        console.wait("Old password: ")
        console.send("pw2")
        console.wait("New password: ")
        console.send("pw3")
        console.wait("Again: ")
        console.send("pw3")
        text = console.wait(bob, 40)
        require(text, "The password was changed.", "bob changes his password")
        store_as_user(console, qmp_path, dump, bob)

        console.send("logout")
        text = login(console, "alice", "Secret-1", "sytem:/HOME/ALICE> ")
        require(text, "Welcome, alice (administrator).", "login of alice")
        alice = "sytem:/HOME/ALICE> "
        text = console.run("ls /HOME/ALICE", alice)
        refuse(text, "G.TXT", "bob copied into the home of alice")
        text = console.run("ls /HOME/BOB", alice)
        require(text, "NOTES", "alice lists the home of bob")
        check_file(image, {"alice": "Secret-1", "bob": "pw3"})
        text = console.run("user remove alice", alice)
        require(text, "cannot remove itself", "alice removes herself")
        text = console.run("user remove bob", alice)
        require(text, "The account was removed", "alice removes bob")
        console.run("touch /System/FIRSTRUN.TXT", alice)
        text = console.run("halt", "System halted.")
    finally:
        console.stop()
    names = check_file(image, {"alice": "Secret-1"})
    if names != {"alice": "admin"}:
        fail(f"accounts after removal: {names}")
    legacy_salt = make_legacy(image, "alice", "Secret-1")

    # A new start asks for a login before the shell runs /ATSTART.TXT. Wrong passwords wait
    # 1 s, then 2 s; the key of an older system logs in and is stored again with new rounds.
    console = Console(iso, str(image))
    try:
        text = console.wait("login: ", 60)
        refuse(text, "sytem:/> ", "the shell ran before the login")
        waits = []
        for _ in range(2):
            console.send("alice")
            console.wait("password: ")
            started = time.monotonic()
            console.send("wrong")
            console.wait("Wrong name or password.", 60)
            waits.append(time.monotonic() - started)
            console.wait("login: ", 20)
        if waits[1] < waits[0] + 0.8 or waits[0] < 1.0:
            fail(f"wrong passwords do not wait longer each time: {waits}")
        console.send("alice")
        console.wait("password: ")
        started = time.monotonic()
        console.send("Secret-1")
        text = console.wait("sytem:/HOME/ALICE> ", 120)
        login_seconds = time.monotonic() - started
        require(text, "Welcome, alice", "login after a restart")
        text = console.run("halt", "System halted.", 60)
    finally:
        console.stop()
    check_file(image, {"alice": "Secret-1"})
    if legacy_salt in read_disk_file(image, "/ACCOUNTS.CFG").decode("ascii"):
        fail("the key of an older system kept its salt after the login")
    print(f"Login with {ROUNDS} PBKDF2 rounds (and storing the key again) took {login_seconds:.1f} s; "
          f"wrong passwords waited {waits[0]:.1f} s and {waits[1]:.1f} s")

    # Started to the desktop, the login screen asks: a wrong password keeps it, the right one
    # brings alice's desktop, whose programs run as alice.
    qmp_path = str(Path(temporary.name) / "qmp-desktop.sock")
    console = Console(iso, str(image), qmp_path, desktop_boot=True)
    try:
        qmp = Qmp(qmp_path)
        screen = lambda condition, what, timeout=60: wait_screen(qmp, dump, condition, what, timeout)

        def enter_password(what):
            # the kernel hashes with interrupts held off now and then (seconds without KVM,
            # longer when the host is busy): keys typed right after a refusal can be lost, so
            # the password goes in again, on an emptied field, when no desktop came
            for attempt in range(2):
                qmp.type("Secret-1\n")
                if attempt:
                    return screen(taskbar_shown, what, 45)
                try:
                    # wait_screen itself: screen() would end the check at once
                    qmp.move(qmp.size[0] - 10, qmp.size[1] // 2)
                    return wait_screen(qmp, dump, taskbar_shown, what, 45)
                except AssertionError:
                    for _ in range(24):
                        qmp.key("backspace")
                    time.sleep(0.5)
        try:
            # the login screen: the round picture of alice in the middle, no taskbar
            login_shown = lambda s: not taskbar_shown(s) and pixel(s, 380, 220) >> 16 > 0x60 and \
                pixel(s, 300, 220) >> 16 < 0x40
            screen(login_shown, "the login screen shows at a desktop start")
            qmp.type("wrong\n")
            # "Wrong password. Try again." in red below the field, once PBKDF2 has said no
            # (seconds without KVM; keys typed meanwhile can be lost while the kernel hashes)
            told = lambda s: any(pixel(s, x, y) >> 16 > 0xE0 and pixel(s, x, y) >> 8 & 255 < 0xC8
                                 for y in range(384, 398) for x in range(310, 490, 2))
            shown = screen(told, "a wrong password is refused", 60)
            if taskbar_shown(shown):
                fail("a wrong password opened the desktop")
            enter_password("the right password opens the desktop")
            # the session is still starting its panels when the taskbar shows: a click on Start
            # right then can be lost, so the menu is opened again when no Terminal came
            time.sleep(2)
            open_terminal(qmp)
            try:
                read_until(console.process, b"sytem:/HOME/ALICE> ", 20)
            except TimeoutError:
                qmp.key("esc")
                time.sleep(1)
                open_terminal(qmp)
                console.wait("sytem:/HOME/ALICE> ", 30)
            qmp.type("whoami\n")
            text = console.wait("sytem:/HOME/ALICE> ", 20)
            require(text, "alice (administrator)", "the desktop runs as alice")
            # Win+L: the lock screen shows alice like the login screen; a wrong password is
            # refused there and the right one brings the desktop back
            qmp.key("meta_l+l")
            screen(login_shown, "Win+L shows the lock screen with alice", 20)
            qmp.type("wrong\n")
            shown = screen(told, "the lock screen refuses a wrong password", 90)
            if taskbar_shown(shown):
                fail("a wrong password unlocked the screen")
            enter_password("the right password unlocks the screen")
        except AssertionError as error:
            fail(str(error))
    finally:
        console.stop()
    print("Accounts check passed: no accounts as before, add, login, logout, home folders, "
          "protected files, own password, SYStore for users, removal, login at start, PBKDF2 file, "
          "login screen of the desktop, lock screen")
    welcome(iso, disk, work, temporary)
    print("Welcome check passed: language, region, first administrator, automatic login once, "
          "Polish texts")


def welcome(iso, disk, work, temporary):
    """After an installation (FIRSTRUN.TXT, no accounts) the desktop starts with the welcome:
    Polish and Europe/Warsaw by default, the first account (an administrator) with the
    automatic login; the next start opens its desktop without the login screen."""
    image = work / "welcome.img"
    shutil.copy(disk, image)
    console = Console(iso, str(image))
    try:
        console.wait("sytem:/> ", 60)
        console.run("touch /System/FIRSTRUN.TXT", "sytem:/> ")
        console.run("halt", "System halted.")
    finally:
        console.stop()
    qmp_path = str(Path(temporary.name) / "qmp-welcome.sock")
    dump = str(Path(temporary.name) / "welcome.ppm")
    console = Console(iso, str(image), qmp_path, desktop_boot=True)
    try:
        qmp = Qmp(qmp_path)
        # the glass card in the middle: light, unlike the corner of the wallpaper
        card = lambda s: not taskbar_shown(s) and pixel(s, 615, 180) >> 16 > 0xD0 and \
            abs((pixel(s, 615, 180) >> 16) - (pixel(s, 20, 20) >> 16)) > 8
        wait_screen(qmp, dump, card, "the welcome shows after an installation", 120)
        time.sleep(1.5)
        for key in ("ret", "ret"):  # Polski, then the region as it is
            qmp.key(key)
            time.sleep(1)
        qmp.type("ola")
        qmp.key("tab")
        qmp.type("Haslo-1")
        qmp.key("tab")
        qmp.type("Haslo-2")
        qmp.key("ret")
        time.sleep(0.8)
        if not card(qmp.screen(dump)):
            fail("different passwords left the account page")
        qmp.key("backspace")
        qmp.type("1")
        qmp.click(222, 357)  # Sign in automatically
        time.sleep(0.5)
        for key in ("ret", "ret", "ret"):  # the account, the look, Start using SYtem
            qmp.key(key)
            time.sleep(1.2)
        wait_screen(qmp, dump, taskbar_shown, "the welcome logs in to the new account", 60)
        # the tour opens on the first desktop; Esc closes it and removes TOUR.TXT
        wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "the tour opens after the welcome", 30)
        time.sleep(1.5)
        qmp.key("esc")
        wait_screen(qmp, dump, lambda s: focused_frame(s) is None, "Esc closes the tour", 15)
        time.sleep(3)
    finally:
        console.stop()
    names = check_file(image, {"ola": "Haslo-1"})
    if names != {"ola": "admin:auto"}:
        fail(f"accounts after the welcome: {names}")
    region = read_disk_file(image, "/System/REGION.CFG") or b""
    for line in (b"LANGUAGE=pl", b"KEYBOARD=pl", b"TIMEZONE=Europe/Warsaw"):
        if line not in region:
            fail(f"/System/REGION.CFG lacks {line.decode()}: {region!r}")
    try:
        left = read_disk_file(image, "/System/FIRSTRUN.TXT")
    except Exception:
        left = None
    if left is not None:
        fail("FIRSTRUN.TXT is still there after the welcome")
    try:
        tour = read_disk_file(image, "/System/TOUR.TXT")
    except Exception:
        tour = None
    if tour is not None:
        fail("TOUR.TXT is still there after the tour closed")
    qmp_path = str(Path(temporary.name) / "qmp-automatic.sock")
    console = Console(iso, str(image), qmp_path, desktop_boot=True)
    try:
        qmp = Qmp(qmp_path)
        wait_screen(qmp, dump, taskbar_shown, "the automatic login opens the desktop", 120)
        open_terminal(qmp)
        console.wait("sytem:/HOME/OLA> ", 30)
        qmp.type("whoami\n")
        text = console.wait("sytem:/HOME/OLA> ", 20)
        require(text, "ola (administrator)", "the desktop runs as ola")
        qmp.type("cd /NOPE\n")
        text = console.wait("sytem:/HOME/OLA> ", 20)
        require(text, "Nie znaleziono", "the shell speaks Polish")
    finally:
        console.stop()


if __name__ == "__main__":
    main()
