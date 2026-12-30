# Struktura projektu

| Katalog/plik | Odpowiedzialność |
| --- | --- |
| `src/boot.asm`, `linker.ld` | Wejście Multiboot i układ pamięci |
| `src/kernel.c`, `src/input.c` | Inicjalizacja, `BOOT.CFG` i kolejka wejścia |
| `src/drivers/` | VGA/COM1, klawiatura PS/2 (zamiana kodów na znaki i obsługa, gdy nie działa `PS2.DRV`), ATA (DMA bus master i PIO, LBA48) |
| `src/drivers/pci.c`, `src/drivers/nic.c` | Przegląd PCI oraz pierścienie i bufory karty e1000 z listą rejestrów dla sterownika (`src/include/e1000.h`) |
| `src/drivers/uhci.c` | Kontrolery USB UHCI: lista ramek, kolejki, deskryptory i bufory dla `USB.DRV`, transfery masowe dla dysków USB |
| `src/drivers/xhci.c` | Kontrolery USB 3 (xHCI): pierścienie poleceń, zdarzeń i transferów, konteksty urządzeń, transfery masowe |
| `src/storage/usbdisk.c` | Dyski USB (bulk-only, SCSI) na xHCI jako dyski 12–13 |
| `src/drivers/video.c`, `src/drivers/mouse.c` | Tryb graficzny BGA, powrót do trybu tekstowego, wskaźnik myszy oraz mysz PS/2 i VMware, gdy nie działa `PS2.DRV` |
| `src/drivers/timer.c`, `src/drivers/rtc.c` | Przerwanie zegara PIT (250 Hz) albo lokalnego APIC, czas z licznika TSC (kalibracja PIT, HPET, CPUID lub RTC) i zegar RTC (czas od sterownika albo własny odczyt układu) |
| `src/drivers/acpi.c` | Tablice ACPI (RSDP, FADT, FACS, ECDT, HPET, DSDT i SSDT), wyłączanie komputera i wpis stanu uśpienia |
| `src/drivers/aml.c` | Interpreter AML: przestrzeń nazw, metody, regiony i pola (pamięć, porty, PCI, EC) |
| `src/drivers/power.c`, `src/drivers/sleep.c` | Bateria, zasilacz, przycisk zasilania (`SYS_POWER`) i uśpienie S3 z odtworzeniem stanu |
| `src/storage/mbr.c` | Partycje MBR (z logicznymi) i GPT |
| `src/drivers/ahci.c` | Dyski i napędy ATAPI SATA na kontrolerach AHCI (DMA jądra, odpytywanie) |
| `src/drivers/nvme.c` | Dyski NVMe (kolejka administracyjna i do czterech kolejek I/O, DMA jądra, przerwania MSI-X/MSI z odpytywaniem jako zapasem) |
| `apps/disk/` | `fdisk`, `format`, `fsck` i wspólny kod tablic partycji (`disk.c`) |
| `src/fs/vfs.c`, `src/fs/fs_driver.h` | Tablica woluminów, litery, ścieżki, aliasy 8.3 i kopiowanie między woluminami |
| `src/fs/fat.c`, `src/fs/exfat.c`, `src/fs/ext4.c` | Sterowniki FAT12/16/32 z długimi nazwami, exFAT i ext4 |
| `apps/lib/mkfs.c`, `apps/lib/mkfs_ext4.c`, `tools/mkfs_image.c` | Formatowanie FAT12/16/32, exFAT i ext4 (w systemie i na komputerze budującym) |
| `src/arch.asm`, `src/arch.c`, `src/syscall.c` | GDT, TSS, IDT, PIC, przerwania, przełączanie kontekstu i wywołania systemowe |
| `src/random.c` | Losowe bajty dla programów (pula z przerwań, ChaCha20) |
| `src/crypto/` | SHA-2, HMAC, HKDF, AES-GCM, ChaCha20-Poly1305, X25519, ECDSA i RSA; jądro używa SHA-256 i ChaCha20, programy wszystkiego przez TLS |
| `src/mm/` | Ramki pamięci fizycznej, przestrzenie adresowe procesów, pamięć współdzielona i sterta jądra |
| `src/proc/` | Procesy, scheduler, ładowarka programów, wiadomości, pseudoterminale, sesja pulpitu i sterowniki (`driver.c`) |
| `apps/drivers/` | Sterowniki Ring 3 `RTC.DRV`, `PS2.DRV`, `E1000.DRV`, `VIRTIO.DRV`, `R8168.DRV`, `ALC.DRV` (wspólny rdzeń kart sieciowych w `netdrv.c`), `AC97.DRV` i `HDA.DRV` (wspólny mikser w `sounddrv.c`), `CD.DRV`, `USB.DRV` i `DRVTEST.DRV` oraz `DRIVERS.CFG`, `NETWORK.CFG`, `HOSTS` i certyfikaty główne `ROOTS.PEM`; wspólne stałe urządzeń PS/2 w `src/include/ps2.h` |
| `apps/wifi/` | Część Wi-Fi niezależna od karty: WPA2-Personal, 4-way handshake, CCMP i ramki 802.11 (`wpa.h`, test `tools/tests/test_wpa.c`) |
| `apps/net/` | Stos sieciowy sterownika (ARP, IPv4, ICMP, IPv6 z ND i SLAAC, UDP, TCP, DHCP, DNS, ustawienia), biblioteka klienta, klient HTTP oraz polecenia `net`, `ping`, `host` i `fetch` |
| `apps/lib/` | Biblioteki programów ELF: sterta na `brk` (`heap.c`), DEFLATE, gzip i zlib (`inflate.c`), fonty TrueType z wygładzaniem (`truetype.c`) oraz obrazki PNG, JPEG, GIF i WebP ze skalowaniem (`picture.c`, `webp.c`) |
| `apps/browser/` | Przeglądarka: okno i pobieranie (`browser.c`), silnik stron (`html.c`, `css.c`, `layout.c`, `paint.c`, `transform.c`, `anim.c`, `fonts.c`, `page.c`, opis w `engine.h`), pliki `/GUI/Web` (`web/`) i licencja fontów `OFL.TXT` |
| `apps/js/` | Silnik JavaScript: interfejs dla programów (`js.h`), lekser, parser i kompilator do kodu bajtowego (`lex.c`, `parse.c`, `compile.c`), maszyna (`run.c`), obiekty i odśmiecacz (`object.c`, `gc.c`), liczby double i BigInt (`num.c`, `math.c`, `bigint.c`), wyrażenia regularne (`regexp.c`, `regexps.c`) i obiekty wbudowane (pozostałe pliki), opis wnętrza w `engine.h` |
| `apps/tls/` | Klient TLS 1.3 (`tls.c`) i certyfikaty X.509 ze sprawdzaniem łańcucha do `/Drivers/ROOTS.PEM` (`x509.c`) |
| `src/levels.c` | Zapis poziomów w `/LEVELS.CFG` |
| `src/environment.c`, `apps/command/startup.c` | Zmienne procesów i zarządzanie `/ATSTART.TXT` |
| `apps/shell/`, `apps/command/` | Zewnętrzna powłoka, kod poleceń, ścieżek, wzorców i edytora oraz osobne programy poleceń |
| `apps/gui/` | Pulpit: `desktop.c`, kompozytor i programy `core/`, programy `apps/`, przykładowe aplikacje SYStore `store/` oraz wspólna biblioteka `lib/` z SDK kontrolek (`ui.h`, `ui.c`, `ui_dialogs.c`, `ui_icons.c`) |
| `apps/gui/core/composit/`, `apps/gui/apps/setup/` | Części kompozytora (`composit.c`) i Ustawień (`setup.c`) po tematach: okna, ramki i szkło, efekty, klawiatura, mysz, blokada ekranu…; każdy z tych plików `.c` dołącza swoje części w miejscu, gdzie stoją, więc to nadal jedna jednostka kompilacji z tym samym kodem |
| `docs/` | Opis systemu po rozdziałach (`*.md`) oraz dokumenty kopiowane do `/Docs` na dysku demonstracyjnym (`*.TXT`) |
| `apps/tests/` | Przykłady `SYB4`, testy ochrony (`sectest.c`: NX, SMEP/SMAP, ASLR), test procesów `proctest.c`, test ELF `elftest.c`, pomiar dysku `speed.c` oraz odrzucane przykłady 32-bitowe `LEGACY1`/`LEGACY2` |
| `src/include/elf.h`, `apps/elf_start.c`, `apps/elf_info.c` | Sprawdzanie plików ELF (wspólne dla jądra, `elfinfo` i pulpitu), start programów ELF z SDK i odczyt `.app_info` |
| `src/include/` | Publiczne interfejsy modułów |
| `tools/` | Obraz demonstracyjny, odrzucane pliki ELF (`make_test_elfs.py`), encje HTML, tablice Unicode i emoji dla przeglądarki (`make_entities.py`, `make_unicode.py`, `make_emoji.py`), znaki i emoji pulpitu (`make_glyphs.c`, `emoji-test.txt` z Unicode), testy dekoderów wideo i dźwięku (`test_h264.c`, `check_video.sh`, `test_aac.c`, `check_audio.sh`) i repozytorium SYStore (`make_store.py`, `store/`, publikacja na GitHubie `publish_store.py`, `store-repos.cfg`) |
| `tools/tests/` | Testy gospodarza w C (`test_*.c`, część `make check`): dekodery, stos sieciowy, GPU na symulowanym układzie, szkło, rysowanie, SYboot, SYStore, gry i inne |
| `tools/fuzz/` | Cele fuzzingu parserów, ich zaślepki na gospodarza, ziarna (`make_seeds.py`) i wejścia regresyjne (`regress/`) |
| `tools/acpi/`, `tools/tests/test_aml.c` | Tablice ACPI testów (ASL dla `iasl`) i test interpretera AML na gospodarzu |
| `tools/smoke/` | Testy QEMU `make smoke` po dziedzinach: wspólne narzędzia (`helpers.py`: QEMU, QMP, zrzuty ekranu), serwer stron testowych (`web.py`), system i urządzenia, pulpit, programy, SYStore, przeglądarka i grafika; kolejność w `suite.py`, uruchamianie `python3 tools/smoke OBRAZ.iso DYSK.img` |
| `tools/check_consistency.py` | Kontrola `-Werror` wszystkich kompilacji i zgodności dokumentacji (README i `docs/*.md`) z kodem (część `make check`) |
| `.github/workflows/ci.yml` | CI: `make check`, `make smoke` i `make fuzz` w kontenerze Arch Linux |

