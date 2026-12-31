"""The kernel, processes, drivers and devices: network, sound, CD, USB, timers, power and SMP."""

from helpers import *  # noqa: F401,F403
from web import *  # noqa: F401,F403


def process_session(iso, disk):
    """Run PROCTEST.BIN, then stop background programs at both levels with and without the
    kill command typed at the prompt."""
    process = start_qemu(iso, disk)
    try:
        output = read_until(process, b"sytem:/> ")
        memory = type_line(process, "mem")
        suite = type_line(process, "Tests/PROCTEST.BIN", timeout=120)
        if "FAIL" in suite or "proctest: all tests passed" not in suite:
            raise AssertionError(f"PROCTEST.BIN failed:\n{suite}")
        output += memory + suite
        for level in ("app", "kl"):
            if level == "kl":
                output += type_line(process, "level Tests/PROCTEST.BIN kl", "Type YES to confirm Ring 0: ")
                output += type_line(process, "YES")
            started = type_line(process, "Tests/PROCTEST.BIN background spin")
            pid = re.search(r"Background PID (\d+)", started).group(1)
            listed = type_line(process, "ps")
            row = re.search(rf"^ *{pid} +0 +(ready|running) .*/PROCTEST\.BIN(.*)$", listed, re.M)
            if not row or (level == "kl") != ("[kl]" in row.group(2)):
                raise AssertionError(f"ps does not list background PID {pid} as {level}:\n{listed}")
            unticketed = type_line(process, f"/BIN/KILL.BIN {pid}")
            expected = "Permission denied: process is protected." if level == "kl" else f"Stopped process {pid}"
            if expected not in unticketed:
                raise AssertionError(f"/BIN/KILL.BIN {pid} as {level}:\n{unticketed}")
            if level == "kl":
                output += type_line(process, f"kill {pid}")
            remaining = type_line(process, "ps")
            if re.search(rf"^ *{pid} ", remaining, re.M):
                raise AssertionError(f"PID {pid} still runs after kill:\n{remaining}")
            output += started + listed + unticketed + remaining
        output += type_line(process, "kill 1")
        after = type_line(process, "mem")
        free = [re.search(r"Free memory: (\d+) of", text).group(1) for text in (memory, after)]
        if free[0] != free[1]:
            raise AssertionError(f"Free memory changed from {free[0]} to {free[1]} KiB")
        return output + after
    finally:
        process.terminate()
        process.communicate(timeout=5)


def elf_session(iso, disk):
    """Run ELFTEST.ELF, also under another name, and MAPTEST.ELF (mmap, munmap, process_fork
    with copy-on-write), and check the refused ELF files, elfinfo and that all memory comes
    back."""
    process = start_qemu(iso, disk)
    try:
        output = read_until(process, b"sytem:/> ")
        memory = type_line(process, "mem")
        suite = type_line(process, "Tests/ELFTEST.ELF", timeout=120)
        if "FAIL" in suite or "elftest: all tests passed" not in suite:
            raise AssertionError(f"ELFTEST.ELF failed:\n{suite}")
        maps = type_line(process, "Tests/MAPTEST.ELF", timeout=180)
        if "FAIL" in maps or "maptest: all tests passed" not in maps:
            raise AssertionError(f"MAPTEST.ELF failed:\n{maps}")
        # Memory runs out: a warning, the disk cache given back, only that program stopped
        files = type_line(process, "cat /Docs/Guide.txt", timeout=60)
        filled = type_line(process, "Tests/MAPTEST.ELF fill", timeout=240)
        require(filled, ["Memory is low: ", "Out of memory; program stopped.", "Program returned -1"])
        output += memory + suite + maps + filled
        for line in ("Tests/ELF32.ELF", "run Tests/ELFDYN.ELF", "Tests/ELFTLS.ELF",
                     "elfinfo Tests/ELFTEST.ELF", "elfinfo Tests/ELFDYN.ELF", "elfinfo Tests/HELLO.BIN",
                     "level Tests/ELFTEST.ELF kl", "cp Tests/ELFTEST.ELF ELFCOPY.DAT",
                     "ELFCOPY.DAT args one \"two words\" 3", "rm ELFCOPY.DAT"):
            output += type_line(process, line, timeout=60)
        after = type_line(process, "mem")
        free = [re.search(r"Free memory: (\d+) of", text).group(1) for text in (memory, after)]
        if free[0] != free[1]:
            raise AssertionError(f"Free memory changed from {free[0]} to {free[1]} KiB")
        return output + after
    finally:
        process.terminate()
        process.communicate(timeout=5)


def security_session(iso, disk):
    """On a processor with NX, SMEP and SMAP (-cpu max): the kernel turns all three on,
    SECTEST.ELF finds code on the stack, heap and data refused, kernel memory and wrapping
    buffers refused by system calls and ASLR at work; with ASLR=0 in /System/SECURITY.CFG two
    starts get the same addresses, without it different ones. ELFTEST.ELF and PROCTEST.BIN
    pass with SMAP on."""
    process = start_qemu(iso, disk, extra=["-cpu", "max"])
    try:
        output = read_until(process, b"sytem:/> ")
        require(output, ["Memory protection: NX, SMEP, SMAP"])
        for program, passed in (("Tests/SECTEST.ELF", "sectest: all tests passed"),
                                ("Tests/ELFTEST.ELF", "elftest: all tests passed"),
                                ("Tests/MAPTEST.ELF", "maptest: all tests passed"),
                                ("Tests/PROCTEST.BIN", "proctest: all tests passed")):
            suite = type_line(process, program, timeout=180)
            if "FAIL" in suite or passed not in suite or "SMAP" in suite or "SMEP" in suite:
                raise AssertionError(f"{program} failed with SMEP and SMAP:\n{suite}")
            output += suite

        def where():
            text = type_line(process, "Tests/SECTEST.ELF where", timeout=30)
            found = re.search(r"sectest where stack (0x[0-9A-F]+) heap (0x[0-9A-F]+)", text)
            if not found:
                raise AssertionError(f"SECTEST.ELF where printed no addresses:\n{text}")
            return found.groups(), text

        randomized = [where() for _ in range(3)]
        if len({places for places, _ in randomized}) < 2:
            raise AssertionError(f"ASLR: three starts got the same addresses {randomized[0][0]}")
        output += type_line(process, "edit /System/SECURITY.CFG",
                            "Type below to append. Enter : alone on a line to save and exit.\r\n")
        output += type_line(process, "ASLR=0", "\r\n")
        output += type_line(process, ":")
        fixed = [where() for _ in range(2)]
        if fixed[0][0] != fixed[1][0]:
            raise AssertionError(f"ASLR=0: the addresses still move: {fixed[0][0]} {fixed[1][0]}")
        output += type_line(process, "rm /System/SECURITY.CFG")
        return output + "".join(text for _, text in randomized + fixed)
    finally:
        process.terminate()
        process.communicate(timeout=5)


def driver_session(iso, disk):
    """The drivers of DRIVERS.CFG: RTC runs in Ring 3 and gets interrupts, DRVTEST breaks each
    rule and is stopped, restarted or given up on, the clock goes on without RTC, drivers do
    not run as programs or stop without the command, and all memory comes back."""
    process = start_qemu(iso, disk)
    try:
        output = read_until(process, b"sytem:/> ")
        require(output, ["Starting drivers: RTC"])
        memory = type_line(process, "mem")
        time.sleep(2.5)
        listed = type_line(process, "driver")
        row = re.search(r"^RTC +running +(\d+) 8 +(\d+)  70-71 \[clock\]", listed, re.M)
        if not row or int(row.group(2)) == 0 or "DRVTEST   stopped" not in listed:
            raise AssertionError(f"driver does not list RTC with interrupts:\n{listed}")
        listed += type_line(process, "ps")
        if not re.search(rf"^ *{row.group(1)} +0 .*/Drivers/RTC\.DRV \[system\] \[driver\]", listed, re.M):
            raise AssertionError(f"ps does not list the RTC driver:\n{listed}")
        output += memory + listed + type_line(process, "Tests/PROCTEST.BIN clock")
        faults = {"ports": ["DRVTEST: port 80 works; now port 71.", "CPU exception 13 in driver; driver stopped."],
                  "memory": ["CPU exception 14 in driver; driver stopped."],
                  "cli": ["CPU exception 13 in driver; driver stopped."]}
        for mode, phrases in faults.items():
            text = wait_output(process, type_line(process, f"driver start drvtest {mode}"),
                               "DRVTEST: restarted after the fault.")
            require(text, phrases + ["Driver DRVTEST stopped on a fault; restarting."])
            output += text
        text = wait_output(process, type_line(process, "driver start drvtest calls"), "DRVTEST: calls done.")
        if "FAIL" in text or text.count("DRVTEST: refused") != 9:
            raise AssertionError(f"DRVTEST calls:\n{text}")
        output += text
        text = wait_output(process, type_line(process, "driver start drvtest always"),
                           "Driver DRVTEST keeps failing; it stays stopped.")
        if text.count("CPU exception 13 in driver") != 4:
            raise AssertionError(f"DRVTEST always should run four times:\n{text}")
        output += text
        steps = ["driver", "/BIN/DRIVER.BIN stop rtc", "driver stop rtc", "driver",
                 "Tests/PROCTEST.BIN clock", "run /Drivers/RTC.DRV", "Drivers/DRVTEST.DRV",
                 "driver start rtc", "driver restart rtc", "driver start rtc", "driver stop nothing",
                 "driver autostart drvtest", "/BIN/DRIVER.BIN manual drvtest", "driver",
                 "driver manual drvtest"]
        for line in steps:
            output += type_line(process, line)
        time.sleep(1.5)
        output += type_line(process, "driver") + type_line(process, "Tests/PROCTEST.BIN clock")
        after = type_line(process, "mem")
        free = [re.search(r"Free memory: (\d+) of", text).group(1) for text in (memory, after)]
        if free[0] != free[1]:
            raise AssertionError(f"Free memory changed from {free[0]} to {free[1]} KiB")
        if output.count("proctest clock:") != 3 or "FAIL" in output:
            raise AssertionError(f"Driver session failed:\n{output}")
        return output + after
    finally:
        process.terminate()
        process.communicate(timeout=5)


def input_session(iso, disk):
    """PS2.DRV reads the PS/2 keyboard; without it the kernel takes the keys and, on the
    desktop, the mouse again; started with selftest it finds the dangerous controller and
    VMware requests refused, and all memory comes back."""
    with tempfile.TemporaryDirectory() as temporary:
        qmp_path = str(Path(temporary) / "qmp.sock")
        dump = str(Path(temporary) / "screen.ppm")
        process = start_qemu(iso, disk, qmp_path)

        def keyboard(word):
            qmp.type(f"echo {word}\n")
            try:
                return read_until(process, f"\r\n{word}\r\nsytem:/> ".encode("ascii"))
            except TimeoutError as error:
                raise TimeoutError(f"PS/2 keys of echo {word}: {error}") from error

        try:
            output = read_until(process, b"sytem:/> ")
            qmp = Qmp(qmp_path)
            memory = type_line(process, "mem")
            listed = type_line(process, "driver")
            if not re.search(r"^PS2 +running +\d+ 1,12 +\d+  60 \[input\]", listed, re.M):
                raise AssertionError(f"driver does not list PS2:\n{listed}")
            output += memory + listed + keyboard("DRIVERKEYS")
            output += type_line(process, "driver stop ps2") + keyboard("KERNELKEYS")
            process.stdin.write(b"desktop\n")
            process.stdin.flush()
            wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s),
                        "the desktop starts without PS2.DRV")
            wait_screen(qmp, dump, lambda s: icon_shown(s, 63, 140), "the desktop's icons are drawn", 20)
            qmp.click(63, 140, times=2)
            qmp.move(790, 300)
            wait_screen(qmp, dump, lambda s: focused_frame(s) is not None,
                        "the kernel's own mouse opens Files from its icon")
            start_log_out(qmp)
            output += read_until(process, b"sytem:/> ")
            text = wait_output(process, type_line(process, "driver start ps2 selftest"),
                               "PS2: dangerous requests are refused.")
            output += text + keyboard("DRIVERAGAIN")
            after = type_line(process, "mem")
            free = [re.search(r"Free memory: (\d+) of", text).group(1) for text in (memory, after)]
            if free[0] != free[1]:
                raise AssertionError(f"Free memory changed from {free[0]} to {free[1]} KiB")
            if "FAIL" in output:
                raise AssertionError(f"Input session failed:\n{output}")
            return output + after
        finally:
            process.terminate()
            process.communicate(timeout=5)


def virtio_session(iso, disk):
    """VIRTIO.DRV drives QEMU's virtio-net card (NETV in DRIVERS.CFG): DHCP, IPv6 from the
    router, ping and a fetch of 1 MiB. With the cable out (QMP set_link) nothing goes out and
    the lease is kept; with the cable back the lease is checked again (INIT-REBOOT) and the
    IPv6 addresses once more (DAD). Started with selftest the driver finds the queue
    registers and every write refused, and all memory comes back."""
    web_port, dns_port, stop_servers = start_test_servers()
    with tempfile.TemporaryDirectory() as temporary:
        qmp_path = str(Path(temporary) / "qmp.sock")
        process = start_qemu(iso, disk, qmp_path,
                             nic=("-netdev", "user,id=net0", "-device", "virtio-net-pci,netdev=net0,id=nic0"))

        def leased(text_before=""):
            for _ in range(30):
                text = type_line(process, "net")
                if "10.0.2.15/24 from DHCP server 10.0.2.2" in text:
                    return text_before + text
                time.sleep(0.5)
            raise AssertionError(f"No DHCP lease over virtio-net:\n{text_before}{text}")

        try:
            output = read_until(process, b"sytem:/> ", 60)
            require(output, ["Starting drivers: RTC, PS2, NETV"])
            if "8086:100E" in output or "NETR" in output:
                raise AssertionError(f"A card of another network driver was reported missing:\n{output}")
            qmp = Qmp(qmp_path)
            memory = type_line(process, "mem")
            listed = type_line(process, "driver")
            if not re.search(r"^NETV +running +\d+ \d+ +\d+  PCI 1AF4:1000 \[network\]", listed, re.M):
                raise AssertionError(f"driver does not list NETV:\n{listed}")
            output += memory + listed + leased() + routed6(process)
            for line, phrases in [("ping 10.0.2.2 2", ["2 sent, 2 received, 0% lost"]),
                                  ("ping fec0::2 1", ["Reply from fec0::2: time="]),
                                  (f"fetch http://10.0.2.2:{web_port}/big.bin /VBIG.BIN",
                                   ["Saved 1048576 bytes to /VBIG.BIN."]),
                                  (f"fetch http://[fec0::2]:{web_port}/hello.txt", ["Hello from the test server."])]:
                text = type_line(process, line, timeout=30)
                require(text, phrases)
                output += text
            qmp.command("set_link", name="nic0", up=False)
            output += read_until(process, b"NET: link down.", 10)
            text = type_line(process, "net")
            require(text, ["link down", "Address   none: the cable is out"])
            text += type_line(process, "ping 10.0.2.2 1", timeout=15)
            require(text, ["1 sent, 0 received, 100% lost"])
            output += text
            qmp.command("set_link", name="nic0", up=True)
            output += read_until(process, b"NET: link up.", 10)
            output += leased() + routed6(process)
            for line, phrases in [("ping 10.0.2.2 1", ["1 sent, 1 received, 0% lost"]),
                                  ("ping fec0::2 1", ["1 sent, 1 received, 0% lost"]),
                                  ("driver stop netv", ["Driver stopped."])]:
                text = type_line(process, line, timeout=20)
                require(text, phrases)
                output += text
            text = wait_output(process, type_line(process, "driver start netv selftest"),
                               "NET: dangerous requests are refused.")
            output += leased(text)
            after = type_line(process, "mem")
            free = [re.search(r"Free memory: (\d+) of", text).group(1) for text in (memory, after)]
            if free[0] != free[1]:
                raise AssertionError(f"Free memory changed from {free[0]} to {free[1]} KiB over virtio-net")
            if "FAIL" in output:
                raise AssertionError(f"virtio-net session failed:\n{output}")
            return output + after
        finally:
            process.terminate()
            process.communicate(timeout=5)
            stop_servers()


def network_session(iso, disk):
    """NET.DRV drives QEMU's e1000 card: it takes 10.0.2.15 from QEMU's DHCP server and pings
    the gateway, itself and names from HOSTS; an address nobody has is unreachable; host asks
    a DNS server for names and aliases; fetch follows redirects and joins chunked and gzip
    answers from a web server on the host; settings change only when net is typed at the
    system shell prompt; started with selftest the driver finds the DMA registers and kernel
    memory refused, and all memory comes back. For https:// a test root takes the place of
    /Drivers/ROOTS.PEM: fetch takes each cipher, ECDSA and RSA chains, wildcards and new keys,
    and refuses wrong names, expired and unknown certificates and servers without TLS 1.3."""
    pki = tempfile.TemporaryDirectory()
    roots = make_test_pki(pki.name).encode()
    size = len(read_disk_file(disk, "/Drivers/ROOTS.PEM"))
    replace_disk_file(disk, "/Drivers/ROOTS.PEM", roots + b"\n" * (size - len(roots)))
    tls_ports, stop_tls = start_tls_servers(pki.name)
    web_port, dns_port, stop_servers = start_test_servers()
    process = start_qemu(iso, disk)

    def leased(prompt_text=""):
        for _ in range(20):
            text = type_line(process, "net")
            if "10.0.2.15/24 from DHCP server 10.0.2.2" in text:
                return prompt_text + text
            time.sleep(0.5)
        raise AssertionError(f"No DHCP lease:\n{prompt_text}{text}")

    try:
        output = read_until(process, b"sytem:/> ")
        require(output, ["Starting drivers: RTC, PS2, NET"])
        memory = type_line(process, "mem")
        listed = type_line(process, "driver")
        if not re.search(r"^NET +running +\d+ \d+ +\d+  PCI 8086:100E \[network\]", listed, re.M):
            raise AssertionError(f"driver does not list NET:\n{listed}")
        output += memory + listed + leased() + routed6(process)
        web = f"http://10.0.2.2:{web_port}"
        checks = [(f"net dns 10.0.2.2:{dns_port}", [f"DNS       10.0.2.2:{dns_port}"]),
                  ("host six.sytem", ["six.sytem has IPv6 address fec0::2"]),
                  ("host dual.sytem", ["dual.sytem has address 10.0.2.2\r\ndual.sytem has IPv6 address fec0::2"]),
                  ("ping six.sytem 1", ["Pinging six.sytem (fec0::2)", "Reply from fec0::2: time=", "hops=255"]),
                  ("ping -6 fe80::2 1", ["Reply from fe80::2: time="]),
                  ("ping -6 10.0.2.2", ["ping: 10.0.2.2: -6 needs an IPv6 address."]),
                  ("ping -6 test.sytem", ["ping: test.sytem: the host has no IPv6 address."]),
                  ("ping fec0::99 1", ["No reply: the host is unreachable."]),
                  ("ping fec0::1::2", ["ping: fec0::1::2: unknown host."]),
                  (f"fetch http://[fec0::2]:{web_port}/hello.txt", ["Hello from the test server."]),
                  (f"fetch http://[FEC0:0::2]:{web_port}/agent", [f"Host: [fec0::2]:{web_port}"]),
                  (f"fetch http://six.sytem:{web_port}/hello.txt", ["Hello from the test server."]),
                  (f"fetch http://dual.sytem:{web_port}/hello.txt", ["Hello from the test server."]),
                  # the AAAA address answers nobody: IPv4 starts 250 ms later and wins
                  (f"fetch http://broken6.sytem:{web_port}/hello.txt", ["Hello from the test server."]),
                  (f"fetch http://[fec0::2]:{web_port}/big.bin /BIG6.BIN", ["Saved 1048576 bytes to /BIG6.BIN."]),
                  ("fetch http://[fec0::2/", ["fetch: http://[fec0::2/: not an http:// or https:// address."]),
                  (f"net dns [fec0::2]:{dns_port}", [f"DNS6      [fec0::2]:{dns_port}", "DNS       none"]),
                  ("host dual.sytem", ["dual.sytem has IPv6 address fec0::2"]),
                  ("net dns [fec0::2", ["Usage: net dns"]),
                  ("net ipv6 off", ["IPv6      off (IPV6=OFF in /Drivers/NETWORK.CFG)"]),
                  ("ping fec0::2 1", ["No reply: the host is unreachable."]),
                  ("net ipv6 on", ["IPv6      fe80::5054:ff:fe12:3456/64"]),
                  (f"net dns 10.0.2.2:{dns_port}", [f"DNS       10.0.2.2:{dns_port}"]),
                  ("host alias.sytem", ["alias.sytem is an alias for test.sytem.",
                                        "test.sytem has address 10.0.2.2"]),
                  ("host many.sytem", ["many.sytem has address 10.0.2.2\r\nmany.sytem has address 10.0.2.20\r\n"
                                       "many.sytem has address 10.0.2.21"]),
                  ("host missing.sytem", ["host: missing.sytem: unknown host."]),
                  (f"fetch http://test.sytem:{web_port}/hello.txt", ["Hello from the test server."]),
                  (f"fetch -h http://alias.sytem:{web_port}/moved",
                   [f"Redirected to http://alias.sytem:{web_port}/hello.txt", "HTTP/1.1 200 OK",
                    "Hello from the test server."]),
                  (f"fetch -h {web}/dir/relative", [f"Redirected to {web}/hello.txt"]),
                  (f"fetch {web}/loop", [f"fetch: {web}/loop: too many redirects."]),
                  (f"fetch {web}/chunked", ["Chunked answer in four parts"]),
                  (f"fetch {web}/small.gz", ["Packed hello"]),
                  (f"fetch {web}/agent", ["Agent: SYtem-fetch/1.0", "Encoding: gzip",
                                          f"Host: 10.0.2.2:{web_port}"]),
                  (f"fetch {web}/packed /PACKED.TXT", [f"Saved {len(TEST_TEXT)} bytes to /PACKED.TXT."]),
                  (f"fetch {web}/big.bin /BIG.BIN", ["Saved 1048576 bytes to /BIG.BIN."]),
                  (f"fetch {web}/big.bin", ["fetch: the answer is not text (application/octet-stream, "
                                            "1048576 bytes); give a file name to save it."]),
                  (f"fetch {web}/none", [f"fetch: {web}/none: the server answered 404 Not Found."]),
                  ("fetch http://127.0.0.1/", ["fetch: http://127.0.0.1/: the connection was refused."]),
                  ("fetch ftp://example.com/", ["fetch: ftp://example.com/: not an http:// or https:// address."])]
        tls = {name: f"https://test.sytem:{port}" for name, port in tls_ports.items()}
        wrong = "the certificate is for another name."
        checks += [(f"fetch {tls['valid']}/hello.txt", ["Hello from the test server."]),
                   (f"fetch {tls['chacha']}/hello.txt", ["Hello from the test server."]),
                   (f"fetch {tls['aes256']}/hello.txt", ["Hello from the test server."]),
                   (f"fetch {tls['rsa']}/hello.txt", ["Hello from the test server."]),
                   (f"fetch https://a.wild.sytem:{tls_ports['valid']}/hello.txt", ["Hello from the test server."]),
                   (f"fetch https://b.a.wild.sytem:{tls_ports['valid']}/hello.txt", [wrong]),
                   (f"fetch https://alias.sytem:{tls_ports['valid']}/hello.txt", [wrong]),
                   (f"fetch https://10.0.2.2:{tls_ports['valid']}/hello.txt", [wrong]),
                   (f"fetch {tls['expired']}/hello.txt",
                    ["the certificate has expired or is not valid yet; check the clock."]),
                   (f"fetch {tls['self']}/hello.txt",
                    ["the certificate is not signed by an authority in /Drivers/ROOTS.PEM."]),
                   (f"fetch {tls['old']}/hello.txt",
                    ["the server shares no TLS settings with SYtem; it may lack TLS 1.3."]),
                   (f"fetch {tls['keyupdate']}/keyupdate", ["Keys were updated."]),
                   (f"fetch {tls['valid']}/big.bin /TBIG.BIN", ["Saved 1048576 bytes to /TBIG.BIN."]),
                   ("net dns auto", ["DNS       10.0.2.3"]),
                   ("ping gateway 2", ["Pinging gateway (10.0.2.2) with 56 bytes of data:",
                                       "Reply from 10.0.2.2: time=", "2 sent, 2 received, 0% lost"]),
                   ("ping 10.0.2.15 1", ["Reply from 10.0.2.15: time=", "TTL=64"]),
                   ("ping localhost 1", ["Reply from 127.0.0.1", "1 sent, 1 received, 0% lost"]),
                   ("ping 10.0.2.99 1", ["No reply: the host is unreachable.", "1 sent, 0 received, 100% lost"]),
                   ("ping nowhere.invalid", ["ping: nowhere.invalid: unknown host."]),  # never resolves (RFC 6761)
                   ("net arp", ["10.0.2.2         52:55:0a:00:02:02"]),
                   ("/BIN/NET.BIN static 10.0.2.30/24 10.0.2.2",
                    ["Network settings change only when net is typed at the system shell prompt."]),
                   ("net static 10.0.2.30/24 10.0.2.2 10.0.2.3", ["Address   10.0.2.30/24, fixed",
                                                                  "DNS       10.0.2.3"]),
                   ("cat /Drivers/NETWORK.CFG", ["MODE=STATIC\r\nADDRESS=10.0.2.30/24\r\nGATEWAY=10.0.2.2\r\n"
                                                 "DNS=10.0.2.3"]),
                   ("ping gateway 1", ["1 sent, 1 received, 0% lost"]),
                   ("net static 10.0.2.30 10.0.2.2", ["Usage: net static ADDRESS/BITS GATEWAY"]),
                   ("net dhcp", ["10.0.2.15/24 from DHCP server 10.0.2.2"]),
                   ("net renew", ["10.0.2.15/24 from DHCP server 10.0.2.2"]),
                   ("driver stop net", ["Driver stopped."]),
                   ("net", ["net: no network driver runs; type driver to see the drivers."])]
        for line, phrases in checks:
            text = type_line(process, line, timeout=20)
            require(text, phrases)
            output += text
        text = wait_output(process, type_line(process, "driver start net selftest"),
                           "NET: dangerous requests are refused.")
        output += leased(text)
        again = type_line(process, "ping gateway 1")
        require(again, ["1 sent, 1 received, 0% lost"])
        output += again
        after = type_line(process, "mem")
        free = [re.search(r"Free memory: (\d+) of", text).group(1) for text in (memory, after)]
        if free[0] != free[1]:
            raise AssertionError(f"Free memory changed from {free[0]} to {free[1]} KiB")
        if "FAIL" in output:
            raise AssertionError(f"Network session failed:\n{output}")
        return output + after
    finally:
        process.terminate()
        process.communicate(timeout=5)
        stop_servers()
        stop_tls()
        pki.cleanup()


def sound_session(iso, disk, directory):
    """AC97.DRV drives QEMU's AC97 card, which writes what it plays into a WAV file: the
    driver refuses dangerous requests, keeps the volumes in /GUI/SOUND.CFG, and volume test
    plays a tone of 1 kHz for a second, changed from 44.1 to 48 kHz."""
    wav = Path(directory) / "sound.wav"
    process = start_qemu(iso, disk, extra=[
        "-audiodev", f"wav,id=sound,out.frequency=48000,path={wav}", "-device", "AC97,audiodev=sound"])
    try:
        output = read_until(process, b"sytem:/> ", 20)
        output += type_line(process, "driver stop sound")
        text = wait_output(process, type_line(process, "driver start sound selftest"),
                           "SOUND: dangerous requests are refused.")
        text = wait_output(process, text, "Driver started as process")  # the command has ended
        output += text
        # the list may come while the driver still sets itself up (or mixed with its messages)
        for attempt in range(10):
            listed = type_line(process, "driver")
            if re.search(r"^SOUND +running +\d+ 11 ", listed, re.M):
                break
            time.sleep(0.5)
        else:
            raise AssertionError(f"The sound driver does not run on IRQ 11:\n{output}{listed}")
        checks = [("volume", ["Master: 80%"]), ("volume 50", ["Master: 50%"]),
                  ("volume test", ["Playing a tone of 1 kHz."]),
                  ("volume", ["Master: 50%", "  Test tone: 100%"]),
                  ("volume Nobody 10", ["  Nobody: 10%"]), ("volume forget Nobody", ["Master: 50%"]),
                  ("volume forget Nobody", ["volume: no program Nobody in the list."]),
                  ("volume Test tone 30", ["  Test tone: 30%"]),
                  ("volume Test tone mute", ["  Test tone: 30% (muted)"]),
                  ("volume forget Test tone", ["Master: 50%"]),
                  ("volume 101", ["Usage: volume"])]
        for line, phrases in checks:
            text = type_line(process, line, timeout=20)
            require(text, phrases)
            output += text
        time.sleep(3)
        output += type_line(process, "cat /GUI/SOUND.CFG")
        require(output, ["MASTER=50"])
        if "Test tone" in output.rsplit("forget Test tone", 1)[1]:
            raise AssertionError(f"volume forget leaves the program in the list:\n{output}")
    finally:
        process.terminate()
        process.communicate(timeout=5)
    data = wav.read_bytes()[44:]
    samples = struct.unpack(f"<{len(data) // 2}h", data[:len(data) // 2 * 2])[0::2]
    loud = [i for i, value in enumerate(samples) if abs(value) > 200]
    if not loud:
        raise AssertionError("The sound card played nothing")
    tone = samples[loud[0]:loud[-1] + 1]
    seconds = len(tone) / 48000
    crossings = sum(1 for a, b in zip(tone, tone[1:]) if a < 0 <= b)
    peak = max(abs(value) for value in tone)
    if not 0.98 <= seconds <= 1.02 or not 990 <= crossings / seconds <= 1010 or not 1500 <= peak <= 5000:
        raise AssertionError(f"The tone lasts {seconds:.3f} s at {crossings / seconds:.0f} Hz, peak {peak}")
    jumps = sum(1 for a, b in zip(tone, tone[1:]) if abs(a - b) > peak * 2 // 5)
    if jumps:
        raise AssertionError(f"The tone jumps {jumps} times")
    return output


def hda_session(iso, disk, directory):
    """HDA.DRV drives QEMU's Intel HD Audio controller with an output codec (intel-hda,
    hda-output), which writes what it plays into a WAV file: the kernel refuses what could reach
    the command rings or the buffer list, the driver finds the codec's output pin and writes it
    to /SYSTEM/SOUND.TXT, and volume test plays a tone of 1 kHz for a second with no jumps."""
    wav = Path(directory) / "hda.wav"
    process = start_qemu(iso, disk, extra=[
        "-audiodev", f"wav,id=sound,out.frequency=48000,path={wav}", "-device", "intel-hda",
        "-device", "hda-output,audiodev=sound"])
    try:
        output = read_until(process, b"sytem:/> ", 20)
        output += type_line(process, "driver stop soundq")
        text = wait_output(process, type_line(process, "driver start soundq selftest"),
                           "SOUND: dangerous requests are refused.")
        text = wait_output(process, text, "Driver started as process")
        output += text
        for attempt in range(10):
            listed = type_line(process, "driver")
            if re.search(r"^SOUNDQ +running +\d+ \d+ ", listed, re.M):
                break
            time.sleep(0.5)
        else:
            raise AssertionError(f"HDA.DRV does not run:\n{output}{listed}")
        text = type_line(process, "cat /SYSTEM/SOUND.TXT")
        require(text, ["HD Audio controller 8086:2668", "codec 0:", ", path ", "speakers on"])
        output += text
        text = type_line(process, "volume test", timeout=20)
        require(text, ["Playing a tone of 1 kHz."])
        output += text
        time.sleep(3)
    finally:
        process.terminate()
        process.communicate(timeout=5)
    data = wav.read_bytes()[44:]
    wav.unlink(missing_ok=True)
    samples = struct.unpack(f"<{len(data) // 2}h", data[:len(data) // 2 * 2])[0::2]
    loud = [i for i, value in enumerate(samples) if abs(value) > 200]
    if not loud:
        raise AssertionError(f"The HD Audio card played nothing:\n{output}")
    tone = samples[loud[0]:loud[-1] + 1]
    seconds = len(tone) / 48000
    crossings = sum(1 for a, b in zip(tone, tone[1:]) if a < 0 <= b)
    peak = max(abs(value) for value in tone)
    jumps = sum(1 for a, b in zip(tone, tone[1:]) if abs(a - b) > peak * 2 // 5)
    if not 0.98 <= seconds <= 1.02 or not 990 <= crossings / seconds <= 1010 or jumps:
        raise AssertionError(f"HD Audio: the tone lasts {seconds:.3f} s at {crossings / seconds:.0f} Hz, {jumps} jumps")
    return output


def low_battery_session(iso, demo_disk, temporary):
    """A low battery (README: Zasilanie): with tools/acpi/lowbatt.asl (8 % left, discharging, the
    charger out) the compositor shows the note Battery low once, and it stays in the list of
    notes (/GUI/NOTICES.TXT)."""
    table = Path(iso).parent / "acpi" / "lowbatt.aml"
    if not table.exists():
        return "SKIP low battery: no ACPI test table (iasl of the ACPICA tools makes build/acpi/lowbatt.aml)"
    disk = str(Path(temporary) / "lowbatt.img")
    shutil.copyfile(demo_disk, disk)
    qmp_path = str(Path(temporary) / "lowbatt-qmp.sock")
    dump = str(Path(temporary) / "lowbatt-screen.ppm")
    process = start_qemu(iso, disk, qmp_path, ["-acpitable", f"file={table}"])
    try:
        read_until(process, b"sytem:/> ", 60)
        qmp = Qmp(qmp_path)
        process.stdin.write(b"desktop\n")
        process.stdin.flush()
        wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop with a low battery", 60)
        time.sleep(12)  # the compositor looks at the battery when it starts and every 30 s
        start_log_out(qmp)
        read_until(process, b"sytem:/> ", 30)
        notes = read_disk_file(disk, "/GUI/NOTICES.TXT").decode("utf-8", "replace")
        if notes.count("Battery low\t10% or less is left. Connect the charger.") != 1:
            raise AssertionError(f"no single Battery low note:\n{notes}")
        return "PASS low battery: 8 % without the charger gives one Battery low note"
    finally:
        process.kill()
        process.wait()


def battery_off_session(iso, demo_disk, temporary):
    """Shutting down at 3 % (README: Zasilanie): with tools/acpi/critbatt.asl (2 % left, the
    charger out) and BATTERYOFF=ON the desktop notes Battery empty and 15 s later shuts the
    system down by itself; without the option it only notes Battery nearly empty and stays."""
    table = Path(iso).parent / "acpi" / "critbatt.aml"
    if not table.exists():
        return "SKIP battery shutdown: no ACPI test table (iasl of the ACPICA tools makes build/acpi/critbatt.aml)"
    results = []
    for on in (True, False):
        disk = str(Path(temporary) / "critbatt.img")
        shutil.copyfile(demo_disk, disk)
        size = len(read_disk_file(disk, "/Docs/ReadMe.txt"))
        body = b"BATTERYOFF=ON\r\n" if on else b"ANIMATIONS=100\r\n"
        replace_disk_file(disk, "/Docs/ReadMe.txt", body + b"#" + b"-" * (size - len(body) - 3) + b"\r\n")
        qmp_path = str(Path(temporary) / "critbatt-qmp.sock")
        dump = str(Path(temporary) / "critbatt-screen.ppm")
        process = start_qemu(iso, disk, qmp_path, ["-acpitable", f"file={table}"])
        try:
            read_until(process, b"sytem:/> ", 60)
            qmp = Qmp(qmp_path)
            put_settings(process)
            process.stdin.write(b"desktop\n")
            process.stdin.flush()
            wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s), "desktop with an empty battery", 60)
            if on:
                read_until(process, b"System halted.", 75)
                notes = read_disk_file(disk, "/GUI/NOTICES.TXT").decode("utf-8", "replace")
                if "Battery empty\t" not in notes:
                    raise AssertionError(f"Battery shutdown: no Battery empty note:\n{notes}")
                results.append("PASS battery shutdown: BATTERYOFF=ON shuts down at 2 % after its note")
            else:
                time.sleep(25)
                start_log_out(qmp)
                read_until(process, b"sytem:/> ", 30)
                notes = read_disk_file(disk, "/GUI/NOTICES.TXT").decode("utf-8", "replace")
                if "Battery empty" in notes or "Battery nearly empty\t" not in notes:
                    raise AssertionError(f"Battery without BATTERYOFF: the notes are\n{notes}")
                results.append("PASS battery shutdown: off by default, only the 5 % note")
        finally:
            process.kill()
            process.wait()
    return "\n".join(results)


def ramfb_session(iso, demo_disk, temporary):
    """A framebuffer the firmware takes from the top of RAM (QEMU's ramfb) leaves the ACPI tables
    above the last usable memory, outside the kernel's map of physical memory: the kernel reads
    them through its device window and starts (it stopped with exception 14 in acpi_init)."""
    disk = str(Path(temporary) / "ramfb.img")
    shutil.copyfile(demo_disk, disk)
    process = start_qemu(iso, disk, extra=["-vga", "none", "-device", "ramfb,use-legacy-x86-rom=on"])
    try:
        output = read_until(process, b"sytem:/> ", 60)
        if "CPU exception" in output or not re.search(r"ACPI: \d+ names", output):
            raise AssertionError(f"ramfb start:\n{output}")
        return "PASS ramfb: ACPI tables above the usable memory are read, the system starts"
    finally:
        process.kill()
        process.wait()


def cd_session(iso, disk, temporary):
    """The disc in the CD drive as /CD through the CD driver: a copy of the system ISO gets
    programs and a file with a long Joliet name (with xorriso, when the host has it). /CD shows in
    the root, lists, reads, copies a large file exactly, runs SYB and ELF programs from the disc
    and refuses changes; it goes away while the driver is stopped and all memory comes back."""
    build = Path(iso).parent
    disc = iso
    long_name = Path(temporary) / "A long file name.text"
    long_name.write_text("A file with a long name on the disc.\n")
    if shutil.which("xorriso"):
        disc = str(Path(temporary) / "cd.iso")
        subprocess.run(["xorriso", "-indev", iso, "-outdev", disc, "-boot_image", "any", "replay",
                        "-compliance", "iso_9660_level=3", "-joliet", "on",
                        "-map", str(build / "tests/hello.bin"), "/PROGRAMS/HELLO.BIN",
                        "-map", str(build / "tests/elftest.elf"), "/PROGRAMS/ELFTEST.ELF",
                        "-map", str(long_name), "/PROGRAMS/A long file name.text"],
                       check=True, capture_output=True)
    process = start_qemu(disc, disk)
    try:
        output = read_until(process, b"sytem:/> ")
        require(output, ["Starting drivers: RTC, PS2, NET, CD"])
        memory = type_line(process, "mem")
        steps = ["ls /", "ls /CD", "ls /CD/BOOT/GRUB", "cat /CD/BOOT/GRUB/GRUB.CFG",
                 "cp /CD/BOOT/KERNEL.ELF /K.ELF", "rm /CD/BOOT/KERNEL.ELF", "mkdir /CD/X",
                 "cp /ATSTART.TXT /CD/A.TXT", "mv /CD/BOOT/KERNEL.ELF /B.ELF"]
        if disc != iso:
            steps += ["ls /CD/PROGRAMS", "/CD/PROGRAMS/HELLO.BIN", "/CD/PROGRAMS/ELFTEST.ELF",
                      "cat /CD/PROGRAMS/ALONGF~1.TEX", 'cat "/cd/programs/a LONG file name.text"',
                      "ls /CD/BOOT"]
        for line in steps:
            output += type_line(process, line, timeout=30)
        stopped = type_line(process, "driver stop cd") + type_line(process, "ls /") + \
            type_line(process, "ls /CD")
        if "<DIR> CD" in stopped or "Path not found." not in stopped:
            raise AssertionError(f"/CD stays while the driver is stopped:\n{stopped}")
        output += stopped + type_line(process, "driver start cd") + type_line(process, "ls /CD")
        after = type_line(process, "mem")
        free = [re.search(r"Free memory: (\d+) of", text).group(1) for text in (memory, after)]
        if free[0] != free[1]:
            raise AssertionError(f"Free memory changed from {free[0]} to {free[1]} KiB")
        require(output, ["<DIR> CD\r\n", "<DIR> BOOT\r\n", "GRUB.CFG", "multiboot /boot/kernel.elf",
                         "Copied /CD/BOOT/KERNEL.ELF -> /K.ELF",
                         "/CD/BOOT/KERNEL.ELF: Permission denied", "/CD/A.TXT: Permission denied",
                         "/CD/BOOT/KERNEL.ELF -> /B.ELF: Permission denied", "Driver started as process"])
        if disc != iso:
            if output.count("A file with a long name on the disc.") < 2:
                raise AssertionError(f"The Joliet name does not open the file:\n{output}")
            require(output, ["A long file name.text", "Hello from HELLO.BIN!\r\nProgram returned 0",
                             "PASS 300 KiB of data loaded and writable", "A file with a long name on the disc."])
        return output + after
    finally:
        process.terminate()
        process.communicate(timeout=5)


def usb_session(iso, disk):
    """A UHCI controller with a USB keyboard, tablet and mouse, the last two behind the hub
    QEMU adds: USB.DRV finds them, usb lists them, the keyboard types (nothing comes while the
    driver is stopped), the tablet follows a device_del and device_add, it opens Files on the
    desktop, and all memory comes back after a restart of the driver."""
    with tempfile.TemporaryDirectory() as temporary:
        qmp_path = str(Path(temporary) / "qmp.sock")
        dump = str(Path(temporary) / "screen.ppm")
        process = start_qemu(iso, disk, qmp_path, USB_DEVICES)

        def keyboard(word):
            qmp.type(f"echo {word}\n")
            try:
                return read_until(process, f"\r\n{word}\r\nsytem:/> ".encode("ascii"))
            except TimeoutError as error:
                raise TimeoutError(f"USB keys of echo {word}: {error}") from error

        try:
            output = read_until(process, b"sytem:/> ")
            qmp = Qmp(qmp_path)
            found = b"USB: QEMU USB Mouse (mouse) on port 2.2.\r\n"
            output += read_until(process, found, 20)
            listed = type_line(process, "usb")
            require(listed, ["1     1    0627:0001  030101  QEMU USB Keyboard",
                             "2     2    0409:55AA  090000  QEMU USB Hub",
                             "2.1   3    0627:0001  030000  QEMU USB Tablet",
                             "2.2   4    0627:0001  030102  QEMU USB Mouse"])
            memory = type_line(process, "mem")
            output += listed + memory + keyboard("USBKEYS")
            stopped = type_line(process, "driver stop usb") + type_line(process, "usb")
            qmp.type("echo LOST\n")
            time.sleep(1)
            stopped += type_line(process, "driver start usb")
            output += stopped + read_until(process, found, 20)
            if "LOST" in output:
                raise AssertionError(f"Keys came while USB.DRV was stopped:\n{output}")
            output += keyboard("USBAGAIN")
            after = type_line(process, "mem")
            free = [re.search(r"Free memory: (\d+) of", text).group(1) for text in (memory, after)]
            if free[0] != free[1]:
                raise AssertionError(f"Free memory changed from {free[0]} to {free[1]} KiB")
            qmp.command("device_del", id="tablet")
            output += read_until(process, b"USB: QEMU USB Tablet (tablet) removed from port 2.1.", 10)
            qmp.command("device_add", driver="usb-tablet", id="tablet2")
            output += read_until(process, b"USB: QEMU USB Tablet (tablet) on port 2.", 10)
            output += type_line(process, "usb")
            process.stdin.write(b"desktop\n")
            process.stdin.flush()
            wait_screen(qmp, dump, lambda s: s[:2] == (800, 600) and taskbar_shown(s),
                        "the desktop starts with USB input")
            wait_screen(qmp, dump, lambda s: icon_shown(s, 63, 140), "the desktop's icons are drawn", 20)
            for attempt in range(3):
                qmp.click(63, 140, times=2)
                qmp.move(790, 300)
                try:
                    wait_screen(qmp, dump, lambda s: focused_frame(s) is not None,
                                "the USB tablet opens Files from its icon", 10 if attempt < 2 else 20)
                    break
                except AssertionError:
                    if attempt == 2:
                        raise
            time.sleep(1.5)  # Files settles; a Start panel opened before would lose its keys to it
            start_log_out(qmp)
            output += read_until(process, b"sytem:/> ")
            require(output, ["Starting drivers: RTC, PS2, NET, CD, USB\r\n", "Driver stopped.",
                             "The USB driver does not run; driver start USB starts it.",
                             "Driver started as process"])
            return output + after
        finally:
            process.terminate()
            process.communicate(timeout=5)


def xhci_session(iso, disk, stick):
    """An xHCI controller without UHCI: a hub with a mouse, a keyboard that types, a tablet and
    a USB stick, which becomes disk 12 with volume D: and takes a copy of a file, then goes
    away again when it is unplugged."""
    with tempfile.TemporaryDirectory() as temporary:
        qmp_path = str(Path(temporary) / "qmp.sock")
        extra = ["-device", "qemu-xhci,id=xhci",
                 "-device", "usb-hub,bus=xhci.0,port=1", "-device", "usb-mouse,bus=xhci.0,port=1.1",
                 "-device", "usb-kbd,bus=xhci.0", "-device", "usb-tablet,bus=xhci.0",
                 "-drive", f"if=none,id=stick,file={stick},format=raw",
                 "-device", "usb-storage,bus=xhci.0,drive=stick,id=stick"]
        process = start_qemu(iso, disk, qmp_path, extra)
        try:
            output = read_until(process, b"sytem:/> ", 20)
            qmp = Qmp(qmp_path)
            for found in (b"USB: disk 12, 128 MiB, volume D:.", b"USB: QEMU USB Mouse (mouse) on port 5.1.",
                          b"USB: QEMU USB Tablet (tablet) on port"):
                if found.decode() not in output:
                    output += read_until(process, found, 20)
            listed = type_line(process, "usb")
            require(listed, ["4   5     2    0409:55AA", "4   5.1   ", "0627:0001  030101  QEMU USB Keyboard",
                             "46F4:0001  080650  QEMU USB HARDDRIVE"])
            output += listed + type_line(process, "cp /GUI/Media.bin /D/XHCI.BIN", timeout=30)
            output += type_line(process, "disks")
            qmp.type("echo XHCIKEYS\n")
            output += read_until(process, b"\r\nXHCIKEYS\r\nsytem:/> ", 10)
            qmp.command("device_del", id="stick")
            output += read_until(process, b"USB: QEMU USB HARDDRIVE (storage) removed from port", 10)
            mounted = type_line(process, "mount")
            if "disk 12" in mounted:
                raise AssertionError(f"The USB volume stayed after the stick went:\n{mounted}")
            require(output, ["Copied /GUI/Media.bin -> /D/XHCI.BIN", "disk 12: QEMU QEMU HARDDISK"])
            return output + mounted
        finally:
            process.terminate()
            process.communicate(timeout=5)


def ehci_session(iso, disk, stick):
    """EHCI with UHCI companions, as in ICH9: a USB stick at high speed on the EHCI controller
    (bus 8) becomes disk 12 with volume D:, a file read from it and one written to it arrive
    whole; a full-speed tablet (QEMU's is high-speed unless usb_version=1) on the same ports is
    handed to its companion UHCI controller and works there; the volume goes with the stick."""
    with tempfile.TemporaryDirectory() as temporary:
        qmp_path = str(Path(temporary) / "qmp.sock")
        extra = EHCI_OPTIONS + ["-device", "usb-tablet,bus=ehci.0,port=1,usb_version=1",
                                "-drive", f"if=none,id=stick,file={stick},format=raw",
                                "-device", "usb-storage,bus=ehci.0,port=2,drive=stick,id=stick"]
        process = start_qemu(iso, disk, qmp_path, extra)
        try:
            output = read_until(process, b"sytem:/> ", 20)
            qmp = Qmp(qmp_path)
            for found in (b"USB: disk 12, 128 MiB, volume D:.", b"USB: QEMU USB Tablet (tablet) on port 1."):
                if found.decode() not in output:
                    output += read_until(process, found, 30)
            listed = type_line(process, "usb")
            lines = listed.splitlines()
            if not any(line.startswith("8 ") and "080650  QEMU USB HARDDRIVE" in line for line in lines):
                raise AssertionError(f"The stick is not on the EHCI controller (bus 8):\n{listed}")
            if not any("0627:0001" in line and "QEMU USB Tablet" in line and not line.startswith("8 ")
                       for line in lines):
                raise AssertionError(f"The tablet did not go to the companion UHCI controller:\n{listed}")
            output += listed
            started = time.monotonic()
            output += type_line(process, "cp /D/GUI/MEDIA.BIN /EREAD.BIN", timeout=60)
            output += type_line(process, "cp /GUI/Media.bin /D/EHCI.BIN", timeout=60)
            copied = time.monotonic() - started
            output += type_line(process, "disks")
            require(output, ["Copied /D/GUI/MEDIA.BIN -> /EREAD.BIN", "Copied /GUI/Media.bin -> /D/EHCI.BIN",
                             "disk 12: QEMU QEMU HARDDISK"])
            qmp.command("device_del", id="stick")
            output += read_until(process, b"USB: QEMU USB HARDDRIVE (storage) removed from port 2.", 10)
            mounted = type_line(process, "mount")
            if "disk 12" in mounted:
                raise AssertionError(f"The USB volume stayed after the stick went:\n{mounted}")
            return output + mounted + f"\n(both copies in {copied:.1f} s)\n"
        finally:
            process.terminate()
            process.communicate(timeout=5)


def uhci_storage_session(iso, disk, stick):
    """A USB stick on a UHCI controller (full speed, bulk-only and SCSI): it becomes disk 12
    with volume D:, a file read from it and one written to it arrive whole, the driver's
    selftest finds the dangerous requests refused, and the volume goes with the stick."""
    with tempfile.TemporaryDirectory() as temporary:
        qmp_path = str(Path(temporary) / "qmp.sock")
        extra = ["-usb", "-drive", f"if=none,id=stick,file={stick},format=raw",
                 "-device", "usb-storage,bus=usb-bus.0,drive=stick,id=stick"]
        process = start_qemu(iso, disk, qmp_path, extra)
        try:
            output = read_until(process, b"sytem:/> ", 20)
            found = b"USB: disk 12, 128 MiB, volume D:."
            if found.decode() not in output:
                output += read_until(process, found, 30)
            qmp = Qmp(qmp_path)
            listed = type_line(process, "usb")
            require(listed, ["46F4:0001  080650  QEMU USB HARDDRIVE"])
            output += listed
            output += type_line(process, "cp /D/GUI/MEDIA.BIN /UREAD.BIN", timeout=60)
            output += type_line(process, "cp /GUI/Media.bin /D/UHCI.BIN", timeout=60)
            output += type_line(process, "disks")
            output += type_line(process, "driver stop usb", timeout=20)
            output += wait_output(process, type_line(process, "driver start usb selftest", timeout=20),
                                  "USB: disk 12, 128 MiB, volume D:.", 30)
            require(output, ["Copied /D/GUI/MEDIA.BIN -> /UREAD.BIN", "Copied /GUI/Media.bin -> /D/UHCI.BIN",
                             "disk 12: QEMU QEMU HARDDISK", "USB: dangerous requests are refused."])
            if "FAIL" in output:
                raise AssertionError(f"USB selftest:\n{output}")
            qmp.command("device_del", id="stick")
            output += read_until(process, b"USB: QEMU USB HARDDRIVE (storage) removed from port", 10)
            mounted = type_line(process, "mount")
            if "disk 12" in mounted:
                raise AssertionError(f"The USB volume stayed after the stick went:\n{mounted}")
            return output + mounted
        finally:
            process.terminate()
            process.communicate(timeout=5)


def timer_session(iso, disk):
    """Machines without a PIT: the local APIC timer takes over, calibrated by the HPET and,
    without one, by the RTC; processes still run, and halt turns the machine off (ACPI)."""
    output = ""
    for machine, source in (("pc,pit=off", "by HPET"), ("q35,pit=off,hpet=off", "by RTC")):
        process = start_qemu(iso, disk, None, ["-machine", machine])
        try:
            text = read_until(process, b"sytem:/> ", 30)
            require(text, ["Timer: local APIC (no PIT interrupts), TSC ", source])
            text += type_line(process, "Tests/PROCTEST.BIN", timeout=60)
            require(text, ["proctest: all tests passed"])
            process.stdin.write(b"halt\n")
            process.stdin.flush()
            text += read_until(process, b"System halted.", 10)
            process.wait(timeout=15)
            output += text
        finally:
            if process.poll() is None:
                process.terminate()
            process.communicate(timeout=5)
    return output


def power_session(iso, disk, config_disk, battery):
    """ACPI (README: Zasilanie): without a battery and with S3 off, power says so, power suspend
    refuses and the power button (QMP system_powerdown) turns the machine off. With the test
    SSDT (tools/acpi/battery.asl, read by the AML interpreter through PCI_Config and
    SystemMemory) the battery and the AC adapter show; with S3=1 in BOOT.CFG power suspend
    sleeps, QEMU wakes the machine and the shell, the disk and processes go on; with two
    processors S3 refuses."""
    output = ""
    with tempfile.TemporaryDirectory() as temporary:
        qmp_path = str(Path(temporary) / "qmp.sock")
        process = start_qemu(iso, disk, qmp_path)
        try:
            qmp = qmp_connect(qmp_path)
            text = read_until(process, b"sytem:/> ", 30)
            text += type_line(process, "power")
            text += type_line(process, "power suspend")
            text += type_line(process, "power now")
            require(text, ["ACPI: ", "Battery: none.", "Power button: watched, pressed 0 times.",
                           "Sleep (S3): off; S3=1 in BOOT.CFG turns it on.",
                           "Sleep is off: S3=1 in BOOT.CFG turns it on", "Usage: power [suspend]"])
            qmp.command("system_powerdown")
            text += read_until(process, b"Power button: shutting down.", 10)
            process.wait(timeout=15)
            output += text
        finally:
            if process.poll() is None:
                process.terminate()
            process.communicate(timeout=5)

        if not battery or not Path(battery).exists():
            print("SKIP power: no ACPI test table (iasl of the ACPICA tools makes build/acpi/battery.aml)")
            return output
        set_boot_config(config_disk, ["S3=1"])
        table = ["-acpitable", f"file={battery}"]
        process = start_qemu(iso, config_disk, qmp_path, table)
        try:
            qmp = qmp_connect(qmp_path)
            text = read_until(process, b"sytem:/> ", 30)
            text += type_line(process, "power")
            require(text, ["1 battery, AC adapter, lid, power button.", "Lid: open.",
                           "Battery: 86%, charging, 0 h 33 min to full",
                           "Charge 43210 mWh of 50000 mWh (design 55000 mWh), rate 12345 mW",
                           "Model SYtem Test Battery, LION", "AC adapter: plugged in.",
                           "Sleep (S3): on (power suspend)."])
            process.stdin.write(b"power suspend\n")
            process.stdin.flush()
            text += read_until(process, b"Sleep: S3.", 10)
            wait_status(qmp, "suspended")
            qmp.command("system_wakeup")
            text += read_until(process, b"sytem:/> ", 20)
            require(text, ["Sleep: awake.", "Awake again."])
            text += type_line(process, "power")
            text += type_line(process, "cp /Docs/ReadMe.txt /AWAKE.TXT")
            text += type_line(process, "Tests/PROCTEST.BIN", timeout=120)
            require(text, ["proctest: all tests passed"])
            if text.count("Model SYtem Test Battery") != 2:
                raise AssertionError(f"power after the wake-up:\n{text}")
            text += type_line(process, "halt", "System halted.", 15)
            process.wait(timeout=15)
            output += text
        finally:
            if process.poll() is None:
                process.terminate()
            process.communicate(timeout=5)
        if read_disk_file(config_disk, "/AWAKE.TXT") != read_disk_file(config_disk, "/Docs/ReadMe.txt"):
            raise AssertionError("the file copied after S3 differs")

        process = start_qemu(iso, config_disk, None, table + ["-smp", "2"])
        try:
            text = read_until(process, b"sytem:/> ", 60)
            text += type_line(process, "power suspend")
            require(text, ["Sleep: it needs one processor (SMP=0 in BOOT.CFG).",
                           "The computer did not go to sleep."])
            output += text
        finally:
            process.terminate()
            process.communicate(timeout=5)
    return output


def desktop_sleep_session(iso, disk, battery):
    """The power button with POWERBUTTON=SUSPEND on the desktop: the session leader puts the
    computer to sleep; after the wake-up the compositor draws the same picture again."""
    set_boot_config(disk, ["S3=1", "POWERBUTTON=SUSPEND"])
    with tempfile.TemporaryDirectory() as temporary:
        qmp_path = str(Path(temporary) / "qmp.sock")
        dump = str(Path(temporary) / "screen.ppm")
        process = start_qemu(iso, disk, qmp_path, ["-acpitable", f"file={battery}"], desktop_boot=True)
        try:
            qmp = qmp_connect(qmp_path)
            wait_screen(qmp, dump, taskbar_shown, "the desktop starts", 90)
            time.sleep(8)  # the battery shows in the taskbar
            before = qmp.screen(dump)
            qmp.command("system_powerdown")
            wait_status(qmp, "suspended", 15)
            qmp.command("system_wakeup")
            text = read_until(process, b"Sleep: awake.", 15)

            def same(screen):
                # the clock in the taskbar may have turned to the next minute
                differing = sum(1 for y in range(0, screen[1] - 60, 4) for x in range(0, screen[0], 4)
                                if pixel(screen, x, y) != pixel(before, x, y))
                return screen[:2] == before[:2] and differing == 0

            wait_screen(qmp, dump, same, "the desktop looks as before the sleep", 15)
            return text
        finally:
            process.kill()
            process.communicate(timeout=5)


def smp_session(iso, disk, config_disk):
    """Several processors: with -smp 2 and 4 every processor starts, SMPTEST.ELF finds them
    and its refusals hold, the process, memory map and stress tests pass while programs run on
    all of them, and halt still turns the machine off. SMP=0 in BOOT.CFG keeps one."""
    output = ""
    for count in (2, 4):
        process = start_qemu(iso, disk, None, ["-smp", str(count)])
        try:
            text = read_until(process, b"sytem:/> ", 60)
            require(text, [f"Processors: {count}."])
            if "did not start" in text:
                raise AssertionError(f"a processor did not start with -smp {count}:\n{text}")
            for line, done, timeout in (("Tests/SMPTEST.ELF", "smptest: all tests passed", 120),
                                        ("Tests/PROCTEST.BIN", "proctest: all tests passed", 120),
                                        ("Tests/MAPTEST.ELF", "maptest: all tests passed", 180),
                                        ("Tests/STRESS.BIN", "stress: all tests passed", 300)):
                result = type_line(process, line, timeout=timeout)
                if "FAIL" in result or done not in result:
                    raise AssertionError(f"{line} with -smp {count} failed:\n{result}")
                text += result
            require(text, [f"     processors: {count}", f"busy children ran on {count} processors"])
            listed = type_line(process, "cpu", timeout=20) + type_line(process, "cpu 2 0", timeout=20)
            require(listed, [f"Processor {count - 1}: APIC ID ", "Permission denied: process is protected."])
            text += listed
            process.stdin.write(b"halt\n")
            process.stdin.flush()
            text += read_until(process, b"System halted.", 10)
            process.wait(timeout=15)
            output += text
        finally:
            if process.poll() is None:
                process.terminate()
            process.communicate(timeout=5)
    config = read_disk_file(config_disk, "/BOOT.CFG")
    comment = b"# SYtem startup program\r\n"
    if not config.startswith(comment):
        raise AssertionError(f"unexpected BOOT.CFG: {config!r}")
    setting = b"SMP=0\r\n"
    replaced = setting + b"#" + b"-" * (len(comment) - len(setting) - 3) + b"\r\n" + config[len(comment):]
    replace_disk_file(config_disk, "/BOOT.CFG", replaced)
    process = start_qemu(iso, config_disk, None, ["-smp", "4"])
    try:
        text = read_until(process, b"sytem:/> ", 60)
        require(text, ["Processors: 1 of 4 (SMP=0 in BOOT.CFG)."])
        result = type_line(process, "Tests/SMPTEST.ELF", timeout=120)
        require(result, ["     processors: 1", "SKIP spreading over processors", "smptest: all tests passed"])
        output += text + result
    finally:
        process.terminate()
        process.communicate(timeout=5)
    process = start_qemu(iso, disk, None, ["-smp", "2", "-fw_cfg", "name=opt/sytem/cmdline,string=text nosmp"],
                         desktop_boot=True)
    try:
        text = read_until(process, b"sytem:/> ", 60)
        require(text, ["Processors: 1 of 2 (boot option nosmp)."])
        output += text
    finally:
        process.terminate()
        process.communicate(timeout=5)
    return output
