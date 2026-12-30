"""SYStore: permissions, the repository, drivers, updates and the store's own programs."""

import io
import zipfile

from helpers import *  # noqa: F401,F403
from web import *  # noqa: F401,F403


def store_permission_session(iso, demo_disk, temporary):
    """SYStore permissions (README: SYStore): a program of the store whose APP.CFG lacks network
    in Permissions= gets no network from the kernel. A copy of the net command, placed as the
    app NETTEST with Permissions=files and installed to /GUI/Apps, is refused; net itself and
    the same app with Permissions=network still reach the network driver."""
    disk = str(Path(temporary) / "permission.img")
    shutil.copyfile(demo_disk, disk)
    size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
    body = b"Name=Net test\r\nProgram=NET.BIN\r\nPermissions=files\r\n"
    replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
    process = start_qemu(iso, disk)
    try:
        output = read_until(process, b"sytem:/> ", 60)
        for line in ("mkdir /Store/NETTEST", "cp /BIN/NET.BIN /Store/NETTEST/NET.BIN",
                     "cp /Docs/ReadMe.txt /Store/NETTEST/APP.CFG", "cp /BIN/NET.BIN /GUI/Apps/NET.BIN"):
            output += type_line(process, line)
        allowed = type_line(process, "net", timeout=20)
        refused = type_line(process, "/GUI/Apps/NET.BIN", timeout=20)
        if "Card" not in allowed:
            raise AssertionError(f"net does not reach the network driver:\n{allowed}")
        if "may not use the network" not in refused or "Card" in refused:
            raise AssertionError(f"An app of the store without network reached the network:\n{refused}")
        return "PASS SYStore permissions: an app without Permissions=network is kept off the network, net is not"
    finally:
        process.terminate()
        process.communicate(timeout=5)


def store_repo_session(iso, demo_disk, temporary):
    """SYStore's HTTPS repositories (README: SYStore): /Store/REPOS.CFG names a repository on a
    test server with a test root certificate. SYStore downloads its app NETUNIT into
    /Store/Net and installs it from its page; BADAPP, whose program is not the one INDEX.TXT
    names, is not downloaded, and UNITS keeps the folder of /Store. A program of /Store/Net
    whose checksum is wrong cannot be copied, even by an administrator."""
    # make_store.py makes build/store a repository too: its index names each program's checksum
    built = Path(demo_disk).parent / "store"
    text = (built / "INDEX.TXT").read_text()
    index = [line.split() for line in text.splitlines() if line and line[0] not in "#@"]
    files_named = [dict(item.split(":", 1) for item in files) for _, _, _, *files in index]
    if (len(index) < 4 or "@format 2" not in text or "@serial " not in text or
            any(hashlib.sha256((built / app_id / program).read_bytes()).hexdigest() != digest or
                "LOGO.BMP" not in named or "APP.CFG" not in named or
                any(hashlib.sha256((built / app_id / name).read_bytes()).hexdigest() != sha for name, sha in named.items())
                for (app_id, program, digest, *_), named in zip(index, files_named))):
        raise AssertionError(f"build/store/INDEX.TXT does not describe the repository: {index}")
    disk = str(Path(temporary) / "store-repo.img")
    shutil.copyfile(demo_disk, disk)
    pki = tempfile.TemporaryDirectory()
    roots = make_test_pki(pki.name).encode()
    size = len(read_disk_file(disk, "/Drivers/ROOTS.PEM"))
    replace_disk_file(disk, "/Drivers/ROOTS.PEM", roots + b"\n" * (size - len(roots)))
    # the repository: NETUNIT is Units under another name, BADAPP's program differs from its index
    served_root = Path(pki.name) / "served"
    repo = served_root / "plain"
    units = read_disk_file(disk, "/Store/UNITS/UNITS.BIN")
    logo = read_disk_file(disk, "/Store/UNITS/LOGO.BMP")
    config = read_disk_file(disk, "/Store/UNITS/APP.CFG").decode("utf-8")
    lines = []
    for app_id, program, served, named in [("NETUNIT", "NETUNIT.BIN", units, units),
                                           ("BADAPP", "BADAPP.BIN", units + b"changed", units),
                                           ("UNITS", "UNITS.BIN", units + b"other", units + b"other")]:
        (repo / app_id).mkdir(parents=True)
        text = re.sub(r"(?m)^Program=.*$", f"Program={program}", config)
        text = re.sub(r"(?m)^Name=.*$", f"Name=Net {app_id.title()}", text)
        (repo / app_id / "APP.CFG").write_text(text + "Sha256=0000\r\n")  # replaced by the store
        (repo / app_id / program).write_bytes(served)
        (repo / app_id / "LOGO.BMP").write_bytes(logo)
        lines.append(f"{app_id} {program} {hashlib.sha256(named).hexdigest()} LOGO.BMP")
    (repo / "INDEX.TXT").write_text("# SYStore index\r\n" + "\r\n".join(lines) + "\r\n")
    # signed repositories (docs/STORE.TXT): NETSIGN comes with its signature; NETCFG's APP.CFG is
    # not the one the index names; FORGED's index is signed by another key than REPOS.CFG gives
    sys.path.insert(0, str(ROOT / "tools"))
    import store_sign
    key = int.from_bytes(hashlib.sha256(b"smoke repository key").digest(), "big") % store_sign.N
    other_key = int.from_bytes(hashlib.sha256(b"someone else").digest(), "big") % store_sign.N
    for folder, signer, apps in (("signed", key, ("NETSIGN", "NETCFG")), ("forged", other_key, ("FORGED",))):
        base = served_root / folder
        entries = ["@format 2", "@serial 4242", "@expires 2099-12-31"]
        for app_id in apps:
            (base / app_id).mkdir(parents=True)
            text = re.sub(r"(?m)^Program=.*$", f"Program={app_id}.BIN", config)
            text = re.sub(r"(?m)^Name=.*$", f"Name=Net {app_id.title()}", text).encode()
            (base / app_id / "APP.CFG").write_bytes(text + (b"Permissions=network\r\n" if app_id == "NETCFG" else b""))
            (base / app_id / f"{app_id}.BIN").write_bytes(units)
            (base / app_id / "LOGO.BMP").write_bytes(logo)
            entries.append(f"{app_id} {app_id}.BIN {hashlib.sha256(units).hexdigest()} "
                           f"APP.CFG:{hashlib.sha256(text).hexdigest()} LOGO.BMP:{hashlib.sha256(logo).hexdigest()}")
        index_bytes = ("\r\n".join(entries) + "\r\n").encode()
        (base / "INDEX.TXT").write_bytes(index_bytes)
        (base / "INDEX.SIG").write_bytes(store_sign.sign(signer, index_bytes))
    public = store_sign.public_hex(key)
    port = free_port()
    server = subprocess.Popen(["openssl", "s_server", "-4", "-accept", str(port), "-WWW", "-quiet", "-tls1_3",
                               "-cert", str(Path(pki.name) / "leaf.pem"), "-key", str(Path(pki.name) / "leaf.key"),
                               "-cert_chain", str(Path(pki.name) / "inter.pem")],
                              cwd=served_root, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    web_port, dns_port, stop_servers = start_test_servers()
    size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
    body = (f"Test=https://test.sytem:{port}/plain/\r\nSigned=https://test.sytem:{port}/signed/ key={public}\r\n"
            f"Forged=https://test.sytem:{port}/forged/ key={public}\r\n").encode()
    replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
    qmp_path = str(Path(temporary) / "repo-qmp.sock")
    dump = str(Path(temporary) / "repo-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)

    terminal = []

    def install_button(screen):
        """Install on the page of the store's window (not the Terminal's)"""
        found = focused_frame(screen)
        if found is None or (terminal and near(found, terminal[0])):
            return None
        row = store_button_row(screen, found[2], found[1])
        return (found[2] - 140, row) if row is not None else None

    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        type_line(process, f"net dns 10.0.2.2:{dns_port}")
        type_line(process, "cp /Docs/ReadMe.txt /Store/REPOS.CFG")
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for repositories", 60)
        time.sleep(2)
        open_terminal(qmp)
        time.sleep(3)
        qmp.move(790, 300)
        terminal.append(focused_frame(qmp.screen(dump)))
        qmp.type("/GUI/Apps/Store.bin NETUNIT\n")
        # the page of NETUNIT opens once the store has downloaded it
        place = install_button(wait_screen(qmp, dump, lambda s: install_button(s) is not None,
                                           "SYStore downloads NETUNIT and shows Install", 90))
        time.sleep(1)
        place = install_button(qmp.screen(dump)) or place
        qmp.click(*place)
        qmp.move(790, 300)
        time.sleep(3)
        qmp.key("alt+f4")
        time.sleep(1.5)
        qmp.type("exit\n")
        time.sleep(1.5)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        installed = type_line(process, "ls /GUI/Apps")
        record = type_line(process, "cat /GUI/Apps/STORE.CFG")
        downloads = type_line(process, "ls /Store/Net")
        app_config = type_line(process, "cat /Store/Net/NETUNIT/APP.CFG")
        if "NETUNIT.BIN" not in installed or "NETUNIT=NETUNIT.BIN" not in record:
            raise AssertionError(f"NETUNIT from the repository is not installed:\n{installed}\n{record}\n{downloads}")
        if "BADAPP" in downloads or "UNITS" in downloads.replace("NETUNIT", ""):
            raise AssertionError(f"SYStore kept a wrong program or replaced an app of /Store:\n{downloads}")
        if "Repository=Test" not in app_config or hashlib.sha256(units).hexdigest() not in app_config:
            raise AssertionError(f"APP.CFG of the download lacks the checksum of the index:\n{app_config}")
        signed_config = type_line(process, "cat /Store/Net/NETSIGN/APP.CFG")
        serials = type_line(process, "cat /Store/Net/SERIALS.CFG")
        if "NETSIGN" not in downloads or "Signed=yes" not in signed_config or "Signed=4242" not in serials:
            raise AssertionError(f"The signed repository's app is missing:\n{downloads}\n{signed_config}\n{serials}")
        if "NETCFG" in downloads or "FORGED" in downloads:
            raise AssertionError(f"SYStore took an APP.CFG or an index its key did not sign:\n{downloads}")
        # the kernel copies a program of /Store/Net only with the checksum of its index
        type_line(process, "cp /Store/Net/NETUNIT/NETUNIT.BIN /Docs/GOOD.BIN")
        type_line(process, "rm /Store/Net/NETUNIT/NETUNIT.BIN")
        type_line(process, "cp /BIN/NET.BIN /Store/Net/NETUNIT/NETUNIT.BIN")
        refused = type_line(process, "cp /Store/Net/NETUNIT/NETUNIT.BIN /Docs/BAD.BIN")
        docs = type_line(process, "ls /Docs")
        if "GOOD.BIN" not in docs or "BAD.BIN" in docs:
            raise AssertionError(f"The kernel's checksum of /Store/Net does not hold:\n{refused}\n{docs}")
        return ("PASS SYStore repositories: NETUNIT downloaded over HTTPS into /Store/Net and installed, "
                "a wrong program and an ID of /Store refused, the kernel checks SHA-256; a signed repository's "
                "app taken with its serial, a changed APP.CFG and an index signed by another key refused")
    finally:
        process.kill()
        process.wait()
        server.kill()
        server.wait(timeout=5)
        stop_servers()
        pki.cleanup()
        Path(disk).unlink(missing_ok=True)


def store_drivers_session(iso, demo_disk, temporary):
    """Drivers of SYStore (README: SYStore, Drivers): /Drivers/STORE.CFG records the drivers
    SYtem comes with. driver remove HDA stops SOUNDQ (QEMU's intel-hda) and takes its lines
    and file away; driver install HDA brings them back running. A repository entry whose line
    names a driver of the system (PS2, in GPU's entry here) is refused. In SYStore's category
    Drivers (Store.bin drivers) AC'97 1.1 of the repository offers Update over 1.0, and Update
    records 1.1. Discover shows no driver until the search names a device of one (1969:2060):
    then the AR8152 driver's card with the Drivers icon comes."""
    disk = str(Path(temporary) / "store-drivers.img")
    shutil.copyfile(demo_disk, disk)
    config = read_disk_file(disk, "/Store/Drivers/AC97/DRIVER.CFG")
    replace_disk_file(disk, "/Store/Drivers/AC97/DRIVER.CFG", config.replace(b"Version=1.0", b"Version=1.1"))
    config = read_disk_file(disk, "/Store/Drivers/GPU/DRIVER.CFG")
    replace_disk_file(disk, "/Store/Drivers/GPU/DRIVER.CFG", config.replace(b"Line=GPU=", b"Line=PS2="))
    qmp_path = str(Path(temporary) / "drivers-qmp.sock")
    dump = str(Path(temporary) / "drivers-screen.ppm")
    process = start_qemu(iso, disk, qmp_path, extra=["-device", "intel-hda", "-device", "hda-output,audiodev=none0",
                                                       "-audiodev", "none,id=none0"])

    def update_button(screen):
        # a filled button: a run of the accent, not a window's outline of one pixel
        for y in range(90, 320, 2):
            for x in range(20, 750, 4):
                if pixel(screen, x, y) == DESKTOP_ACCENT and \
                        all(pixel(screen, x + dx, y + 3) == DESKTOP_ACCENT for dx in (8, 16, 24, 32)):
                    return x + 20, y + 10
        return None

    def running(name):
        for attempt in range(10):
            if re.search(rf"^{name} +running ", type_line(process, "driver"), re.M):
                return True
            time.sleep(0.5)
        return False

    try:
        read_until(process, b"sytem:/> ", 60)
        record = type_line(process, "cat /Drivers/STORE.CFG")
        require(record, ["HDA=1.0 HDA.DRV SOUNDH,SOUNDQ", "ALC=1.0 ALC.DRV NETA,NETB", "AC97=1.0 AC97.DRV SOUND"])
        if not running("SOUNDQ"):
            raise AssertionError("HDA.DRV does not drive QEMU's intel-hda")
        require(type_line(process, "driver remove hda", timeout=20), ["The driver is removed."])
        listed = type_line(process, "driver")
        config = type_line(process, "cat /Drivers/DRIVERS.CFG")
        files = type_line(process, "ls /Drivers")
        if "SOUNDQ" in listed or "SOUNDQ=" in config or "HDA.DRV" in files.upper() or \
                "HDA=" in type_line(process, "cat /Drivers/STORE.CFG"):
            raise AssertionError(f"driver remove left HD Audio behind:\n{listed}{config}{files}")
        require(type_line(process, "driver install hda", timeout=20), ["The driver is installed."])
        if not running("SOUNDQ"):
            raise AssertionError("driver install HDA did not start SOUNDQ again")
        require(type_line(process, "cat /Drivers/DRIVERS.CFG"), ["SOUNDQ=/Drivers/HDA.DRV PCI=8086:2668 ROLE=SOUND"])
        require(type_line(process, "cat /Drivers/STORE.CFG"), ["HDA=1.0 HDA.DRV SOUNDH,SOUNDQ"])
        # a repository entry may not replace a driver of the system, nor remove one
        require(type_line(process, "driver install gpu", timeout=20), ["cannot be installed or removed"])
        require(type_line(process, "driver remove ps2"), ["No such driver in /Store/Drivers"])
        if not running("PS2") or "PS2=/Drivers/PS2.DRV" not in type_line(process, "cat /Drivers/DRIVERS.CFG"):
            raise AssertionError("the store's GPU entry touched the keyboard driver")
        qmp = Qmp(qmp_path)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for drivers", 60)
        time.sleep(2)
        open_terminal(qmp)
        time.sleep(3)
        qmp.type("/GUI/Apps/Store.bin drivers\n")
        place = update_button(wait_screen(qmp, dump, lambda s: update_button(s) is not None,
                                          "SYStore's category Drivers offers AC'97 1.1", 20))
        qmp.click(*place)
        qmp.move(790, 300)
        wait_screen(qmp, dump, lambda s: update_button(s) is None, "Update leaves no driver to update", 20)
        qmp.key("alt+f4")
        time.sleep(1.5)
        # the search finds a driver by the device of the Drivers program's list
        chip = color_icon_pixels(ROOT / "apps/gui/icons/COLOR/DRIVERS.SIC", 64)
        qmp.type("/GUI/Apps/Store.bin\n")
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and focused_frame(s) is not None, "SYStore opens", 20)
        time.sleep(5)
        if icon_found(qmp.screen(dump), chip, (0, 60, 760, 470)):
            raise AssertionError("Discover shows a driver before any search")
        qmp.type("1969:2060")
        wait_screen(qmp, dump, lambda s: icon_found(s, chip, (0, 60, 760, 470)),
                    "searching 1969:2060 finds the AR8152 driver", 20)
        qmp.key("alt+f4")
        time.sleep(1.5)
        qmp.type("exit\n")
        time.sleep(1.5)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        record = type_line(process, "cat /Drivers/STORE.CFG")
        if "AC97=1.1 AC97.DRV SOUND" not in record:
            raise AssertionError(f"SYStore did not record the driver's update: {record!r}")
        return ("PASS SYStore drivers: HDA removed and installed again (SOUNDQ runs), PS2 protected, AC'97 "
                "1.0 -> 1.1 in the category Drivers, 1969:2060 finds the AR8152 driver")
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def store_update_session(iso, demo_disk, temporary):
    """SYStore's updates (README: SYStore): Pairs installed with version 0.9 in the store's
    record /GUI/Apps/STORE.CFG shows on the Updates tab; Update copies the repository's
    version over it (the kernel lets the store overwrite only programs its record names) and
    the record says 1.0, after which the tab has nothing to update. At sign-in the desktop's
    Store.bin check told of the one update in a notification, kept in /GUI/NOTICES.TXT. Then,
    with AUTO=ON in the user's /SYSTORE/STORE.CFG and the record at 0.9 again, the check at the
    next sign-in installs the update itself and names Pairs in its notice; the history
    /SYSTORE/HISTORY.TXT has both updates."""
    disk = str(Path(temporary) / "store-update.img")
    shutil.copyfile(demo_disk, disk)
    size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
    body = b"PAIRS=PAIRS.BIN 0.9\r\n"
    replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
    size = len(read_disk_file(disk, "/Docs/Guide.txt"))
    body = b"NOTIFY=ON\r\nAUTO=ON\r\n"
    replace_disk_file(disk, "/Docs/Guide.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
    qmp_path = str(Path(temporary) / "update-qmp.sock")
    dump = str(Path(temporary) / "update-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)

    def update_button(screen):
        for y in range(90, 320, 2):
            for x in range(560, 780, 4):
                if pixel(screen, x, y) == DESKTOP_ACCENT:
                    return x + 20, y + 10
        return None

    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        type_line(process, "cp /Docs/ReadMe.txt /GUI/Apps/STORE.CFG")
        type_line(process, "cp /Store/PAIRS/PAIRS.BIN /GUI/Apps/PAIRS.BIN")
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for updates", 60)
        time.sleep(2)
        open_terminal(qmp)
        time.sleep(3)
        qmp.type("/GUI/Apps/Store.bin updates\n")
        place = update_button(wait_screen(qmp, dump, lambda s: update_button(s) is not None,
                                          "SYStore's Updates tab offers Pairs", 20))
        qmp.click(*place)
        qmp.move(790, 300)
        wait_screen(qmp, dump, lambda s: update_button(s) is None, "Update leaves nothing to update", 20)
        qmp.key("alt+f4")
        time.sleep(1.5)
        qmp.type("cat /GUI/Apps/STORE.CFG\n")
        time.sleep(1)
        qmp.type("exit\n")
        time.sleep(1.5)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        record = type_line(process, "cat /GUI/Apps/STORE.CFG")
        if "PAIRS=PAIRS.BIN 1.0" not in record:
            raise AssertionError(f"SYStore did not record the update: {record!r}")
        notices = type_line(process, "cat /GUI/NOTICES.TXT")
        if not re.search(r"SYStore\s+1 update is ready\.", notices):
            raise AssertionError(f"SYStore check did not tell of the update at sign-in: {notices!r}")
        # AUTO=ON: the next sign-in updates Pairs by itself
        type_line(process, "rm /GUI/Apps/STORE.CFG")
        copied = type_line(process, "cp /Docs/ReadMe.txt /GUI/Apps/STORE.CFG")
        copied += type_line(process, "cp /Docs/Guide.txt /SYSTORE/STORE.CFG")
        copied += type_line(process, "cat /GUI/Apps/STORE.CFG") + type_line(process, "cat /SYSTORE/STORE.CFG")
        if "PAIRS=PAIRS.BIN 0.9" not in copied or "AUTO=ON" not in copied:
            raise AssertionError(f"the record and AUTO=ON for the next sign-in are not in place: {copied!r}")
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for automatic updates", 60)
        time.sleep(14)  # Store.bin check waits 5 s after the sign-in
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        record = type_line(process, "cat /GUI/Apps/STORE.CFG")
        if "PAIRS=PAIRS.BIN 1.0" not in record:
            raise AssertionError(f"SYStore check with AUTO=ON did not update Pairs: {record!r}")
        notices = type_line(process, "cat /GUI/NOTICES.TXT")
        if not re.search(r"SYStore\s+Updated: Pairs\.", notices):
            raise AssertionError(f"SYStore check did not name the automatic update: {notices!r}")
        history = type_line(process, "cat /SYSTORE/HISTORY.TXT")
        if len(re.findall(r"\d{4}-\d\d-\d\d \d\d:\d\d\|U\|Pairs\|1\.0", history)) != 2:
            raise AssertionError(f"SYStore's history does not have both updates: {history!r}")
        return ("PASS SYStore updates: a notification at sign-in, Pairs 0.9 -> 1.0 from the Updates tab, "
                "recorded in /GUI/Apps/STORE.CFG; with AUTO=ON the check updates it itself, both in the history")
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def store_apps_session(iso, demo_disk, temporary):
    """The sample apps SYStore got on 2026-12-29 (README: SYStore), started from /Store by the
    Terminal: To-do keeps a typed task in TODO.TXT of the home folder, Colors keeps a typed HEX
    color in COLORS.CFG with Keep (Enter), Focus counts down after Space and Disk Space lists
    the root and goes into its biggest folder with Down and Enter. Reversi (2026-12-30): Enter
    plays black's first move at the keyboard's cell and the computer answers, so there are
    three white discs instead of two. Archives (an ELF program: its list and the files it
    unpacks are on its heap) opens a ZIP of Python's zipfile and Ctrl+E unpacks it next to it.
    The ZIP takes the place of /Docs/SDK.TXT on the copy of the disk, its comment filling the
    rest of the file; Win+R opens it in Archives, installed in /GUI/Apps. Passwords shows a new password after Space; Reader, installed, shows an unpacked .md chapter
    from Win+R and End scrolls it."""
    disk = str(Path(temporary) / "store-apps.img")
    shutil.copyfile(demo_disk, disk)
    size = len(read_disk_file(disk, "/Docs/SDK.TXT"))

    # chapters of the documentation until the comment (at most 65535 bytes) can fill the rest
    chapters = ["README.md", "docs/start.md", "docs/pulpit.md", "docs/sterowniki.md", "docs/przegladarka.md"]

    def project_zip(names, comment):
        packed = io.BytesIO()
        with zipfile.ZipFile(packed, "w", zipfile.ZIP_DEFLATED) as archive:
            for name in names:
                archive.writestr(name, (ROOT / name).read_bytes())
            archive.comment = comment
        return packed.getvalue()
    names = chapters[:2]
    while len(project_zip(names, b"")) < size - 60000 and len(names) < len(chapters):
        names = chapters[:len(names) + 1]
    data = project_zip(names, b"")
    data = project_zip(names, b" " * (size - len(data)))  # a comment adds its own length
    replace_disk_file(disk, "/Docs/SDK.TXT", data)
    qmp_path = str(Path(temporary) / "apps-qmp.sock")
    dump = str(Path(temporary) / "apps-screen.ppm")
    process = start_qemu(iso, disk, qmp_path)

    def still(description):
        """the area of the focused window stays the same over two looks"""
        last = qmp.screen(dump)
        deadline = time.monotonic() + 20
        while True:
            time.sleep(0.4)
            screen = qmp.screen(dump)
            if changed_pixels(last, screen, area) == 0:
                return screen
            if time.monotonic() > deadline:
                raise AssertionError(f"Desktop check failed: {description}")
            last = screen

    def window(description, other):
        found = []

        def check(screen):
            found[:] = [focused_frame(screen)]
            return found[0] is not None and not near(found[0], other)
        qmp.move(795, 300)
        wait_screen(qmp, dump, check, description, 20)
        return found[0]

    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        type_line(process, "cp /Docs/SDK.TXT /Project.zip")
        type_line(process, "cp /Store/ARCHIVE/ARCHIVE.BIN /GUI/Apps/ARCHIVE.BIN")  # as SYStore installs it
        type_line(process, "cp /Store/READER/READER.BIN /GUI/Apps/READER.BIN")
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop for the store apps", 60)
        time.sleep(2)
        open_terminal(qmp)
        time.sleep(6)  # after SYStore's check at the sign-in (5 s), which reads the store
        console = focused_frame(qmp.screen(dump))
        qmp.type("/Store/TODO/TODO.BIN\n")
        window("To-do opens", console)
        time.sleep(1)
        qmp.type("Buy bread\n")
        time.sleep(1)
        qmp.key("alt+f4")
        window("the Terminal is back after To-do", (-99, -99, -99, -99))
        time.sleep(1)
        qmp.type("/Store/COLORS/COLORS.BIN\n")
        window("Colors opens", console)
        time.sleep(1)
        qmp.key("ctrl+a")
        qmp.type("30A46C\n")
        time.sleep(1)
        qmp.key("alt+f4")
        time.sleep(2)
        qmp.type("/Store/FOCUS/FOCUS.BIN\n")
        frame = window("Focus opens", console)
        time.sleep(1)
        area = (frame[0], frame[1] + 60, frame[2], frame[1] + 300)
        before = qmp.screen(dump)
        qmp.key("spc")
        wait_screen(qmp, dump, lambda s: changed_pixels(before, s, area) > 200, "Focus counts down after Space", 10)
        qmp.key("alt+f4")
        time.sleep(2)
        qmp.type("/Store/SPACE/SPACE.BIN\n")
        frame = window("Disk Space opens", console)
        area = (frame[0] + 8, frame[1] + 40, frame[2] - 8, frame[3] - 40)
        still("Disk Space has measured the root")
        qmp.key("down")
        before = still("Disk Space chose the biggest folder")
        qmp.key("ret")
        wait_screen(qmp, dump, lambda s: changed_pixels(before, s, area) > 1500,
                    "Disk Space goes into the biggest folder", 20)
        qmp.key("alt+f4")
        time.sleep(2)
        qmp.type("/Store/REVERSI/REVERSI.BIN\n")
        frame = window("Reversi opens", console)
        area = (frame[0] + 22, frame[1] + 84, frame[0] + 432, frame[1] + 494)  # the board (window colour around)

        def white_discs(screen):
            return sum(1 for y in range(area[1], area[3], 2) for x in range(area[0], area[2], 2)
                       if pixel(screen, x, y) == 0xF6F8FA)
        start = white_discs(still("Reversi shows its board"))
        if start < 200:
            raise AssertionError(f"Reversi shows no white discs ({start} pixels)")
        qmp.key("ret")
        wait_screen(qmp, dump, lambda s: white_discs(s) > start * 1.35, "the computer answers black's first move", 10)
        qmp.key("alt+f4")
        time.sleep(2)
        qmp.key("meta_l+r")  # a ZIP opens in the installed Archives
        time.sleep(2)
        qmp.type("/Project.zip\n")
        frame = window("Archives opens the ZIP from Win+R", console)
        area = (frame[0] + 8, frame[1] + 40, frame[2] - 8, frame[3] - 40)
        still("Archives lists the ZIP")
        qmp.key("ctrl+e")
        time.sleep(3)
        qmp.key("esc")  # no need to open the folder
        time.sleep(1)
        qmp.key("alt+f4")
        time.sleep(2)
        qmp.type("/Store/PASSWORD/PASSWORD.BIN\n")
        frame = window("Passwords opens", console)
        area = (frame[0] + 24, frame[1] + 50, frame[2] - 24, frame[1] + 130)  # the password
        before = still("Passwords shows a password")
        qmp.key("spc")
        wait_screen(qmp, dump, lambda s: changed_pixels(before, s, area) > 80, "Space makes another password", 10)
        qmp.key("alt+f4")
        time.sleep(2)
        qmp.key("meta_l+r")  # a chapter of the unpacked docs opens in the installed Reader
        time.sleep(2)
        qmp.type("/Project/docs/start.md\n")
        frame = window("Reader opens the Markdown file from Win+R", console)
        area = (frame[0] + 8, frame[1] + 40, frame[2] - 24, frame[3] - 40)
        page = still("Reader shows the page")
        ink = sum(1 for y in range(area[1], area[3], 2) for x in range(area[0], area[2], 2)
                  if max(pixel(page, x, y) >> 16, pixel(page, x, y) >> 8 & 255, pixel(page, x, y) & 255) < 0x80)
        if ink < 400:
            raise AssertionError(f"Reader shows no text of the chapter ({ink} dark pixels)")
        qmp.key("end")
        wait_screen(qmp, dump, lambda s: changed_pixels(page, s, area) > 2000, "End scrolls Reader to the end", 10)
        qmp.key("alt+f4")
        time.sleep(2)
        qmp.type("exit\n")
        time.sleep(1.5)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        tasks = type_line(process, "cat /TODO.TXT")
        if "[ ] Buy bread" not in tasks:
            raise AssertionError(f"To-do did not keep the task: {tasks!r}")
        colors = type_line(process, "cat /COLORS.CFG")
        if "#30A46C" not in colors:
            raise AssertionError(f"Colors did not keep the color: {colors!r}")
        unpacked = type_line(process, "cat /Project/docs/start.md")
        if "BOOT.CFG" not in unpacked:
            raise AssertionError(f"Archives did not unpack the ZIP: {unpacked[:300]!r}")
        return "PASS SYStore apps: To-do, Colors, Focus, Disk Space, Reversi, Archives, Passwords and Reader from /Store"
    finally:
        process.kill()
        process.wait()
        Path(disk).unlink(missing_ok=True)


def store_session(iso, disk):
    """SYStore from the Terminal, which waits for it: the page of Hex Viewer shows its logo and
    Install; Install copies the program to /GUI/Apps and the buttons become Remove and Open;
    Open starts Hex Viewer; a comment is saved in the home folder; Remove deletes the program
    after a question. Pairs is installed from its page, so ls lists it."""
    with tempfile.TemporaryDirectory() as temporary:
        qmp_path = str(Path(temporary) / "qmp.sock")
        dump = str(Path(temporary) / "screen.ppm")
        process = start_qemu(iso, disk, qmp_path)

        def frame(description, condition=lambda found: True, timeout=10):
            qmp.move(qmp.size[0] - 10, qmp.size[1] // 2)
            found = []

            def check(screen):
                found[:] = [focused_frame(screen)]
                return found[0] is not None and condition(found[0])
            wait_screen(qmp, dump, check, description, timeout)
            return found[0]

        def terminal(line, timeout=10):
            qmp.type(line + "\n")
            return read_until(process, b"sytem:/> ", timeout)

        try:
            output = read_until(process, b"sytem:/> ")
            qmp = Qmp(qmp_path)
            process.stdin.write(b"desktop\n")
            process.stdin.flush()
            wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s),
                        "the desktop starts for SYStore")
            open_terminal(qmp)
            output += read_until(process, b"exit to close.\r\n\r\nsytem:/> ")
            console = frame("the Terminal opens")
            qmp.type("/GUI/Apps/Store.bin HEXVIEW\n")
            store = frame("SYStore opens on the page of Hex Viewer", lambda f: not near(f, console), 20)
            # the window grows as it opens: its frame counts once two looks agree
            for _ in range(50):
                time.sleep(0.2)
                again = frame("SYStore stays in front while it opens", lambda f: not near(f, console), 10)
                if near(again, store, 0):
                    break
                store = again
            left, top, right, bottom = store
            shown = wait_screen(qmp, dump, lambda s: store_button_row(s, right, top) is not None,
                                "the Install button of Hex Viewer shows")
            button = store_button_row(shown, right, top)
            install = (right - 140, button)
            remove = (right - 219, button)
            window = pixel(shown, *remove)
            # the logo's dark gray glass, far darker than the light card around it
            wait_screen(qmp, dump, lambda s: sum(pixel(s, left + 40, button + 60).to_bytes(3, "big")) < 300 and
                        pixel(s, *install) == DESKTOP_ACCENT, "the logo of Hex Viewer and Install show")
            qmp.click(*install)
            frame("Install keeps SYStore in front", lambda f: near(f, store), 20)
            wait_screen(qmp, dump, lambda s: pixel(s, *remove) != window and pixel(s, *install) == DESKTOP_ACCENT,
                        "Install makes the Remove and Open buttons")
            time.sleep(1)  # not a double click
            qmp.click(*install)
            frame("Open starts Hex Viewer", lambda f: not near(f, store), 15)
            qmp.key("alt+f4")
            frame("SYStore is in front again", lambda f: near(f, store), 15)
            qmp.key("end")
            time.sleep(0.5)
            qmp.move(qmp.size[0] - 10, qmp.size[1] // 2)
            time.sleep(0.3)
            qmp.click(right - 120, comment_button_row(qmp.screen(dump), store))
            time.sleep(1)
            qmp.type("Smoke test comment\n")
            time.sleep(1)
            qmp.key("home")
            time.sleep(0.5)
            qmp.click(*remove)
            time.sleep(1)
            qmp.key("ret")
            qmp.move(qmp.size[0] - 10, qmp.size[1] // 2)
            wait_screen(qmp, dump, lambda s: pixel(s, *remove) == window, "Remove brings Install back")
            for key in ("esc", "esc"):
                qmp.key(key)
                time.sleep(0.5)
            output += read_until(process, b"sytem:/> ")
            qmp.type("/GUI/Apps/Store.bin PAIRS\n")
            frame("SYStore opens on the page of Pairs", lambda f: near(f, store), 20)
            wait_screen(qmp, dump, lambda s: pixel(s, *install) == DESKTOP_ACCENT, "Pairs can be installed")
            qmp.click(*install)
            qmp.move(qmp.size[0] - 10, qmp.size[1] // 2)
            wait_screen(qmp, dump, lambda s: pixel(s, *remove) != window, "Pairs is installed")
            for key in ("esc", "esc"):
                qmp.key(key)
                time.sleep(0.5)
            output += read_until(process, b"sytem:/> ")
            apps = terminal("ls /GUI/Apps")
            if "HEXVIEW.BIN" in apps or "PAIRS.BIN" not in apps:
                raise AssertionError(f"SYStore: /GUI/Apps should hold PAIRS.BIN, not HEXVIEW.BIN:\n{apps}")
            output += apps + terminal("cat /SYSTORE/HEXVIEW.TXT")
            qmp.type("exit\n")
            time.sleep(1)
            start_log_out(qmp)
            output += read_until(process, b"sytem:/> ")
            require(output, ["|You|Smoke test comment\r\n"])
            return output
        finally:
            process.terminate()
            process.communicate(timeout=5)


def store_github_session(iso, demo_disk, temporary):
    """SYtem's own disk (README: SYStore, Repozytorium na GitHubie) has no apps in /Store; its
    /Store/REPOS.CFG names the signed repository on GitHub. With no network SYStore still opens,
    and at the end of Discover, under All apps, says the repository could not be reached, with
    a Check again button in the middle that asks again and keeps the store working."""
    shipped = Path(demo_disk).parent / "demo-disk.img"
    disk = str(Path(temporary) / "store-github.img")
    shutil.copyfile(shipped, disk)
    if b"raw.githubusercontent.com/openplace1/SYStore/main/pc/" not in read_disk_file(disk, "/Store/REPOS.CFG"):
        raise AssertionError("SYtem's disk does not name the GitHub repository in /Store/REPOS.CFG")
    qmp_path = str(Path(temporary) / "github-qmp.sock")
    dump = str(Path(temporary) / "github-screen.ppm")
    process = start_qemu(iso, disk, qmp_path, nic=("-nic", "none"))

    def check_again(screen):
        """The middle of the Check again button, 130 pixels wide in the middle of the page (a
        little left of the window's middle, by the scroll bar): the lowest run of rows that
        differ from the page 30 pixels left and right of the middle but not 100 pixels away,
        which the wider text above it does"""
        found = focused_frame(screen)
        if found is None or found[2] - found[0] < 600:
            return None
        left, top, right, bottom = found
        middle = (left + right) // 2
        page = pixel(screen, left + 12, (top + bottom) // 2)  # the page beside the cards
        rows = [y for y in range(top + 80, bottom - 40)
                if pixel(screen, middle - 30, y) != page and pixel(screen, middle + 30, y) != page and
                pixel(screen, middle - 100, y) == page and pixel(screen, middle + 100, y) == page]
        if not rows:
            return None
        cluster = [rows[-1]]
        for y in reversed(rows[:-1]):
            if cluster[-1] - y > 2:
                break
            cluster.append(y)
        return (middle, (cluster[0] + cluster[-1]) // 2) if 20 <= len(cluster) <= 40 else None

    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop with no network", 60)
        time.sleep(2)
        qmp.key("meta_l+r")
        time.sleep(2)
        qmp.type("/GUI/Apps/Store.bin\n")
        qmp.move(790, 300)
        wait_screen(qmp, dump, lambda s: (lambda f: f is not None and f[2] - f[0] >= 600)(focused_frame(s)),
                    "SYStore opens", 30)
        time.sleep(8)  # it asks the repository once the window shows; with no network it cannot
        qmp.key("end")
        place = check_again(wait_screen(qmp, dump, lambda s: check_again(s) is not None,
                                        "Check again under All apps when the repository cannot be reached", 30))
        window = focused_frame(qmp.screen(dump))
        qmp.click(*place)
        time.sleep(8)
        wait_screen(qmp, dump, lambda s: check_again(s) is not None and focused_frame(s) == window,
                    "SYStore still works after Check again", 30)
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 60)
        return ("PASS SYStore on SYtem's disk: no local apps, REPOS.CFG names GitHub, with no network "
                "Check again stands under All apps and asks again")
    finally:
        process.terminate()
        process.communicate(timeout=5)
        Path(disk).unlink(missing_ok=True)
