"""Boot QEMU and verify BOOT.CFG, external programs, FAT32 writes, persistence, processes,
drivers and the desktop with its windows. With --stress, run only the stress test (make check).

The tests live in modules by subject; main runs them in their order."""

from helpers import *  # noqa: F401,F403
from web import *  # noqa: F401,F403
from system import *  # noqa: F401,F403
from desktop import *  # noqa: F401,F403
from apps import *  # noqa: F401,F403
from store import *  # noqa: F401,F403
from browser import *  # noqa: F401,F403
from graphics import *  # noqa: F401,F403


def main(iso, demo_disk):
    no_disk = session(iso, None, [], "Boot stopped.\r\n")
    require(no_disk, ["No volume mounted. Boot stopped."])

    with tempfile.TemporaryDirectory() as temporary:
        disk = str(Path(temporary) / "disk.img")
        shutil.copyfile(demo_disk, disk)
        long_line = "x" * 190
        steps = [
            ("disks", "sytem:/> "), ("ls", "sytem:/> "),
            ("BIN/LS.BIN /Docs", "sytem:/> "),
            ("run SHELL.BIN", "sytem:/> "), ("exit", "sytem:/> "),
            ("cp Docs/ReadMe.txt BAD.BIN", "sytem:/> "), ("run BAD.BIN", "sytem:/> "),
            ("rm BAD.BIN", "sytem:/> "), ("cp Tests/HELLO.BIN /GUI/Core/X.BIN", "sytem:/> "),
            ("run Tests/HELLO.BIN", "sytem:/> "), ("Tests/HELLO.BIN", "sytem:/> "),
            ("mkdir A", "sytem:/> "), ("mkdir B", "sytem:/> "),
            ("cd A", "sytem:/A> "), ("pwd", "sytem:/A> "),
            ("edit BIG.TXT", "Type below to append. Enter : alone on a line to save and exit.\r\n"),
        ]
        steps += [("changed", "\r\n"), (":show", "\r\n")]
        steps += [(long_line, "\r\n")] * 5
        steps += [
            (":", "sytem:/A> "),
            ("rmdir /A", "sytem:/A> "),
            ("cp BIG.TXT COPY.TXT", "sytem:/A> "),
            ("mv BIG.TXT ../B/MOVED.TXT", "sytem:/A> "),
            ("mv /A /B", "sytem:/B/A> "),
            ("ls *.TXT", "sytem:/B/A> "),
        ]
        first = session(iso, disk, steps)
        require(first, ["Starting /System/Shell.bin",
                        "SYtem 0.7 shell. Type help for commands, exit to close.",
                        "Not a valid SYB or ELF program.", "p1: type 0x0C", "Guide.txt", "HELLO.BIN",
                        "/Tests/HELLO.BIN -> /GUI/Core/X.BIN: Permission denied: protected system file.",
                        "Hello from HELLO.BIN!",
                        "Program returned 0", "Saved.", "Moved /A -> /B/A",
                        "COPY.TXT", "Directory is not empty."])

        second = session(iso, disk, [
            ("cat /B/A/COPY.TXT", "sytem:/> "),
            ("ls /B", "sytem:/> "),
            ("edit /B/A/COPY.TXT", "Type below to append. Enter : alone on a line to save and exit.\r\n"),
            ("short", "\r\n"),
            (":", "sytem:/> "),
            ("cat /B/A/COPY.TXT", "sytem:/> "),
            ("cp /B/A/*.TXT /B", "sytem:/> "),
            ("rm /B/*.TXT", "sytem:/> "),
            ("rm /B/A/COPY.TXT", "sytem:/> "),
            ("rmdir /B/A", "sytem:/> "),
            ("rmdir /B", "sytem:/> "),
            # head, tail, wc, find and grep (README: Polecenia) on the demo disk's ReadMe
            ("head -n 2 /Docs/ReadMe.txt", "sytem:/> "),
            ("tail -n 1 /Docs/ReadMe.txt", "sytem:/> "),
            ("wc /Docs/ReadMe.txt", "sytem:/> "),
            ("find / *.MP3", "sytem:/> "),
            ("grep -i -n demo /Docs", "sytem:/> "),
            ("date", "sytem:/> "),
            # Tab completes a command and a name; with several commands it lists them
            ("tai\t-n 1 /Docs/Rea\t", "sytem:/> "),
            ("c\t", "sytem:/> "),
        ])
        require(second, ["changed\r\n:show\r\n", long_line, "MOVED.TXT", "short",
                         "Copied /B/A/COPY.TXT",
                         "Removed /B/A", "Removed /B",
                         "SYtem FAT32 demo disk.\r\nThis file spans two clusters, so the FAT chain is exercised.\r\nsytem:/> ",
                         "tail -n 1 /Docs/ReadMe.txt\r\nReading data from ATA and FAT32 works.\r\nsytem:/> ",
                         "      20     141       806 /Docs/ReadMe.txt",
                         "/Music/Demo.mp3\r\n", "/Docs/ReadMe.txt:1:SYtem FAT32 demo disk."])
        if not re.search(r"date\r\n20\d\d-\d\d-\d\d \d\d:\d\d:\d\d ", second):
            raise AssertionError("date prints no date and time")
        if "tail -n 1 /Docs/ReadMe.txt \r\nReading data from ATA and FAT32 works.\r\n" not in second:
            raise AssertionError("Tab did not complete tai and /Docs/Rea")
        if not re.search(r"\r\n(?=[^\r\n]*\bcat\b)(?=[^\r\n]*\bclear\b)[^\r\n]*\bcpu\b", second):
            raise AssertionError("Tab after c did not list the commands")
        check_filesystem(disk)

        fallback_disk = str(Path(temporary) / "fallback.img")
        shutil.copyfile(demo_disk, fallback_disk)
        hide_boot_config(fallback_disk)
        fallback = session(iso, fallback_disk, [("help", "sytem:/> ")])
        require(fallback, ["Starting /SHELL.BIN", "help [command]"])

        level_disk = str(Path(temporary) / "levels.img")
        shutil.copyfile(demo_disk, level_disk)
        levels = session(iso, level_disk, [
            ("level Tests/RING.BIN", "sytem:/> "),
            ("Tests/RING.BIN", "sytem:/> "),
            ("Tests/IOPROBE.BIN", "sytem:/> "),
            ("Tests/MEMPROBE.BIN", "sytem:/> "),
            ("Tests/LEVELTRY.BIN", "sytem:/> "),
            ("level Tests/RING.BIN kl", "Type YES to confirm Ring 0: "),
            ("NO", "sytem:/> "),
            ("level Tests/RING.BIN", "sytem:/> "),
            ("level Tests/RING.BIN kl", "Type YES to confirm Ring 0: "),
            ("YES", "sytem:/> "),
            ("level Tests/IOPROBE.BIN kl", "Type YES to confirm Ring 0: "),
            ("YES", "sytem:/> "),
            ("level Tests/MEMPROBE.BIN kl", "Type YES to confirm Ring 0: "),
            ("YES", "sytem:/> "),
            ("Tests/RING.BIN", "sytem:/> "),
            ("Tests/IOPROBE.BIN", "sytem:/> "),
            ("Tests/MEMPROBE.BIN", "sytem:/> "),
            ("level Tests/LEVELTRY.BIN kl", "Type YES to confirm Ring 0: "),
            ("YES", "sytem:/> "),
            ("level Tests/RING.BIN app", "sytem:/> "),
            ("Tests/LEVELTRY.BIN", "Type YES to confirm Ring 0: "),
            ("NO", "sytem:/> "),
            ("level Tests/RING.BIN", "sytem:/> "),
            ("Tests/LEVELTRY.BIN", "Type YES to confirm Ring 0: "),
            ("YES", "sytem:/> "),
            ("level Tests/RING.BIN", "sytem:/> "),
            ("rm Tests/LEVELTRY.BIN", "sytem:/> "),
            ("rm LEVELS.CFG", "sytem:/> "),
            ("run /BIN/LEVEL.BIN", "sytem:/> "),
            ("mount", "sytem:/> "),
            ("log", "sytem:/> "),
        ])
        require(levels, ["/Tests/RING.BIN = app (Ring 3)", "Program ring: app (Ring 3)",
                         "CPU exception 13 in app; program stopped.",
                         "CPU exception 14 in app; program stopped.",
                         # the system log keeps where in the program's code it happened
                         "IOPROBE: stopped by CPU exception 13 at 0x",
                         "MEMPROBE: stopped by CPU exception 14 at 0x",
                         "Program ring: kl (Ring 0)", "I/O access succeeded in kl",
                         "Kernel memory read succeeded in kl",
                         "Protected policy write denied", "Unapproved mount denied",
                         "Permission denied: level change requires the shell command or Ring 0.",
                         "WARNING: kl runs in Ring 0", "Level change cancelled.",
                         "Level request accepted", "Permission denied: protected system file.",
                         "Privileged command must be typed at the system shell prompt.",
                         "FAT32: disk 0, partition 1"])
        persisted = session(iso, level_disk, [
            ("level Tests/RING.BIN", "sytem:/> "),
            ("Tests/RING.BIN", "sytem:/> "),
            ("level Tests/RING.BIN app", "sytem:/> "),
            ("Tests/RING.BIN", "sytem:/> "),
        ])
        require(persisted, ["/Tests/RING.BIN = kl (Ring 0)", "Program ring: kl (Ring 0)",
                            "Program ring: app (Ring 3)"])
        session(iso, level_disk, [("level /System/Shell.bin kl", "Type YES to confirm Ring 0: "),
                                  ("YES", "sytem:/> ")])
        privileged_shell = session(iso, level_disk, [
            ("help level", "sytem:/> "), ("Tests/RING.BIN", "sytem:/> ")])
        require(privileged_shell, ["Running /ATSTART.TXT", "level <file> [kl|app]",
                                   "Program ring: app (Ring 3)"])
        check_filesystem(level_disk)

        scripted_disk = str(Path(temporary) / "scripted-level.img")
        shutil.copyfile(demo_disk, scripted_disk)
        session(iso, scripted_disk, [("atstart add level Tests/RING.BIN kl", "sytem:/> ")])
        scripted = session(iso, scripted_disk, [("level Tests/RING.BIN", "sytem:/> ")])
        require(scripted, ["Privileged command must be typed at the system shell prompt.",
                           "/Tests/RING.BIN = app (Ring 3)"])

        startup_disk = str(Path(temporary) / "startup.img")
        shutil.copyfile(demo_disk, startup_disk)
        configured = session(iso, startup_disk, [
            ("set TEMP=ok", "sytem:/> "),
            ("echo ${TEMP}", "sytem:/> "),
            ("unset TEMP", "sytem:/> "),
            ("echo X${TEMP}Y", "sytem:/> "),
            ("atstart add echo REMOVE_ME", "sytem:/> "),
            ("atstart replace 4 echo ALSO_REMOVE", "sytem:/> "),
            ("atstart list", "sytem:/> "),
            ("atstart del 4", "sytem:/> "),
            ("atstart set GREETING=Hello", "sytem:/> "),
            ("atstart add echo $GREETING", "sytem:/> "),
            ("atstart list", "sytem:/> "),
        ])
        require(configured, ["Running /ATSTART.TXT", "Startup ready", "ok\r\nsytem:/> ",
                             "XY\r\nsytem:/> ", "4: echo ALSO_REMOVE",
                             "4: set GREETING=Hello",
                             "5: echo $GREETING"])
        started = session(iso, startup_disk, [("set", "sytem:/> ")])
        require(started, ["Running /ATSTART.TXT\r\nStartup ready\r\nHello\r\n",
                          "GREETING=Hello"])
        if "REMOVE_ME" in started or "ALSO_REMOVE" in started:
            raise AssertionError("Deleted startup line ran after reboot")

        removed = session(iso, startup_disk, [
            ("atstart unset GREETING", "sytem:/> "),
            ("atstart del 4", "sytem:/> "),
            ("atstart list", "sytem:/> "),
        ])
        require(removed, ["Saved /ATSTART.TXT.", "3: echo $BOOTMSG"])
        after_removal = session(iso, startup_disk, [("set", "sytem:/> ")])
        if "GREETING=Hello" in after_removal or "REMOVE_ME" in after_removal:
            raise AssertionError("Removed startup variable or line persisted")

        edited = session(iso, startup_disk, [
            ("atstart edit", "Type below to append. Enter : alone on a line to save and exit.\r\n"),
            ("echo VIA_EDITOR", "\r\n"),
            (":", "sytem:/> "),
        ])
        require(edited, ["EDIT /ATSTART.TXT", "Saved."])
        edited_boot = session(iso, startup_disk, [])
        require(edited_boot, ["Running /ATSTART.TXT", "VIA_EDITOR"])
        check_filesystem(startup_disk)

        process_disk = str(Path(temporary) / "processes.img")
        shutil.copyfile(demo_disk, process_disk)
        require(process_session(iso, process_disk), [
            "Foreground command still runs", "Out of memory; program stopped.",
            "Permission denied: process is protected."])

        elf_disk = str(Path(temporary) / "elf.img")
        shutil.copyfile(demo_disk, elf_disk)
        require(elf_session(iso, elf_disk), [
            "32-bit ELF program; SYtem is 64-bit and runs only x86-64 programs (build with -m64).",
            "Dynamically linked ELF program; SYtem has no shared libraries (link with -static).",
            "ELF program uses thread-local storage (TLS), which SYtem does not support.",
            "ELF64, little-endian, x86-64, executable (ET_EXEC)", "App info: ELF test (console program)",
            "SYtem: Static x86-64 executable; runs at app level (Ring 3).",
            "interpreter: /lib/ld-linux-x86-64.so.2", "/Tests/HELLO.BIN: 82 bytes\r\nNot an ELF file.",
            "ELF programs run only at app level (Ring 3).",
            "ELFCOPY.DAT args one \"two words\" 3\r\nProgram returned 0"])
        check_filesystem(elf_disk)

        security_disk = str(Path(temporary) / "security.img")
        shutil.copyfile(demo_disk, security_disk)
        require(security_session(iso, security_disk), [
            "PASS code on the stack does not run", "PASS system calls refuse kernel memory",
            "PASS each start gets other stack and heap addresses (ASLR)"])
        check_filesystem(security_disk)

        driver_disk = str(Path(temporary) / "drivers.img")
        shutil.copyfile(demo_disk, driver_disk)
        drivers = driver_session(iso, driver_disk)
        require(drivers, [
            "DRVTEST   failed        - -             0  80 [manual] [restarts: 3] [fault 13]",
            "Permission denied: type driver at the system shell prompt.", "Driver stopped.",
            "RTC       stopped       - 8", "Drivers start with the system; type driver to list them.",
            "Driver restarting.", "The driver is already running.", "No such driver; type driver to list them.",
            "The driver starts with the system.", "The driver starts only with driver start.",
            "DRVTEST   failed        - -             0  80 [restarts: 3] [fault 13]"])
        if not re.search(r"^RTC +running +\d+ 8 ", drivers.rsplit("NAME", 1)[1], re.M):
            raise AssertionError(f"RTC does not run again:\n{drivers}")
        check_filesystem(driver_disk)
        driver_config_sessions(iso, demo_disk, temporary)
        cd_disk = str(Path(temporary) / "cd.img")
        shutil.copyfile(demo_disk, cd_disk)
        cd_session(iso, cd_disk, temporary)
        if read_disk_file(cd_disk, "/K.ELF") != (Path(iso).parent / "kernel.elf").read_bytes():
            raise AssertionError("/K.ELF copied from /CD differs from the kernel on the disc")
        check_filesystem(cd_disk)
        input_disk = str(Path(temporary) / "input.img")
        shutil.copyfile(demo_disk, input_disk)
        input_session(iso, input_disk)
        usb_disk = str(Path(temporary) / "usb.img")
        shutil.copyfile(demo_disk, usb_disk)
        usb_session(iso, usb_disk)
        check_filesystem(usb_disk)
        smp_disk = str(Path(temporary) / "smp.img")
        smp_config_disk = str(Path(temporary) / "smp-config.img")
        shutil.copyfile(demo_disk, smp_disk)
        shutil.copyfile(demo_disk, smp_config_disk)
        smp_session(iso, smp_disk, smp_config_disk)
        check_filesystem(smp_disk)
        check_filesystem(smp_config_disk)
        power_disk = str(Path(temporary) / "power.img")
        power_config_disk = str(Path(temporary) / "power-config.img")
        shutil.copyfile(demo_disk, power_disk)
        shutil.copyfile(demo_disk, power_config_disk)
        battery = Path(iso).parent / "acpi" / "battery.aml"
        power_session(iso, power_disk, power_config_disk, str(battery))
        check_filesystem(power_config_disk)
        if battery.exists():
            shutil.copyfile(demo_disk, power_disk)
            desktop_sleep_session(iso, power_disk, str(battery))
            check_filesystem(power_disk)
        os.remove(power_disk)
        os.remove(power_config_disk)
        timer_disk = str(Path(temporary) / "timer.img")
        shutil.copyfile(demo_disk, timer_disk)
        timer_session(iso, timer_disk)
        check_filesystem(timer_disk)
        xhci_disk = str(Path(temporary) / "xhci.img")
        xhci_stick = str(Path(temporary) / "stick.img")
        shutil.copyfile(demo_disk, xhci_disk)
        shutil.copyfile(demo_disk, xhci_stick)
        xhci_session(iso, xhci_disk, xhci_stick)
        check_filesystem(xhci_stick)
        if read_disk_file(xhci_stick, "/XHCI.BIN") != (Path(iso).parent / "gui" / "media.bin").read_bytes():
            raise AssertionError("/XHCI.BIN on the USB stick differs from /GUI/Media.bin")
        shutil.copyfile(demo_disk, xhci_stick)
        ehci_disk = str(Path(temporary) / "ehci.img")
        shutil.copyfile(demo_disk, ehci_disk)
        ehci_session(iso, ehci_disk, xhci_stick)
        check_filesystem(xhci_stick)
        check_filesystem(ehci_disk)
        media = (Path(iso).parent / "gui" / "media.bin").read_bytes()
        if read_disk_file(xhci_stick, "/EHCI.BIN") != media or read_disk_file(ehci_disk, "/EREAD.BIN") != media:
            raise AssertionError("a file copied to or from the USB stick on EHCI differs from /GUI/Media.bin")
        os.remove(ehci_disk)
        uhci_disk = str(Path(temporary) / "uhci.img")
        shutil.copyfile(demo_disk, uhci_disk)
        shutil.copyfile(demo_disk, xhci_stick)
        uhci_storage_session(iso, uhci_disk, xhci_stick)
        check_filesystem(xhci_stick)
        check_filesystem(uhci_disk)
        media = (Path(iso).parent / "gui" / "media.bin").read_bytes()
        if read_disk_file(xhci_stick, "/UHCI.BIN") != media or read_disk_file(uhci_disk, "/UREAD.BIN") != media:
            raise AssertionError("a file copied to or from the USB stick on UHCI differs from /GUI/Media.bin")
        os.remove(uhci_disk)
        network_disk = str(Path(temporary) / "network.img")
        shutil.copyfile(demo_disk, network_disk)
        network_session(iso, network_disk)
        check_filesystem(network_disk)
        if read_disk_file(network_disk, "/BIG.BIN") != TEST_BIG or \
                read_disk_file(network_disk, "/TBIG.BIN") != TEST_BIG or \
                read_disk_file(network_disk, "/BIG6.BIN") != TEST_BIG or \
                read_disk_file(network_disk, "/PACKED.TXT") != TEST_TEXT:
            raise AssertionError("Files fetch saved differ from what the web server sent")
        virtio_disk = str(Path(temporary) / "virtio.img")
        shutil.copyfile(demo_disk, virtio_disk)
        virtio_session(iso, virtio_disk)
        check_filesystem(virtio_disk)
        if read_disk_file(virtio_disk, "/VBIG.BIN") != TEST_BIG:
            raise AssertionError("The file fetch saved over virtio-net differs from what the web server sent")
        os.remove(virtio_disk)

        sound_disk = str(Path(temporary) / "sound.img")
        shutil.copyfile(demo_disk, sound_disk)
        sound_session(iso, sound_disk, temporary)
        check_filesystem(sound_disk)
        hda_session(iso, sound_disk, temporary)
        check_filesystem(sound_disk)

        legacy_disk = str(Path(temporary) / "legacy.img")
        shutil.copyfile(demo_disk, legacy_disk)
        # SYtem is 64-bit: programs of the old 32-bit formats are refused with a clear message
        legacy = session(iso, legacy_disk, [
            ("Tests/LEGACY1.BIN", "sytem:/> "),
            ("level Tests/LEGACY2.BIN kl", "Type YES to confirm Ring 0: "), ("YES", "sytem:/> "),
            ("/Tests/LEGACY2.BIN", "sytem:/> "),
            ("echo $LEGACY", "sytem:/> "),
        ])
        old = "32-bit SYB program (SYB1-SYB3); SYtem is 64-bit and runs only SYB4 and x86-64 ELF."
        require(legacy, [f"Tests/LEGACY1.BIN\r\n{old}", f"/Tests/LEGACY2.BIN\r\n{old}"])
        if "Legacy SYB" in legacy:
            raise AssertionError("a 32-bit program ran on the 64-bit system")

        boot_disk = str(Path(temporary) / "boot.img")
        shutil.copyfile(demo_disk, boot_disk)
        desktop_boot_session(iso, boot_disk)
        check_filesystem(boot_disk)

        desktop_disk = str(Path(temporary) / "desktop.img")
        shutil.copyfile(demo_disk, desktop_disk)
        require(desktop_session(iso, desktop_disk), [
            "sytem:/> desktop", "SYtem 0.7 shell. Type help for commands, exit to close.",
            "/GUI/Apps/Terminal.bin", "Permission denied: process is protected.",
            "kl programs run only in text mode, not on the desktop.",
            "32-bit SYB program (SYB1-SYB3); SYtem is 64-bit and runs only SYB4 and x86-64 ELF.",
            "sytem:/> reboot\r\nPrivileged command must be typed at the system shell prompt.",
            "sytem:/> halt\r\nPrivileged command must be typed at the system shell prompt.",
            "Network settings change only when net is typed at the system shell prompt.",
            "Reply from 127.0.0.1", "1 sent, 1 received, 0% lost", "localhost has address 127.0.0.1",
            "fetch: http://127.0.0.1/x: the connection was refused.",
            "PASS desktop roles are refused", "PASS pixels of other programs are out of reach",
            "PASS shared glyphs are read-only",
            "PASS the compositor cannot be stopped", "proctest gui: all tests passed",
            "HELLO=/Tests/HELLO.BIN", "[Tools]", "/Tests/LEGACY1.BIN\r\n", "ATSTART.TXT",
            "RESOLUTION=800x600", "[800x600]\r\n", "[1024x768]\r\n", "Player.lnk=12,290\r\n", "SystemInfo.lnk=124,106\r\n"])
        check_filesystem(desktop_disk)

        print(glass_session(iso, demo_disk, temporary), flush=True)
        print(gpu_sim_session(iso, demo_disk, temporary), flush=True)
        print(screens_session(iso, demo_disk, temporary), flush=True)
        print(screens_left_session(iso, demo_disk, temporary), flush=True)
        print(animation_session(iso, demo_disk, temporary), flush=True)
        print(start_session(iso, demo_disk, temporary), flush=True)
        print(default_look_session(iso, demo_disk, temporary), flush=True)
        print(setup_search_session(iso, demo_disk, temporary), flush=True)
        print(setup_tree_session(iso, demo_disk, temporary), flush=True)
        print(lock_session(iso, demo_disk, temporary), flush=True)
        print(quick_session(iso, demo_disk, temporary), flush=True)
        print(access_session(iso, demo_disk, temporary), flush=True)
        print(night_session(iso, demo_disk, temporary), flush=True)
        print(evening_session(iso, demo_disk, temporary), flush=True)
        print(flat_session(iso, demo_disk, temporary), flush=True)
        print(bar_colors_session(iso, demo_disk, temporary), flush=True)
        print(clips_session(iso, demo_disk, temporary), flush=True)
        print(desks_session(iso, demo_disk, temporary), flush=True)
        print(store_update_session(iso, demo_disk, temporary), flush=True)
        print(store_apps_session(iso, demo_disk, temporary), flush=True)
        print(store_drivers_session(iso, demo_disk, temporary), flush=True)
        print(language_session(iso, demo_disk, temporary), flush=True)
        print(files_browse_session(iso, demo_disk, temporary), flush=True)
        print(store_permission_session(iso, demo_disk, temporary), flush=True)
        print(store_repo_session(iso, demo_disk, temporary), flush=True)
        print(store_github_session(iso, demo_disk, temporary), flush=True)
        print(log_session(iso, demo_disk, temporary), flush=True)
        print(data_files_session(iso, demo_disk, temporary), flush=True)
        print(shortcuts_session(iso, demo_disk, temporary), flush=True)
        print(system_sounds_session(iso, demo_disk, temporary), flush=True)
        print(icon_set_session(iso, demo_disk, temporary), flush=True)
        print(notes_session(iso, demo_disk, temporary), flush=True)
        print(record_session(iso, demo_disk, temporary), flush=True)
        print(player_session(iso, demo_disk, temporary), flush=True)
        print(crash_session(iso, demo_disk, temporary), flush=True)
        print(undo_recovery_session(iso, demo_disk, temporary), flush=True)
        print(downloads_session(iso, demo_disk, temporary), flush=True)
        print(viewer_session(iso, demo_disk, temporary), flush=True)
        print(terminal_clip_session(iso, demo_disk, temporary), flush=True)
        print(low_battery_session(iso, demo_disk, temporary), flush=True)
        print(search_sum_session(iso, demo_disk, temporary), flush=True)
        print(paste_tab_session(iso, demo_disk, temporary), flush=True)
        print(calendar_note_session(iso, demo_disk, temporary), flush=True)
        print(alarm_session(iso, demo_disk, temporary), flush=True)
        print(battery_off_session(iso, demo_disk, temporary), flush=True)
        print(remote_session(iso, demo_disk, temporary), flush=True)
        print(ramfb_session(iso, demo_disk, temporary), flush=True)

        store_disk = str(Path(temporary) / "store.img")
        shutil.copyfile(demo_disk, store_disk)
        store_session(iso, store_disk)
        check_filesystem(store_disk)

        browser_disk = str(Path(temporary) / "browser.img")
        shutil.copyfile(demo_disk, browser_disk)
        require(browser_session(iso, browser_disk), ["This program needs the SYtem desktop."])
        check_filesystem(browser_disk)

        restart_disk = str(Path(temporary) / "restart.img")
        shutil.copyfile(demo_disk, restart_disk)
        replace_program(restart_disk, "WALLPA~1BIN", "PWD     BIN")  # the alias of Wallpaper.bin
        restarted = session(iso, restart_disk, [
            ("desktop", "returning to the shell.\r\nsytem:/> "),
            ("echo RESTART_DONE", "RESTART_DONE\r\nsytem:/> "), ("halt", "System halted.")])
        require(restarted, ["Desktop: /GUI/Core/Wallpaper.bin keeps stopping",
                            "RESTART_DONE\r\nsytem:/> "])
    print("QEMU smoke test passed: Ring 0/3, NX, SMEP, SMAP and ASLR, level persistence, startup, commands, FAT32, "
          "processes, ELF64, Ring 3 drivers, CD, USB (UHCI, xHCI, USB disk), APIC timer and ACPI power off, ACPI battery, power button and S3 sleep, several processors (SMP), network with IPv6, virtio-net and the cable out and back, sound, 32-bit programs refused, desktop windows, liquid glass at every quality, SYStore, the browser "
          "and restarts")
