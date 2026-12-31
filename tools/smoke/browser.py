"""The browser against the test web server."""

from helpers import *  # noqa: F401,F403
from web import *  # noqa: F401,F403


def browser_session(iso, disk):
    """The browser on the desktop: at the text prompt it asks for the desktop; started from the
    Terminal it shows a page of the web server on the host with its style sheet, an inline SVG
    and a PNG, GIF and JPEG picture in their sizes, two of them over one kept connection, runs its scripts (the
    external one passes its language checks, the inline one fails, both shown on about:console,
    and noscript stays hidden; the DOM and network checks pass: XMLHttpRequest gets JSON and
    a cookie, fetch sends it back with a POST, another origin answers through CORS after a
    preflight or is refused without it; a box that a timer appends after DOMContentLoaded shows
    up and turns another color when clicked), follows a link, goes back with Alt+Left and sends
    a form with POST and what was typed in its field; module scripts load through an import map,
    with JSON, another origin and import(), and start a module Worker and a blob: Worker; a CSS
    animation of a box centred by translateX(-50%) runs and ends with animationend; the emoji
    panel (Win+.) types an emoji into a field of a page. Closed
    with Alt+F4, it leaves no process behind and all memory comes back."""
    web_port, _, stop_servers = start_test_servers()
    # A second server: another origin for the scripts' CORS checks
    cross = http.server.ThreadingHTTPServer(("127.0.0.1", 0), TestWebHandler)
    threading.Thread(target=cross.serve_forever, daemon=True).start()
    TestWebHandler.cross_port = cross.server_address[1]
    TestWebHandler.seen.clear()
    with tempfile.TemporaryDirectory() as temporary:
        qmp_path = str(Path(temporary) / "qmp.sock")
        dump = str(Path(temporary) / "screen.ppm")
        # 64-bit programs need more memory than the 32-bit ones did: pointers are twice as big
        process = start_qemu(iso, disk, qmp_path, extra=["-m", "128M"])

        def terminal(line, timeout=10):
            qmp.type(line + "\n")
            try:
                return read_until(process, b"sytem:/> ", timeout)
            except TimeoutError as error:
                raise TimeoutError(f"Terminal after {line!r}: {error}") from error

        def shows(color, description, timeout=20):
            # The pointer goes aside so that it does not hide the page.
            qmp.move(qmp.size[0] - 10, qmp.size[1] - 40)

            def large(screen):
                area = color_area(screen, color)
                return area is not None and area[2] - area[0] >= 100 and area[3] - area[1] >= 20
            return wait_screen(qmp, dump, large, description, timeout)

        def centre(screen, color):
            left, top, right, bottom = color_area(screen, color)
            return (left + right) // 2, (top + bottom) // 2

        try:
            output = read_until(process, b"sytem:/> ")
            qmp = Qmp(qmp_path)
            output += type_line(process, "/GUI/Apps/Browser.bin")
            for _ in range(20):
                text = type_line(process, "net")
                if "10.0.2.15/24 from DHCP server 10.0.2.2" in text:
                    break
                time.sleep(0.5)
            output += text + type_line(process, "mem") + type_line(process, "ps")
            # The network driver keeps the memory its connections needed; everything else comes
            # back.
            before = int(free_memory(output)) + network_memory(output)
            process.stdin.write(b"desktop\n")
            process.stdin.flush()
            wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and
                        taskbar_shown(s), "the desktop starts")
            open_terminal(qmp)
            output += read_until(process, b"exit to close.\r\n\r\nsytem:/> ")
            qmp.type(f"/GUI/Apps/Browser.bin http://10.0.2.2:{web_port}/smoke.htm\n")
            screen = shows(LINK_COLOR, "the browser shows the test page with its style sheet")
            if not color_area(screen, PAGE_COLOR):
                raise AssertionError("The page has no background from its style sheet")

            def pictures(screen):
                for color, width, height in PICTURE_SIZES:
                    area = color_area(screen, color)
                    if not area or (area[2] - area[0] + 1, area[3] - area[1] + 1) != (width, height):
                        return False
                return True
            screen = wait_screen(qmp, dump, pictures,
                                 "the test page shows its PNG, GIF and JPEG pictures and its SVG")
            if color_area(screen, NOSCRIPT_COLOR):
                raise AssertionError("The noscript part shows while scripts run")
            # The script's box comes after a timer; a click on it changes its color.
            screen = shows(DOM_COLOR, "the script adds its box to the page")
            qmp.click(*centre(screen, DOM_COLOR))
            shows(CLICKED_COLOR, "a click on the box runs its listener")
            # The external script passes its checks with a warning; the inline one fails.
            qmp.key("ctrl+l")
            qmp.type("about:console\n")
            wait_screen(qmp, dump, lambda s: color_area(s, CONSOLE_WARN) is not None and
                        color_area(s, CONSOLE_ERROR) is not None,
                        "about:console shows the warning and the error of the scripts")
            qmp.key("alt+left")
            screen = shows(LINK_COLOR, "Alt+Left goes back from the console")
            qmp.click(*centre(screen, LINK_COLOR))
            shows(SECOND_COLOR, "the link opens the second page")
            qmp.key("alt+left")
            screen = shows(FIELD_COLOR, "Alt+Left goes back to the test page")
            qmp.click(*centre(screen, FIELD_COLOR))
            qmp.type("sytem\n")
            shows(FOUND_COLOR, "Enter in the field sends the form")
            qmp.key("ctrl+l")
            qmp.type(f"http://10.0.2.2:{web_port}/leave.htm\n")
            shows(LEFT_COLOR, "a page that a script leaves while its added sheet still comes: "
                              "the next page runs its scripts")
            qmp.key("ctrl+l")
            qmp.type(f"http://10.0.2.2:{web_port}/referrer.htm\n")
            shows(REFERRER_COLOR, "a frame of another origin gets its page's origin as Referer and "
                                  "document.referrer")
            qmp.key("ctrl+l")
            qmp.type(f"http://10.0.2.2:{web_port}/frames.htm\n")
            shows(FRAME_COLOR, "an iframe of another origin shows its page")
            shows(FRAMES_COLOR, "the frame and a Worker answer over MessageChannels and "
                                "crypto.subtle.digest gives SHA-256")
            qmp.key("ctrl+l")
            qmp.type(f"http://10.0.2.2:{web_port}/modules.htm\n")
            shows(MODULES_COLOR, "module scripts with an import map, JSON, another origin and "
                                 "import(), a module Worker and a blob: Worker pass", 30)
            qmp.key("ctrl+l")
            qmp.type(f"http://10.0.2.2:{web_port}/anim.htm\n")
            screen = shows(ANIM_DONE_COLOR, "a CSS animation runs and ends with animationend")
            done, reference = color_area(screen, ANIM_DONE_COLOR), color_area(screen, ANIM_REF_COLOR)
            if not reference or abs(done[0] - reference[0]) > 1 or abs(done[2] - reference[2]) > 1:
                raise AssertionError(f"translateX(-50%) does not centre the box: {done} {reference}")
            qmp.key("ctrl+l")
            qmp.type(f"http://10.0.2.2:{web_port}/layout.htm\n")
            shows(LAYOUT_COLOR, "scrolling boxes, observers, load of pictures and of sheets that "
                                "scripts add, all: unset, stacking contexts, column flex and "
                                "emoji sequences work")
            # Win+. opens the emoji panel; Enter there types its first emoji into the field.
            qmp.key("ctrl+l")
            qmp.type(f"http://10.0.2.2:{web_port}/emoji.htm\n")
            screen = shows(EMOJI_FIELD_COLOR, "the page with a field for the emoji panel")
            qmp.click(*centre(screen, EMOJI_FIELD_COLOR))
            qmp.key("meta_l+dot")
            time.sleep(3)
            qmp.key("ret")
            qmp.key("esc")
            shows(EMOJI_DONE_COLOR, "the emoji panel types an emoji into the page's field")
            # A video plays to its end in its media process and shows its last picture.
            qmp.key("ctrl+l")
            qmp.type(f"http://10.0.2.2:{web_port}/video.htm\n")
            screen = shows(VIDEO_COLOR, "an MP4 video plays to its end with its events, times and size", 45)
            left, top, _, _ = color_area(screen, VIDEO_COLOR)
            shown = pixel(screen, left + 180, top - 140)
            if any(abs((shown >> shift & 255) - (VIDEO_LAST >> shift & 255)) > 12 for shift in (0, 8, 16)):
                raise AssertionError(f"The video shows {shown:06X}, not its last picture {VIDEO_LAST:06X}")
            qmp.key("ctrl+l")
            qmp.type(f"http://10.0.2.2:{web_port}/mse.htm\n")
            screen = shows(MSE_COLOR, "the video plays from fragments a MediaSource gets")
            left, top, _, _ = color_area(screen, MSE_COLOR)
            shown = pixel(screen, left + 180, top - 140)
            if any(abs((shown >> shift & 255) - (VIDEO_LAST >> shift & 255)) > 12 for shift in (0, 8, 16)):
                raise AssertionError(f"The MSE video shows {shown:06X}, not its last picture {VIDEO_LAST:06X}")
            qmp.key("alt+f4")
            output += read_until(process, b"sytem:/> ", 10)
            # A new browser, whose first page has a video and no scripts
            time.sleep(1)
            qmp.type(f"/GUI/Apps/Browser.bin http://10.0.2.2:{web_port}/plainvideo.htm\n")
            screen = shows(PLAIN_VIDEO_COLOR, "a page without scripts shows its video")
            left, top, _, _ = color_area(screen, PLAIN_VIDEO_COLOR)
            near = lambda value: all(abs((value >> shift & 255) - (VIDEO_LAST >> shift & 255)) <= 12
                                     for shift in (0, 8, 16))
            wait_screen(qmp, dump, lambda s: near(pixel(s, left + 180, top - 140)),
                        "the video of a page without scripts plays to its last picture", 15)
            qmp.key("alt+f4")
            output += read_until(process, b"sytem:/> ", 10)
            time.sleep(1)
            listed = terminal("ps")
            if "BROWSER.BIN" in listed.upper() or "MEDIA.BIN" in listed.upper():
                raise AssertionError(f"Browser processes are left after Alt+F4:\n{listed}")
            output += listed
            qmp.type("exit\n")
            time.sleep(1)
            start_log_out(qmp)
            wait_screen(qmp, dump, lambda s: s[:2] == (720, 400), "text mode after exit")
            output += read_until(process, b"sytem:/> ")
            output += type_line(process, "mem", "processes: 6\r\nsytem:/> ") + type_line(process, "ps")
            if int(free_memory(output)) + network_memory(output) != before:
                raise AssertionError(f"Memory did not come back after the browser:\n{output}")
            paths = [path for path, _, _ in TestWebHandler.seen]
            for path in ("/smoke.htm", "/smoke.css", "/smoke.js", "/pic.png", "/pic.gif", "/pic.jpg", "/gone.png",
                         "/second.htm", "POST /find q=sytem", "/api/data", "POST /api/echo a=1",
                         "OPTIONS /api/cors", "PUT /api/cors", "/frames.htm", "/framed.htm",
                         "/worker.js", "/wlib.js", "/modules.htm", "/main.mjs", "/lib.mjs",
                         "/data.json", "/cross.mjs", "/dyn.mjs", "/mworker.mjs", "/anim.htm",
                         "/layout.htm", "/late.css", "/dot.png", "/emoji.htm", "/video.htm",
                         "/video.mp4", "/mse.htm", "/mse.mp4", "/plainvideo.htm"):
                if path not in paths:
                    raise AssertionError(f"The browser did not ask for {path}: {paths}")
            # Keep-alive: in at least one load of the page the second picture came over the
            # connection of the first. Another request (the POST of the page) may take that
            # connection first when both are under way, so one load is enough.
            shared = False
            png_port = None
            for path, _, port in TestWebHandler.seen:
                if path == "/pic.png":
                    png_port = port
                elif path == "/pic.gif" and png_port is not None:
                    shared |= port == png_port
                    png_port = None
            if not shared:
                raise AssertionError(f"The pictures did not share a connection: {TestWebHandler.seen}")
            agents = {agent for _, agent, _ in TestWebHandler.seen}
            if agents != {"Mozilla/5.0 (X11; SYtem x86_64; rv:128.0) Gecko/20100101 Firefox/128.0 SYtemBrowser/0.7"}:
                raise AssertionError(f"Browser user agents: {agents}")
            return output
        finally:
            process.terminate()
            process.communicate(timeout=5)
            stop_servers()
            cross.shutdown()
            cross.server_close()
