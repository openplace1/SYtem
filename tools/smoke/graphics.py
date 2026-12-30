"""The GPU simulation, Liquid Glass and the second screen."""

from helpers import *  # noqa: F401,F403
from web import *  # noqa: F401,F403


def glass_session(iso, demo_disk, temporary):
    """Liquid glass at every quality: with GLASS=FULL, MEDIUM and SIMPLE and with
    GLASSREDUCE=ON the desktop opens Files, Start and a menu and moves a window; the compositor's
    frame times (GLASSSTATS=ON writes /GUI/GLASS.TXT) show glass drawn at that quality, frames
    on average within GLASS_LIMIT_MS, and the desktop stays up. SETUP.CFG gets there by copying
    a file of the same size that the image has (/Docs/ReadMe.txt) in the shell."""
    results = []
    for name, lines, level in (("full", ["GLASS=FULL"], "full"), ("medium", ["GLASS=MEDIUM"], "medium"),
                               ("simple", ["GLASS=SIMPLE"], "simple"),
                               ("reduced", ["GLASS=FULL", "GLASSREDUCE=ON"], "simple"),
                               ("no lens", ["GLASS=FULL", "LIQUIDGLASS=OFF", "BLURRADIUS=9"], "simple"),
                               ("tuned", ["GLASS=FULL", "GLASSPOWER=40", "GLASSREFRACT=180", "GLASSDISPERSE=70",
                                          "BLUR=OFF", "GLASSBEVEL=oops"], "full"),
                               ("no effects", ["GLASS=FULL", "EFFECTS=OFF"], "simple")):
        disk = str(Path(temporary) / f"glass-{name}.img")
        shutil.copyfile(demo_disk, disk)
        size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
        body = "".join(line + "\r\n" for line in lines + ["GLASSSTATS=ON"]).encode()
        replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
        qmp_path = str(Path(temporary) / "glass-qmp.sock")
        dump = str(Path(temporary) / "glass-screen.ppm")
        process = start_qemu(iso, disk, qmp_path)
        try:
            read_until(process, b"sytem:/> ", 60)
            qmp = Qmp(qmp_path)
            type_line(process, "cp /Docs/ReadMe.txt /GUI/SETUP.CFG")
            process.stdin.write(b"desktop\n")
            process.stdin.flush()
            wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), f"desktop with {name} glass", 60)
            wait_screen(qmp, dump, lambda s: icon_shown(s, 63, 232), "the desktop's icons are drawn", 20)
            qmp.click(63, 232, times=2)  # Files
            wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, f"Files opens with {name} glass", 20)
            left, top, right, bottom = focused_frame(qmp.screen(dump))
            qmp.drag(left + 140, top + 12, left + 200, top + 60)  # moved: cheap glass on the way
            closed = pixel(qmp.screen(dump), 300, 420)
            qmp.key("meta_l")
            # light or dark, as the glass tint follows what is below
            wait_screen(qmp, dump, lambda s: pixel(s, 300, 420) != closed, f"Start with {name} glass", 20)
            for x in range(20, 400, 60):  # the light follows the pointer over Start
                qmp.move(x, 300)
            qmp.key("esc")
            time.sleep(0.8)
            qmp.click(700, 200, button="right")  # the desktop's menu, glass
            time.sleep(1.2)
            qmp.key("esc")
            time.sleep(3)  # the compositor writes its numbers every 2 seconds
            wait_screen(qmp, dump, taskbar_shown, f"the desktop stays up with {name} glass", 10)
            start_log_out(qmp)
            read_until(process, b"sytem:/> ", 30)
            text = type_line(process, "cat /GUI/GLASS.TXT")
            values = dict(re.findall(r"(\w+)=([\w.]+)", text))
            if values.get("level") != level or int(values.get("frames_" + level, "0")) <= 0:
                raise AssertionError(f"{name} glass: drawn at {values.get('level')}, not {level}: {text!r}")
            average = float(values.get("average_ms", "nan"))
            if not average < GLASS_LIMIT_MS:
                raise AssertionError(f"{name} glass: frames take {average} ms on average: {text!r}")
            results.append(f"PASS {name} glass: {values['frames']} frames, {average} ms on average, "
                           f"worst {values['worst_ms']} ms")
            type_line(process, "halt", "System halted.")
        finally:
            process.kill()
            process.wait()
        check_filesystem(disk)
        os.remove(disk)
    return "\n".join(results)


def screens_session(iso, demo_disk, temporary):
    """The extended desktop (README: Rozszerzony pulpit), simulated: BOOT.CFG SCREENSIM=640x480
    puts a second screen right of the 800x600 one, in one 1440x600 mode. The taskbar, Start and
    the desktop's name stay on the first screen; Files opens there, Win+Shift+Right moves it to
    the second, Win+Up maximizes it over the second screen only, Win+Shift+Left takes it back
    maximized onto the first one, above the taskbar."""
    disk = str(Path(temporary) / "screens.img")
    shutil.copyfile(demo_disk, disk)
    set_boot_config(disk, ["SCREENSIM=640x480"])
    qmp_path = str(Path(temporary) / "screens-qmp.sock")
    dump = str(Path(temporary) / "screens-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    light = lambda color: min(color >> 16, color >> 8 & 255, color & 255) > 0xB0
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (1440, 600) and taskbar_shown(s),
                    "the desktop opens over both screens, 1440x600, the taskbar on the first", 60)
        qmp.move(1430, 590)
        # the taskbar's clock is at the first screen's right edge; nothing of it on the second
        screen = wait_screen(qmp, dump, lambda s: light(pixel(s, 700, 569)) and not light(pixel(s, 1100, 569)),
                             "the taskbar ends at the first screen's edge", 20)
        if any(light(pixel(screen, x, y)) for x in range(820, 1430, 10) for y in range(10, 470, 10)):
            raise AssertionError("the second screen shows something besides the wallpaper")
        qmp.key("meta_l")
        wait_screen(qmp, dump, start_shown, "Start opens on the first screen")
        time.sleep(1)
        qmp.key("esc")
        time.sleep(1.5)
        wait_screen(qmp, dump, lambda s: any(light(pixel(s, px, py)) for py in range(212, 238, 2)
                                             for px in range(47, 79, 2)), "the desktop's icons are drawn", 60)
        qmp.click(63, 232, times=2)
        frame = lambda s: focused_frame(s)
        wait_screen(qmp, dump, lambda s: frame(s) is not None and frame(s)[2] < 800,
                    "Files opens on the first screen", 30)
        qmp.move(1430, 590)
        time.sleep(1)
        qmp.key("meta_l+shift+right")
        wait_screen(qmp, dump, lambda s: frame(s) is not None and frame(s)[0] >= 800 and frame(s)[2] < 1440 and
                    frame(s)[3] < 480, "Win+Shift+Right moves Files onto the second screen", 20)
        qmp.key("meta_l+up")
        wait_screen(qmp, dump, lambda s: light(pixel(s, 1120, 470)) and light(pixel(s, 806, 240)) and
                    not light(pixel(s, 1120, 500)) and not light(pixel(s, 790, 240)),
                    "Win+Up maximizes Files over the second screen only", 20)
        qmp.key("meta_l+shift+left")
        wait_screen(qmp, dump, lambda s: light(pixel(s, 400, 500)) and light(pixel(s, 6, 300)) and
                    not light(pixel(s, 1120, 240)) and taskbar_shown(s),
                    "Win+Shift+Left takes it back maximized onto the first screen", 20)
        qmp.key("alt+f4")
        time.sleep(1.5)
        start_log_out(qmp)
        wait_screen(qmp, dump, lambda s: s[:2] == (720, 400), "text mode after the log-out", 30)
        read_until(process, b"sytem:/> ", 30)
    finally:
        process.kill()
        process.wait()
    return ("PASS extended desktop: two screens in one mode, the taskbar and Start on the first, "
            "a window moves, maximizes on either screen and comes back")


def screens_left_session(iso, demo_disk, temporary):
    """The extended desktop with the monitor left of the laptop (Setup: Extend to the left),
    simulated: SCREENSIM=640x480,LEFT puts the second screen at the left of the 800x600 one, so
    the first screen starts at x 640 of the 1440x600 mode. Programs still place things as if the
    first screen lay at 0,0: the taskbar, Start, the desktop's icons and its menu come out on the
    first screen; Win+Shift+Left moves Files onto the monitor, Win+Up maximizes it there only,
    Win+Shift+Right takes it back maximized onto the first screen."""
    disk = str(Path(temporary) / "screens-left.img")
    shutil.copyfile(demo_disk, disk)
    set_boot_config(disk, ["SCREENSIM=640x480,LEFT"])
    qmp_path = str(Path(temporary) / "screens-left-qmp.sock")
    dump = str(Path(temporary) / "screens-left-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)
    light = lambda color: min(color >> 16, color >> 8 & 255, color & 255) > 0xB0
    first = 640
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (1440, 600) and pixel(s, first + 36, 572) == DESKTOP_ACCENT,
                    "the desktop opens over both screens, the taskbar on the first one at the right", 60)
        qmp.move(5, 5)
        screen = wait_screen(qmp, dump, lambda s: light(pixel(s, first + 700, 569)) and not light(pixel(s, 300, 569)),
                             "the taskbar lies on the first screen only", 20)
        if any(light(pixel(screen, x, y)) for x in range(20, 630, 10) for y in range(10, 470, 10)):
            raise AssertionError("the monitor at the left shows something besides the wallpaper")
        qmp.key("meta_l")
        wait_screen(qmp, dump, lambda s: not light(pixel(s, 300, 420)) and
                    (light(pixel(s, first + 300, 420)) or pixel(s, first + 300, 420) & 255 < 0x40),
                    "Start opens on the first screen", 20)
        time.sleep(1)
        qmp.key("esc")
        time.sleep(1.5)
        wait_screen(qmp, dump, lambda s: any(light(pixel(s, px, py)) for py in range(212, 238, 2)
                                             for px in range(first + 47, first + 79, 2)),
                    "the desktop's icons are drawn on the first screen", 60)
        qmp.click(first + 300, 300, button="right")
        wait_screen(qmp, dump, lambda s: sum(light(pixel(s, x, y)) for x in range(first + 310, first + 420, 6)
                                             for y in range(305, 360, 6)) > 40,
                    "the desktop's menu opens where it was clicked", 20)
        qmp.key("esc")
        time.sleep(1)
        qmp.click(first + 63, 232, times=2)
        frame = lambda s: focused_frame(s)
        wait_screen(qmp, dump, lambda s: frame(s) is not None and frame(s)[0] >= first,
                    "Files opens on the first screen", 30)
        qmp.move(first + 790, 590)
        time.sleep(1)
        qmp.key("meta_l+shift+left")
        wait_screen(qmp, dump, lambda s: frame(s) is not None and frame(s)[2] < first and frame(s)[3] < 480,
                    "Win+Shift+Left moves Files onto the monitor at the left", 20)
        qmp.key("meta_l+up")
        wait_screen(qmp, dump, lambda s: light(pixel(s, 320, 470)) and light(pixel(s, 634, 240)) and
                    not light(pixel(s, 320, 500)) and not light(pixel(s, 650, 240)),
                    "Win+Up maximizes Files over the monitor only", 20)
        qmp.key("meta_l+shift+right")
        wait_screen(qmp, dump, lambda s: light(pixel(s, first + 400, 500)) and light(pixel(s, first + 6, 300)) and
                    not light(pixel(s, 320, 240)) and pixel(s, first + 36, 572) == DESKTOP_ACCENT,
                    "Win+Shift+Right takes it back maximized onto the first screen", 20)
        qmp.key("alt+f4")
        time.sleep(1.5)
        start_log_out(qmp)
        wait_screen(qmp, dump, lambda s: s[:2] == (720, 400), "text mode after the log-out", 30)
        read_until(process, b"sytem:/> ", 30)
    finally:
        process.kill()
        process.wait()
    return ("PASS extended desktop at the left: programs' places follow the first screen, "
            "a window moves, maximizes and comes back")


def gpu_sim_session(iso, demo_disk, temporary):
    """The desktop's GPU paths (README: Grafika na GPU) draw what the processor draws: with
    BOOT.CFG GPUSIM=ALL the kernel draws every GPU request of the compositor as Ironlake's 3D
    pipeline would (stretches, blends, halving and frost of glass, the lenses, copies and fills), and the
    desktop, Files and Start match pixel for pixel, within 8 and 0.2% of the screen beyond it,
    the screens of GPUSIM=OFF. GLASS=FULL, as the slow simulation would lower GLASS=AUTO."""
    screens = {}
    for mode in ("OFF", "ALL"):
        disk = str(Path(temporary) / f"gpusim-{mode}.img")
        shutil.copyfile(demo_disk, disk)
        set_boot_config(disk, [f"GPUSIM={mode}"])
        size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
        body = b"GLASS=FULL\r\n"
        replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
        qmp_path = str(Path(temporary) / "gpusim-qmp.sock")
        dump = str(Path(temporary) / "gpusim-screen.ppm")
        process = start_qemu(iso, disk, qmp_path, extra=["-m", "128M"])  # room for the browser
        try:
            read_until(process, b"sytem:/> ", 60)
            qmp = Qmp(qmp_path)
            if mode == "ALL":
                # G5: the benchmark draws through GPU_DRAW, alpha-keeping fills included
                bench = type_line(process, "Tests/GPUBENCH.BIN", timeout=90)
                if ("the GPU draws for programs" not in bench or "GPU refused" in bench.split("gradient")[0] or
                        not re.search(r"translucent fill 512x512: processor \d+ Mpx/s, GPU \d+ Mpx/s", bench)):
                    raise AssertionError(f"GPUBENCH.BIN with GPUSIM=ALL:\n{bench}")
                # G8: the hang test needs GPU.DRV on Ironlake; here it says so and ends
                hang = type_line(process, "Tests/RECOVER.BIN", timeout=20)
                if "no GPU.DRV answers" not in hang:
                    raise AssertionError(f"RECOVER.BIN without an Ironlake GPU:\n{hang}")
            type_line(process, "cp /Docs/ReadMe.txt /GUI/SETUP.CFG")
            process.stdin.write(b"desktop\n")
            process.stdin.flush()
            wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), f"desktop with GPUSIM={mode}", 60)
            time.sleep(4)
            qmp.move(790, 300)
            time.sleep(1)
            screens[mode, "desktop"] = qmp.screen(dump)
            # Files: a glass window, frosted. Under the slow simulation the desktop handles the
            # second click of a double click well over 450 ms after the first; it counts from
            # the times the kernel took them, so one double click opens Files.
            wait_screen(qmp, dump, lambda s: icon_shown(s, 63, 232), "the desktop's icons are drawn", 60)
            qmp.click(63, 232, times=2)
            wait_screen(qmp, dump, lambda s: focused_frame(s) is not None, f"Files opens with GPUSIM={mode}", 30)
            qmp.move(790, 300)
            time.sleep(4)
            screens[mode, "Files"] = qmp.screen(dump)
            qmp.key("meta_l")
            time.sleep(4)
            # the simulation draws slowly, a frame of the opening can take longer than 0.6 s:
            # Start is taken once its card stayed the same for three looks in a row
            card = (10, 150, 360, 548)
            last = qmp.screen(dump)
            deadline = time.monotonic() + 45
            still = 0
            while True:
                time.sleep(0.6)
                shown = qmp.screen(dump)
                still = still + 1 if changed_pixels(last, shown, card) == 0 else 0
                if still >= 3 or time.monotonic() > deadline:
                    break
                last = shown
            screens[mode, "Start"] = shown
            qmp.key("esc")
            time.sleep(1.5)
            if mode == "ALL":
                # G7: the browser's video pictures stretched by the GPU into its frame, in place,
                # the window opaque
                web_port, _, stop_servers = start_test_servers()
                try:
                    qmp.key("meta_l+r")
                    time.sleep(3)
                    qmp.type(f"browser http://10.0.2.2:{web_port}/plainvideo.htm\n")
                    screen = wait_screen(qmp, dump, lambda s: color_area(s, PLAIN_VIDEO_COLOR) is not None,
                                         "the browser shows the page with a video, GPUSIM=ALL", 90)
                    left, top, _, _ = color_area(screen, PLAIN_VIDEO_COLOR)
                    near = lambda value: all(abs((value >> shift & 255) - (VIDEO_LAST >> shift & 255)) <= 12
                                             for shift in (0, 8, 16))
                    wait_screen(qmp, dump, lambda s: near(pixel(s, left + 180, top - 140)) and
                                near(pixel(s, left + 30, top - 75)) and near(pixel(s, left + 330, top - 200)),
                                "the GPU draws the browser's video to its last picture, GPUSIM=ALL", 90)
                    qmp.key("alt+f4")
                    time.sleep(3)
                finally:
                    stop_servers()
            start_log_out(qmp, slow=True, dump=dump)
            read_until(process, b"sytem:/> ", 120)  # the simulation ends the session slowly
            log = type_line(process, "log", timeout=20)
            simulated = "drawn by the processor as the GPU would (GPUSIM=ALL)" in log
            if (mode == "ALL") != simulated:
                raise AssertionError(f"GPUSIM={mode}: the GPU requests were{'' if simulated else ' not'} simulated")
            lenses = "GPU lenses for programs: drawn by the processor as the GPU would" in log
            if (mode == "ALL") != lenses:
                raise AssertionError(f"GPUSIM={mode}: the glass lenses were{'' if lenses else ' not'} drawn as the GPU's (G4c)")
            type_line(process, "halt", "System halted.")
        finally:
            process.kill()
            process.wait()
        os.remove(disk)
    results = []
    for name in ("desktop", "Files", "Start"):
        (width, height, cpu), (_, _, gpu) = screens["OFF", name], screens["ALL", name]
        differ = 0
        for y in range(height):
            for x in range(width):
                if 625 <= x < 790 and y >= 545:
                    continue  # the clock may turn over between the two runs
                o = (y * width + x) * 3
                if max(abs(cpu[o + k] - gpu[o + k]) for k in range(3)) > 8:
                    differ += 1
        if differ > width * height // 500:
            Path(dump).write_bytes(b"P6\n%d %d\n255\n" % (width, height) + gpu)
            shutil.copyfile(dump, ROOT / "build" / "smoke-failed.ppm")
            raise AssertionError(f"GPUSIM=ALL draws {name} differently: {differ} pixels")
        results.append(f"{name} {differ}")
    return "PASS the GPU paths draw as the processor (" + ", ".join(results) + " pixels differ)"
