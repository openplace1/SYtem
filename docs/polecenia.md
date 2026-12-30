# Polecenia

Tab dopełnia ostatnie słowo wiersza (w konsoli i w Terminalu, bo robi to jądro,
`src/proc/complete.c`): pierwsze słowo jako polecenie z `/BIN`, pozostałe jako nazwę pliku
lub folderu względem bieżącego katalogu albo podanej ścieżki. Folder dostaje `/`, plik spację,
a nazwa ze spacjami cudzysłów. Gdy pasuje kilka nazw, dopisuje się ich wspólny początek,
a jeśli nie ma czego dopisać, pod wierszem pojawia się ich lista.

| Polecenie | Działanie |
| --- | --- |
| `help`, `help edit`, `help run` | Lista poleceń lub szczegóły wybranego polecenia |
| `pwd`, `cd DOCS`, `cd ..`, `cd /` | Bieżący katalog i nawigacja |
| `ls`, `ls *.TXT`, `cat /Docs/ReadMe.txt` | Lista katalogu i odczyt plików tekstowych |
| `head /Docs/ReadMe.txt`, `tail -n 5 /System/Log.txt`, `wc /Docs/ReadMe.txt` | Pierwsze lub ostatnie wiersze pliku (bez `-n` 10) oraz liczba wierszy, słów i bajtów |
| `find /Docs`, `find / *.BMP`, `grep -i -n hello /Docs` | Nazwy pod folderem pasujące do wzorca; wiersze z tekstem w pliku albo w całym folderze (`-i` bez wielkości liter, `-n` z numerami) |
| `date` | Data i godzina strefy czasowej z `/System/REGION.CFG` |
| `touch NOWY.TXT`, `mkdir DANE` | Tworzenie pliku i katalogu |
| `rm NOWY.TXT`, `rm *.TXT`, `rmdir DANE` | Usuwanie plików i pustych katalogów |
| `edit NOTATKA.TXT` | Prosty edytor tekstu |
| `atstart`, `atstart add`, `atstart del`, `atstart replace` | Zarządzanie `/ATSTART.TXT` |
| `set NAME=value`, `set`, `unset NAME` | Zmienne sesji |
| `cp A.TXT B.TXT`, `mv B.TXT DANE/` | Kopiowanie plików, przenoszenie i zmiana nazw |
| `run /Tests/HELLO.BIN`, `/Tests/HELLO.BIN`, `TESTS/ELFTEST.ELF a b` | Uruchomienie programu SYB4 lub ELF (rozpoznawanego po zawartości) |
| `elfinfo /Tests/ELFTEST.ELF` | Nagłówek i segmenty pliku ELF oraz to, czy SYtem go uruchomi |
| `level /Tests/HELLO.BIN`, `level /Tests/HELLO.BIN kl` | Odczyt lub zmiana poziomu programu |
| `disks`, `mount`, `mount 1 2 E ro`, `mount -u E` | Dyski, partycje MBR/GPT i woluminy (opis w „Woluminy”) |
| `ps`, `kill 12` | Lista procesów i zatrzymanie procesu (opis niżej) |
| `driver`, `driver stop rtc`, `driver start drvtest calls` | Sterowniki z `/Drivers` (opis niżej) |
| `usb` | Klawiatury, myszy, tablety i huby USB, które znalazł sterownik USB |
| `net`, `net static 10.0.2.20/24 10.0.2.2`, `ping gateway` | Stan i ustawienia sieci, sprawdzenie połączenia (opis niżej) |
| `host example.com`, `fetch https://example.com`, `fetch http://10.0.2.2:8000/a.txt A.TXT` | Adresy nazwy z DNS; pobranie strony przez HTTP albo HTTPS (opis niżej) |
| `mem`, `about`, `echo tekst`, `clear` | Pamięć i liczba procesów, wersja, obsługa konsoli |
| `desktop` | Pulpit graficzny (opis niżej) |
| `exit` | Zamyka powłokę uruchomioną w oknie Terminal |
| `reboot`, `halt` | Restart i zatrzymanie |

Ścieżki bez `/` na początku są względne wobec `pwd`. `*` oraz `?` działają w
ostatnim członie ścieżki w `ls`, `cat`, `rm`, `rmdir`, `cp` i `mv`. Powłoka
przetwarza maksymalnie 64 dopasowania naraz. `cp` kopiuje pliki; `mv` może
przenosić również katalogi. `rmdir` usuwa tylko puste katalogi. Cel dla wielu
źródeł musi być istniejącym katalogiem. Nazwy mogą być długie, ze spacjami
i polskimi znakami; argument ze spacją ujmij w cudzysłów (`mkdir "/D/Nowy folder"`).

## Woluminy

Jądro czyta i zapisuje FAT12, FAT16, FAT32 (z długimi nazwami VFAT), exFAT
oraz ext4, a ext2 i ext3 czyta. Na ext4 działają ekstenty, sumy kontrolne
metadanych (crc32c) i grup, katalogi z indeksem htree (przy pierwszej zmianie
stają się zwykłymi katalogami, co Linux i `e2fsck` akceptują), dowiązania
symboliczne (widoczne, nieśledzone) i prawa dostępu. SYtem sam dziennika
(jbd2) nie prowadzi, ale dziennik, który Linux zostawił po nagłym wyłączeniu,
odtwarza przy montowaniu do zapisu, tak jak `e2fsck`: transakcje zakończone
blokiem commit trafiają na swoje miejsca z pominięciem bloków odwołanych
rekordem revoke, niezakończona transakcja jest pomijana, a potem dziennik jest
oznaczany jako pusty i znika flaga `needs_recovery`. Na konsoli pojawia się
`ext4: journal recovered: …`. Obsługiwany jest dziennik w i-węźle woluminu, bez
sum kontrolnych i z sumami v2/v3. Sum bloków sterownik nie sprawdza: polega na
tym, że jbd2 zapisuje commit dopiero po danych. Tylko do odczytu zostaje
wolumin z dziennikiem na osobnym urządzeniu, z fast commit, z async commit
albo z ponad 2048 rekordami revoke, wolumin montowany `ro` oraz wolumin z
listą sierot, którą sprząta Linux. Tylko do odczytu jest też wolumin z
funkcjami, których sterownik nie zapisuje (np. quota, bigalloc, ext2/ext3 bez
ekstentów). `mount` podaje powód. Po odtworzeniu zapisy SYtemu zostawiają
wolumin, który `e2fsck -f` uznaje za czysty. Sprawdza to `tools/check_fs.py`
na obrazach z przerwaną pracą, przygotowanych przez `debugfs` (`jo`, `jw`,
`jc`), porównując pliki z wynikiem odtworzenia przez `e2fsck`. Nazwy na ext4
rozróżniają wielkość liter; stare programy i aliasy 8.3 znajdują pliki mimo to. Wolumin z `/BOOT.CFG` albo `/SHELL.BIN` (albo dysk
RAM od GRUB-a) jest katalogiem głównym `/`, a każda inna partycja każdego dysku
dostaje literę i pojawia się jako katalog `/D`, `/E`… Płyta zostaje pod `/CD`.
Partycje to MBR (podstawowe 1–4 i logiczne od 5) oraz GPT (1–128).

`mount` pokazuje woluminy, `mount DYSK PARTYCJA [LITERA|/] [ro]` montuje
partycję (0 to cały dysk bez tablicy partycji), a `mount -u LITERA` odmontowuje.
Kopiowanie i przenoszenie działają między woluminami. Stare programy dostają
dla długich nazw aliasy 8.3 (na FAT zapisane na dysku, na exFAT liczone: dwa
znaki, skrót i `~1`), więc działają bez zmian. Pliki systemu mają długie nazwy
(`/GUI/Apps/Setup.bin`, `/Docs/ReadMe.txt`, `/Pictures/Wallpapers`; tabela w
`tools/long_names.py`). Chronione programy zmieniły tylko wielkość liter, więc
ich aliasy 8.3 to dawne nazwy. Kilka nazw zmieniło się bardziej (`Calculator`,
`CharacterMap`, `SystemInfo`, `Compositor`, `Wallpaper`, `Wallpapers`,
`Screenshots`, `Languages`): gdy dawna ścieżka niczego nie nazywa, jądro otwiera
nową (`legacy_names` w `src/fs/vfs.c`), więc stare ustawienia, skróty i
przypięcia działają dalej. Wolumin exFAT, którego nie
odmontowano czysto, jest tylko do odczytu, dopóki nie sprawdzi go `fsck`.
Dyski SATA obsługuje sterownik AHCI w jądrze (kontroler PCI klasy 01:06:01):
dyski dostają numery 4–8 po czterech miejscach IDE, a napęd CD/DVD na SATA działa
jako `/CD` jak na IDE. Jądro trzyma cały DMA kontrolera (strony poleceń i bufor
pośredni), więc kontroler nie widzi pamięci programów. System startuje też z
dysku SATA (np. QEMU `-M q35`).
Dyski NVMe (kontroler PCI klasy 01:08:02, np. w laptopach) obsługuje sterownik
`nvme.c` w jądrze: dostają numery 10 i 11 (po RAM-dysku 9), działają tak samo
(`fdisk 10`, `format`, `install 10`) i system z nich startuje. Jak przy AHCI,
jądro trzyma kolejki i bufory pośrednie, więc kontroler nie widzi pamięci
programów. Sterownik prosi o cztery kolejki I/O (Set Features). Kolejka 1 jest
odpytywana i obsługuje wywołania, które nie mogą zasnąć: start systemu, surowy
zapis dysku i wszystko poza blokadą woluminu. Kolejki 2–4 zgłaszają
zakończenie polecenia przerwaniem MSI-X (albo MSI) na wektor 0x30+n przez
lokalny APIC. Program, którego wywołanie systemowe czeka na dysk, najpierw
przez 50 µs odpytuje, a potem zasypia; procesor w tym czasie wykonuje inne
procesy albo czeka w `hlt`. Zgubione przerwanie kosztuje najwyżej jeden tik,
bo śpiący sprawdza kolejkę co tik. Bez MSI, z jedną przyznaną kolejką albo z
opcją startową `polled` wszystko jest odpytywane jak dawniej, a na konsoli
widać `NVMe: 1 I/O queue, polled` zamiast `NVMe: 4 I/O queues, interrupts by
MSI-X`. INTx nie jest używane, bo tę linię dzielą sterowniki Ring 3. Na jednym
rdzeniu kilka kolejek nie przyspiesza pojedynczego strumienia. Pozwala
natomiast, by polecenie odpytywane i polecenie śpiące szły naraz, bez
wspólnego bufora.
Obsługiwane są przestrzenie nazw z sektorami 512 B (najczęstsze ustawienie
fabryczne), do dwóch dysków. Gdy firmware umieści rejestry kontrolera powyżej
4 GiB (OVMF, część laptopów), jądro sięga do nich stroną 4 MiB z rozszerzeniem
PSE-36. W QEMU: `-drive file=nvme.img,if=none,id=n -device nvme,serial=1,drive=n`.

### Partycje, formatowanie i sprawdzanie

| Polecenie | Działanie |
|---|---|
| `fdisk` | Dyski, partycje (MBR i GPT) i ich woluminy |
| `fdisk 1 new gpt`, `fdisk 1 new mbr` | Nowa, pusta tablica partycji |
| `fdisk 1 add 100 exfat`, `fdisk 1 add rest linux` | Nowa partycja (MiB albo reszta dysku; typy `fat32`, `exfat`, `linux`, `efi`, `bios`) wyrównana do 1 MiB |
| `fdisk 1 del 2`, `fdisk 1 active 1` | Usunięcie partycji, partycja startowa MBR |
| `format 1 2 ext4 Dane`, `format E exfat Pendrive` | Nowy system plików (`fat12`, `fat16`, `fat32`, `fat`, `exfat`, `ext4`) i montowanie |
| `fsck E`, `fsck 1 2 repair` | Sprawdzenie (i naprawa) FAT, exFAT albo ext4 |

Tablica partycji dysku zmienia się tylko wtedy, gdy żaden jego wolumin nie
jest zamontowany; jądro przepuszcza wtedy surowy zapis wyłącznie do wnętrza
niezamontowanych partycji. `format` i `fsck` odmontowują wolumin na czas pracy
(z wyjątkiem woluminu systemowego, którego nie zmieniają). Polecenia działają
tylko wpisane w powłoce systemowej (przepustka `DISKS`). `fsck` sprawdza na FAT
łańcuchy, katalogi i zgubione klastry; na exFAT zbiory wpisów, klastry użyte
dwa razy i mapę bitową; na ext4 sumy kontrolne grup, liczniki wolnych bloków i
i-węzłów oraz znacznik czystego odmontowania. Naprawa przywraca zapis woluminu,
który po przerwanej pracy był tylko do odczytu. ext4 tworzony przez `format`
nie ma dziennika (Linux go montuje; `tune2fs -j` może go dodać).

Ekran tekstowy rozumie UTF-8. Znaki, które ma czcionka VGA (CP437: litery
zachodnie, ramki, `½`, `°`), pokazuje wprost, polskie i inne litery z
akcentami jako litery bez ogonków (`ż` → `z`), a pozostałe jako `?`. Linia
szeregowa i okna Terminala dostają bajty bez zmian, a `cat` nie zamienia już
bajtów UTF-8 na kropki.

`zip ARCHIWUM.ZIP PLIK|FOLDER...` pakuje pliki i foldery (z zawartością) do
archiwum ZIP z kompresją Deflate, a `unzip ARCHIWUM.ZIP [FOLDER]` je rozpakowuje
(`unzip -l` tylko wypisuje). Nazwy są w UTF-8, archiwum i każdy plik w nim mają
najwyżej 8 MiB; nazwy z `..` albo ścieżką bezwzględną są pomijane. Oba polecenia
są programami ELF w `/BIN`. Files pokazuje długie nazwy (VFAT, exFAT, ext4) i
zachowuje je przy kopiowaniu, przenoszeniu i tworzeniu.

Files ma też kosz: `Delete` przenosi zaznaczone elementy woluminu systemowego do
`/TRASH` (miejsce *Trash* w panelu; skąd pochodzą, zapisuje `/GUI/TRASH.CFG`),
skąd *Restore from Trash* odkłada je na miejsce, a *Empty Trash* w menu folderu
usuwa wszystko. `Shift+Delete`, *Delete for good* oraz elementy innych woluminów
są usuwane od razu. `Ctrl+F` (albo *Search...*) szuka nazw zawierających tekst
we wszystkich podfolderach; wyniki pokazują ścieżki względne, a przejście w inne
miejsce kończy wyszukiwanie. *Compress to ZIP* pakuje zaznaczone elementy, a
*Extract here* rozpakowuje archiwum do nowego folderu (przez `zip` i `unzip`).

Program *Disks* (`/GUI/Apps/Disks.bin`, w menu Start w folderze *System*)
pokazuje dyski, partycje i woluminy, robi nowe tablice GPT/MBR, dodaje i usuwa
partycje, formatuje (FAT32, FAT według rozmiaru, exFAT, ext4), sprawdza z naprawą
oraz montuje i odmontowuje. Każda zmiana dysku wymaga potwierdzenia; tablicy
dysku systemowego i woluminu systemowego zmienić się nie da. Jądro daje
przepustkę `DISKS` tylko temu plikowi.

`make check` formatuje woluminy każdego rodzaju (`tools/check_fs.py`), puszcza na
nich FSTEST w QEMU i sprawdza je potem `fsck.fat`, `e2fsck` oraz
`tools/check_exfat.py`. `/Tests/FSTEST.ELF /D` mocno testuje wolumin: 150 plików z długimi nazwami,
dziury, duży plik, zagnieżdżone katalogi, zmiany nazw i ten sam wolny obszar na
końcu.

## Edytor

`edit PLIK.TXT` otwiera istniejący plik lub zaczyna nowy. Na ekranie pojawi
się dotychczasowa treść pliku, a pod nią miejsce na nowe linie. Wpisuj tekst
i zatwierdzaj każdą linię klawiszem Enter. Aby zapisać plik i wrócić do
powłoki, wpisz samo `:` w osobnej linii i naciśnij Enter. Tylko taka linia
kończy edycję; na przykład `:tekst` zostanie zapisany jako zwykły tekst.
Nowe linie są dopisywane na końcu pliku. Limit pliku to 8192 bajtów ASCII.

```text
edit NOTATKA.TXT
Pierwsza linia
Druga linia
:
```

## Poziomy `kl` i `app`

Domyślnie każdy plik `.BIN` działa jako `app` w Ring 3. Program widzi tylko
własny obszar pamięci (256 KiB); pamięć jądra i porty I/O są chronione przez
stronicowanie i uprawnienia procesora. Wywołania systemowe przechodzą przez
`int 0x80`. Błąd ochrony pamięci lub portu kończy program, a powłoka działa dalej.
Jądro sprawdza każdy bufor przekazany w wywołaniu; jeden zapis pliku obejmuje do
8 MiB (obrazy z Painta), a pliki czyta się kawałkami przez `read_at`.

Poziom można ustawić poleceniem:

```text
level /Tests/RING.BIN       # pokaż poziom
level /Tests/RING.BIN kl    # ostrzeżenie; wpisz YES, aby ustawić Ring 0
level /Tests/RING.BIN app   # wróć do Ring 3
/Tests/RING.BIN             # pokaż bieżący ring procesora
```

Ścieżka może być względna lub bezwzględna. Zmiany są zapisywane w
`/LEVELS.CFG` i obowiązują po restarcie. Polecenie `level` musi być wpisane
bezpośrednio w powłoce systemowej (PID 1) w trybie tekstowym; wpis w `/ATSTART.TXT` i wywołanie polecenia przez inny
program nie nadają uprawnienia do zmiany poziomu. Program `app` nie może też
zapisywać `/LEVELS.CFG`, `/BOOT.CFG`, pliku powłoki, `/BIN/LEVEL.BIN`,
`/BIN/MOUNT.BIN`, `/GUI/Desktop.bin`, `/GUI/Apps/Setup.bin`, plików w
`/GUI/Core` ani plików oznaczonych jako `kl`.
Montowanie dysku wymaga wpisania `mount` w powłoce systemowej albo programu w
Ring 0.

Program Ring 0 może zgłosić zmianę poziomu przez API. Przy każdej próbie
ustawienia `kl`, także z programu Ring 0, jądro pokazuje ostrzeżenie i czeka
na dokładny wpis `YES`; inna odpowiedź anuluje zmianę. `kl` daje programowi
pełny dostęp do jądra, pamięci i sprzętu, więc używaj go tylko z zaufanymi
plikami. `RING.BIN`, `IOPROBE.BIN`, `MEMPROBE.BIN` i `LEVELTRY.BIN` w `/Tests` pokazują
poziomy, ochronę i potwierdzanie zmian.

Kod działający w Ring 0 może technicznie ominąć API i zmienić pamięć jądra
bez pytania. To ograniczenie procesora, dlatego uruchomienie obcego programu
na poziomie `kl` wymaga szczególnej ostrożności. Konta (niżej) nie chronią
danych na dysku wyjętym z komputera ani przed programami `kl`.

## Konta użytkowników

Bez kont system działa jak dotąd: każdy program ma konto systemowe i może
wszystko, na co pozwalają poziomy i przepustki. Pierwsze konto, zawsze
administratora, dodaje `user add NAZWA` w powłoce systemowej albo program
*Accounts* (menu Start, folder *System*). Od następnego startu pulpit zaczyna
od ekranu logowania (`/GUI/Core/Login.bin`): rozmyta i przyciemniona tapeta,
godzina i dzień u góry, w środku okrągły obrazek konta z jego pierwszą literą,
nazwa i szklane pole hasła (kropki); pozostałe konta stoją w rzędzie w lewym
dolnym rogu (klik albo strzałki), a w prawym dolnym rogu są okrągłe przyciski
Restart i Shut down. Enter albo strzałka w polu wysyła nazwę i hasło do
`/GUI/Desktop.bin`, który loguje sam siebie (`ACCOUNT_LOGIN`, tylko przed
zalogowaniem i tylko on), więc pasek zadań, tapeta i każdy program sesji należą
do tego konta. Złe hasło potrząsa polem i opóźnia następną próbę o sekundę.
Konto z włączonym logowaniem automatycznym (powitanie albo Ustawienia > Region,
szósty element `:auto` w `/ACCOUNTS.CFG`) otwiera pulpit bez pytania, ale tylko
raz po starcie: po *Wyloguj* ekran logowania pyta znowu.
W trybie tekstowym (albo po `logout`) powłoka systemowa przed czymkolwiek, także
przed `/ATSTART.TXT`, pyta o nazwę i hasło; wpisuje się je w jądrze, a hasło
widać jako gwiazdki. Przy starcie do pulpitu `/ATSTART.TXT` wykonuje się przed
logowaniem, na koncie systemowym.
Programy dziedziczą konto po rodzicu, a `USER` i `HOME` są w ich środowisku.
Powłoka zaczyna w folderze domowym `/HOME/NAZWA`.

| Polecenie | Działanie |
| --- | --- |
| `whoami` | pokazuje konto |
| `logout` | kończy programy sesji i pyta o nowe logowanie (tylko powłoka systemowa) |
| `user` | lista kont |
| `user add NAZWA [admin]` | nowe konto (hasło dwa razy) |
| `user remove NAZWA` | usuwa konto; folder domowy zostaje |
| `user password [NAZWA]` | zmiana hasła; własnego po podaniu starego |
| `user admin NAZWA yes\|no` | rola administratora |

Administrator może to samo co konto systemowe; zarządzanie kontami wymaga
wpisania `user` w powłoce systemowej albo programu *Accounts* uruchomionego
przez administratora. Zwykłe konto nie odczyta ani nie zmieni cudzych
folderów domowych i nie zmieni `/BIN`, `/BOOT`, `/Drivers`, `/GUI/Apps`,
`/GUI/Core`, `/Store`, `/System`, `/SHELL.BIN`, `/BOOT.CFG` ani `/ATSTART.TXT`;
programy do `/GUI/Apps` instaluje tylko przez SYStore. Nie dostaje
przepustek `level`, `mount`, `driver`, `net` ani narzędzi dysków. Settings,
Drivers, Disks i Accounts działają u niego bez uprawnień, a `kill` kończy
tylko jego własne programy. Konta leżą w `/ACCOUNTS.CFG`, którego żaden
program nie odczyta ani nie zmieni. Hasła są zapisane jako PBKDF2-HMAC-SHA-256
z 16 bajtami losowej soli i liczbą rund w rekordzie (`:r600000` na końcu wiersza).
Nowe hasła dostają 600 000 rund (`ACCOUNT_ROUNDS`, zalecenie OWASP dla
PBKDF2-HMAC-SHA-256). W QEMU bez KVM logowanie trwa ok. 2 s, z KVM ułamek
sekundy. Jądro co 1024 rundy oddaje procesor innym procesom, więc pulpit nie
staje. Wiersze ze starszych wersji, bez `:r`, oznaczają 4096 rund i nadal się
logują. Po pierwszym poprawnym haśle jądro zapisuje taki klucz od nowa, z nową
solą i 600 000 rund. Starszy system nie przeczyta już nowego pliku kont.
Porównanie kluczy idzie w stałym czasie, a nieznana nazwa liczy się tak samo
długo jak znana. Każde kolejne błędne hasło dla tej samej nazwy czeka dwa razy
dłużej (1, 2, 4… do 30 s), a poprawne zeruje licznik. Usunięcie ostatniego
konta usuwa plik i przywraca pracę bez logowania. `make check` sprawdza konta w
`tools/check_accounts.py`, także instalację przez SYStore na zwykłym koncie oraz
powitanie z logowaniem automatycznym.

## Procesy

Każdy program `.BIN` uruchomiony przez powłokę, polecenie albo funkcję API
`spawn()` staje się procesem. Powłoka startowa ma PID 1; kolejne procesy dostają
rosnące numery, które nie są używane ponownie. Polecenie `ps` pokazuje PID,
rodzica, stan (`ready`, `running`, `waiting`, `exited`), średni udział w czasie
procesora od startu procesu (`CPU%`), zużyty czas procesora (`TIME`), zajętą
pamięć (strony programu, utworzona przez niego pamięć współdzielona, stos jądra
i tablice stron procesu) i plik; `[low]` oznacza niski priorytet:

```text
  PID PARENT STATE   CPU%     TIME     MEMORY PROGRAM
    1      0 waiting   0%     0.0s     36 KiB /System/Shell.bin [system]
    5      0 ready    56%     2.3s     52 KiB /Tests/PROCTEST.BIN
   77      1 running   0%     0.0s     28 KiB /BIN/PS.BIN
```

Powłoka czeka na zakończenie wpisanego polecenia. Program może jednak
uruchamiać inne procesy w tle (`spawn`) i czekać na nie (`wait`).
`PROCTEST.BIN background` zostawia w tle proces, który można obejrzeć przez
`ps` i zatrzymać przez `kill`. Liczbę procesów ogranicza tylko pamięć RAM.

Proces ma priorytet normalny albo niski (`PROCESS_PRIORITY_LOW`). Proces o niskim
priorytecie dostaje procesor, gdy żaden zwykły nie czeka, a mimo to najpóźniej
co 250 ms, więc nigdy nie stoi w miejscu. Nowy proces dziedziczy priorytet
rodzica. Obniżyć priorytet można na zasadach `kill`, a podnieść go z powrotem
mogą tylko programy systemowe, więc program nie odzyska więcej, niż dostał.

Zegar PIT przerywa pracę 250 razy na sekundę (co 4 ms), a program dostaje
procesor na co najmniej dwa takie tiki. Program, który nie oddaje procesora, i
tak zostaje wywłaszczony. Czas systemu liczy licznik cykli procesora (TSC),
skalibrowany przy starcie zegarem PIT, więc zgadza się z zegarem RTC także
wtedy, gdy jądro długo pracowało z wyłączonymi przerwaniami.

Nowsze komputery mogą nie mieć działającego PIT. Wtedy jądro kalibruje TSC
licznikiem HPET (adres z tabeli ACPI `HPET`), a bez niego częstotliwością z
CPUID (liście 0x15/0x16) albo, na samym końcu, pełną sekundą zegara RTC. Gdy
przerwanie PIT nie dociera do kontrolera przerwań, takty daje zegar lokalnego
APIC w trybie okresowym (250 Hz, skalibrowany przez TSC), a 8259 dalej
obsługuje resztę przerwań przez LINT0. Jądro pisze wtedy przy starcie np.
`Timer: local APIC (no PIT interrupts), TSC 2496 MHz by HPET, HPET.` W QEMU
sprawdza się to opcjami `-machine pc,pit=off` i `-machine pc,pit=off,hpet=off`.

`halt` zapisuje bufory systemów plików i wyłącza komputer przez ACPI (stan S5):
jądro szuka tablicy RSDP w obszarach BIOS-u i w regionach ACPI mapy pamięci
(tam zostawia ją UEFI), czyta FADT i pakiet `\_S5` z DSDT (tablice leżące nad
ostatnią pamięcią do użytku, np. gdy firmware wzięło końcówkę RAM-u na framebuffer
jak `ramfb` w QEMU, czyta przez własne okno urządzeń; sprawdza to sesja `ramfb` w
`make smoke`), w razie potrzeby
włącza tryb ACPI (`SMI_CMD`) i zapisuje `SLP_TYP` z `SLP_EN` do rejestrów
PM1a/PM1b, a na komputerach „hardware-reduced” do `SLEEP_CONTROL_REG`. Gdy to
nie zadziała, zostaje komunikat, że komputer można wyłączyć ręcznie.
`reboot` także najpierw zapisuje bufory. Proces czekający na klawisz,
na inny proces albo na `sleep()` nie zużywa czasu procesora, a gdy nic nie ma do
zrobienia, procesor czeka w instrukcji `hlt`. Każdy proces ma własny stos
jądra, własny stan koprocesora x87 i własną przestrzeń adresową:

| Adresy | Zawartość |
| --- | --- |
| `0x00000000`–`0x003FFFFF` | Jądro i niska pamięć, tylko Ring 0 |
| `0x00400000`–`0x0FFFFFFF` | Okno programu: 3 MiB od adresu ładowania z nagłówka, ze stosem na końcu |
| `0x00400000`–`0x2FFFFFFF` | Program ELF: segmenty, sterta i stos (szczegóły niżej) |
| `0x20000000`– | Pamięć karty dla programu `kl`, który sam włączył grafikę |
| `0x40000000`–`0xBEFFFFFF` | Pamięć współdzielona procesu: do 256 obiektów po najwyżej 16 MiB, każdy z niezamapowaną stroną ochronną |
| `0xC0000000`–`0xF7FFFFFF` | Cała pamięć RAM widziana przez jądro, tylko Ring 0 |
| `0xF8000000`– | Pamięć karty, do której jądro kopiuje obraz kompozytora, tylko Ring 0 |

Program Ring 3 widzi tylko własne okno programu i obiekty pamięci
współdzielonej, które sam utworzył albo które utworzono dla niego; odczyt
pamięci jądra albo innego procesu kończy się wyjątkiem 14 i zatrzymaniem
programu. Strony obrazu i
górna strona stosu są przydzielane przy starcie, pozostałe strony okna przy
pierwszym użyciu. Program `kl` dostaje od razu całe okno. Przy zakończeniu procesu jądro zwalnia jego strony, tablice
stron, stos jądra, zmienne, wiadomości, pamięć współdzieloną, pseudoterminale i
ewentualnie tryb graficzny. Obiekt pamięci współdzielonej powstaje tylko wtedy,
gdy po jego przydzieleniu zostaje zapas pamięci; inaczej `shm_create` zwraca
błąd braku pamięci.

Nad danymi programu Ring 3 leży 32 KiB niezamapowanych stron ochronnych. Stos,
który urośnie aż do nich, zatrzymuje program z komunikatem `Stack overflow;
program stopped.` zamiast nadpisać jego dane. Jądro zapamiętuje powód
zakończenia procesu (wyjście, `kill`, wyjątek procesora z adresem, brak
pamięci, przepełnienie stosu) i przekazuje go w wiadomościach `KERNEL_MSG_CHILD`
i `KERNEL_MSG_EXIT`.

W danej chwili z systemu plików korzysta jeden proces; inne czekają na swoją
kolej. Długa operacja, np. kopiowanie dużego pliku, co 4 ms oddaje na chwilę
procesor programom, które czekają na swoją kolej, więc kursor, okna i
programy niekorzystające z dysku działają dalej. Program `kl` dostaje dysk na
wyłączność, tak jak dawniej.

Jądro trzyma w pamięci 128 sektorów FAT i 128 sektorów katalogów (po 64 KiB),
więc wyszukanie pliku i przejście po jego łańcuchu klastrów zwykle nie sięga
dysku. Zmiany FAT trafiają na dysk razem przy zakończeniu operacji, a zapisy
katalogów od razu. Sąsiednie klastry pliku są czytane jednym poleceniem ATA
prosto do bufora programu, port danych dysku jest czytany i zapisywany po 32
bity, a odczyt kawałkami (`read_at`) zaczyna od miejsca, w którym skończył się
poprzedni, zamiast przechodzić łańcuch od początku.

`STRESS.BIN bench` mierzy typowe operacje. Mediana z trzech przebiegów w QEMU
(TCG, bez KVM) przed tymi zmianami i po nich:

| Operacja | Przed | Po |
| --- | --- | --- |
| Zapis pliku 4 MiB | 238 ms | 187 ms |
| Odczyt tego pliku po 64 KiB | 349 ms | 197 ms |
| Odczyt tego pliku po 4 KiB | 1818 ms | 195 ms |
| Kopia tego pliku | 517 ms | 381 ms |
| 50 razy start i koniec małego programu | 84 ms | 55 ms |
| Samo ładowanie Painta (104 KiB) | 3,6 ms | 2,2 ms |
| 200 nowych plików w jednym folderze | 192 ms | 49 ms |
| 1000 wyszukań tych plików | 389 ms | 61 ms |
| 20 razy lista tego folderu | 86 ms | 13 ms |
| Usunięcie 200 plików | 118 ms | 37 ms |

Przy braku pamięci `spawn()` zwraca błąd, a polecenie wpisane w powłoce
wypisuje `Not enough RAM to load a program.`. Program, który przy rosnącym
stosie lub danych nie dostanie strony, zostaje zatrzymany z komunikatem
`Out of memory; program stopped.`. Jądro trzyma 256 KiB tylko dla siebie.
Programy uruchomione w tle zostawiają wolne kolejne 256 KiB, więc nawet gdy
zapełnią pamięć, w powłoce nadal działają `ps` i `kill`.

`kill PID` zatrzymuje proces razem z programami, które uruchomił. Każdy program
może zatrzymać własne procesy potomne i zwykłe programy. Procesy systemowe
(oznaczone `[system]`, np. powłoka) i programy `kl` zatrzyma tylko polecenie
`kill` wpisane bezpośrednio w powłoce systemowej (PID 1) albo program Ring 0.
Procesu o PID 1 nie da się zatrzymać. Ten sam program uruchomiony inaczej, np.
jako `/BIN/KILL.BIN 6` albo w oknie Terminal na pulpicie, nie dostaje tego
uprawnienia.

Programy `kl` w formacie `SYB4` też są wywłaszczane.

`PROCTEST.BIN` bez argumentów sprawdza PID-y, wywłaszczanie, stan x87, izolację
pamięci, kopie zmiennych, przydział stron, uprawnienia `kill` i wywołań
sterowników, zwalnianie pamięci i zachowanie przy jej braku. Test zapełnia na
chwilę całą pamięć. `PROCTEST.BIN clock` przez 3 s sprawdza, czy zegar RTC
idzie razem z zegarem systemu.

`STRESS.BIN` (część `make check`) uruchamia i kończy 240 procesów, zabija 16
zajętych, zapełnia skrzynkę wiadomości, tworzy 100 obiektów pamięci
współdzielonej i 40 plików, które kopiuje, przenosi i usuwa; po każdej części
sprawdza, czy wolna pamięć wróciła do stanu sprzed testu. Potem sprawdza
stronę ochronną stosu, a w czasie kopiowania pliku 4 MiB mierzy najdłuższe
czekanie innego programu na procesor (wymagane poniżej 100 ms albo poniżej jednej
czwartej czasu kopii, bo pod emulacją na zajętym hoście wątek procesora czasem traci
procesor hosta; kopia, która zagłodziłaby inne programy, i tak tego nie spełni) i porównuje zegar
systemu z zegarem RTC. `STRESS.BIN hang` i `STRESS.BIN crash`, uruchomione w
oknie Terminal, otwierają okno, którego program przestaje odpowiadać albo kończy
się błędem.
