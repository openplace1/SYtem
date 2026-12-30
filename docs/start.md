# Start systemu

## Start systemu i `BOOT.CFG`

Po zamontowaniu dysku jądro przełącza ekran w tryb graficzny (rozdzielczość z
`RESOLUTION=` w `/GUI/SETUP.CFG`, domyślnie 800×600; po UEFI tryb firmware'u) i
pokazuje ekran startowy: napis SYtem na ciemnym tle i cienki zaokrąglony pasek
postępu, który rośnie z kolejnymi krokami startu (sterowniki, każdy uruchomiony
program). Tekst konsoli czeka w tym czasie w jej kopii (i jak zawsze idzie na COM1).
Powłoka systemowa wykonuje `/ATSTART.TXT` i sama uruchamia pulpit; kompozytor
przejmuje obraz w tym samym trybie i z tym samym obrazem, dopełnia pasek, gdy
pierwsze okna sesji (ekran logowania albo pulpit) są gotowe, i płynnie go
wygasza. Gdy pulpit nie może wystartować (brak karty graficznej) albo trzy razy z
rzędu kończy się po chwili, powłoka zostaje w trybie tekstowym z logowaniem w
konsoli. Pytanie programu w konsoli albo wyjątek procesora w jądrze też przywraca
tekst. Wylogowanie kończy sesję: wraca ekran startowy i zaczyna się następna.

Tryb tekstowy (awaryjny) włącza słowo `text` (albo `recovery`) w wierszu poleceń
jądra: pozycja „SYtem (recovery: text mode)” w menu GRUB-a, które pokazuje Esc
albo Shift przytrzymany przy starcie. W QEMU to samo daje
`-fw_cfg name=opt/sytem/cmdline,string=text` (tak startują testy). Wtedy
powłoka pokazuje znak zachęty, a `desktop` uruchamia pulpit jak dawniej.

GRUB ładuje `kernel.elf`. Jądro uruchamia sterowniki i montuje pierwszy znaleziony
wolumin FAT32, po czym czyta `/BOOT.CFG`. Przykładowa zawartość:

```text
SHELL=/System/Shell.bin
SMP=1
```

Wskazany program zostaje uruchomiony jako powłoka. `SMP=0` zostawia pracę
jednemu procesorowi (patrz „Wiele procesorów”); bez tej linii działają wszystkie.
`AML=0` wyłącza interpreter AML, `S3=1` włącza uśpienie, a
`POWERBUTTON=OFF|SUSPEND|IGNORE` mówi, co robi przycisk zasilania (patrz
„Zasilanie”), a `GPUSIM=ON|ALL` każe procesorowi rysować prośby programów o GPU tak, jak
narysowałby je układ (patrz „Symulowane GPU”), a `SCREENSIM=640x480` symuluje drugi
ekran obok pierwszego (`SCREENSIM=640x480,LEFT`: po jego lewej; patrz „Rozszerzony pulpit”). Gdy `BOOT.CFG` nie ma na
dysku, jądro próbuje `/SHELL.BIN`. Niepoprawny plik konfiguracyjny, brak FAT32
lub brak wskazanej powłoki zatrzymuje start z komunikatem błędu. Na dysku
demonstracyjnym jest także `/SHELL.BIN`, aby działał wariant domyślny.

Powłoka dla polecenia `ls` szuka `/BIN/LS.BIN`, dla `edit` — `/BIN/EDIT.BIN`
itd. Nazwy poleceń mają do 8 znaków. Plik `.BIN` można nadal uruchomić przez
`run /Tests/HELLO.BIN` albo wpisując `/Tests/HELLO.BIN`. Zmiana programu startowego wymaga
podmiany pliku wskazanego w `BOOT.CFG` albo zmiany tej ścieżki. Obecny edytor
dopisuje linie, więc istniejący `BOOT.CFG` należy najpierw usunąć i utworzyć
ponownie, jeśli chcesz zmienić jego treść z poziomu systemu.

### SYboot: własny program rozruchowy

SYboot (`boot/syboot/`) to własny program rozruchowy SYtemu dla 64-bitowego UEFI, napisany
od zera w C i asemblerze, bez GRUB-a i bez bibliotek UEFI (`efi.h` opisuje tylko to, czego
używa, według specyfikacji). Na pendrive'ie leży jako `/boot/syboot.efi`, a menu GRUB-a
(Esc przy starcie) na 64-bitowym UEFI ma pozycję „SYtem (live, SYboot: own boot loader)”,
która go uruchamia; w QEMU i na dysku można go też położyć jako `\EFI\BOOT\BOOTX64.EFI`.

Co robi, krok po kroku:
1. czyta `\boot\syboot.cfg` z partycji, z której go uruchomiono (linie `KERNEL=`, `MODULE=`,
   `OPTIONS=`, komentarze `#`); bez pliku bierze `\boot\kernel.elf` i, jeśli jest,
   `\boot\system.img` jako dysk RAM z opcją `live` — jak pozycja GRUB-a na pendrive'ie;
2. ładuje segmenty ELF jądra pod ich adresy fizyczne (od 1 MiB, poniżej 4 GiB);
3. kładzie dysk RAM możliwie nisko tuż za jądrem, bo jądro zatrzymuje dla siebie każdą ramkę
   poniżej jego końca;
4. informację Multiboot 1 (mapa pamięci z mapy UEFI, wiersz poleceń, moduł, nazwa „SYboot”,
   bufor ramki GOP w trybie, w którym zostawił go firmware) układa poniżej 1 MiB, z dala od
   0x7000–0xAFFF, gdzie jądro uruchamia pozostałe procesory;
5. opuszcza firmware (`ExitBootServices`, przy zmienionej mapie ponawia) i przez
   trampolinę (`trampoline.asm`, skopiowaną do strony poniżej 1 MiB) przechodzi z trybu
   długiego do 32-bitowego trybu chronionego bez stronicowania, czyli tak, jak Multiboot
   uruchamia jądro: EAX = 0x2BADB002, EBX = informacja.

Jądro wypisuje na początku nazwę programu, który je uruchomił („SYtem kernel | x86-64 |
SYboot”). Cały kod jest niezależny od położenia: `tools/make_efi.py` sam składa obraz PE32+
(jedna sekcja `.text` i pusta `.reloc`) i odrzuca plik ELF z jakąkolwiek relokacją, więc
firmware może załadować go gdziekolwiek. Błąd (brak jądra, zła linia `syboot.cfg`, zajęta
pamięć jądra) SYboot opisuje na ekranie, czeka na klawisz i wraca do firmware'u.

`make check` uruchamia `tools/test_syboot.c` (konfiguracja, plan ELF, mapa pamięci:
sortowanie, łączenie sąsiadów, typy UEFI na typy Multiboot, brak miejsca, `mem_upper` do
pierwszej dziury, kolory bufora ramki, układ struktury Multiboot) i `tools/check_syboot.py`:
QEMU z OVMF startuje przez SYboot do pulpitu na buforze ramki firmware'u, z `syboot.cfg`
o innych nazwach do powłoki z dyskiem RAM, a zły `syboot.cfg` zostaje odrzucony.

**SYboot dla BIOS-u.** `SYBOOT.BIN` (`bios_entry.asm`, `bios.c`, `bios_core.c`) to 32-bitowy
program ładowany pod 0x20000 w trybie rzeczywistym z numerem dysku w DL. Włącza A20,
przechodzi do trybu chronionego, a BIOS woła przez krótki powrót do trybu rzeczywistego
(`bios_call`). Odczytuje dysk, z którego wystartował, przez rozszerzenia INT 13h (porcjami po
32 KiB). Znajduje partycję FAT32 (GPT z ochronnym MBR albo zwykły MBR) z `\boot\syboot.cfg`
lub `\boot\kernel.elf` i czyta ją własnym czytnikiem FAT32 (nazwy 8.3). Mapę pamięci bierze
z E820 (posortowaną, z pierwszeństwem zarezerwowanych obszarów). Tryb ekranu wybiera przez
VBE: 32-bitowy z liniowym buforem ramki w natywnym rozmiarze panelu, inaczej 1024x768 albo
800x600, a opcja `text` zostawia tryb tekstowy. Natywny rozmiar bierze najpierw z VBIOS-u:
w ROM-ie karty (0xC0000) szuka tablicy Intela `$VBT`, w jej `BIOS_DATA_BLOCK` czyta typ panelu
(blok 40) i jego taktowanie (bloki 41 i 42: szczegółowe taktowanie, inaczej `x_res`/`y_res`).
Dopiero gdy jej nie ma, korzysta z EDID (VBE 4F15). To, co znalazł, dopisuje za swoją nazwą
w informacji Multiboot, a jądro zapisuje to w `/SYSTEM/LOG.TXT`, np. „Boot loader: SYboot-BIOS
screen 1366x768; panel 1366x768 (video BIOS); EDID none; VBE 32-bit: 640x480 800x600 …”.
Jeśli VBIOS nie ma trybu VBE w rozmiarze panelu (Toshiba z Ironlake ma tylko 1024x768,
640x480 i 800x600), SYboot ustawia 1024x768, a potem na karcie Intela (8086:0042 i 0046, jak
GPU.DRV) robi to samo co natywny tryb GPU.DRV, tym samym kodem (`apps/drivers/gpu_core.c`):
sprawdza, że potok pokazuje bufor ramki VBE i skaluje go na panel, wyłącza skalowanie, ustawia
źródło potoku na rozmiar panelu, a linie płaszczyzny na 64-bajtowo wyrównaną szerokość
(1366x768: 5504 bajty). Wcześniej sprawdza tak jak jądro przed przerzucaniem stron
(`flip_gtt_linear`), że każdą stronę nowego rozmiaru GTT mapuje w jednym ciągu na pamięć
graficzną za buforem ramki i że nie jest to RAM z mapy E820 (pamięć, którą podaje VBE, bywa
mniejsza niż to, co naprawdę jest zmapowane). Jeśli licznik klatek potoku stanie, przywraca
poprzednie rejestry; gdy w ogóle nie przełącza, log mówi dlaczego („native mode: …”). Jądro dostaje wtedy bufor ramki w natywnym
rozmiarze, a w logu jest „pipe A native 1366x768, the panel fitter off”. Opcja `vbe` w
`syboot.cfg` zostawia tryb VBE. Powłoka i polecenie `about`
podają program rozruchowy ze zmiennej `LOADER`, którą ustawia jądro (GRUB, SYboot,
SYboot-BIOS). Dalej robi to samo co wersja UEFI: ten sam
`syboot.cfg`, segmenty ELF, dysk RAM za jądrem, Multiboot 1 z nazwą „SYboot-BIOS”. Komunikaty
idą na ekran i na COM1. Uruchomić go można na dwa sposoby:
- **z GRUB-a**: menu na BIOS-ie (Esc przy starcie) ma pozycję „SYtem (live, SYboot: own boot
  loader)”, która poleceniem `ntldr /boot/syboot.bin` ładuje cały plik pod 0x20000;
- **bez GRUB-a**: `make usb-syboot` robi `build/sytem-usb-syboot.img`, w którym MBR to
  `mbr.asm` (440 bajtów). MBR wczytuje `SYBOOT.BIN` z partycji BIOS boot (od LBA 2048, pod
  0x1A8 numer sektora, pod 0x1B0 liczba sektorów) i skacze do niego. Na UEFI ten obraz dalej
  startuje GRUB.

`make check` uruchamia też `tools/test_syboot_bios.c`: E820, partycje GPT i MBR, czytanie
FAT32 w dowolnych kawałkach (na dyskach z `tools/make_syboot_disk.py`), wybór trybu VBE,
EDID i tablicę VBT (przesunięcia od `BIOS_DATA_BLOCK` i od bloku 42, `fp_timing` bez
szczegółowego taktowania, zły typ panelu, tablica za końcem ROM-u) i plan natywnego trybu
(tylko potok z buforem ramki VBE, który skaluje; dziura w GTT, RAM za GTT i koniec GTT
odrzucone). `check_syboot.py` startuje w QEMU z SeaBIOS cztery przypadki: obraz z MBR SYboota do
pulpitu na buforze VBE, pozycję GRUB-a, dysk MBR z `syboot.cfg` (opcja `text`) i zły
`syboot.cfg`. 32-bitowe UEFI dalej startuje GRUB.

## Polecenia startowe i zmienne

Po uruchomieniu powłoka czyta `/ATSTART.TXT` i wykonuje jego linie po kolei,
zanim pokaże pierwszy prompt. Puste linie i linie zaczynające się od `#` są
pomijane. Plik może mieć do 8192 bajtów, a pojedyncza linia do 255 znaków.
Przykład:

```text
# Wykonaj przy starcie
set GREETING=Hello
echo $GREETING
run /Tests/HELLO.BIN
```

`set NAME=value` ustawia zmienną w bieżącej sesji, `set` wypisuje zmienne,
a `unset NAME` ją usuwa. W poleceniach można używać `$NAME` albo `${NAME}`;
niezdefiniowana zmienna daje pusty tekst. Nazwa może mieć do 23 znaków, wartość
do 127, a jeden proces może mieć 32 zmienne. Aby zmienna była ustawiana także
po restarcie, dodaj do `/ATSTART.TXT` linię `set NAME=value`.

Zmienne i bieżący katalog należą do procesu. Nowy proces dostaje ich kopię od
rodzica, a zmiany w kopii nie wpływają na innych. Polecenia `set`, `unset`,
`cd`, `mv` (gdy przenosi bieżący katalog), `mount` i `atstart set|unset`
oddają po zakończeniu swój katalog i zmienne powłoce, która je uruchomiła i
na nie czeka. Robią to jawnie przez funkcję API `export_state()`.

Plikiem startowym można zarządzać bez opuszczania powłoki:

```text
atstart list                     # pokaż linie z numerami
atstart add echo Gotowe          # dopisz polecenie
atstart replace 2 echo Nowe      # zmień linię 2
atstart del 2                    # usuń linię 2
atstart set GREETING=Hello       # dodaj lub zmień zapisaną zmienną
atstart unset GREETING           # usuń zapisaną zmienną
atstart edit                     # otwórz edytor do dopisywania
atstart clear                    # wyczyść plik
```

W `atstart add` znak `$` jest zapisywany dosłownie. Wpis
`atstart add echo $GREETING` rozwinie zmienną dopiero przy następnym starcie. `atstart set` i
`atstart unset` aktualizują też zmienną bieżącej sesji.
