"""The built-in programs: Notes, Recorder, Player, Viewer, Downloads, Files, Calendar, Clock, Remote access."""

from helpers import *  # noqa: F401,F403
from web import *  # noqa: F401,F403


def notes_session(iso, demo_disk, temporary):
    """Notes (README: Notatki): Win+R notes opens it with a new note, which saves itself; Ctrl+N
    makes a second one, and both are text files of /Docs/Notes after the window closes."""
    disk = str(Path(temporary) / "notes.img")
    shutil.copyfile(demo_disk, disk)
    qmp_path = str(Path(temporary) / "notes-qmp.sock")
    dump = str(Path(temporary) / "notes-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for Notes", 60)
        time.sleep(2)
        qmp.key("meta_l+r")
        time.sleep(2)
        qmp.type("notes\n")
        wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "Notes opens", 20)
        time.sleep(2)
        qmp.type("Shopping list\nmilk\n")
        time.sleep(3)  # a second after the last key it saves itself
        qmp.key("ctrl+n")
        time.sleep(1.5)
        qmp.type("Second note\n")
        time.sleep(1)
        qmp.key("alt+f4")  # closing saves too
        time.sleep(2)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        first = type_line(process, "cat /Docs/Notes/NOTE0001.TXT")
        second = type_line(process, "cat /Docs/Notes/NOTE0002.TXT")
        if "Shopping list" not in first or "milk" not in first or "Second note" not in second:
            raise AssertionError(f"the notes were not saved:\n{first}\n{second}")
        return "PASS Notes: notes save themselves into /Docs/Notes, Ctrl+N makes another, closing saves"
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def record_session(iso, demo_disk, temporary):
    """Screen recording (README: Nagrywanie ekranu): Win+Alt+R starts it and a red dot shows
    beside the clock; Files opens meanwhile; Win+Alt+R again writes
    /Pictures/Recordings/REC0001.SVR, whose frames show the desktop and then Files."""
    disk = str(Path(temporary) / "record.img")
    shutil.copyfile(demo_disk, disk)
    qmp_path = str(Path(temporary) / "record-qmp.sock")
    dump = str(Path(temporary) / "record-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    red_dot = lambda s: sum(1 for y in range(548, 592) for x in range(600, 800) if pixel(s, x, y) == 0xE5484D)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for recording", 60)
        time.sleep(2)
        desk = qmp.screen(dump)
        qmp.key("meta_l+alt+r")
        wait_screen(qmp, dump, lambda s: red_dot(s) > 20, "a red dot beside the clock while recording", 10)
        time.sleep(1.5)
        qmp.key("meta_l+e")
        time.sleep(3)
        qmp.key("meta_l+alt+r")
        time.sleep(6)
        if red_dot(qmp.screen(dump)) > 0:
            raise AssertionError("the red dot stays after the recording stopped")
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        process.stdin.write(b"halt\n")
        process.stdin.flush()
        read_until(process, b"System halted.", 30)
    finally:
        process.kill()
        process.wait()
    try:
        width, height, frames = svr_frames(read_disk_file(disk, "/Pictures/Recordings/REC0001.SVR"))
    finally:
        Path(disk).unlink(missing_ok=True)
    if (width, height) != (800, 600) or len(frames) < 20:
        raise AssertionError(f"the recording is {width}x{height} with {len(frames)} frames")
    first, last = frames[0], frames[-1]
    if first[60 * 800 + 400] != pixel(desk, 400, 60):
        raise AssertionError("the first frame is not the desktop")
    changed = sum(1 for a, b in zip(first, last) if a != b)
    if changed < 20000:
        raise AssertionError(f"Files does not show in the last frame ({changed} pixels changed)")
    return f"PASS screen recording: Win+Alt+R records {len(frames)} frames into REC0001.SVR with the red dot"


def player_session(iso, demo_disk, temporary):
    """The Player (README: Odtwarzacz): /Music/Demo.mp3 plays through AC97 with the melody's first
    note, A at 440 Hz, decoded by lib/mp3.c; the playlist marks it and Page Down goes to the next
    file of the folder; F makes the window fullscreen without the taskbar and Esc brings both
    back; /Videos/Sample.mp4 shows its pictures through the media process."""
    disk = str(Path(temporary) / "player.img")
    wav = Path(temporary) / "player.wav"
    shutil.copyfile(demo_disk, disk)
    qmp_path = str(Path(temporary) / "player-qmp.sock")
    dump = str(Path(temporary) / "player-screen.ppm")
    process = start_qemu(iso, disk, qmp_path, extra=[
        "-audiodev", f"wav,id=sound,out.frequency=48000,path={wav}", "-device", "AC97,audiodev=sound"])
    accent_rows = lambda s, x0, x1, y0, y1: sorted({y for y in range(y0 + 6, y1 - 72, 2) for x in range(x0, x1, 40)
                                                    if pixel(s, x, y) == DESKTOP_ACCENT})
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for the Player", 60)
        time.sleep(2)
        qmp.key("meta_l+r")
        time.sleep(2)
        qmp.type("player /Music/Demo.mp3\n")
        wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, "the Player opens", 20)
        time.sleep(5)
        screen = qmp.screen(dump)
        x0, y0, x1, y1 = focused_frame(screen)
        rows = accent_rows(screen, x1 - 220, x1 - 20, y0, y1)
        if not rows:
            raise AssertionError("the playlist marks no file")
        qmp.key("pgdn")
        time.sleep(3)
        moved = accent_rows(qmp.screen(dump), x1 - 220, x1 - 20, y0, y1)
        if not moved or min(moved) <= min(rows):
            raise AssertionError(f"Page Down does not go to the next file ({rows[:3]} -> {moved[:3]})")
        # Start.wav is the last of /Music: without Repeat the list ends there, R (Repeat all)
        # makes Page Down go round to the first, and R twice more turns Repeat off again
        qmp.key("pgdn")
        time.sleep(2)
        stays = accent_rows(qmp.screen(dump), x1 - 220, x1 - 20, y0, y1)
        if not stays or min(stays) != min(moved):
            raise AssertionError(f"Page Down at the last file moved without Repeat ({moved[:3]} -> {stays[:3]})")
        qmp.key("r")
        time.sleep(1)
        qmp.key("pgdn")
        time.sleep(3)
        round_rows = accent_rows(qmp.screen(dump), x1 - 220, x1 - 20, y0, y1)
        if not round_rows or min(round_rows) != min(rows):
            raise AssertionError(f"with Repeat all Page Down does not go round to the first file ({round_rows[:3]})")
        qmp.key("r")
        time.sleep(0.5)
        qmp.key("r")
        time.sleep(1)
        qmp.key("f")
        wait_screen(qmp, dump, lambda s: not taskbar_shown(s), "fullscreen hides the taskbar", 10)
        qmp.key("esc")
        wait_screen(qmp, dump, lambda s: taskbar_shown(s) and focused_frame(s) is not None,
                    "Esc leaves fullscreen", 10)
        qmp.key("alt+f4")
        time.sleep(2)
        qmp.key("meta_l+r")
        time.sleep(2)
        qmp.type("player /Videos/Sample.mp4\n")
        # the Player's own window, not the Run box still fading out, and the video's picture
        # inside it (the blue wallpaper around looks much like the video's last picture)
        player = lambda s: (lambda f: f if f and f[2] - f[0] >= 500 and f[3] - f[1] >= 300 else None)(focused_frame(s))
        wait_screen(qmp, dump, lambda s: player(s) is not None, "the Player opens the video", 20)
        shows = lambda s: (lambda f: f is not None and
                           sum(1 for y in range(f[1] + 40, f[3] - 60, 6) for x in range(f[0] + 10, f[2] - 240, 6)
                               if abs((pixel(s, x, y) >> 16) - (VIDEO_LAST >> 16)) < 40 and
                               abs((pixel(s, x, y) & 0xFF) - (VIDEO_LAST & 0xFF)) < 40) > 30)(player(s))
        # a few seconds: a Player that repaints its window every tick before the first picture
        # starves the media process, which then needs half a minute or more
        wait_screen(qmp, dump, shows, "the video's last picture", 20)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
    finally:
        process.terminate()
        process.communicate(timeout=5)
        Path(disk).unlink(missing_ok=True)
    data = wav.read_bytes()[44:]
    wav.unlink(missing_ok=True)
    samples = struct.unpack(f"<{len(data) // 2}h", data[:len(data) // 2 * 2])[0::2]
    loud = [i for i, value in enumerate(samples) if abs(value) > 1000]
    if not loud:
        raise AssertionError("the Player played no sound")
    first_note = samples[loud[0] + 2400:loud[0] + 2400 + 9600]
    a, other = tone_power(first_note, 48000, 440), max(tone_power(first_note, 48000, f) for f in (330, 392, 523, 587))
    if a < 8 * other:
        raise AssertionError(f"the first note is not A 440 Hz ({a:.3g} against {other:.3g})")
    return "PASS Player: Demo.mp3 plays A 440 Hz, the playlist steps on and goes round with Repeat, fullscreen hides the taskbar, MP4 shows"


def viewer_session(iso, demo_disk, temporary):
    """Viewer (README: Viewer) with a picture: Right goes to the next picture of the folder by
    name (CITY, then Dunes), Left back; R turns it a quarter, so the turned wallpaper fits as a
    narrow column with the window's panel beside it; 1 shows every pixel, so the picture fills
    the window, and 0 fits it again. F5 starts a slideshow, which goes on to Dunes by itself
    until Esc. A PNG made here (red and blue halves below a see-through
    band) opens too: the band shows the light checkerboard."""
    disk = str(Path(temporary) / "viewer.img")
    shutil.copyfile(demo_disk, disk)
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    rows = [b"\0" + (b"\x10\x20\x30\x00" * 160 if y < 40 else b"\xdc\x1e\x1e\xff" * 80 + b"\x1e\x3c\xdc\xff" * 80)
            for y in range(120)]
    png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 160, 120, 8, 6, 0, 0, 0)) +
           chunk(b"IDAT", zlib.compress(b"".join(rows))) + chunk(b"IEND", b""))
    size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
    replace_disk_file(disk, "/Docs/ReadMe.txt", png + b"\0" * (size - len(png)))
    qmp_path = str(Path(temporary) / "viewer-qmp.sock")
    dump = str(Path(temporary) / "viewer-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        type_line(process, "cp /Docs/ReadMe.txt /Pictures/TEST.PNG")
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for Viewer", 60)
        time.sleep(2)
        qmp.key("meta_l+r")
        time.sleep(2)
        qmp.type("/GUI/Apps/Viewer.bin /PICTURES/WALLPAPR/CITY.BMP\n")
        qmp.move(qmp.size[0] - 10, qmp.size[1] // 2)
        found = []

        def window(screen):
            found[:] = [focused_frame(screen)]
            return found[0] is not None and found[0][2] - found[0][0] > 400
        wait_screen(qmp, dump, window, "Viewer opens", 30)
        # the window grows as it opens: its frame counts once two looks agree
        for _ in range(50):
            seen = found[0]
            time.sleep(0.2)
            wait_screen(qmp, dump, window, "Viewer stays open", 10)
            if near(found[0], seen, 0):
                break
        left, top, right, bottom = found[0]
        middle = ((left + right) // 2, (top + bottom) // 2 + 12)
        side = (left + (right - left) // 4, (top + bottom) // 2 + 12)  # inside the picture, beside it once turned

        def orange(color):
            r, g, b = color >> 16 & 255, color >> 8 & 255, color & 255
            return r > 150 and r > g + 25 > b + 25

        def dark(color):
            return sum(color.to_bytes(3, "big")) < 240

        def look(keys, description, condition):
            for key in keys:
                qmp.key(key)
                time.sleep(0.3)
            qmp.move(qmp.size[0] - 10, qmp.size[1] // 2)
            wait_screen(qmp, dump, condition, description, 20)
        look([], "CITY shows dark", lambda s: dark(pixel(s, *middle)))
        look(["right"], "Right shows Dunes, orange", lambda s: orange(pixel(s, *middle)) and orange(pixel(s, *side)))
        look(["r"], "R turns Dunes into a narrow column", lambda s: orange(pixel(s, *middle)) and
             not orange(pixel(s, *side)) and not dark(pixel(s, *side)))
        look(["1"], "1 shows every pixel, filling the window", lambda s: orange(pixel(s, *side)))
        look(["0"], "0 fits the turned picture again", lambda s: not orange(pixel(s, *side)))
        look(["left"], "Left goes back to CITY", lambda s: dark(pixel(s, *middle)))
        # F5: the slideshow goes on to Dunes by itself within 4 s; Esc ends it, so it stays
        look(["f5"], "the slideshow shows Dunes after 4 s", lambda s: orange(pixel(s, *middle)))
        qmp.key("esc")
        time.sleep(1)
        before_wait = qmp.screen(dump)
        time.sleep(5.5)
        if changed_pixels(before_wait, qmp.screen(dump), (middle[0] - 100, middle[1] - 60, middle[0] + 100, middle[1] + 60)) > 20:
            raise AssertionError("Viewer: Esc does not end the slideshow")
        qmp.key("esc")
        time.sleep(1.5)
        qmp.key("meta_l+r")
        time.sleep(2)
        qmp.type("/GUI/Apps/Viewer.bin /Pictures/TEST.PNG\n")
        x, y = middle

        def near_color(color, wanted):
            return all(abs((color >> s & 255) - (wanted >> s & 255)) <= 24 for s in (0, 8, 16))
        look([], "the PNG shows its red and blue halves and a light band",
             lambda s: near_color(pixel(s, x - 40, y + 25), 0xDC1E1E) and near_color(pixel(s, x + 40, y + 25), 0x1E3CDC)
             and sum(pixel(s, x, y - 45).to_bytes(3, "big")) > 650)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        process.stdin.write(b"halt\n")
        process.stdin.flush()
        read_until(process, b"System halted.", 30)
        return "PASS Viewer: Right and Left go through a folder's pictures, R turns, 1 and 0 zoom, F5 slideshow; a PNG opens"
    finally:
        process.kill()
        process.wait()


def downloads_session(iso, demo_disk, temporary):
    """Downloads (README: Pobieranie): started with an address, Downloads.bin gets the file in
    pieces asked for with Range; Space pauses it (no more requests come), Space again resumes
    it from the byte it reached instead of the start, and the file lands in /Downloads under the
    name of Content-Disposition, the same as on the server, with a DONE line in
    /GUI/DOWNLOADS.CFG."""
    disk = str(Path(temporary) / "downloads.img")
    shutil.copyfile(demo_disk, disk)
    qmp_path = str(Path(temporary) / "downloads-qmp.sock")
    dump = str(Path(temporary) / "downloads-screen.ppm")
    web_port, _, stop_servers = start_test_servers()
    TestWebHandler.ranges = []
    process = start_qemu(iso, disk, qmp_path)
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for downloads", 60)
        time.sleep(2)
        qmp.key("meta_l+r")
        time.sleep(2)
        qmp.type(f"downloads http://10.0.2.2:{web_port}/ranged.bin\n")
        deadline = time.time() + 60
        while len(TestWebHandler.ranges) < 2 and time.time() < deadline:
            time.sleep(0.1)
        if len(TestWebHandler.ranges) < 2:
            raise AssertionError(f"Downloads asks for no pieces ({TestWebHandler.ranges})")
        qmp.key("spc")
        time.sleep(3)
        paused = len(TestWebHandler.ranges)
        time.sleep(3)
        if len(TestWebHandler.ranges) != paused:
            raise AssertionError(f"pieces are still asked for after Space paused the download: {TestWebHandler.ranges}")
        qmp.key("spc")
        deadline = time.time() + 90
        while time.time() < deadline and not any(end >= len(TEST_RANGED) - 1 for _, end in TestWebHandler.ranges):
            time.sleep(0.2)
        time.sleep(4)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        process.stdin.write(b"halt\n")
        process.stdin.flush()
        read_until(process, b"System halted.", 30)
    finally:
        process.kill()
        process.wait()
        stop_servers()
    ranges = TestWebHandler.ranges
    try:
        if ranges[paused][0] == 0 or ranges[paused][0] != ranges[paused - 1][1] + 1:
            raise AssertionError(f"the resumed download does not go on where it stopped: {ranges}")
        saved = read_disk_file(disk, "/Downloads/Report 2026.bin")
        listed = read_disk_file(disk, "/GUI/DOWNLOADS.CFG").decode("utf-8", "replace")
    finally:
        Path(disk).unlink(missing_ok=True)
    if saved != TEST_RANGED:
        raise AssertionError(f"the downloaded file has {len(saved)} bytes, not the server's {len(TEST_RANGED)}")
    line = f"DONE\t{len(TEST_RANGED)}\t{len(TEST_RANGED)}\t/Downloads/Report 2026.bin\t"
    if line not in listed:
        raise AssertionError(f"DOWNLOADS.CFG has no DONE line for the file: {listed!r}")
    return (f"PASS Downloads: {len(ranges)} Range pieces, paused after {paused} and resumed at byte "
            f"{ranges[paused][0]}, Report 2026.bin in /Downloads and DOWNLOADS.CFG")


def files_browse_session(iso, demo_disk, temporary):
    """Files (README: Files): the button at the end of the bar turns the list into a grid in
    which BMP pictures show small copies of themselves; typing in Search finds the names below
    the folder a moment after the last key, and a part of the path opens its folder."""
    disk = str(Path(temporary) / "files-browse.img")
    shutil.copyfile(demo_disk, disk)
    qmp_path = str(Path(temporary) / "browse-qmp.sock")
    dump = str(Path(temporary) / "browse-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)

    def colors(screen, box):
        left, top, right, bottom = box
        return len({pixel(screen, x, y) for y in range(top, bottom, 2) for x in range(left, right, 2)})

    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for Files", 60)
        open_terminal(qmp)
        time.sleep(2)
        qmp.type("/GUI/Apps/Files.bin /PICTURES/WALLPAPR\n")
        time.sleep(1)
        shown = wait_screen(qmp, dump, lambda s: focused_frame(s) is not None and colors(s, (300, 160, 560, 400)) > 8,
                            "Files lists the wallpapers", 30)
        left, top, right, bottom = focused_frame(shown)
        first_cell = (left + 272, top + 90, left + 330, top + 130)  # the cell after ..
        qmp.click(right - 24, top + 44)  # the view button at the end of the bar
        grid = wait_screen(qmp, dump, lambda s: colors(s, first_cell) > 40, "a picture shows itself in the grid", 20)
        second_row = (left + 150, top + 160, right - 30, top + 220)
        before = colors(grid, second_row)
        qmp.click(right - 120, top + 44)  # Search
        qmp.type("hi")
        if before < 20:
            raise AssertionError("Files: the grid of the wallpapers has no second row")
        # one look with both: the list is empty for a moment while the search runs
        found = (left + 150, top + 90, left + 250, top + 130)
        wait_screen(qmp, dump, lambda s: colors(s, second_row) < 6 and colors(s, found) >= 20,
                    "Search leaves Hills.bmp alone", 20)
        qmp.click(left + 175, top + 44)  # PICTURES in the path
        wait_screen(qmp, dump, lambda s: colors(s, first_cell) < 20, "a part of the path opens its folder", 20)
        qmp.key("alt+f4")
        time.sleep(1)
        qmp.key("alt+f4")
        time.sleep(1)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        type_line(process, "halt", "System halted.")
    finally:
        process.kill()
        process.wait()
    check_filesystem(disk)
    Path(disk).unlink(missing_ok=True)
    return "PASS Files: grid with picture thumbnails, Search after typing, a part of the path opens its folder"


def calendar_note_session(iso, demo_disk, temporary):
    """Calendar reminders (README: Calendar): with the clock at 2027-03-14 12:00 UTC and a note
    for that day in /GUI/CALENDAR.CFG, the desktop shows it once as a note (kept in
    /GUI/NOTICES.TXT), and not a note of another day; with REMIND=0 nothing is shown."""
    results = []
    for remind in (True, False):
        disk = str(Path(temporary) / "calendar-note.img")
        shutil.copyfile(demo_disk, disk)
        size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
        body = (b"MONDAY=1\nWEEKS=1\n" + (b"" if remind else b"REMIND=0\n") +
                b"20270313=Yesterday's note\n20270314=Dentist at 15:30\n")
        replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 2) + b"\n")
        qmp_path = str(Path(temporary) / "calendar-qmp.sock")
        dump = str(Path(temporary) / "calendar-screen.ppm")
        process = start_qemu(iso, disk, qmp_path, ["-rtc", "base=2027-03-14T12:00:00"])
        try:
            read_until(process, b"sytem:/> ", 60)
            qmp = Qmp(qmp_path)
            type_line(process, "cp /Docs/ReadMe.txt /GUI/CALENDAR.CFG")
            type_line(process, "rm /GUI/NOTICES.TXT")
            process.stdin.write(b"desktop\n")
            process.stdin.flush()
            wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for the calendar", 60)
            time.sleep(4)
            start_log_out(qmp)
            read_until(process, b"sytem:/> ", 30)
            try:
                notes = read_disk_file(disk, "/GUI/NOTICES.TXT").decode("utf-8", "replace")
            except Exception:
                notes = ""
            count = notes.count("Calendar\tDentist at 15:30")
            if count != (1 if remind else 0) or "Yesterday" in notes:
                raise AssertionError(f"Calendar (remind {remind}): the notes are {notes!r}")
            results.append("PASS calendar: " + ("today's note shown once" if remind else "REMIND=0 shows nothing"))
        finally:
            process.kill()
            process.wait()
    return "\n".join(results)


def alarm_session(iso, demo_disk, temporary):
    """The Clock's alarm (README: Clock): with ALARM=1 at 07:00 in /GUI/CLOCK.CFG and the clock
    at 06:59:40 UTC, the desktop rings it as a note (Alarm, 07:00 in /GUI/NOTICES.TXT) though
    the Clock is closed; with ALARM=0 it stays quiet, and with the Clock open the Clock rings it
    alone (no note)."""
    results = []
    for on, clock in ((True, False), (False, False), (True, True)):
        disk = str(Path(temporary) / "alarm.img")
        shutil.copyfile(demo_disk, disk)
        size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
        body = b"ANALOG=1\nALARM=" + (b"1" if on else b"0") + b"\nALARM_HOUR=7\nALARM_MINUTE=0\n"
        replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 2) + b"\n")
        qmp_path = str(Path(temporary) / "alarm-qmp.sock")
        dump = str(Path(temporary) / "alarm-screen.ppm")
        started = time.time()
        process = start_qemu(iso, disk, qmp_path, ["-rtc", "base=2027-03-15T06:59:40"])
        try:
            read_until(process, b"sytem:/> ", 60)
            qmp = Qmp(qmp_path)
            type_line(process, "cp /Docs/ReadMe.txt /GUI/CLOCK.CFG")
            type_line(process, "rm /GUI/NOTICES.TXT")
            process.stdin.write(b"desktop\n")
            process.stdin.flush()
            wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for the alarm", 60)
            if clock:
                qmp.key("meta_l+r")
                time.sleep(1.5)
                qmp.type("/GUI/Apps/Clock.bin\n")
            # the guest's clock started at 06:59:40: 45 s later it is past 07:00:20, and the
            # desktop looks every 10 s
            time.sleep(max(0.0, started + 45 - time.time()))
            start_log_out(qmp)
            read_until(process, b"sytem:/> ", 30)
            try:
                notes = read_disk_file(disk, "/GUI/NOTICES.TXT").decode("utf-8", "replace")
            except Exception:
                notes = ""
            if notes.count("Alarm\t07:00") != (1 if on and not clock else 0):
                raise AssertionError(f"Alarm (on {on}, Clock open {clock}): the notes are {notes!r}")
            results.append("PASS alarm: " + ("the open Clock rings it alone" if clock else
                                             "rings at 07:00 with the Clock closed" if on else "ALARM=0 stays quiet"))
        finally:
            process.kill()
            process.wait()
    return "\n".join(results)


def remote_session(iso, demo_disk, temporary):
    """Remote access (README: Zdalny dostęp): with REMOTE=ON and CODE=314159 in /GUI/REMOTE.CFG
    the session starts /GUI/Core/Remote.bin, and tools/remote.py connects through QEMU's port
    forwarding. A wrong code is refused; with the right one the screen it sends is the screen,
    a command of its shell makes a folder, a file goes there and back unchanged, Win+R with
    typed text runs a program, and a second connection is turned away. Its window's End remote
    access button ends it: the port closes and SETUP.CFG has REMOTE=OFF."""
    sys.path.insert(0, str(ROOT / "tools"))
    from remote import Remote
    disk = str(Path(temporary) / "remote.img")
    shutil.copyfile(demo_disk, disk)
    for path, body in (("/Docs/ReadMe.txt", b"REMOTE=ON\r\n"), ("/Docs/Guide.txt", b"CODE=314159\r\n")):
        size = len(read_disk_file(disk, path))
        replace_disk_file(disk, path, body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    qmp_path = str(Path(temporary) / "remote-qmp.sock")
    dump = str(Path(temporary) / "remote-screen.ppm")
    process = start_qemu(iso, disk, qmp_path,
                         nic=("-nic", f"user,model=e1000,hostfwd=tcp:127.0.0.1:{port}-:7070"))
    address = f"127.0.0.1:{port}"
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        type_line(process, "cp /Docs/ReadMe.txt /GUI/SETUP.CFG")
        type_line(process, "cp /Docs/Guide.txt /GUI/REMOTE.CFG")
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop with remote access", 60)
        deadline = time.monotonic() + 30
        while True:
            try:
                Remote(address, "000000")
                raise AssertionError("Remote access: a wrong code was taken")
            except RuntimeError as error:
                if "wrong code" not in str(error):
                    raise AssertionError(f"Remote access: a wrong code got {error}")
                break
            except (ConnectionError, OSError):
                if time.monotonic() > deadline:
                    raise AssertionError("Remote access: nothing listens on port 7070")
                time.sleep(1)
        remote = Remote(address, "314159")
        # the screen it sends is the screen
        shot = str(Path(temporary) / "remote-shot.ppm")
        qmp.move(790, 590)
        time.sleep(1)
        remote.shot(shot)
        sent = Path(shot).read_bytes()
        sent = sent[sent.index(b"255\n") + 4:]
        width, height, screen = qmp.screen(dump)
        differ = sum(1 for i in range(0, len(screen), 3) if max(abs(screen[i + k] - sent[i + k]) for k in range(3)) > 8)
        if (remote.width, remote.height) != (width, height) or differ > width * height // 500:
            raise AssertionError(f"Remote access: the screen sent differs in {differ} pixels")
        # a command, a file there and back
        remote.run("mkdir /RM")
        payload = bytes(random.Random(7).getrandbits(8) for _ in range(100000))
        remote.ask(f"PUT /RM/data.bin {len(payload)}", payload)
        (size,) = remote.ask("GET /RM/data.bin")
        if remote.exactly(size) != payload:
            raise AssertionError("Remote access: the file came back different")
        # keys and typed text: Win+R runs mkdir
        remote.key(ord("r"), 8)
        time.sleep(2)
        data = "/BIN/MKDIR.BIN /TX".encode()
        remote.ask(f"TEXT {len(data)}", data)
        remote.key(10)
        time.sleep(3)
        data = b"ls /"
        unfinished, size = remote.ask(f"RUN {len(data)}", data)
        listing = remote.exactly(size).decode("utf-8", "replace")
        if unfinished or "RM" not in listing or "TX" not in listing:
            raise AssertionError(f"Remote access: ls / after mkdir and Win+R shows\n{listing}")
        # one at a time
        try:
            Remote(address, "314159")
            raise AssertionError("Remote access: a second connection was taken")
        except RuntimeError as error:
            if "busy" not in str(error):
                raise AssertionError(f"Remote access: a second connection got {error}")
        # End remote access, the button of its window, from the remote side
        remote.key(27)  # Win+R's program window away first
        time.sleep(1)
        remote.shot(shot)
        frame = remote.frame
        def blue(x, y):
            o = (y * remote.width + x) * 3
            return frame[o] < 80 and 100 < frame[o + 1] < 160 and frame[o + 2] > 220
        button = None  # a wide blue bar, 12 pixels thick at least: not a window's edge
        for y in range(0, remote.height - 14, 2):
            run = 0
            for x in range(remote.width):
                run = run + 1 if blue(x, y) else 0
                if run >= 120 and blue(x - 60, y + 12):
                    button = (x - 60, y + 8)
                    break
            if button:
                break
        if not button:
            raise AssertionError("Remote access: the End remote access button is not on the screen")
        remote.mouse(*button)
        remote.mouse(*button, 1)
        time.sleep(0.1)
        try:
            remote.mouse(*button, 0)
        except (RuntimeError, ConnectionError, OSError):
            pass
        time.sleep(3)
        try:
            Remote(address, "314159")
            raise AssertionError("Remote access: the port is still open after End remote access")
        except RuntimeError as error:
            shutil.copyfile(shot, ROOT / "build" / "smoke-failed.ppm")
            raise AssertionError(f"Remote access: after a click at {button} on End remote access: {error}")
        except (ConnectionError, OSError):
            pass
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        type_line(process, "halt", "System halted.")
    finally:
        process.kill()
        process.wait()
    settings = read_disk_file(disk, "/GUI/SETUP.CFG").decode("utf-8", "replace")
    if "REMOTE=OFF" not in settings:
        raise AssertionError(f"Remote access: SETUP.CFG after the end has\n{settings}")
    return ("PASS remote access: the code, the screen, a command, a file both ways, Win+R with text, one "
            "connection at a time, and the end from its window")
