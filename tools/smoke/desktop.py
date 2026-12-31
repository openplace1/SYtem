"""The desktop: Start, Setup, the lock screen, desks, menus, the taskbar styles and accessibility."""

from helpers import *  # noqa: F401,F403
from web import *  # noqa: F401,F403


def desktop_boot_session(iso, disk):
    """Started without the text option, the system shows the boot screen and then the desktop by
    itself: nothing is typed at a prompt. Log out in Start ends the session; the boot screen
    shows again until the next session's desktop is there."""
    with tempfile.TemporaryDirectory() as temporary:
        qmp_path = str(Path(temporary) / "qmp.sock")
        dump = str(Path(temporary) / "screen.ppm")
        process = start_qemu(iso, disk, qmp_path, desktop_boot=True)
        try:
            for _ in range(50):
                try:
                    qmp = Qmp(qmp_path)
                    break
                except OSError:
                    time.sleep(0.1)
            wait_screen(qmp, dump, boot_screen_shown, "the boot screen shows", 60)
            wait_screen(qmp, dump, taskbar_shown, "the desktop starts by itself", 60)
            start_log_out(qmp)
            wait_screen(qmp, dump, lambda s: not taskbar_shown(s), "Log out ends the session", 20)
            wait_screen(qmp, dump, taskbar_shown, "the next session starts after Log out", 60)
            output = read_until(process, b"Startup ready", 5)
            if "sytem:/>" in output:
                raise AssertionError("the system shell showed its prompt in a desktop start")
            return output
        finally:
            process.kill()


def desktop_session(iso, disk):
    """Drive /GUI/Desktop.bin with QMP keys and the mouse: Files opens from its icon, is resized,
    maximized, restored and walked through halves and quarters with Win+arrows; a desktop icon
    moves with Ctrl+arrows and Ctrl+Z; files are
    dragged to the desktop, Start and the taskbar; Start gets
    a folder; Alt+Tab switches windows; the Terminal checks permissions; Setup changes the
    resolution with the keyboard and keeps or takes it back; Drivers turns Autostart of a
    driver on and off, which a copy of it may not; Exit to shell gives all memory
    back. Console windows copy their text to COM1, so the Terminal is read from the serial
    output."""
    with tempfile.TemporaryDirectory() as temporary:
        qmp_path = str(Path(temporary) / "qmp.sock")
        dump = str(Path(temporary) / "screen.ppm")
        process = start_qemu(iso, disk, qmp_path)

        def terminal(line, timeout=10, prompt=b"sytem:/> "):
            qmp.type(line + "\n")
            try:
                return read_until(process, prompt, timeout)
            except TimeoutError as error:
                raise TimeoutError(f"Terminal after {line!r}: {error}") from error

        def frame(description, condition=lambda found: True, timeout=10):
            # The pointer goes aside so that it does not hide an edge.
            qmp.move(qmp.size[0] - 10, qmp.size[1] // 2)
            found = []

            def check(screen):
                found[:] = [focused_frame(screen)]
                return found[0] is not None and condition(found[0])
            wait_screen(qmp, dump, check, description, timeout)
            return found[0]

        try:
            output = read_until(process, b"sytem:/> ")
            qmp = Qmp(qmp_path)
            output += type_line(process, "level Tests/RING.BIN kl", "Type YES to confirm Ring 0: ")
            output += type_line(process, "YES")
            output += type_line(process, "mem")
            before = free_memory(output)
            process.stdin.write(b"desktop\n")
            process.stdin.flush()
            wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and
                        taskbar_shown(s), "taskbar and Start at 800x600")
            # Ctrl+arrows move the selected desktop icon and Ctrl+Z takes moves back, so
            # System info ends one grid place to the right.
            qmp.click(175, 40)
            for key in ("ctrl+right", "ctrl+right", "ctrl+z", "ctrl+right"):
                qmp.key(key)
            time.sleep(0.5)
            # Files opens from its icon, the third in the first column of the desktop.
            wait_screen(qmp, dump, lambda s: icon_shown(s, 63, 232), "the desktop's icons are drawn", 20)
            qmp.click(63, 232, times=2)
            left, top, right, bottom = frame("double click opens Files")
            # Smaller by 60 pixels only, so that the rows dragged below still show under the
            # floating bar of the address
            qmp.drag(right - 1, bottom - 1, right - 221, bottom - 61)
            frame("corner drag makes Files smaller",
                  lambda f: f[0] == left and abs(f[2] - right + 220) <= 2 and abs(f[3] - bottom + 60) <= 2)
            time.sleep(1)
            small = frame("Files stays smaller")
            qmp.click(small[0] + 100, small[1] + 12, times=2)
            frame("title double click maximizes", lambda f: f[:3] == (0, 0, 799))
            # between the title capsule and the bar of the address, which floats in the middle
            qmp.click(140, 12, times=2)
            frame("title double click restores", lambda f: near(f, small))
            # Win+arrows walk Files from the left half through the top quarters to the bottom
            # right quarter, and Win+Down from there puts it back.
            for keys, place in (("meta_l+left", (0, 0, 399, 539)), ("meta_l+up", (0, 0, 399, 269)),
                                ("meta_l+right", (400, 0, 799, 269)),
                                ("meta_l+down", (400, 0, 799, 539)),
                                ("meta_l+down", (400, 270, 799, 539))):
                qmp.key(keys)
                frame(f"{keys} snaps Files to {place}", lambda f, place=place: near(f, place))
            qmp.key("meta_l+down")
            frame("Win+Down restores Files", lambda f: near(f, small))
            # Rows of / in Files: twelve folders (BOOT, CD, Music, STORE and Videos among them)
            # fill the small window, so End scrolls to the files, where ATSTART.TXT is copied to
            # the desktop with Ctrl from the fourth row from the end; Home goes back up and Tests, the eleventh, opens. In /Tests,
            # after the four ELF files and GPUBENCH.BIN, HELLO.BIN goes on Start and LEGACY1.BIN is
            # pinned to the taskbar.
            row = lambda index: small[1] + 99 + 20 * index
            qmp.key("end")
            time.sleep(0.8)
            qmp.drag(small[0] + 60, row(7), 600, 450, held="ctrl")  # the fourth row from the end
            qmp.key("home")
            time.sleep(0.8)
            qmp.click(small[0] + 60, row(10), times=2)
            time.sleep(1.5)
            qmp.drag(small[0] + 60, row(7), *START_BUTTON)
            qmp.drag(small[0] + 60, row(9), *TASKBAR_MIDDLE)
            # A new Start folder from the menu of an empty place in the Start panel.
            qmp.key("meta_l")
            wait_screen(qmp, dump, start_shown, "Win key opens the Start panel")
            time.sleep(0.6)
            qmp.click(380, 400, button="right")  # an empty place of the grid
            time.sleep(0.8)
            qmp.click(430, 416)
            time.sleep(0.8)
            for _ in range(10):
                qmp.key("backspace")
            qmp.type("Tools\n")
            time.sleep(0.5)
            qmp.key("esc")
            time.sleep(1)  # the Start panel slides away before the click on its button
            # The Terminal opens from the menu of the Start button; Alt+Tab goes to Files and back.
            open_terminal(qmp)
            output += read_until(process, b"exit to close.\r\n\r\nsytem:/> ")
            console = frame("Terminal has the focus", lambda f: not near(f, small))
            unswitched = qmp.screen(dump)
            qmp.hold("alt", True)
            qmp.key("tab")
            # the card is of glass (or plain with Simple glass): it changes the middle of the screen
            wait_screen(qmp, dump, lambda s: changed_pixels(unswitched, s, (300, 200, 500, 280)) > 300,
                        "Alt+Tab shows the window switcher")
            qmp.hold("alt", False)
            frame("Alt+Tab activates Files", lambda f: near(f, small))
            qmp.hold("alt", True)
            qmp.key("tab")
            qmp.hold("alt", False)
            frame("Alt+Tab returns to the Terminal", lambda f: near(f, console))
            output += terminal("ps")
            taskbar = re.search(r"^ *(\d+) .*/GUI/Core/Taskbar\.bin", output, re.M).group(1)
            output += terminal(f"kill {taskbar}")
            output += terminal("Tests/LEGACY1.BIN")
            output += terminal("Tests/RING.BIN")
            output += terminal("reboot")
            output += terminal("halt")
            output += terminal("net dhcp")
            output += terminal("ping 127.0.0.1 1")
            output += terminal("host localhost")
            output += terminal("fetch 127.0.0.1/x")
            output += terminal("Tests/PROCTEST.BIN gui", timeout=30)
            # Setup from the keyboard: Tab reaches the chosen resolution, Right the next one,
            # Space picks it; Enter keeps it, Esc takes the next one back.
            qmp.type("/GUI/Apps/Setup.bin display\n")
            frame("Setup opens", lambda f: not near(f, console))
            for key in ("tab", "right", "spc"):
                qmp.key(key)
            wait_screen(qmp, dump, lambda s: s[:2] == (1024, 768), "Space picks 1024x768")
            time.sleep(2)
            qmp.key("ret")
            time.sleep(2)
            wait_screen(qmp, dump, lambda s: s[:2] == (1024, 768) and
                        taskbar_shown(s), "Enter keeps 1024x768")
            for key in ("up", "spc"):
                qmp.key(key)
            wait_screen(qmp, dump, lambda s: s[:2] == (800, 600), "Space picks 800x600")
            time.sleep(2)
            qmp.key("esc")
            wait_screen(qmp, dump, lambda s: s[:2] == (1024, 768), "Esc takes 800x600 back")
            qmp.key("spc")
            wait_screen(qmp, dump, lambda s: s[:2] == (800, 600), "Space picks 800x600 again")
            time.sleep(2)
            qmp.key("ret")
            time.sleep(1)
            qmp.key("esc")
            qmp.key("esc")
            output += read_until(process, b"sytem:/> ")
            output += terminal("cat /GUI/START.CFG")
            output += terminal("cat /GUI/PINS.CFG")
            output += terminal("ls /GUI/Desktop")
            output += terminal("cat /GUI/SETUP.CFG")
            output += terminal("cat /GUI/ICONS.CFG")
            # The Internet page of Setup from the keyboard. Tab passes Renew; Down and Space
            # choose a fixed address, which starts as the one from DHCP with its gateway and
            # DNS server; the address becomes 10.0.2.30/24 and Apply saves it. A copy of Setup
            # elsewhere cannot save; Setup itself goes back to DHCP.
            def internet(program, keys):
                qmp.type(f"{program} internet\n")
                frame(f"{program} opens", lambda f: not near(f, console))
                time.sleep(2)
                for key in keys:
                    if key.startswith("type "):
                        qmp.type(key[5:])
                    else:
                        qmp.key(key)
                time.sleep(1)
                qmp.key("esc")
                qmp.key("esc")
                return read_until(process, b"sytem:/> ")

            fixed = ["tab", "tab", "down", "spc", "tab", "spc"] + ["backspace"] * 5 + \
                    ["type 30/24", "tab", "tab", "tab", "tab", "spc"]
            automatic = ["tab", "up", "spc", "tab", "up", "spc", "tab", "spc"]
            output += internet("/GUI/Apps/Setup.bin", fixed)
            text = terminal("cat /Drivers/NETWORK.CFG") + terminal("net")
            require(text, ["the Internet page of Setup", "MODE=STATIC\r\nADDRESS=10.0.2.30/24\r\n"
                           "GATEWAY=10.0.2.2\r\nDNS=10.0.2.3\r\n", "Address   10.0.2.30/24, fixed"])
            output += text + terminal("cp /GUI/Apps/Setup.bin /SETUP2.BIN")
            output += internet("/SETUP2.BIN", automatic)
            text = terminal("cat /Drivers/NETWORK.CFG")
            require(text, ["MODE=STATIC\r\nADDRESS=10.0.2.30/24"])
            output += text + internet("/GUI/Apps/Setup.bin", automatic)
            text = terminal("cat /Drivers/NETWORK.CFG") + terminal("rm /SETUP2.BIN")
            require(text, ["MODE=DHCP\r\nsytem:/> "])
            output += text
            # Drivers from the keyboard: Down four times reaches DRVTEST, Tab its Autostart box
            # and Space turns it on, which takes MANUAL out of DRIVERS.CFG. A copy elsewhere
            # gets no permission; Drivers itself turns it off again.
            def drivers_app(program):
                qmp.type(f"{program}\n")
                frame(f"{program} opens", lambda f: not near(f, console))
                time.sleep(1.5)
                for key in ("down",) * 5 + ("tab", "spc"):
                    qmp.key(key)
                time.sleep(1)
                qmp.key("esc")
                return read_until(process, b"sytem:/> ")

            def drvtest_manual():
                text = terminal("driver")
                row = re.search(r"^DRVTEST [^\r\n]*", text, re.M)
                if not row:
                    raise AssertionError(f"driver does not list DRVTEST:\n{text}")
                return "[manual]" in row.group(0), text

            output += drivers_app("/GUI/Apps/Drivers.bin")
            manual, text = drvtest_manual()
            output += text + terminal("cp /GUI/Apps/Drivers.bin /DRV2.BIN")
            if manual:
                raise AssertionError(f"Drivers did not turn on Autostart of DRVTEST:\n{text}")
            output += drivers_app("/DRV2.BIN")
            manual, text = drvtest_manual()
            if manual:
                raise AssertionError(f"A copy of Drivers changed DRIVERS.CFG:\n{text}")
            output += text + drivers_app("/GUI/Apps/Drivers.bin")
            manual, text = drvtest_manual()
            text += terminal("rm /DRV2.BIN") + terminal("cat /Drivers/DRIVERS.CFG")
            if not manual or "DRVTEST=/Drivers/DRVTEST.DRV PORTS=80 MANUAL\r\n" not in text:
                raise AssertionError(f"Drivers did not turn Autostart of DRVTEST off:\n{text}")
            output += text
            qmp.type("exit\n")
            frame("exit closes the Terminal and Files has the focus", lambda f: near(f, small))
            start_log_out(qmp)
            text = wait_screen(qmp, dump, lambda s: s[:2] == (720, 400), "text mode after exit")
            if not any(pixel(text, x, y) for y in range(16) for x in range(0, 720, 3)):
                raise AssertionError("Text console was not restored after the desktop")
            # The system shell prompts again once the desktop command has returned; the shell,
            # the clock, input, network and CD drivers and mem are left.
            output += read_until(process, b"sytem:/> ")
            output += type_line(process, "mem", "processes: 6\r\nsytem:/> ")
            if free_memory(output) != before:
                raise AssertionError(f"Free memory changed from {before} to "
                                     f"{free_memory(output)} KiB after the desktop:\n{output}")
            return output
        finally:
            process.terminate()
            process.communicate(timeout=5)


def start_session(iso, demo_disk, temporary):
    """Start (README: Start): a sum typed into the search shows its result in the first row,
    where nothing is found for letters that match nothing; Enter copies it and closes Start.
    A program started from the search goes into /GUI/RECENT.CFG, and so does a file Notepad opens
    with Ctrl+O, unless RECENT=OFF."""
    results = []
    for name, lines in (("recent", []), ("no recent", ["RECENT=OFF"])):
        disk = str(Path(temporary) / "start-menu.img")
        shutil.copyfile(demo_disk, disk)
        size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
        body = "".join(line + "\r\n" for line in lines + ["ANIMATIONS=100"]).encode()
        replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
        qmp_path = str(Path(temporary) / "start-qmp.sock")
        dump = str(Path(temporary) / "start-screen.ppm")
        process = start_qemu(iso, disk, qmp_path)
        try:
            read_until(process, b"sytem:/> ", 60)
            qmp = Qmp(qmp_path)
            put_settings(process)
            type_line(process, "rm /GUI/RECENT.CFG")
            process.stdin.write(b"desktop\n")
            process.stdin.flush()
            desk = wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s),
                               f"desktop for Start ({name})", 60)
            time.sleep(2.5)
            desk = qmp.screen(dump)
            first_row = (40, 112, 460, 160)
            if name == "recent":
                qmp.key("meta_l")
                time.sleep(1.5)
                qmp.type("zzqq")
                nothing = wait_stable(qmp, dump, first_row, "Start finds nothing for zzqq", 10)
                for _ in range(4):
                    qmp.key("backspace")
                qmp.type("12*7+1")
                sum_shown = wait_stable(qmp, dump, first_row, "Start works out 12*7+1", 10)
                if changed_pixels(nothing, sum_shown, first_row) < 30:
                    raise AssertionError("Start: no result row for the sum 12*7+1")
                qmp.key("ret")
                closed = wait_stable(qmp, dump, (40, 60, 460, 500), "Start closes after copying the sum", 10)
                if changed_pixels(desk, closed, (40, 60, 460, 500)) > 60:
                    raise AssertionError("Start: Enter on a sum does not close Start")
            qmp.key("meta_l")
            time.sleep(1.5)
            qmp.type("notepad")
            time.sleep(1)
            qmp.key("ret")
            wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, f"Notepad opens from Start ({name})", 15)
            time.sleep(1)
            # a file opened through Notepad's own Open goes to the recent list as well
            qmp.key("ctrl+o")
            time.sleep(1.5)
            qmp.type("/Docs/Guide.txt\n")
            time.sleep(2)
            qmp.key("alt+f4")
            time.sleep(1.5)
            start_log_out(qmp)
            read_until(process, b"sytem:/> ", 30)
            text = type_line(process, "cat /GUI/RECENT.CFG")
            noted = "Notepad" in text
            if noted != (name == "recent") or ("/Docs/Guide.txt" in text) != (name == "recent"):
                raise AssertionError(f"Start ({name}): /GUI/RECENT.CFG holds {text!r}")
            results.append(f"PASS Start {name}: " + ("sum 12*7+1 shown and copied, Notepad and a file it opened noted as recent"
                                                     if noted else "nothing remembered with RECENT=OFF"))
        finally:
            process.kill()
            process.wait()
            Path(disk).unlink(missing_ok=True)
    return "\n".join(results)


def setup_tree_session(iso, demo_disk, temporary):
    """Setup's categories (README: Setup): Down from Display goes through Sound, Region,
    Accessibility and Log into
    Look, which opens with Appearance, Desktop and Taskbar, the page lit in the sidebar. Shift+Tab
    and Space press Restore the defaults of this page, which brings TASKBARCOLORS=DARK back to
    THEME. Narrowed, the page has the window; Esc goes back to the pages of Look (Taskbar lit
    across the window), then to the categories, and closes Setup."""
    disk = str(Path(temporary) / "setup-tree.img")
    shutil.copyfile(demo_disk, disk)
    size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
    body = b"TASKBARCOLORS=DARK\r\n"
    replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
    qmp_path = str(Path(temporary) / "tree-qmp.sock")
    dump = str(Path(temporary) / "tree-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)

    def lit(x, y, description):
        wait_screen(qmp, dump, lambda s: pixel(s, x, y) == DESKTOP_ACCENT, description, 10)

    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        put_settings(process)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for Setup's tree", 60)
        time.sleep(2)
        qmp.key("meta_l")
        time.sleep(1.5)
        qmp.type("setup")
        time.sleep(1)
        qmp.key("ret")
        frame = focused_frame(wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "Setup opens", 15))
        left, top, right, bottom = frame
        row = lambda index: top + 54 + 30 * index
        time.sleep(1.5)
        lit(left + 160, row(1), "Setup starts on Display under System")
        for _ in range(7):  # Sound, Region, Accessibility, Log, then Look's Appearance, Desktop, Taskbar
            qmp.key("down")
            time.sleep(0.5)
        # System, Look, Appearance, Desktop, Taskbar
        lit(left + 160, row(4), "Down seven times opens Look and Taskbar in the sidebar")
        qmp.key("shift+tab")
        time.sleep(0.5)
        qmp.key("spc")
        time.sleep(2)
        qmp.drag(right, (top + bottom) // 2, right - 230, (top + bottom) // 2)
        time.sleep(2.5)
        frame = focused_frame(qmp.screen(dump)) or frame
        left, top, right, bottom = frame
        if right - left > 640:
            raise AssertionError(f"Setup's window was not narrowed: {frame}")
        if pixel(qmp.screen(dump), left + 160, row(4)) == DESKTOP_ACCENT:
            raise AssertionError("Narrow Setup still shows the sidebar beside the page")
        for _ in range(2):  # the first takes the focus off the button
            qmp.key("esc")
            time.sleep(0.8)
        # the back row, Appearance, Desktop, Taskbar: lit across the window
        lit(right - 120, row(3), "Esc shows the pages of Look with Taskbar lit")
        qmp.key("esc")
        time.sleep(0.8)
        wait_screen(qmp, dump, lambda s: pixel(s, right - 120, row(3)) != DESKTOP_ACCENT, "Esc shows the categories", 10)
        qmp.key("esc")
        time.sleep(1.5)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        config = type_line(process, "cat /GUI/SETUP.CFG")
        if "TASKBARCOLORS=THEME" not in config:
            raise AssertionError(f"Restore the defaults of this page left /GUI/SETUP.CFG as {config!r}")
        return ("PASS Setup categories: Down opens Look, the page is lit in the sidebar, Restore the "
                "defaults of this page, narrow Setup goes back with Esc")
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def default_look_session(iso, demo_disk, temporary):
    """The default look (README: Pulpit i ikony): without /GUI/SETUP.CFG, as on a live USB stick that
    never showed the welcome, the desktop has the Light theme on the Silk picture, what the
    welcome offers first: the wallpaper is light and has many colors (not a gradient), the Start
    panel is light and the accent stays blue."""
    disk = str(Path(temporary) / "default-look.img")
    shutil.copyfile(demo_disk, disk)
    qmp_path = str(Path(temporary) / "look-qmp.sock")
    dump = str(Path(temporary) / "look-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)

    def brightness(color):
        return ((color >> 16) + (color >> 8 & 255) + (color & 255)) // 3

    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        type_line(process, "rm /GUI/SETUP.CFG")
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "the desktop in its default look", 60)
        qmp.move(790, 300)
        time.sleep(3)
        screen = qmp.screen(dump)
        wall = [pixel(screen, x, y) for y in range(40, 480, 8) for x in range(300, 640, 8)]
        average = sum(brightness(c) for c in wall) // len(wall)
        if average < 0x90 or len(set(wall)) < 200:
            raise AssertionError(f"Default look: the wallpaper is not Silk (brightness {average}, {len(set(wall))} colors)")
        qmp.key("meta_l")
        time.sleep(2)
        panel = brightness(pixel(qmp.screen(dump), 300, 420))
        if panel < 0xC0:
            raise AssertionError(f"Default look: the Start panel is not light ({panel})")
        qmp.key("esc")
        return "PASS default look: the Light theme on Silk without SETUP.CFG, a light Start, the blue accent"
    finally:
        process.kill()
        process.wait()


def setup_search_session(iso, demo_disk, temporary):
    """Setup (README: Setup): letters typed outside a field search all pages; zzqq finds
    nothing, dark finds the Dark colors, Enter opens Appearance with that choice focused and
    Space picks it, which makes the window dark; Ctrl+Z takes it back and the window is light
    again, and so is the theme saved in /GUI/SETUP.CFG."""
    disk = str(Path(temporary) / "setup-search.img")
    shutil.copyfile(demo_disk, disk)
    qmp_path = str(Path(temporary) / "setup-qmp.sock")
    dump = str(Path(temporary) / "setup-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)

    def settled(area, description):
        last = qmp.screen(dump)
        deadline = time.monotonic() + 15
        while True:
            time.sleep(0.4)
            screen = qmp.screen(dump)
            if changed_pixels(last, screen, area) == 0:
                return screen
            if time.monotonic() > deadline:
                raise AssertionError(f"Desktop check failed: {description}")
            last = screen

    def brightness(screen, area):
        left, top, right, bottom = area
        values = [pixel(screen, x, y) for y in range(top, bottom, 6) for x in range(left, right, 6)]
        return sum((c >> 16) + (c >> 8 & 255) + (c & 255) for c in values) // (3 * len(values))

    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        type_line(process, "rm /GUI/SETUP.CFG")
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for Setup search", 60)
        time.sleep(2)
        qmp.key("meta_l")
        time.sleep(1.5)
        qmp.type("setup")
        time.sleep(1)
        qmp.key("ret")
        frame = focused_frame(wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "Setup opens", 15))
        left, top, right, bottom = frame
        pane = (left + 210, top + 40, right - 10, bottom - 10)
        light = settled(pane, "Setup settles")
        qmp.type("zzqq")
        nothing = settled(pane, "Setup searches for zzqq")
        for _ in range(4):
            qmp.key("backspace")
        qmp.type("dark")
        found = settled(pane, "Setup searches for dark")
        if changed_pixels(nothing, found, pane) < 30 or changed_pixels(light, nothing, pane) < 30:
            raise AssertionError("Setup: the search shows no results for dark")
        qmp.key("ret")
        time.sleep(1)
        qmp.key("spc")
        dark = settled(pane, "Setup with the dark colors")
        if brightness(dark, pane) > brightness(light, pane) - 60:
            raise AssertionError("Setup: the found Dark choice did not make the window dark")
        qmp.key("ctrl+z")
        back = settled(pane, "Setup after Ctrl+Z")
        if brightness(back, pane) < brightness(light, pane) - 30:
            raise AssertionError("Setup: Ctrl+Z did not take the dark colors back")
        qmp.key("alt+f4")
        time.sleep(1.5)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        text = type_line(process, "cat /GUI/SETUP.CFG")
        if "THEME=Dark" in text:
            raise AssertionError(f"Setup: Ctrl+Z left the dark theme saved: {text!r}")
        return "PASS Setup search: dark found, picked from the results and taken back with Ctrl+Z"
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def lock_session(iso, demo_disk, temporary):
    """Lock screen (README: Blokada ekranu): Win+L covers the desktop (no taskbar) and a typed
    letter does not reach the focused Notepad; without accounts a key unlocks and the Notepad
    text is unchanged. With CORNERS=LOCK,... the top left corner locks; a click unlocks."""
    disk = str(Path(temporary) / "lock.img")
    shutil.copyfile(demo_disk, disk)
    size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
    body = b"CORNERS=LOCK,NONE,NONE,NONE\r\n"
    replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
    qmp_path = str(Path(temporary) / "lock-qmp.sock")
    dump = str(Path(temporary) / "lock-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        put_settings(process)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for the lock", 60)
        time.sleep(2)
        qmp.key("meta_l")
        time.sleep(1.5)
        qmp.type("notepad")
        time.sleep(1)
        qmp.key("ret")
        wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "Notepad opens for the lock", 15)
        time.sleep(1)
        qmp.move(400, 300)
        qmp.key("meta_l+l")
        wait_screen(qmp, dump, lambda s: not taskbar_shown(s) and focused_frame(s) is None,
                             "Win+L locks the screen", 10)
        time.sleep(1)
        if taskbar_shown(qmp.screen(dump)):
            raise AssertionError("Lock: the lock screen did not stay")
        qmp.type("q")
        unlocked = wait_screen(qmp, dump, lambda s: taskbar_shown(s) and focused_frame(s) is not None,
                               "the key unlocks the screen", 10)
        # the letter went nowhere: the Notepad text stays empty
        frame = focused_frame(unlocked)
        text_row = (frame[0] + 10, frame[1] + 60, frame[2] - 10, frame[1] + 90)
        qmp.key("ctrl+a")
        time.sleep(0.5)
        selected = qmp.screen(dump)
        if changed_pixels(unlocked, selected, text_row) > 20:
            raise AssertionError("Lock: the key typed on the lock screen reached Notepad")
        qmp.key("alt+f4")
        time.sleep(1.5)
        qmp.move(0, 0)
        wait_screen(qmp, dump, lambda s: not taskbar_shown(s), "the LOCK hot corner locks the screen", 10)
        time.sleep(1)
        qmp.move(400, 300)
        time.sleep(0.3)
        qmp.click(400, 300)
        wait_screen(qmp, dump, taskbar_shown, "a click unlocks the screen", 10)
        return "PASS lock screen: Win+L and the LOCK corner lock, keys stay away from windows, a key or click unlocks"
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def desks_session(iso, demo_disk, temporary):
    """Virtual desktops (README: Pulpity wirtualne): Ctrl+Win+Right leaves Notepad on desktop 1
    (no window, the taskbar without it), Ctrl+Win+Left brings it back; with Shift Notepad goes
    along to desktop 2 and is not on desktop 1 then."""
    disk = str(Path(temporary) / "desks.img")
    shutil.copyfile(demo_disk, disk)
    qmp_path = str(Path(temporary) / "desks-qmp.sock")
    dump = str(Path(temporary) / "desks-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for desktops", 60)
        time.sleep(2)
        qmp.move(790, 300)
        qmp.key("meta_l")
        time.sleep(1.5)
        qmp.type("notepad")
        time.sleep(1)
        qmp.key("ret")
        wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "Notepad opens on desktop 1", 15)
        time.sleep(1.5)
        apps = (215, 552, 515, 590)  # the programs of the taskbar (not the clock)

        def icons(screen):
            # icons differ from the glass of the programs' part, light or dark: its color is taken
            # at its right end, where no icon stands
            base = pixel(screen, 600, 571)
            return sum(1 for y in range(558, 586, 2) for x in range(270, apps[2], 2)
                       if max(abs((pixel(screen, x, y) >> shift & 255) - (base >> shift & 255))
                              for shift in (0, 8, 16)) > 60) > 20
        wait_screen(qmp, dump, icons, "Notepad shows on the taskbar", 15)
        qmp.key("ctrl+meta_l+right")
        wait_screen(qmp, dump, lambda s: focused_frame(s) is None and not icons(s),
                    "desktop 2 has no window and none on the taskbar", 15)
        qmp.key("ctrl+meta_l+left")
        wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "Notepad is back on desktop 1", 15)
        time.sleep(1)
        qmp.key("ctrl+shift+meta_l+right")
        wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "Notepad goes along to desktop 2", 15)
        time.sleep(1.5)
        if focused_frame(qmp.screen(dump)) is None:
            raise AssertionError("Desktops: Notepad did not go along to desktop 2")
        qmp.key("ctrl+meta_l+left")
        wait_screen(qmp, dump, lambda s: focused_frame(s) is None, "desktop 1 is empty now", 15)
        # the window menu sends Notepad on from desktop 2 to desktop 3; the view stays
        qmp.key("ctrl+meta_l+right")
        wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "Notepad is on desktop 2", 15)
        time.sleep(1)
        qmp.key("alt+spc")
        time.sleep(1.5)
        for key in ("up", "up", "ret"):  # Close, then Move to the next desktop
            qmp.key(key)
            time.sleep(0.5)
        wait_screen(qmp, dump, lambda s: focused_frame(s) is None and not icons(s),
                    "the window menu moves Notepad to desktop 3", 15)
        qmp.key("ctrl+meta_l+right")
        wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "Notepad is on desktop 3", 15)
        time.sleep(1)
        # a letter in the window menu: C is only Close, which it chooses at once
        qmp.key("alt+spc")
        time.sleep(1.5)
        qmp.key("c")
        wait_screen(qmp, dump, lambda s: focused_frame(s) is None and not icons(s),
                    "C in the window menu closes Notepad", 15)
        return ("PASS virtual desktops: Ctrl+Win+Left/Right switch, the taskbar follows, with Shift a window "
                "goes along, the window menu moves one (and C closes it)")
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def clips_session(iso, demo_disk, temporary):
    """Clipboard history (README: Historia schowka): Notepad copies "first", then "second";
    Win+V shows the panel, Down and Enter paste the older one: the line then looks the same as
    "first" typed by hand, not as "second"."""
    disk = str(Path(temporary) / "clips.img")
    shutil.copyfile(demo_disk, disk)
    qmp_path = str(Path(temporary) / "clips-qmp.sock")
    dump = str(Path(temporary) / "clips-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for the clipboard", 60)
        time.sleep(2)
        qmp.key("meta_l")
        time.sleep(1.5)
        qmp.type("notepad")
        time.sleep(1)
        qmp.key("ret")
        opened = wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "Notepad opens for the clipboard", 15)
        time.sleep(1)
        frame = focused_frame(opened)
        text_row = (frame[0] + 2, frame[1] + 60, frame[2] - 10, frame[1] + 90)
        qmp.move(790, 300)

        def clear():
            qmp.key("ctrl+a")
            time.sleep(0.3)
            qmp.key("delete")
            time.sleep(0.6)
        for word in ("first", "second"):
            qmp.type(word)
            time.sleep(0.5)
            qmp.key("ctrl+a")
            time.sleep(0.3)
            qmp.key("ctrl+c")
            time.sleep(0.5)
            clear()
        empty = qmp.screen(dump)
        qmp.key("meta_l+v")
        time.sleep(2)
        panel = qmp.screen(dump)
        if changed_pixels(empty, panel, (200, 40, 600, 200)) < 150:
            raise AssertionError("Clipboard history: Win+V shows no panel")
        qmp.key("down")
        time.sleep(0.4)
        qmp.key("ret")
        time.sleep(2)
        pasted = qmp.screen(dump)
        # changed_pixels looks at every 4th pixel: a short word changes about ten of them
        if changed_pixels(empty, pasted, text_row) < 4:
            raise AssertionError("Clipboard history: nothing was pasted")
        clear()
        qmp.type("first")
        time.sleep(1)
        typed = qmp.screen(dump)
        if changed_pixels(pasted, typed, text_row) > 2:
            raise AssertionError("Clipboard history: the pasted text is not the older copy")
        return "PASS clipboard history: Win+V lists the copies, Down and Enter paste the older one"
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def bar_colors_session(iso, demo_disk, temporary):
    """Taskbar colors (README: Pasek zadań): with the default TASKBARCOLORS=THEME the Blue
    theme, whose windows are light, gets a light taskbar; TASKBARCOLORS=DARK, copied into
    /GUI/SETUP.CFG, makes it dark at the next start of the desktop."""
    disk = str(Path(temporary) / "bar.img")
    shutil.copyfile(demo_disk, disk)
    size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
    body = b"TASKBARCOLORS=DARK\r\n"
    replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
    qmp_path = str(Path(temporary) / "bar-qmp.sock")
    dump = str(Path(temporary) / "bar-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)

    def search_ink(screen):
        """The mean brightness of the empty right part of the Search pill"""
        values = [pixel(screen, x, y) for y in range(566, 576, 3) for x in range(170, 230, 4)]
        return sum((c >> 16) + (c >> 8 & 255) + (c & 255) for c in values) // (3 * len(values))

    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        shown = []
        for config in (None, "DARK"):
            if config:
                put_settings(process)
            process.stdin.write(b"desktop\n")
            process.stdin.flush()
            wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for taskbar colors", 60)
            time.sleep(3)
            shown.append(search_ink(qmp.screen(dump)))
            start_log_out(qmp)
            read_until(process, b"sytem:/> ", 30)
        if shown[0] < 150:
            raise AssertionError(f"Taskbar colors: Blue with TASKBARCOLORS=THEME is not light ({shown[0]})")
        if shown[1] > 90:
            raise AssertionError(f"Taskbar colors: TASKBARCOLORS=DARK is not dark ({shown[1]})")
        return f"PASS taskbar colors: light like the Blue theme ({shown[0]}), dark with TASKBARCOLORS=DARK ({shown[1]})"
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def log_session(iso, demo_disk, temporary):
    """The system log (README: Log systemowy): log TEXT adds a line with the time and the
    program's name, the same text once per start; log shows it, /SYSTEM/LOG.TXT keeps it and
    the next start shows it again after its own start line."""
    disk = str(Path(temporary) / "log.img")
    shutil.copyfile(demo_disk, disk)
    try:
        for start in range(2):
            process = start_qemu(iso, disk)
            try:
                read_until(process, b"sytem:/> ", 60)
                if not start:
                    type_line(process, "log Hello from the smoke test")
                    type_line(process, "log Hello from the smoke test")
                    shown = type_line(process, "log")
                    if shown.count("LOG: Hello from the smoke test") != 1 or "system: SYtem started" not in shown:
                        raise AssertionError(f"log does not show the line once:\n{shown}")
                    kept = type_line(process, "cat /SYSTEM/LOG.TXT")
                    if "LOG: Hello from the smoke test" not in kept:
                        raise AssertionError(f"/SYSTEM/LOG.TXT lacks the line:\n{kept}")
                else:
                    type_line(process, "log Second start")
                    shown = type_line(process, "log")
                    if ("LOG: Hello from the smoke test" not in shown or shown.count("system: SYtem started") != 2
                            or shown.index("Hello from") > shown.index("Second start")):
                        raise AssertionError(f"the log of the first start is not kept:\n{shown}")
                process.stdin.write(b"halt\n")
                process.stdin.flush()
                read_until(process, b"System halted.", 30)
            finally:
                process.kill()
                process.wait()
        return "PASS system log: log adds a line once per start, /SYSTEM/LOG.TXT keeps it for the next start"
    finally:
        Path(disk).unlink(missing_ok=True)


def data_files_session(iso, demo_disk, temporary):
    """Data files (README: Pliki danych): a theme in its own file of /GUI/Themes (TEST.CFG is
    the theme TEST, chosen in SETUP.CFG) paints the desktop, while its lines nobody understands
    and a missing /GUI/MODES.CFG only go to the system log; Mint.cfg is there with its long
    name."""
    disk = str(Path(temporary) / "data-files.img")
    shutil.copyfile(demo_disk, disk)
    size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
    # one file for both: SETUP.CFG takes THEME=, the theme takes the colors
    body = (b"THEME=TEST\r\ndesktop_top=C00000 desktop_bottom=C00000 accent=00A000\r\n"
            b"window=GGGGGG\r\nnonsense\r\nWALLPAPER=GRADIENT\r\nACCENT=THEME\r\n")
    replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
    qmp_path = str(Path(temporary) / "data-qmp.sock")
    dump = str(Path(temporary) / "data-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        themes = type_line(process, "ls /GUI/Themes")
        for line in ("cp /Docs/ReadMe.txt /GUI/Themes/TEST.CFG", "rm /GUI/SETUP.CFG", "cp /Docs/ReadMe.txt /GUI/SETUP.CFG",
                     "rm /GUI/MODES.CFG"):
            type_line(process, line)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        # the glass pills take the red in, so the taskbar is found by the theme's green Start button
        red = lambda s: s[:2] == (800, 600) and pixel(s, 400, 60) >> 16 > 0xA0 and \
            pixel(s, 400, 60) >> 8 & 255 < 0x40 and \
            any(pixel(s, x, y) >> 8 & 255 > 0x80 and pixel(s, x, y) >> 16 < 0x40 for x in range(24, 46, 2) for y in range(560, 582, 2))
        wait_screen(qmp, dump, red, "the theme of /GUI/Themes/TEST.CFG paints the desktop red", 60)
        time.sleep(2)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        log = type_line(process, "log")
        expected = ["Mint.cfg" if "Mint.cfg" in themes else "MINT.CFG?",
                    "TEST.CFG line 3: a color is not understood", "TEST.CFG line 4: not understood; skipped",
                    "/GUI/MODES.CFG is missing or cannot be read; the defaults are used"]
        if "Mint.cfg" not in themes:
            raise AssertionError(f"/GUI/Themes lacks Mint.cfg:\n{themes}")
        missing = [text for text in expected[1:] if text not in log]
        if missing or log.count("MODES.CFG is missing") != 1:
            raise AssertionError(f"the log lacks {missing} (or has a line twice):\n{log}")
        return ("PASS data files: a theme of /GUI/Themes paints the desktop, its broken lines and a missing "
                "MODES.CFG go to the log once")
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def shortcuts_session(iso, demo_disk, temporary):
    """Win shortcuts (README: Skróty): /GUI/KEYS.CFG gives Win+K a program with an argument,
    which opens Setup on its Shortcuts page; lines with an unknown action or keys go to the
    log. Restore the defaults of this page (Shift+Tab, Space) writes the usual shortcuts back."""
    disk = str(Path(temporary) / "shortcuts.img")
    shutil.copyfile(demo_disk, disk)
    size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
    body = b"WIN+K=/GUI/Apps/Setup.bin shortcuts\r\nWIN+Q=bogus\r\nWIN+5=desktop\r\n"
    replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
    qmp_path = str(Path(temporary) / "keys-qmp.sock")
    dump = str(Path(temporary) / "keys-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        type_line(process, "rm /GUI/KEYS.CFG")  # the one SYtem brings
        type_line(process, "cp /Docs/ReadMe.txt /GUI/KEYS.CFG")
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for shortcuts", 60)
        time.sleep(2)
        qmp.key("meta_l+k")
        wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "Win+K of KEYS.CFG opens Setup", 20)
        time.sleep(2)
        qmp.key("shift+tab")
        time.sleep(0.5)
        qmp.key("spc")
        time.sleep(2)
        qmp.key("alt+f4")
        time.sleep(1.5)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        keys = type_line(process, "cat /GUI/KEYS.CFG")
        log = type_line(process, "log")
        if "WIN+D=desktop" not in keys or "WIN+K=" in keys:
            raise AssertionError(f"Restore the defaults did not write the usual shortcuts:\n{keys}")
        for text in ("KEYS.CFG line 2: an unknown action", "KEYS.CFG line 3: the keys are not WIN+"):
            if text not in log:
                raise AssertionError(f"the log lacks {text!r}:\n{log}")
        return ("PASS shortcuts: Win+K of /GUI/KEYS.CFG starts Setup on its Shortcuts page, wrong lines go "
                "to the log, Restore the defaults writes the usual ones")
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def system_sounds_session(iso, demo_disk, temporary):
    """System sounds (README: Dźwięki systemowe): with ON=YES in /GUI/SOUNDS.CFG the desktop's
    start plays Start.wav through AC97 (QEMU writes it into a WAV file); a screenshot whose
    sound file is missing stays silent and the log says why, as it does for an unknown event."""
    disk = str(Path(temporary) / "sounds.img")
    wav = Path(temporary) / "sounds.wav"
    shutil.copyfile(demo_disk, disk)
    size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
    body = b"ON=YES\r\nVOLUME=100\r\nscreenshot=Nope.wav\r\nbogus=1\r\n"
    replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
    qmp_path = str(Path(temporary) / "sounds-qmp.sock")
    dump = str(Path(temporary) / "sounds-screen.ppm")
    process = start_qemu(iso, disk, qmp_path, extra=[
        "-audiodev", f"wav,id=sound,out.frequency=48000,path={wav}", "-device", "AC97,audiodev=sound"])
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        type_line(process, "cp /Docs/ReadMe.txt /GUI/SOUNDS.CFG")
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for sounds", 60)
        time.sleep(4)
        qmp.key("meta_l+shift+s")
        time.sleep(4)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        log = type_line(process, "log")
        for text in ("/GUI/Sounds/Nope.wav is missing or cannot be read", "SOUNDS.CFG line 4: an unknown event"):
            if text not in log:
                raise AssertionError(f"the log lacks {text!r}:\n{log}")
    finally:
        process.terminate()
        process.communicate(timeout=5)
        Path(disk).unlink(missing_ok=True)
    data = wav.read_bytes()[44:]
    wav.unlink(missing_ok=True)
    samples = struct.unpack(f"<{len(data) // 2}h", data[:len(data) // 2 * 2])[0::2]
    loud = [i for i, value in enumerate(samples) if abs(value) > 300]
    if not loud:
        raise AssertionError("The start of the desktop played no sound")
    seconds = (loud[-1] - loud[0]) / 48000
    if not 0.8 <= seconds <= 2.0:
        raise AssertionError(f"The start sound lasts {seconds:.2f} s, not about 1.4 s")
    return ("PASS system sounds: Start.wav plays when the desktop starts, a missing sound file and an "
            "unknown event go to the log")


def icon_set_session(iso, demo_disk, temporary):
    """Icon sets (README: Zestawy ikon): one file is both /GUI/SETUP.CFG (ICONSET=Test, then
    ICONS=ON, the desktop's icons shown, which once also named the set) and the set's
    /GUI/Icons/Test/FILES.ICN with a red folder of 16 pixels, so Files draws its folders red;
    the lines FILES.ICN does not understand go to the log. The set also has the colour icon
    BROWSER.SIC of the set Color: the desktop draws the Browser with its pixels."""
    disk = str(Path(temporary) / "icons.img")
    shutil.copyfile(demo_disk, disk)
    size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
    body = (b"ICONSET=Test\r\nICONS=ON\r\nicon folder\r\ncolor R FF0000\r\ncolor Q GGGGGG\r\n" +
            b"|RRRRRRRRRRRRRRRR|\r\n" * 16)
    replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
    qmp_path = str(Path(temporary) / "icons-qmp.sock")
    dump = str(Path(temporary) / "icons-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    red = lambda s: sum(1 for y in range(40, 560, 2) for x in range(0, 800, 2) if pixel(s, x, y) == 0xFF0000)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        type_line(process, "mkdir /GUI/Icons/Test")
        type_line(process, "cp /Docs/ReadMe.txt /GUI/Icons/Test/FILES.ICN")
        type_line(process, "cp /GUI/Icons/Color/BROWSER.SIC /GUI/Icons/Test/BROWSER.SIC")
        put_settings(process)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for icon sets", 60)
        time.sleep(2)
        browser = color_icon_pixels(ROOT / "apps/gui/icons/COLOR/BROWSER.SIC", 32)
        wait_screen(qmp, dump, lambda s: icon_found(s, browser, (0, 0, 240, 120)),
                    "the desktop draws the Browser with BROWSER.SIC of the set", 10)
        qmp.key("meta_l+e")
        wait_screen(qmp, dump, lambda s: red(s) > 150, "Files draws the folders of the Test icon set", 20)
        qmp.key("alt+f4")
        time.sleep(1.5)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        log = type_line(process, "log")
        for text in ("FILES.ICN line 1: not understood", "FILES.ICN line 5: a color is not understood"):
            if text not in log:
                raise AssertionError(f"the log lacks {text!r}:\n{log}")
        return ("PASS icon sets: ICONSET=Test (with ICONS=ON) draws Files' folders from its FILES.ICN and the "
                "Browser from its BROWSER.SIC, broken lines go to the log")
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def crash_session(iso, demo_disk, temporary):
    """The crash window (README: Okno błędu programu): /Tests/WINCRASH.BIN writes to address
    0; the desktop opens Crash.bin with its red sign, Enter (Restart) starts the program again,
    which stops again and brings the window back, Show log opens the system log, and the log
    on the disk has the program's line once. The same log tells the display's write speed
    before and with write-combining (README: Sterownik grafiki Intel, Write-combining)."""
    disk = str(Path(temporary) / "crash.img")
    shutil.copyfile(demo_disk, disk)
    qmp_path = str(Path(temporary) / "crash-qmp.sock")
    dump = str(Path(temporary) / "crash-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    red_sign = lambda s: sum(1 for y in range(0, 540, 2) for x in range(0, 800, 2) if pixel(s, x, y) == 0xE5484D)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for the crash test", 60)
        time.sleep(2)
        qmp.key("meta_l+r")
        time.sleep(2)
        qmp.type("/Tests/WINCRASH.BIN\n")
        wait_screen(qmp, dump, lambda s: red_sign(s) > 150, "the crash window after the program stopped", 30)
        time.sleep(1)
        qmp.key("ret")
        wait_screen(qmp, dump, lambda s: red_sign(s) < 20, "the crash window closing on Restart", 15)
        wait_screen(qmp, dump, lambda s: red_sign(s) > 150, "the crash window again after the restarted program stopped", 30)
        time.sleep(1)
        before = qmp.screen(dump)
        qmp.key("shift+tab")
        time.sleep(0.5)
        qmp.key("spc")
        time.sleep(5)
        after = qmp.screen(dump)
        changed = sum(1 for y in range(0, 540, 4) for x in range(0, 800, 4) if pixel(before, x, y) != pixel(after, x, y))
        if changed < 1500:
            raise AssertionError(f"Show log opens nothing ({changed} sampled pixels changed)")
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        process.stdin.write(b"halt\n")
        process.stdin.flush()
        read_until(process, b"System halted.", 30)
    finally:
        process.kill()
        process.wait()
    try:
        log = read_disk_file(disk, "/SYSTEM/LOG.TXT").decode("utf-8", "replace")
    finally:
        Path(disk).unlink(missing_ok=True)
    lines = [line for line in log.splitlines() if "Crash test" in line and "stopped" in line]
    # the log keeps one line for the same text within a start, so the two stops make one
    if len(lines) != 1:
        raise AssertionError(f"the system log has {len(lines)} lines for the stopped program: {log[-600:]!r}")
    speed = [line for line in log.splitlines() if "Video: Display writes:" in line]
    if not speed or "MB/s write-combining" not in speed[0]:
        raise AssertionError(f"the system log lacks the display's write-combining speed: {speed!r}")
    return "PASS crash window: Restart starts the program again, Show log opens the log, the log line, write-combining"


def undo_recovery_session(iso, demo_disk, temporary):
    """Files undo and Notepad recovery (README: Files, Notatnik). In Files /Docs/ReadMe.txt is
    renamed (F2), moved to the Trash (Delete), brought back (Ctrl+Z), copied and pasted, the copy
    undone into the Trash (Ctrl+Z) and the rename undone (Ctrl+Z): ReadMe.txt is back and the
    Trash holds "Renamed (2).txt". Notepad gets text for a new /Docs/Draft.txt and the session
    ends without saving: /GUI/Recovery keeps the text, and in the next session Notepad offers it
    back for the same file, and saved it is in Draft.txt."""
    disk = str(Path(temporary) / "undo.img")
    shutil.copyfile(demo_disk, disk)
    qmp_path = str(Path(temporary) / "undo-qmp.sock")
    dump = str(Path(temporary) / "undo-screen.ppm")
    original = read_disk_file(disk, "/Docs/ReadMe.txt")

    def desktop(process):
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        qmp = Qmp(qmp_path)
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for undo", 60)
        time.sleep(2)
        return qmp

    def run(qmp, line, wait=4):
        qmp.key("meta_l+r")
        time.sleep(2)
        qmp.type(line + "\n")
        time.sleep(wait)

    process = start_qemu(iso, disk, qmp_path)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = desktop(process)
        run(qmp, "files /Docs/ReadMe.txt")
        qmp.key("f2")
        time.sleep(2)
        qmp.key("end")
        for _ in range(12):  # "ReadMe.txt" goes
            qmp.key("backspace")
        time.sleep(0.3)
        qmp.type("Renamed.txt\n")
        time.sleep(2)
        for key, pause in [("delete", 2), ("ctrl+z", 2), ("ctrl+c", 1), ("ctrl+v", 3), ("ctrl+z", 3), ("ctrl+z", 3)]:
            qmp.key(key)
            time.sleep(pause)
        qmp.key("esc")
        time.sleep(1)
        run(qmp, "notepad /Docs/Draft.txt")
        qmp.type("recovered text 42")
        time.sleep(4)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        process.stdin.write(b"halt\n")
        process.stdin.flush()
        read_until(process, b"System halted.", 30)
    finally:
        process.kill()
        process.wait()
    renamed_back = read_disk_file(disk, "/Docs/ReadMe.txt")
    for gone in ["/Docs/Renamed.txt", "/Docs/Renamed (2).txt"]:
        try:
            read_disk_file(disk, gone)
        except Exception:
            continue
        raise AssertionError(f"{gone} is still there after Ctrl+Z")
    trashed = read_disk_file(disk, "/TRASH/Renamed (2).txt")
    if renamed_back != original or trashed != original:
        raise AssertionError("ReadMe.txt or the copy undone into the Trash changed")
    try:
        draft = read_disk_file(disk, "/Docs/Draft.txt")
    except Exception:
        draft = b""
    if draft:
        raise AssertionError(f"Draft.txt was saved without asking: {draft!r}")

    process = start_qemu(iso, disk, qmp_path)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = desktop(process)
        run(qmp, "notepad /Docs/Draft.txt", 5)
        qmp.key("ret")  # Yes: restore
        time.sleep(2)
        qmp.key("ctrl+s")
        time.sleep(3)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        process.stdin.write(b"halt\n")
        process.stdin.flush()
        read_until(process, b"System halted.", 30)
    finally:
        process.kill()
        process.wait()
    try:
        draft = read_disk_file(disk, "/Docs/Draft.txt")
    finally:
        Path(disk).unlink(missing_ok=True)
    if draft != b"recovered text 42":
        raise AssertionError(f"Draft.txt after the restore holds {draft!r}")
    return ("PASS Files undo (rename, Trash, copy, three Ctrl+Z) and Notepad recovery after the "
            "session ended: the text came back and was saved")


def language_session(iso, demo_disk, temporary):
    """Languages (README: Region i język): with LANGUAGE=de, fr, es or it in /System/REGION.CFG
    a program started then reads /System/Languages/DE.TXT (FR, ES, IT) and speaks that language:
    /BIN/CD.BIN to a missing folder answers in it, and en brings English back."""
    disk = str(Path(temporary) / "language.img")
    shutil.copyfile(demo_disk, disk)
    languages = [("de", "/Docs/ReadMe.txt", "Pfad nicht gefunden."), ("fr", "/Docs/SDK.TXT", "Chemin introuvable."),
                 ("es", "/Docs/WIFI.TXT", "No se encontr"), ("it", "/Docs/PORT64.TXT", "Percorso non trovato."),
                 ("en", "/Docs/Guide.txt", "Path not found.")]
    for code, path, _ in languages:
        size = len(read_disk_file(disk, path))
        body = f"LANGUAGE={code}\r\nKEYBOARD=us\r\nTIMEZONE=UTC\r\n".encode()
        replace_disk_file(disk, path, body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
    process = start_qemu(iso, disk)
    try:
        read_until(process, b"sytem:/> ", 60)
        for code, path, expected in languages:
            type_line(process, "rm /System/REGION.CFG")  # cp does not overwrite
            copied = type_line(process, f"cp {path} /System/REGION.CFG")
            # a new program reads the region; the shell keeps the language it started with
            answer = type_line(process, "/BIN/CD.BIN /NOPE")
            if expected not in answer:
                raise AssertionError(f"LANGUAGE={code}: cd /NOPE answers {answer!r}, not {expected!r} ({copied!r})")
        type_line(process, "halt", "System halted.")
    finally:
        process.kill()
        process.wait()
    check_filesystem(disk)
    Path(disk).unlink(missing_ok=True)
    return "PASS languages: the shell answers in German, French, Spanish and Italian, then English again"


def access_session(iso, demo_disk, temporary):
    """Accessibility (README: Ułatwienia dostępu): with ZOOM=200 and COLORFILTER=INVERT in
    /GUI/SETUP.CFG the desktop starts magnified and inverted; Win+Esc ends the magnifier, so the
    Start button shows in the inverted accent color. Win+= twice is 200% again: the point under
    the pointer stays and one 2n pixels away shows what was n away. Win+- twice gives back the
    picture, Inverted colors in quick settings turns the filter off, Night light there takes
    away blue but not red (COLORFILTER=WARM), and the
    shipped /GUI/KEYS.CFG (with WIN+==zoom-in) leaves nothing in the log."""
    disk = str(Path(temporary) / "access.img")
    shutil.copyfile(demo_disk, disk)
    size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
    body = b"ZOOM=200\r\nCOLORFILTER=INVERT\r\n"
    replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
    qmp_path = str(Path(temporary) / "access-qmp.sock")
    dump = str(Path(temporary) / "access-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        put_settings(process)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        time.sleep(8)  # magnified: the taskbar is out of sight
        if taskbar_shown(inverted(qmp.screen(dump))):
            raise AssertionError("Accessibility: ZOOM=200 does not magnify the desktop at login")
        qmp.key("meta_l+esc")
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(inverted(s)),
                    "Win+Esc ends the magnifier and the inverted Start button shows", 30)
        point = (130, 330)
        qmp.move(*point)
        time.sleep(1.5)
        plain = wait_stable(qmp, dump, (0, 0, 800, 540), "the desktop is still")
        for _ in range(2):
            qmp.key("meta_l+equal")
            time.sleep(0.8)
        time.sleep(1)
        near = qmp.screen(dump)
        if changed_pixels(plain, near, (0, 0, 800, 540)) < 1000:
            raise AssertionError("Accessibility: Win+= does not magnify")
        # the tablet may put the pointer a pixel off, so a pixel may blend its neighbors: each
        # channel lies within those of the 3x3 pixels around the one expected
        checked = wrong = 0
        for dy in range(-120, 0, 4):
            for dx in range(-120, 0, 4):
                checked += 1
                shown = pixel(near, point[0] + dx, point[1] + dy)
                around = [pixel(plain, point[0] + dx // 2 + ox, point[1] + dy // 2 + oy)
                          for oy in (-1, 0, 1) for ox in (-1, 0, 1)]
                if any(not min(c >> shift & 255 for c in around) <= (shown >> shift & 255) <=
                       max(c >> shift & 255 for c in around) for shift in (16, 8, 0)):
                    wrong += 1
        if wrong > checked // 50:
            raise AssertionError(f"Accessibility: 200% does not keep the point under the pointer: "
                                 f"{wrong} of {checked} pixels differ")
        for _ in range(2):
            qmp.key("meta_l+minus")
            time.sleep(0.8)
        wait_screen(qmp, dump, lambda s: changed_pixels(plain, s, (0, 0, 800, 540)) < 40,
                    "Win+- twice gives back the picture", 10)
        # quick settings: the seventh switch, Inverted colors, turns the filter off
        qmp.click(690, 569)
        time.sleep(2)
        for key in ("tab",) * 6 + ("spc",):
            qmp.key(key)
            time.sleep(0.4)
        qmp.key("esc")
        wait_screen(qmp, dump, lambda s: taskbar_shown(s), "Inverted colors in quick settings turns the filter off", 10)
        # the eighth switch, Night light: the same desktop with less blue and the same red
        true_colors = wait_stable(qmp, dump, (0, 0, 800, 540), "the desktop is still in true colors")
        qmp.click(690, 569)
        time.sleep(2)
        for key in ("tab",) * 7 + ("spc",):
            qmp.key(key)
            time.sleep(0.4)
        qmp.key("esc")

        def warm(screen):
            sums = [0, 0, 0]
            for y in range(20, 520, 10):
                for x in range(20, 780, 10):
                    before, after = pixel(true_colors, x, y), pixel(screen, x, y)
                    sums[0] += abs((after >> 16) - (before >> 16))
                    sums[1] += (before & 255) - (after & 255)
                    sums[2] += before & 255
            return sums[0] < 2000 and sums[1] > sums[2] // 4
        wait_screen(qmp, dump, warm, "Night light in quick settings takes away blue and keeps red", 10)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        config = type_line(process, "cat /GUI/SETUP.CFG")
        if "COLORFILTER=WARM" not in config:
            raise AssertionError(f"Accessibility: quick settings left /GUI/SETUP.CFG as {config!r}")
        log = type_line(process, "log")
        if "KEYS.CFG" in log:
            raise AssertionError(f"Accessibility: the shipped KEYS.CFG has lines SYtem does not read:\n{log}")
        return ("PASS accessibility: ZOOM= and COLORFILTER= at login, Win+Esc, Win+= keeps the point under "
                "the pointer at 200%, Win+- gives the picture back, quick settings turn the filter off and on the night light, KEYS.CFG "
                "reads WIN+==")
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def night_session(iso, demo_disk, temporary):
    """Night light in the evening (README: Ułatwienia dostępu): with NIGHTLIGHT=ON from 0 to 24
    o'clock the desktop starts warm although COLORFILTER is NONE, so turning Night light on by
    hand in quick settings changes nothing on the screen; SETUP.CFG then keeps both."""
    disk = str(Path(temporary) / "night.img")
    shutil.copyfile(demo_disk, disk)
    size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
    body = b"NIGHTLIGHT=ON\r\nNIGHTFROM=0\r\nNIGHTTO=24\r\n" + BLUE_LOOK
    replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
    qmp_path = str(Path(temporary) / "night-qmp.sock")
    dump = str(Path(temporary) / "night-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        put_settings(process)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        accent = DESKTOP_ACCENT
        warm_accent = accent & 0xFF0000 | (accent >> 8 & 255) * 232 & 0xFF00 | (accent & 255) * 160 >> 8
        # the desktop's window shows the wallpaper's colours before its icons, never a light flash
        brightest = [0]
        def warm_start(screen):
            if screen[:2] != (800, 600):
                return False
            brightest[0] = max(brightest[0], pixel(screen, 400, 200) >> 16)
            return pixel(screen, 36, 572) == warm_accent
        wait_screen(qmp, dump, warm_start,
                    "the desktop starts with the Start button in the night light's warm accent", 60)
        for _ in range(15):
            brightest[0] = max(brightest[0], pixel(qmp.screen(dump), 400, 200) >> 16)
            time.sleep(0.1)
        if brightest[0] >= 0x80:
            raise AssertionError(f"The desktop flashed light when it started (red {brightest[0]})")
        qmp.move(400, 300)
        # still for 1.5 s: the wallpaper's colours come before its icons and the taskbar's glass
        deadline = time.monotonic() + 30
        automatic = wait_stable(qmp, dump, (0, 0, 800, 540), "the desktop is still")
        while True:
            time.sleep(1.5)
            again = wait_stable(qmp, dump, (0, 0, 800, 600), "the desktop is still")
            if changed_pixels(automatic, again, (0, 0, 800, 600)) == 0:
                break
            if time.monotonic() > deadline:
                raise AssertionError("Desktop check failed: the desktop keeps changing")
            automatic = again
        qmp.click(690, 569)
        time.sleep(2)
        for key in ("tab",) * 7 + ("spc",):
            qmp.key(key)
            time.sleep(0.4)
        qmp.key("esc")
        time.sleep(1)
        qmp.move(400, 300)
        wait_screen(qmp, dump, lambda s: pixel(s, 36, 572) == warm_accent and
                    changed_pixels(automatic, s, (0, 0, 800, 540)) < 40,
                    "Night light by hand looks like the automatic one", 15)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        config = type_line(process, "cat /GUI/SETUP.CFG")
        if "NIGHTLIGHT=ON" not in config or "COLORFILTER=WARM" not in config or "NIGHTTO=24" not in config:
            raise AssertionError(f"Night light: /GUI/SETUP.CFG is {config!r}")
        return "PASS night light: NIGHTLIGHT=ON warms the desktop by itself in its hours, like Night light by hand; no light flash at the start"
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def terminal_clip_session(iso, demo_disk, temporary):
    """Copy and paste in the Terminal (README: Terminal): after clear, echo /PASTEOK prints the
    word at the start of the second line; a double click selects it and Ctrl+Shift+C copies
    it; mkdir and Ctrl+Shift+V make the folder. Twenty lines of mkdir (220 bytes, more than
    the 64 keys a pseudo-terminal holds) shown by cat are selected by dragging and copied and
    pasted through the right button's menu: all twenty folders come. The line history: after
    mkdir /H1 and rmdir /H1, Up twice brings mkdir back and Enter makes /H1 again; Left and
    Down typed before mkdir /H2 put nothing into its line; mkd and Tab give mkdir (/H3)."""
    disk = str(Path(temporary) / "clip.img")
    shutil.copyfile(demo_disk, disk)
    size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
    body = b"".join(b"mkdir /L%02d\r\n" % n for n in range(1, 21))
    replace_disk_file(disk, "/Docs/ReadMe.txt", b"#" + b"-" * (size - len(body) - 3) + b"\r\n" + body)
    qmp_path = str(Path(temporary) / "clip-qmp.sock")
    dump = str(Path(temporary) / "clip-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    try:
        output = read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for the Terminal", 60)
        open_terminal(qmp)
        output += read_until(process, b"exit to close.\r\n\r\nsytem:/> ")
        found = []

        def window(screen):
            found[:] = [focused_frame(screen)]
            return found[0] is not None
        wait_screen(qmp, dump, window, "the Terminal opens", 20)
        for _ in range(50):
            seen = found[0]
            time.sleep(0.2)
            wait_screen(qmp, dump, window, "the Terminal stays", 10)
            if near(found[0], seen, 0):
                break
        left, top = found[0][0] + 1, found[0][1] + 1
        # the cell's middle: the text starts 4 pixels in, below the 30 pixel top row
        cell = lambda column, row: (left + 4 + column * 8 + 4, top + 34 + row * 16 + 8)

        def run(line):
            qmp.type(line + "\n")
            time.sleep(1.5)
        run("clear")
        run("echo /PASTEOK")
        qmp.click(*cell(3, 1), times=2)
        time.sleep(0.5)
        qmp.key("ctrl+shift+c")
        time.sleep(0.5)
        qmp.type("mkdir ")
        qmp.key("ctrl+shift+v")
        time.sleep(1)
        qmp.key("ret")
        time.sleep(1.5)
        # 20 lines of mkdir at the end of ReadMe.txt fill rows 4 to 23 above the prompt (row
        # 24); dragged over and pasted through the menu, all of them run
        run("clear")
        run("cat /Docs/ReadMe.txt")
        qmp.drag(*cell(0, 4), *cell(30, 23))
        time.sleep(0.5)
        qmp.click(*cell(10, 24), button="right")
        time.sleep(1)
        qmp.key("c")  # Copy, by its first letter
        time.sleep(0.5)
        qmp.click(*cell(10, 24), button="right")
        time.sleep(1)
        qmp.key("p")  # Paste
        time.sleep(4)
        qmp.key("ret")  # the last line has no new line of its own
        time.sleep(2)
        run("mkdir /H1")
        run("rmdir /H1")
        qmp.key("up")
        time.sleep(0.3)
        qmp.key("up")
        time.sleep(0.3)
        qmp.key("ret")
        time.sleep(1.5)
        qmp.key("left")
        qmp.key("down")
        run("mkdir /H2")
        qmp.type("mkd")
        qmp.key("tab")  # completes mkdir
        time.sleep(0.5)
        run("/H3")
        run("exit")
        output += read_until(process, b"sytem:/> ", 20)
        start_log_out(qmp)
        output += read_until(process, b"sytem:/> ", 30)
        listing = type_line(process, "ls /")
        if "PASTEOK" not in listing:
            raise AssertionError(f"Terminal: copy and paste made no /PASTEOK:\n{listing}")
        made = [f"L{n:02}" for n in range(1, 21) if f"L{n:02}" in listing]
        if len(made) != 20:
            raise AssertionError(f"Terminal: the long paste made only {made}:\n{listing}")
        if not re.search(r"\bH1\b", listing):
            raise AssertionError(f"Terminal: Up twice and Enter did not run mkdir /H1 again:\n{listing}")
        if not re.search(r"<DIR> H2\r?\n", listing):
            raise AssertionError(f"Terminal: Left and Down went into the line of mkdir /H2:\n{listing}")
        if not re.search(r"<DIR> H3\r?\n", listing):
            raise AssertionError(f"Terminal: Tab did not complete mkd into mkdir:\n{listing}")
        return ("PASS Terminal: a double click and Ctrl+Shift+C copy a word, Ctrl+Shift+V pastes it; 20 dragged "
                "lines paste whole through the menu; Up brings back a line, other keys add nothing, Tab completes")
    finally:
        process.kill()
        process.wait()


def paste_tab_session(iso, demo_disk, temporary):
    """A pasted tab (README: Terminal): mkdir /Doc with a tab after it, typed in Notepad and
    copied, pasted into the Terminal makes /Doc: the tab is a space there, not Tab, which would
    complete /Doc to /Docs/."""
    disk = str(Path(temporary) / "paste-tab.img")
    shutil.copyfile(demo_disk, disk)
    qmp_path = str(Path(temporary) / "paste-tab-qmp.sock")
    dump = str(Path(temporary) / "paste-tab-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for the pasted tab", 60)
        time.sleep(2.5)
        qmp.key("meta_l+r")
        time.sleep(1.5)
        qmp.type("notepad\n")
        wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "Notepad opens", 15)
        time.sleep(1)
        qmp.type("mkdir /Doc")
        qmp.key("tab")
        qmp.key("ctrl+a")
        qmp.key("ctrl+c")
        time.sleep(0.5)
        qmp.key("alt+f4")
        time.sleep(1.5)
        qmp.key("tab")  # from Save to Don't save
        qmp.key("ret")
        time.sleep(1.5)
        open_terminal(qmp)
        read_until(process, b"exit to close.\r\n\r\nsytem:/> ")
        wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "the Terminal opens", 20)
        time.sleep(1)
        qmp.key("ctrl+shift+v")
        time.sleep(1.5)
        qmp.key("ret")
        time.sleep(1.5)
        qmp.type("exit\n")
        time.sleep(1.5)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        listing = type_line(process, "ls /")
        if not re.search(r"<DIR> Doc\r?\n", listing):
            raise AssertionError(f"Terminal: the pasted tab did not stay a space:\n{listing}")
        return "PASS pasted tab: a tab pasted into the Terminal is a space, not Tab"
    finally:
        process.kill()
        process.wait()


def search_sum_session(iso, demo_disk, temporary):
    """Search (README: Pasek zadań): 12*7+1 typed after Win+S is worked out like in Start, and
    Enter copies 85; pasted after mkdir /S in the Terminal it makes /S85."""
    disk = str(Path(temporary) / "search-sum.img")
    shutil.copyfile(demo_disk, disk)
    qmp_path = str(Path(temporary) / "search-sum-qmp.sock")
    dump = str(Path(temporary) / "search-sum-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for the search", 60)
        time.sleep(2.5)
        qmp.key("meta_l+s")
        time.sleep(1.5)
        qmp.type("12*7+1")
        time.sleep(1)
        qmp.key("ret")
        time.sleep(1.5)
        open_terminal(qmp)
        read_until(process, b"exit to close.\r\n\r\nsytem:/> ")
        wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "the Terminal opens", 20)
        time.sleep(1)
        qmp.type("mkdir /S")
        qmp.key("ctrl+shift+v")
        time.sleep(1)
        qmp.key("ret")
        time.sleep(1.5)
        qmp.type("exit\n")
        time.sleep(1.5)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        listing = type_line(process, "ls /")
        if not re.search(r"<DIR> S85\r?\n", listing):
            raise AssertionError(f"Search: Enter on 12*7+1 did not copy 85:\n{listing}")
        return "PASS search: 12*7+1 shows its sum and Enter copies 85"
    finally:
        process.kill()
        process.wait()


def evening_session(iso, demo_disk, temporary):
    """Dark theme in the evening (README: Wygląd): with EVENINGTHEME=DARK and the night light's
    hours from 0 to 24 o'clock, Viewer opens with the dark panel of the Dark theme though THEME
    stays BLUE; with hours that never come (NIGHTFROM=NIGHTTO) it has the light panel of Blue.
    With the usual hours and the clock at 19:58:50 UTC (the zone of the demo disk), Viewer opens
    light and turns dark by itself after 20:00, when the compositor sees the evening begin."""
    results = []
    for always in (True, False, None):
        disk = str(Path(temporary) / "evening.img")
        shutil.copyfile(demo_disk, disk)
        size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
        body = BLUE_LOOK + b"EVENINGTHEME=DARK\r\n" + (b"NIGHTFROM=0\r\nNIGHTTO=24\r\n" if always
                                                       else b"NIGHTFROM=5\r\nNIGHTTO=5\r\n" if always is False
                                                       else b"NIGHTFROM=20\r\nNIGHTTO=7\r\n")
        replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
        qmp_path = str(Path(temporary) / "evening-qmp.sock")
        dump = str(Path(temporary) / "evening-screen.ppm")
        clock = ["-rtc", f"base={time.strftime('%Y-%m-%d', time.gmtime())}T19:58:50"] if always is None else []
        process = start_qemu(iso, disk, qmp_path, clock)
        try:
            read_until(process, b"sytem:/> ", 60)
            qmp = Qmp(qmp_path)
            put_settings(process)
            process.stdin.write(b"desktop\n")
            process.stdin.flush()
            # the Start sign in the accent of the theme shown: Dark's (388BFD) in the evening
            wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and
                        pixel(s, 36, s[1] - 28) == (0x388BFD if always else DESKTOP_ACCENT),
                        "the desktop shows Start in the Dark theme's accent" if always else "desktop for the evening", 60)
            time.sleep(2)
            qmp.key("meta_l+r")
            time.sleep(2)
            qmp.type("/GUI/Apps/Viewer.bin\n")
            qmp.move(qmp.size[0] - 10, qmp.size[1] // 2)
            # the empty text area low in Viewer's first window (68, 52, 669, 453) has the field
            # color of the theme: Dark's 010409, Blue's FFFFFF
            field = 0x010409 if always else 0xFFFFFF
            wait_screen(qmp, dump, lambda s: pixel(s, 368, 430) == field and pixel(s, 120, 430) == field,
                        "Viewer is dark in the evening" if always else "Viewer is light before the evening", 30)
            if always is None:
                wait_screen(qmp, dump, lambda s: pixel(s, 368, 430) == 0x010409 and pixel(s, 120, 430) == 0x010409,
                            "Viewer turns dark by itself after 20:00", 90)
            start_log_out(qmp)
            read_until(process, b"sytem:/> ", 30)
            config = type_line(process, "cat /GUI/SETUP.CFG")
            if "THEME=BLUE" not in config or "EVENINGTHEME=DARK" not in config or "NIGHTFROM=" not in config:
                raise AssertionError(f"Evening theme: /GUI/SETUP.CFG is {config!r}")
            results.append(always)
        finally:
            process.kill()
            process.wait()
            Path(disk).unlink(missing_ok=True)
    return "PASS evening theme: EVENINGTHEME=DARK darkens windows in the night light's hours only, THEME stays"


def flat_session(iso, demo_disk, temporary):
    """The flat taskbar (README: Pasek zadań): with TASKSTYLE=FLAT the bar lies on the screen
    edge, 40 pixels high at 800x600, with the sign of Start in the accent color in its
    square button at the left. Start opens against the bar and the left side of the screen, the
    search (Win+S) against the bar, quick settings against the bar and the right side; Esc
    closes each. SETUP.CFG keeps TASKSTYLE=FLAT."""
    disk = str(Path(temporary) / "flat.img")
    shutil.copyfile(demo_disk, disk)
    size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
    body = b"TASKSTYLE=FLAT\r\n" + BLUE_LOOK
    replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
    qmp_path = str(Path(temporary) / "flat-qmp.sock")
    dump = str(Path(temporary) / "flat-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        put_settings(process)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        # Start's sign in the middle of the 48x40 button at the bottom left: squares of 13
        # pixels 3 apart, the front one (20..32, 576..588) in the accent, the back one see-through
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and pixel(s, 26, 582) == DESKTOP_ACCENT and
                    pixel(s, 30, 586) == DESKTOP_ACCENT and pixel(s, 16, 572) != DESKTOP_ACCENT,
                    "the flat taskbar shows Start's sign at the bottom left", 60)
        qmp.move(400, 300)
        wait_screen(qmp, dump, lambda s: icon_shown(s, 63, 232), "the desktop's icons are drawn", 20)
        plain = wait_stable(qmp, dump, (0, 0, 800, 560), "the desktop is still")
        if taskbar_shown(plain):
            raise AssertionError("Flat taskbar: the round Start button of the floating taskbar shows")

        def opened(points, description):
            wait_screen(qmp, dump, lambda s: all(pixel(s, x, y) != pixel(plain, x, y) for x, y in points),
                        description, 15)
            qmp.key("esc")
            qmp.move(400, 300)  # no label of the taskbar over the desktop
            wait_screen(qmp, dump, lambda s: changed_pixels(plain, s, (0, 0, 800, 560)) < 40,
                        description + ", and Esc closes it", 15)

        qmp.click(24, 580)
        opened([(1, 400), (1, 559), (200, 559), (100, 450)], "Start opens against the bar and the left side")
        qmp.key("meta_l+s")
        opened([(120, 559), (300, 559), (200, 450)], "the search opens against the bar")
        qmp.click(750, 580)
        opened([(798, 559), (798, 450), (700, 500)], "quick settings open against the bar and the right side")
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        config = type_line(process, "cat /GUI/SETUP.CFG")
        if "TASKSTYLE=FLAT" not in config:
            raise AssertionError(f"Flat taskbar: /GUI/SETUP.CFG is {config!r}")
        return "PASS flat taskbar: TASKSTYLE=FLAT, square Start; Start, search and quick settings open against the bar"
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def quick_session(iso, demo_disk, temporary):
    """Quick settings (README: Szybkie ustawienia): a click on the taskbar's clock opens them
    over it; Tab to Do not disturb and Space turn it on (QUIET=ON in /GUI/SETUP.CFG). A
    screenshot then shows no note in the corner, but /GUI/NOTICES.TXT keeps it, and quick
    settings opened again list it (they are taller)."""
    disk = str(Path(temporary) / "quick.img")
    shutil.copyfile(demo_disk, disk)
    qmp_path = str(Path(temporary) / "quick-qmp.sock")
    dump = str(Path(temporary) / "quick-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        type_line(process, "rm /GUI/NOTICES.TXT")
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for quick settings", 60)
        time.sleep(2.5)
        above = (420, 120, 796, 540)
        desk = qmp.screen(dump)
        clock = (690, 569)
        qmp.click(*clock)
        time.sleep(2)
        panel = qmp.screen(dump)
        if changed_pixels(desk, panel, above) < 300:
            raise AssertionError("Quick settings: the clock does not open them")
        for key in ("tab", "tab", "tab", "spc"):
            qmp.key(key)
            time.sleep(0.4)
        time.sleep(1)
        qmp.key("esc")
        # the panel shrinks back into the clock; a busy host may take longer than the animation,
        # so the screen to compare with is one that has stopped changing
        wait_screen(qmp, dump, lambda s: changed_pixels(desk, s, above) <= 60,
                    "Quick settings: Esc closes them", 8)
        quiet = wait_stable(qmp, dump, (420, 120, 796, 596), "Quick settings: closed for good", 8)
        qmp.key("meta_l+shift+s")
        time.sleep(5)
        after = qmp.screen(dump)
        if changed_pixels(quiet, after, (420, 380, 796, 540)) > 60:
            raise AssertionError("Quick settings: a note showed with Do not disturb on")
        qmp.click(*clock)
        time.sleep(2)
        listed = qmp.screen(dump)
        if changed_pixels(panel, listed, above) < 100:
            raise AssertionError("Quick settings: the screenshot's note is not in the list")
        qmp.key("esc")
        time.sleep(1)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        notes = type_line(process, "cat /GUI/NOTICES.TXT")
        config = type_line(process, "cat /GUI/SETUP.CFG")
        if "Screenshot saved" not in notes:
            raise AssertionError(f"Quick settings: /GUI/NOTICES.TXT holds {notes!r}")
        if "QUIET=ON" not in config:
            raise AssertionError("Quick settings: Do not disturb is not in /GUI/SETUP.CFG")
        return "PASS quick settings: the clock opens them, Do not disturb hides the note, NOTICES.TXT and the list keep it"
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def animation_session(iso, demo_disk, temporary):
    """Animations (README: Animacje): with ANIMATIONS=10 (a tenth of the speed) Files opens
    over two seconds, so a moment after the double click its window is on the way (drawn
    without its outline) and later stands in place; Win+Down shrinks it into the taskbar the
    same way; FPS=ON shows the frame counter. Start grows out of its button: soon after the
    click its glass stands above the button while the top of the card is still the desktop,
    and Esc shrinks it back into the button the same way; the desktop menu grows out of the point
    it was opened at and leaves nothing behind when it closes. With ANIMATIONS=0 the window is there
    at once and there is no counter, Settings... of the desktop's menu opens Settings, the Terminal moves when dragged by the middle of its top
    row (nothing of the program's is there), and a broken ANIMATIONS= value gives the normal
    speed while the desktop starts as always."""
    results = []
    for name, lines in (("slow", ["ANIMATIONS=10", "FPS=ON"]), ("off", ["ANIMATIONS=0", "WALLPAPER=/PICTURES/WALLPAPR/HILLS.BMP"]),
                        ("broken", ["ANIMATIONS=fast!", "FPS=maybe"])):
        disk = str(Path(temporary) / f"anim-{name}.img")
        shutil.copyfile(demo_disk, disk)
        size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
        body = "".join(line + "\r\n" for line in lines + ["GLASSSTATS=ON"]).encode()
        replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
        qmp_path = str(Path(temporary) / "anim-qmp.sock")
        dump = str(Path(temporary) / "anim-screen.ppm")
        process = start_qemu(iso, disk, qmp_path)
        try:
            read_until(process, b"sytem:/> ", 60)
            qmp = Qmp(qmp_path)
            put_settings(process)
            process.stdin.write(b"desktop\n")
            process.stdin.flush()
            desk = wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s),
                               f"desktop with {name} animations", 60)
            time.sleep(1.5)
            if name == "slow":
                wait_screen(qmp, dump, fps_shown, "the frame counter shows", 5)
            elif fps_shown(qmp.screen(dump)):
                raise AssertionError(f"{name} animations: a frame counter without FPS=ON")
            desk = qmp.screen(dump)
            middle = (150, 100, 620, 500)  # right of the icons, left of the counter, above the taskbar
            wait_screen(qmp, dump, lambda s: icon_shown(s, 63, 232), "the desktop's icons are drawn", 20)
            qmp.click(63, 232, times=2)  # Files
            moving = None
            if name == "slow":
                time.sleep(0.7)
                moving = qmp.screen(dump)
            shown = wait_screen(qmp, dump, lambda s: focused_frame(s) is not None,
                                f"Files opens with {name} animations", 15 if name == "slow" else 10)
            if moving is not None and (focused_frame(moving) is not None or changed_pixels(desk, moving, middle) < 50
                                       or changed_pixels(shown, moving, middle) < 50):
                raise AssertionError("slow animations: Files is not on its way 0.7 s after the click")
            left, top, right, bottom = focused_frame(shown)
            area = (max(left, 150), max(top, 40), min(right, 620), min(bottom, 500))
            qmp.key("meta_l+down")
            going = None
            if name == "slow":
                time.sleep(0.6)
                going = qmp.screen(dump)
            gone = wait_stable(qmp, dump, area, f"Files is minimized with {name} animations", 15)
            if changed_pixels(shown, gone, area) < 50:
                raise AssertionError(f"{name} animations: Win+Down does not minimize Files")
            if going is not None and (changed_pixels(shown, going, area) < 50 or changed_pixels(gone, going, area) < 50):
                raise AssertionError("slow animations: Files does not shrink on its way to the taskbar")
            if name == "slow":
                check_start_grows(qmp, dump)
                check_menu_grows(qmp, dump)
            if name == "off":
                check_desktop_menu_settings(qmp, dump)
                check_terminal_drag(qmp, dump)
            start_log_out(qmp)
            read_until(process, b"sytem:/> ", 30)
            text = type_line(process, "cat /GUI/GLASS.TXT")
            values = dict(re.findall(r"(\w+)=([\w.]+)", text))
            results.append(f"PASS {name} animations: {values.get('frames')} frames, "
                           f"{values.get('average_ms')} ms on average, worst {values.get('worst_ms')} ms")
            type_line(process, "halt", "System halted.")
        finally:
            process.kill()
            process.wait()
        check_filesystem(disk)
        os.remove(disk)
    return "\n".join(results)
