# 64 bity

SYtem jest 64-bitowy (x86-64): jądro działa w trybie długim, a wszystkie
programy, sterowniki i testy są programami x86-64. Wersja 32-bitowa (i386)
została usunięta. Programy 32-bitowe (`SYB1`, `SYB2`, `SYB3`, ELF i386) system
odrzuca z jasnym komunikatem. Szczegóły są w `docs/PORT64.TXT` (na dysku
`/Docs/Port64.txt`):

- GRUB ładuje jądro przez Multiboot v1 w trybie 32-bitowym; `boot.asm`
  sprawdza procesor („SYtem needs a 64-bit (x86-64) processor.”), buduje
  tablice stron 4-poziomowe i przełącza się w tryb długi. Działa tak samo z
  BIOS-u i z UEFI (także 32-bitowego, przez GRUB `i386-efi`);
- każdy proces ma własne tablice PML4/PDPT; jądro, mapa pamięci fizycznej
  (do 896 MiB RAM) i okno urządzeń są wspólne i niedostępne z Ring 3. Rejestry
  urządzeń powyżej 4 GiB (np. NVMe pod UEFI) mapują strony 4 KiB;
- wywołania systemowe nadal idą przez `int 0x80` (numer w `rax`, argumenty w
  `rbx`, `rcx`, `rdx`, `rsi`, `rdi`). Adresy programów leżą poniżej 4 GiB, więc
  interfejs programów (`app_api_t`) się nie zmienił;
- programy mogą używać SSE/SSE2: jądro zapisuje stan FPU/SSE każdego procesu
  (`FXSAVE`), a samo kompiluje się bez SSE (`-mgeneral-regs-only`);
- nagłówek programów `.BIN` to teraz `SYB4`, a programy ELF są 64-bitowe
  (`ld -m elf_x86_64`).

Ograniczenie na teraz: jądro używa do 896 MiB RAM, a programy mają adresy
poniżej 4 GiB.

## Ochrona pamięci

Przy starcie jądro pisze, co włączyło, np. `Memory protection: NX, SMEP, SMAP`.
Starszy procesor bez którejś z tych funkcji działa dalej bez niej (`no SMEP`).

- **NX** (bit 63 wpisu tablicy stron, `EFER.NXE` ustawia `boot.asm`): wykonywać
  można tylko kod. Kod jądra (`.text`) jest tylko do odczytu i wykonania, stałe
  (`.rodata`) tylko do odczytu, a dane, stos jądra, pamięć fizyczna pod
  `0xC0000000` i okno urządzeń są bez prawa wykonania. Jądro działa z
  `CR0.WP`, więc samo też nie zapisze strony tylko do odczytu. W programach ELF
  prawa idą za flagami segmentów (`PF_X`, `PF_W`); stos, sterta i pamięć
  współdzielona nie dają się wykonać. Program `.BIN` (`SYB4`) to jeden płaski
  obraz kodu i danych, więc strony z treścią pliku zostają wykonywalne, a reszta
  okna (wyzerowane dane i stos) nie. Skok do stosu albo sterty kończy program
  wyjątkiem 14, a nie jądro.
- **SMEP** (`CR4` bit 20): jądro nie wykona kodu ze strony programu. Programy
  poziomu `kl` (Ring 0) mają dlatego strony bez bitu użytkownika.
- **SMAP** (`CR4` bit 21): jądro nie sięga do stron programu poza wywołaniem
  systemowym, które sprawdziło bufor. `process_user_range` po sprawdzeniu
  otwiera dostęp (`stac`), a każdy powrót z wywołania i każde wejście
  przerwania zamyka go (`clac`). `arch_switch` zapisuje `RFLAGS`, więc proces
  czekający w wywołaniu nie przekazuje otwartego dostępu następnemu. Gdy jądro
  dotknie strony programu poza tym oknem albo wykona ją (SMEP), zatrzymuje się
  tylko program, którego wywołanie trwało (`SMAP: kernel touched program
  memory`), a nie cały system.
- **ASLR**: każdy start programu ELF dostaje stos przesunięty losowo o 0–64 MiB
  w dół i stertę zaczynającą się o 0–16 MiB za ostatnim segmentem (strony 4 KiB,
  liczby z `src/random.c`). Plik `/System/SECURITY.CFG` z wierszem `ASLR=0`
  wyłącza losowanie do debugowania; jądro czyta go przy każdym starcie programu
  ELF. Programy `.BIN` ładują się pod adres z nagłówka i nie są przesuwane.
- bufory wywołań systemowych: `process_user_range` sprawdza adres i rozmiar bez
  przepełnienia (`address + size` nie zawija się za 4 GiB) i odrzuca pamięć
  jądra. Proces ma jeden wątek, a swoje strony zmienia tylko sam (`brk`, pamięć
  współdzielona), więc sprawdzony bufor zostaje ważny do końca wywołania.
  Struktury, które jądro czyta kilka razy, kopiuje najpierw do siebie (np.
  prostokąty `display_present`).

Test: `/Tests/SECTEST.ELF` ([sectest.c](../apps/tests/sectest.c)) sprawdza kod na
stosie, stercie i w danych, zapis do stałych, bufory w pamięci jądra i
zawijające się bufory oraz to, że trzy starty dostają różne adresy.
`SECTEST.ELF where` wypisuje adresy stosu i sterty. `make smoke` uruchamia go w
QEMU z `-cpu max` (NX, SMEP i SMAP), razem z `ELFTEST.ELF` i `PROCTEST.BIN`, i
sprawdza, że przy `ASLR=0` adresy się nie zmieniają.

## Mapy pamięci, fork i brak pamięci

- **`mmap`/`munmap`** (API w wersji 15): program dostaje strony wyzerowane przy
  pierwszym dotknięciu albo prywatną kopię pliku od podanego przesunięcia. Mapy
  leżą między `0x30001000` a `0x3FFFF000`, przy ASLR od losowego miejsca do
  16 MiB wyżej. Program ma ich najwyżej 16, każda kończy się niezmapowaną
  stroną strażniczą. Mapy nie są wykonywalne, a bez `MMAP_WRITE` są tylko do
  odczytu. Mapa pliku jest czytana od razu, więc błąd strony nigdy nie czeka na
  dysk. Zapisy zostają w pamięci, bez zapisu zwrotnego do pliku (brak
  `MAP_SHARED`). `munmap` usuwa całe strony, także ze środka mapy.
- **`process_fork`**: kopia programu wraca z tego samego wywołania z wynikiem 0,
  a rodzic dostaje PID dziecka. Strony są wspólne i kopiowane przy zapisie
  (COW): zapisywalne strony stają się w obu procesach tylko do odczytu z bitem
  programowym `PAGE_COW`, a `pmm` liczy właścicieli każdej ramki (do 256).
  Pierwszy zapis kopiuje stronę albo, gdy drugi właściciel już ją oddał, tylko
  przywraca prawo zapisu. Tak samo dzieje się, gdy w stronę pisze jądro, np.
  w bufor wywołania systemowego. Zwolnienie (koniec procesu, `brk`, `munmap`)
  odejmuje jednego właściciela. Dziecko działa w tle, bez przepustek.
  Rozwidlić się nie mogą programy `kl`, sterowniki, programy pulpitu z
  `/GUI/Core`, powłoka ani programy z pamięcią współdzieloną (okna):
  `PROCESS_NO_FORK`. Nie ma `exec`: dziecko uruchamia inny program przez `spawn`.
- **Pamięć podręczna dysku** (`src/storage/diskcache.c`): odczytane bloki 4 KiB
  zostają w wolnych ramkach, do 16 MiB i tylko ponad 25% wolnej pamięci RAM.
  Zapis idzie od razu na dysk i poprawia kopię w pamięci. Odłączenie pendrive'a
  usuwa jego bloki. Programy widzą tę pamięć jako wolną (`mem`, Tasks).
- **Brak pamięci**: zanim jądro odmówi programowi ramki albo startu nowego
  programu, oddaje bloki z pamięci podręcznej dysku według algorytmu zegarowego
  (clock). Gdy i to nie wystarczy, a wolne zostało mniej niż 1/16 RAM-u (albo
  mniej niż 4 MiB), pisze `Memory is low: … KiB free.` na konsoli i wysyła
  kompozytorowi `KERNEL_MSG_MEMORY`; pulpit pokazuje powiadomienie *Memory is
  low* (najwyżej co 10 s). Program, któremu zabrakło strony, kończy się jak
  dotąd, a reszta systemu działa dalej. Pliku wymiany (swap) nie ma: przy
  braku pamięci system nie wyrzuca stron programów na dysk. Kosztowałoby to
  zapis dysku w środku obsługi błędu strony, a dyski i system plików nie
  obsługują jeszcze takiego oczekiwania.

Test: `/Tests/MAPTEST.ELF` ([maptest.c](../apps/tests/maptest.c)) sprawdza mapy
anonimowe i plików, `munmap` ze środka, odmowy (rozmiar 0, za duże mapy, złe
flagi, `MMAP_FIXED` na zajętym miejscu, brak pliku), błędy strony przy zapisie
do mapy tylko do odczytu, dotknięciu usuniętej strony i wykonaniu kodu z mapy,
a przy `process_fork` to, że dziecko widzi pamięć z chwili rozwidlenia, a zapisy
obu stron zostają ich własne (także zapis jądra w bufor). Sprawdza też osiem
dzieci naraz i to, że po wszystkich wraca każda strona, także tablice stron
(`munmap` i zmniejszenie sterty przez `brk` oddają puste tablice). `MAPTEST.ELF
fill` zapisuje 192 MiB przy 64 MiB RAM-u: `make smoke` sprawdza wtedy
ostrzeżenie, zatrzymanie tylko tego programu i powrót całej pamięci. `make
smoke` uruchamia test zwykle i pod `-cpu max`. Przejście na adresy programów powyżej 4 GiB jest
opisane jako plan w [docs/PORT64.TXT](PORT64.TXT).

## Wiele procesorów (SMP)

Jądro czyta listę procesorów z tablicy ACPI MADT i budzi pozostałe sekwencją
INIT–SIPI–SIPI. Kod startowy (16 → 32 → 64 bity) leży w wolnej pamięci
konwencjonalnej poniżej 1 MiB. Każdy procesor dostaje własny GDT, TSS, stos jądra,
zegar lokalnego APIC (250 Hz) i dane pod `gs:0`
(`swapgs` przy wejściu z Ring 3 i powrocie do niego). Przy starcie pojawia się
`Processors: 4.`, a gdy któryś nie odpowie, `Processor with APIC ID N did not
start.`. `SMP=0` w `BOOT.CFG` daje `Processors: 1 of 4 (SMP=0 in BOOT.CFG).`,
a opcja startowa `nosmp` (np. `-fw_cfg name=opt/sytem/cmdline,string=nosmp`)
— `Processors: 1 of 4 (boot option nosmp).`.

Programy działają na wszystkich procesorach naraz, ale jądro — pisane dla
jednego procesora i działające z wyłączonymi przerwaniami — wykonuje się na
jednym naraz: chroni je jedna blokada (biletowa, więc sprawiedliwa). Procesor
bierze ją przy wejściu do jądra i oddaje przy powrocie do programu albo gdy nie
ma nic do roboty (wtedy czeka w `hlt` na tablicach stron jądra). Długa praca
jądra (kopiowanie, zapisy na dysk) w punktach `scheduler_pause` oddaje blokadę
czekającemu procesorowi. Przerwania budzące procesor i takty zegara, które
zastały program w Ring 3, nie czekają na blokadę, tylko kończą przydział czasu.
Węższe blokady mają tylko dane jednego procesora, liczniki (operacje atomowe) i
sama blokada. Rozbicie jądra na drobne blokady to dalszy krok, nie zrobiony.

Każdy procesor ma swoją kolejkę: proces należy do najmniej obciążonego
procesora, na którym może działać, a procesor bez własnej pracy zabiera gotowy
proces innemu (równoważenie). Maska procesorów procesu jest dziedziczona przez
dzieci. Sterowniki (mapa portów I/O jest w TSS procesora 0), programy `kl` i
programy `/GUI/Core` działają tylko na procesorze 0.

```text
cpu                 # procesory: APIC ID, który PID wykonują, czas bezczynności
cpu 12              # na których procesorach może działać proces 12
cpu 12 0,2          # tylko na procesorach 0 i 2 (zasady jak przy kill)
cpu 12 all          # znowu na wszystkich
```

Program robi to samo przez `app_api->cpu` (API w wersji 16, opis w
[docs/SDK.TXT](SDK.TXT)). `/Tests/SMPTEST.ELF` sprawdza opis procesorów,
przypinanie do każdego z nich, dziedziczenie maski, rozkład pracujących
procesów i to, że cztery takie same zadania kończą się szybciej razem niż po
kolei (do trzech prób, bo pod emulacją na zajętym hoście procesory wirtualne nie
zawsze od razu dostają własne procesory hosta). Sprawdza też odmowy: pusta maska, procesory, których nie ma, nieistniejący
proces, sterownik i proces systemowy. `make smoke` uruchamia z `-smp 2` i
`-smp 4` testy `SMPTEST.ELF`, `PROCTEST.BIN`, `MAPTEST.ELF` i `STRESS.BIN`, potem
`halt`, a na kopii dysku z `SMP=0` i z opcją `nosmp` sprawdza, że działa jeden procesor. QEMU bez
KVM emuluje procesory wątkami, więc czasy w tych testach nie mówią nic o
prawdziwym sprzęcie; na nim SMP nie było sprawdzane.

## Zasilanie: ACPI, bateria, przycisk i uśpienie

Jądro ma własny interpreter AML (`src/drivers/aml.c`): ładuje DSDT i wszystkie
SSDT, wykonuje metody `_STA`/`_INI` i czyta przez nie stan baterii i zasilacza.
Regiony operacyjne sięgają do pamięci, portów, przestrzeni konfiguracyjnej PCI
i kontrolera wbudowanego (EC, porty z tablicy ECDT albo z `_CRS` urządzenia
`PNP0C09`, czas oczekiwania 5 ms); pola zwykłe, indeksowane i bankowe, pakiety,
bufory, łańcuchy, `Mutex`, `Notify` i większość operatorów ACPI 6. Metoda
działa na osobnym stosie 64 KiB z limitem pętli i zagnieżdżeń, a każdy błąd
(nieznany operator, region w nieobsługiwanej przestrzeni, EC bez odpowiedzi)
kończy tylko tę metodę z opisem. Przy starcie pojawia się np. `ACPI: 365 names,
1 battery, AC adapter, power button.`

```text
power            # bateria, zasilacz, przycisk zasilania i uśpienie
power suspend    # uśpienie S3 (tylko z S3=1 w BOOT.CFG, w powłoce systemowej)
```

```text
Battery: 86%, charging, 0 h 33 min to full
  Charge 43210 mWh of 50000 mWh (design 55000 mWh), rate 12345 mW, voltage 12000 mV
  Model SYtem Test Battery, LION
AC adapter: plugged in.
Power button: watched, pressed 0 times.
Sleep (S3): on (power suspend).
```

Bateria (`PNP0C0A`) jest czytana przez `_BIX` albo `_BIF` i `_BST`, zasilacz
(`ACPI0003`) przez `_PSR`; wartości z kilku baterii są sumowane. Gdy metoda
zawiedzie, `power` pokazuje dlaczego (np. `the embedded controller does not
answer at 0x62`), a pasek zadań nie pokazuje baterii. Pokrywę (`PNP0C0D`) jądro czyta
przez `_LID` co najwyżej co pół sekundy; `power` pokazuje `Lid: open.` albo `Lid: closed.`. Programy pytają przez
`app_api->power` (API w wersji 17, [docs/SDK.TXT](SDK.TXT)); stan jest
czytany ponownie po `Notify` albo po 5 sekundach. Na pasku zadań, obok
zegara, jest ikona baterii z procentami (wyłącza ją Settings → Taskbar → Battery
beside the clock, ustawienie `BATTERYICON` w `/GUI/SETUP.CFG`). Gdy bateria
rozładowuje się bez zasilacza, kompozytor (co 30 s) daje powiadomienie z dźwiękiem
„Battery low” przy 10% i „Battery nearly empty” przy 5%, każde raz; po podłączeniu
ładowarki mogą przyjść znowu. Test `low_battery_session` ładuje do QEMU baterię z
8% ([tools/acpi/lowbatt.asl](../tools/acpi/lowbatt.asl)). Opcja Settings → Taskbar →
Shut down at 3% (`BATTERYOFF=ON`, domyślnie wyłączona) przy 3% daje powiadomienie
„Battery empty” i po 15 s wyłącza system tak jak Shut down w Start (programy się
zamykają, bufory dysków są zapisywane); podłączenie ładowarki w tym czasie to odwołuje.
Sprawdza to `battery_off_session` z baterią 2%
([tools/acpi/critbatt.asl](../tools/acpi/critbatt.asl)).

Przycisk zasilania: jądro włącza `PWRBTN_EN` w PM1 i sprawdza `PWRBTN_STS` co
100 ms (bez przerwania SCI; zdarzenia GPE i zapytania EC `_Qxx` nie są
obsługiwane). Bez pulpitu `POWERBUTTON=OFF` (domyślnie) zapisuje bufory i
wyłącza komputer (`Power button: shutting down.`), `SUSPEND` usypia go, a
`IGNORE` tylko liczy naciśnięcia. Na pulpicie jądro wysyła wiadomość
`KERNEL_MSG_POWER` do `/GUI/Desktop.bin`, który zamyka sesję i wyłącza
komputer albo go usypia.

Uśpienie S3 (do pamięci) jest **domyślnie wyłączone**; włącza je `S3=1` w
`BOOT.CFG`. `power suspend` (powłoka systemowa) albo Start → przycisk
zasilania → Sleep na pulpicie wykonuje `_PTS(3)`, zapisuje bufory, zapamiętuje
rejestry procesora, FPU i konfigurację PCI wszystkich urządzeń (adresy BAR,
linia przerwania, MSI, na końcu rejestr poleceń) i wpisuje `SLP_TYP` z
`SLP_EN`. Po obudzeniu firmware skacze do wektora w FACS, gdzie leży kod
startowy z SMP (16 → 64 bity); jądro odtwarza GDT, IDT, PIC, zegar (PIT, HPET,
lokalny APIC, TSC), COM1, PCI, tryb graficzny BGA, a kompozytor rysuje cały
ekran od nowa; sterowniki Ring 3 są uruchamiane ponownie, więc ustawiają swoje
urządzenia od zera, i na końcu jest `_WAK(3)`.

S3 odmawia z komunikatem, gdy działa więcej niż jeden procesor (`SMP=0`), gdy
są dyski SATA (AHCI) albo NVMe (ich kolejki trzeba by budować od nowa) i gdy
obraz pokazuje karta ustawiona przez UEFI (GOP), której bez sterownika grafiki
nie da się przywrócić. Ryzyko na prawdziwym sprzęcie: firmware może po
obudzeniu zostawić urządzenia w stanie, którego jądro nie zna (karta
graficzna inna niż BGA, kontrolery USB, karta sieciowa przed restartem
sterownika), a EC może czekać na zdarzenia, których jądro nie obsługuje.
Dlatego przełącznik jest domyślnie wyłączony; S3 było sprawdzane tylko w QEMU.

QEMU nie ma baterii, więc testy ładują dodatkową tablicę SSDT
(`tools/acpi/battery.asl`, kompilowaną przez `iasl` z pakietu ACPICA do
`build/acpi/battery.aml`) opcją `-acpitable`. Jej `_BIF` czyta producenta
mostka przez `PCI_Config`, a `_BST` adres COM1 z obszaru danych BIOS-u przez
`SystemMemory`, więc poprawne liczby pokazują, że regiony działają. `make
check` uruchamia `build/tools/test_aml` (interpreter na komputerze budującym z
AddressSanitizer i UBSan) na tablicach testowych z `tools/acpi/`: operatory,
regiony, pola, mutexy, błędy wykonania, tablica z błędami (`aml_bad.asl`),
każdy obcięty prefiks tablicy i 3000 losowo zmienionych kopii. `make smoke`
sprawdza `power` bez baterii, przycisk zasilania (QMP `system_powerdown`),
baterię i pokrywę z SSDT, `power suspend` z obudzeniem (QMP `system_wakeup`), po którym
działa dysk i `PROCTEST.BIN`, odmowę przy `-smp 2` oraz uśpienie przyciskiem
na pulpicie, po którym obraz jest taki sam jak przed nim. Bez `iasl` testy z
baterią są pomijane (`SKIP`).
