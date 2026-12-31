# Budowanie i uruchamianie

Wymagane są: `make`, `gcc` dla x86-64, `ld`, `nasm`, `grub-mkrescue`,
`grub-file`, `xorriso`, moduły GRUB `i386-pc`, `qemu-system-x86_64`, `python3`,
`mkfs.vfat` oraz fonty Noto dla przeglądarki (Noto Sans, Serif i Sans Mono, w
Arch Linux paczka `noto-fonts`, oraz Noto Color Emoji, paczka
`noto-fonts-emoji`). Budowanie kopiuje je z `/usr/share/fonts/noto`; inny folder
podaje `make FONT_DIR=/inny/folder`, a inny plik emoji `make EMOJI_FONT=plik.ttf`. Font
znaków chińskich, japońskich i koreańskich (Droid Sans Fallback, licencja Apache 2.0) leży w
repozytorium w `fonts/`; inny podaje `make CJK_FONT=plik.ttf` (TrueType z tabelą `glyf`).
Font systemu, Inter, i font kolumnowy JetBrains Mono (oba SIL OFL, licencje
`fonts/OFL-INTER.TXT` i `fonts/OFL-JBMONO.TXT`) też leżą w `fonts/`. Tapety rysuje
`python3` z numpy i Pillow (paczki `python-numpy` i `python-pillow`); bez nich powstaje
tylko mała `Hills.bmp`. `fsck.vfat` jest używany przez test, gdy jest dostępny, a `ffmpeg` z `libx264` przez `make check` do porównania dekoderów
H.264 i AAC z wzorcem (bez niego ta część jest pomijana), a Pillow z WebP do porównania
dekodera WebP z libwebp. `make check` potrzebuje też `iasl` (pakiet ACPICA, tablice testowe
ACPI) i kompilatora z AddressSanitizer i UBSan (GCC je ma), a `make fuzz` — `clang` z
libFuzzerem (w Arch Linux paczki `clang` i `compiler-rt`).

```sh
make check                    # ISO, dysk demo, dekodery wideo, dźwięku i WebP, stos sieciowy, interpreter AML i rdzeń szkła na gospodarzu, powtórki fuzzingu, kontrola -Werror i README, Multiboot i STRESS.BIN w QEMU
make smoke                    # test QEMU: pliki, edytor, procesy, poziomy, sterowniki, CD, USB (UHCI, xHCI, pendrive na obu), wiele procesorów, sieć z IPv6, virtio-net i odłączanym kablem, ACPI (bateria, przycisk, S3), dźwięk, stare formaty, pulpit i przeglądarka
make fuzz                     # fuzzing parserów z libFuzzerem, ASan i UBSan, FUZZ_TIME sekund na każdy (domyślnie 60)
make run-demo                 # QEMU z przykładowym dyskiem FAT32
make run-demo-headless        # to samo przez COM1 w terminalu
make run-usb                  # dysk demo z klawiaturą, myszą i tabletem USB (UHCI)
make run-xhci                 # to samo na xHCI (USB 3) z pendrive'em (kopia dysku demo w build/usb-stick.img)
make usb                      # obraz pendrive'a build/sytem-usb.img (GRUB dla BIOS i UEFI)
make run-live                 # ten obraz (na kopii) z BIOS-em; run-live-efi z UEFI (OVMF)
make run DISK_IMAGE=/sciezka/do/dysku.img
```

Wszystkie cele `run` dają maszynie 1 GiB RAM-u i używają KVM, gdy jest
dostępne (bez niego QEMU emuluje procesor samo). Dodają też kartę dźwiękową AC97
grającą przez PipeWire; `make run-demo SOUND=pa` (PulseAudio), `SOUND=alsa` albo
`SOUND=none` (bez głośników) wybiera inne wyjście QEMU.

`make demo-disk` tworzy `build/demo-disk.img` z partycją MBR/FAT32. W katalogu
głównym są tylko `BOOT.CFG`, `ATSTART.TXT` i zapasowy `SHELL.BIN`, a reszta leży
w folderach:

| Folder | Zawartość |
| --- | --- |
| `/BIN` | Osobne programy poleceń |
| `/Docs` | `GUIDE.TXT`, `README.TXT` i opis SDK `SDK.TXT` (z katalogu `docs/` repozytorium) |
| `/GUI` | Pulpit: `CORE` dla programów systemowych, `APPS` dla aplikacji, `WEB` i `FONTS` dla przeglądarki |
| `/Pictures` | Obrazy; tapety w `/Pictures/Wallpapers` |
| `/System` | Powłoka startowa `SHELL.BIN` i tekst polecenia `help` w `HELP.TXT` (z `apps/shell/data`): wiersz z użyciem polecenia, pod nim wiersze wcięte dwiema spacjami; `:before` i `:after` to wiersze nad i pod listą |
| `/Tests` | `HELLO.BIN`, programy do sprawdzenia ringów, test procesów `PROCTEST.BIN`, test obciążeniowy `STRESS.BIN`, przykłady starych 32-bitowych formatów `LEGACY1.BIN`, `LEGACY2.BIN` (odrzucane), test ELF `ELFTEST.ELF` i odrzucane pliki `ELF32.ELF`, `ELFDYN.ELF`, `ELFTLS.ELF` |

Skrypt `tools/make_demo_disk.py` przyjmuje programy katalogu głównego,
po `--` polecenia dla `/BIN`, a po drugim `--` pliki w dowolnych podkatalogach
w postaci `GUI/CORE/TASKBAR.BIN=build/gui/core/taskbar.bin`. Teksty dysku
(`BOOT.CFG`, `ATSTART.TXT`, `DOCS/README.TXT`, `DOCS/GUIDE.TXT`) są plikami w
`tools/disk`, kopiowanymi bajt w bajt (z końcami wierszy CRLF). Test `make smoke`
pracuje na kopiach tego obrazu. Po własnych zmianach na dysku demonstracyjnym
można go odtworzyć przez `make clean && make demo-disk`. Cele `run` dodają kartę
sieciową `-nic user,model=e1000` (sieć użytkownika QEMU: komputer dostaje
10.0.2.15, brama to 10.0.2.2, serwer DNS 10.0.2.3). QEMU w terminalu zamyka się skrótem
`Ctrl+A`, następnie `X`. Ścieżkę modułów GRUB można zmienić przez
`make GRUB_DIR=/inna/sciezka`.

## Pendrive i instalacja na dysku

`make usb` tworzy `build/sytem-usb.img`, obraz do zapisania na pendrive (np.
`dd if=build/sytem-usb.img of=/dev/sdX bs=4M conv=fsync` na Linuksie albo Rufus
w trybie DD; **cały pendrive zostanie nadpisany**). Ma tablicę GPT z dwiema
partycjami: partycję startową BIOS z GRUB-em (`core.img`, który ładuje kod z
pierwszego sektora) i partycję systemową EFI (FAT32) z
`EFI/BOOT/BOOTX64.EFI`, `BOOTIA32.EFI`, jądrem, `grub.cfg` i `SYSTEM.IMG`, czyli
woluminem systemowym. GRUB ładuje ten wolumin do pamięci jako dysk RAM (numer 9),
więc system z pendrive'a działa na każdym komputerze, który z niego wystartuje,
także bez sterownika USB pamięci masowej. Zmiany w nim znikają po wyłączeniu, a
partycja EFI pendrive'a jest widoczna jako `/D`. Potrzeba co najmniej 256 MiB
RAM-u. Budowanie wymaga `grub-mkimage` z platformami `i386-pc`, `x86_64-efi` i
`i386-efi` (`make GRUB_LIB=/inny/folder`).

Na komputerze z UEFI nie ma trybu tekstowego VGA: GRUB zostawia obraz graficzny
(GOP), a jądro rysuje w nim tekst konsoli 80×25 (powiększony, gdy ekran na to
pozwala) czcionką 8×16. Czcionka pochodzi przy budowaniu z czcionek konsoli
hosta (`CONSOLE_FONT`, domyślnie `default8x16.psfu.gz` z kbd); pulpit używa jej
zamiast czcionki z karty VGA. Pamięć jądro bierze z mapy pamięci Multiboot
(dziury firmware'u są pomijane).

Na komputerze z BIOS-em (legacy/CSM) pendrive i zainstalowany system proszą GRUB o tryb VBE
(`gfxpayload=1024x768x32,800x600x32,auto`, ustawiane po poleceniu `multiboot`, bo ono
nadpisuje tę zmienną według nagłówka jądra). Nagłówek Multiboot przyjmuje bufor ramki, ale
woli tryb tekstowy, więc obraz ISO i pozycja „recovery: text mode” zostają w trybie
tekstowym. Pulpit rysuje wtedy w buforze ramki VBE jak w buforze GOP; karta Bochs z QEMU
dalej pozwala zmieniać rozdzielczość.

System z pendrive'a startuje do pulpitu i od razu otwiera kreator
**Install SYtem** (`/GUI/Apps/Install.bin`, też w menu Start, folder *System*).
Kreator zajmuje cały ekran; kropki u góry pokazują krok, a Enter i Esc działają
jak *Continue* i *Back*:

1. powitanie: *Install* albo *Try SYtem* (zamyka kreator, system działa dalej z
   pamięci);
2. wybór dysku: karty z nazwą, rodzajem i rozmiarem; dysku, z którego działa
   system, i dysków za małych nie da się wybrać (strzałki też wybierają);
3. sposób: *Erase the disk and install* (nowa tablica GPT), *Install in the free
   space* (największe wolne miejsce dysku GPT, pozostałe partycje zostają) albo
   *Choose partitions*, oraz system plików woluminu (FAT32, exFAT, ext4);
4. przy wyborze partycji: tabela partycji dysku, w której tworzy się nowe
   (rodzaj: SYtem, EFI, BIOS boot, dane; rozmiar: 1 MiB, 64 MiB, 512 MiB, całe
   wolne miejsce), usuwa i wskazuje partycję na system. Partycja EFI jest
   potrzebna; jeśli ma już system plików FAT (np. Windowsa), zostaje
   i dostaje tylko pliki SYtemu (`EFI/SYTEM`, `boot/`), a cudzy
   `EFI/BOOT/BOOTX64.EFI` nie jest nadpisywany. Bez partycji BIOS boot dysk
   startuje tylko z UEFI. Zmiany trafiają na dysk dopiero po *Install*;
5. podsumowanie z ostrzeżeniem, co zostanie skasowane, i przycisk *Install*;
6. pasek postępu z bieżącym krokiem (kopiowanie plików to większa część);
7. *Restart* albo opis błędu. Wynik trafia też na konsolę (COM1).

Zainstalowany system nie dostaje kont ani folderów `/HOME` systemu, z którego
instalowano, za to dostaje `/System/FIRSTRUN.TXT`: pierwszy start pulpitu
zaczyna się od powitania z tworzeniem konta.

## Powitanie po instalacji

`/GUI/Core/Welcome.bin` startuje, gdy jest `/System/FIRSTRUN.TXT` i nie ma
jeszcze żadnego konta (sam plik przy istniejących kontach niczego nie otwiera,
a zwykłe konto nie może pisać do `/System`). Na tapecie stoi jedna karta z
matowego szkła; kroki przenikają się, a karta sprężyście zmienia wysokość:

1. **Język**: Polski (domyślnie), English, Deutsch, Français, Español albo Italiano
   (dwa rzędy po trzy; strzałki chodzą po nich); teksty zmieniają się od razu;
2. **Język i region**: klawiatura (polska programisty albo US), strefa czasowa
   (strzałki; domyślnie Europe/Warsaw z czasem letnim, obok godzina w tej
   strefie) i format daty (14.11.2026, 2026-11-14, 11/14/2026);
3. **Konto**: nazwa, hasło dwa razy i przełącznik *Loguj automatycznie*;
   pierwsze konto jest administratorem;
4. **Wygląd**: tapeta (sześć z dysku: jasne Silk, Alpine i Lagoon, ciemne
   Dusk, Aurora i Nebula) widoczna od razu w tle, motyw jasny albo ciemny (sam
   dobiera się do tapety, dopóki go nie zmienisz) i kolor akcentu;
5. **Gotowe**: ustawienia trafiają do `/GUI/SETUP.CFG` i `/System/REGION.CFG`,
   konto do `/ACCOUNTS.CFG`, `FIRSTRUN.TXT` znika, a pulpit loguje się od razu
   na nowe konto.

Enter przechodzi dalej, Esc wraca, Tab i strzałki przechodzą między polami.

## Język, klawiatura i strefa czasowa

`/System/REGION.CFG` trzyma `LANGUAGE=pl|en|de|fr|es|it`, `KEYBOARD=pl|us` i
`TIMEZONE=Europe/Warsaw` (UTC i 27 stref z regułami czasu letniego UE, USA i
Australii). Zmienia je powitanie albo strona *Region* w Ustawieniach (tylko
administrator). Teksty pochodzą z `/System/Languages/PL.TXT` (wiersze
`English=Polski`), a dla niemieckiego, francuskiego, hiszpańskiego i włoskiego z
`DE.TXT`, `FR.TXT`, `ES.TXT` i `IT.TXT` (`English=Deutsch` itd.); pomoc powłoki
jest po polsku w `/System/Languages/HELP_PL.TXT`, w pozostałych językach po
angielsku. Programy przepuszczają swoje angielskie teksty przez `tr()`
(`apps/lib/region.h`), a nowy program czyta język od razu (powłoka, która już
działa, zostaje przy swoim). Nazwy języków w Ustawieniach i w powitaniu są
zawsze w ich własnym języku. `make check` (`tools/translations.py`) pilnuje, by
każdy z czterech plików tłumaczył dokładnie te teksty co `PL.TXT`, z tymi samymi
końcami wierszy, tabulatorami i spacjami na końcach, bez powtórzonych kluczy, a
`tools/test_region.c` przepuszcza każdy wiersz pięciu plików przez `tr()`. W pliku
`\n` to koniec wiersza, a `\=` znak równości w angielskim tekście (pierwszy zwykły
`=` kończy klucz, np. `Sleep is off: S3\=1 in BOOT.CFG…=…`).
Układ polski daje ą ć ę ł ń ó ś ź ż z prawym Altem (AltGr) w oknach pulpitu;
konsola tekstowa zostaje przy układzie US. Klawiatura numeryczna działa
wszędzie: `* - + /` i Enter zawsze, cyfry i kropka przy włączonym NumLock (tak jest
od startu; dioda może tego nie pokazywać, bo system jej nie ustawia), a bez niego
albo z Shiftem strzałki, Home, End, Page Up/Down, Insert i Delete. Klawisz Pause jest
pomijany, a dodatkowy klawisz ISO obok lewego Shifta daje `\` i `|`
([keyboard.c](../src/drivers/keyboard.c), `tools/test_keyboard.c` w `make check`).
Zegar komputera trzyma UTC (TLS i
przeglądarka liczą na nim), a zegar paska, Kalendarz, Notatnik i wygaszacz
pokazują czas strefy.

`install DYSK [fat32|exfat|ext4] [free]` wpisany w uruchomionym systemie (najlepiej z
pendrive'a; w trybie tekstowym albo w Terminalu) robi to samo co kreator bez
okna. Po pytaniu (trzeba wpisać `YES`; słowo `yes` na końcu polecenia je
pomija) robi kolejno:

1. nową tablicę GPT: 1 MiB partycji startowej BIOS, 64 MiB partycji EFI, reszta
   na system (FAT32 domyślnie); z `free` te same trzy partycje w największym
   wolnym miejscu dysku GPT, a pozostałe zostają;
2. GRUB dla BIOS: kod w pierwszym sektorze i `core.img` w partycji BIOS boot;
3. partycję EFI z GRUB-em dla UEFI 64- i 32-bitowego, jądrem, `grub.cfg` i
   znacznikiem `boot/sytem.id`;
4. wolumin systemowy z kopią plików uruchomionego systemu.

Dysk startuje potem z BIOS-em i z UEFI. GRUB dla UEFI czyta konfigurację z
partycji, z której wystartował. GRUB dla BIOS-u (`grub/early-bios.cfg` wbudowany
w `core.img`) szuka partycji ze znacznikiem `/boot/sytem.id` najpierw na dysku,
z którego wystartował, więc partycja EFI nie musi mieć numeru 2 (bez znacznika:
partycja 2). Dysk, z którego działa system, jest odrzucany. Do instalacji potrzebne są pliki
`/BOOT` (jądro i GRUB), które ma każdy wolumin systemowy budowany przez `make`.
`make check` sprawdza na kopiach obrazów start z BIOS-em i z UEFI, instalację i
start zainstalowanego dysku (bez OVMF część UEFI jest pomijana), instalację w
wolnym miejscu obok partycji, która musi zostać nietknięta, oraz kreator
pulpitu prowadzony klawiszami.
