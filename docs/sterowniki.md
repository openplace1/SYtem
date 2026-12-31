# Sterowniki

Sterowniki to programy ELF z katalogu `/Drivers`, które działają w Ring 3.
Plik `/Drivers/DRIVERS.CFG` podaje w każdej linii nazwę, plik, porty
wejścia-wyjścia, przerwania i rolę:

```
RTC=/Drivers/RTC.DRV PORTS=70-71 IRQ=8 ROLE=CLOCK
PS2=/Drivers/PS2.DRV PORTS=60 IRQ=1,12 ROLE=INPUT
NET=/Drivers/E1000.DRV PCI=8086:100E ROLE=NETWORK
NETV=/Drivers/VIRTIO.DRV PCI=1AF4:1000 ROLE=NETWORK
NETR=/Drivers/R8168.DRV PCI=10EC:8168 ROLE=NETWORK
NETA=/Drivers/ALC.DRV PCI=1969:2060 ROLE=NETWORK
NETB=/Drivers/ALC.DRV PCI=1969:2062 ROLE=NETWORK
SOUND=/Drivers/AC97.DRV PCI=8086:2415 ROLE=SOUND
SOUNDH=/Drivers/HDA.DRV PCI=8086:3B56 ROLE=SOUND
SOUNDQ=/Drivers/HDA.DRV PCI=8086:2668 ROLE=SOUND
GPU=/Drivers/GPU.DRV PCI=8086:0046 ROLE=DISPLAY
GPUD=/Drivers/GPU.DRV PCI=8086:0042 ROLE=DISPLAY
CD=/Drivers/CD.DRV ROLE=CD
USB=/Drivers/USB.DRV ROLE=USB
DRVTEST=/Drivers/DRVTEST.DRV PORTS=80 MANUAL
```

Porty są szesnastkowe (do 8 portów albo zakresów), `IRQ` to numery od 1 do 15,
`ROLE` to `CLOCK`, `INPUT`, `NETWORK`, `CD`, `USB`, `SOUND`, `DISPLAY` albo `NONE`, a `MANUAL` oznacza start tylko
przez `driver start`. `PCI=VVVV:DDDD` wskazuje kartę PCI numerami producenta i
urządzenia; jej przerwanie podaje PCI, więc linia nie ma `IRQ`, a porty karty
nie trafiają do nikogo. Jądro przegląda PCI przy starcie, czyta plik po
uruchomieniu powłoki (ta zostaje PID 1) i startuje pozostałe sterowniki
(`Starting drivers: RTC, PS2, NET, CD, USB`). Każdy port i
każde przerwanie należy do jednego sterownika, a każdą rolę ma najwyżej jeden.
Porty jądra (kontrolery przerwań i DMA, PIT, port 64 kontrolera klawiatury,
reset, PCI, ATA, VGA i BGA, COM1, port myszy VMware) oraz przerwania urządzeń
jądra (IRQ 0, 2, 4, 14 i 15) nie trafiają do żadnego. Porty zegara 70–71
dostaje tylko sterownik z `ROLE=CLOCK`, a port 60 oraz IRQ 1 i 12 tylko
sterownik z `ROLE=INPUT`. Linia, która łamie te zasady, nie uruchamia
sterownika, a jądro wypisuje powód.

- Mapa portów w TSS otwiera porty sterownika tylko na czas, gdy ma on
  procesor. Inny port, `cli` albo odczyt pamięci jądra kończy go wyjątkiem.
- Przerwanie urządzenia jądro maskuje i wysyła sterownikowi jako wiadomość
  `KERNEL_MSG_IRQ` (nadawca 0). Sterownik obsługuje urządzenie i wywołuje
  `irq_enable(irq)`. Sterownik z nowym przerwaniem dostaje procesor przed
  innymi programami.
- Sterownik zatrzymany przez wyjątek, brak pamięci albo przepełnienie stosu
  startuje ponownie po 250 ms, najwyżej 3 razy na minutę. Potem zostaje
  zatrzymany (`Driver DRVTEST keeps failing; it stays stopped.`). Po zwykłym
  końcu, `kill` albo `driver stop` nie wraca.
- Sterowniki są procesami systemowymi, więc zwykły program ich nie zatrzyma.
  Same nie dostają przy tym innych uprawnień niż te z `DRIVERS.CFG`.
- Urządzeń, które mogą zrobić więcej niż trzeba, sterownik nie dostaje
  wprost: o nie prosi jądro przez `driver_device`, a jądro sprawdza każde
  polecenie.
- Pliki z `/Drivers` nie uruchamiają się jako programy. Programy Ring 3 nie
  zmienią ani nie dodadzą plików w `/Drivers`, ani poleceń, które w powłoce
  systemowej dostają przepustkę (`LEVEL`, `MOUNT`, `KILL`, `REBOOT`, `HALT`,
  `DRIVER` i `NET` w `/BIN`), bo przepustkę dostaje plik pod tą ścieżką.

`driver` wypisuje nazwę, stan, PID, IRQ, liczbę przerwań, porty (albo kartę
PCI) i rolę każdego sterownika, a `ps` oznacza je `[driver]`. `driver start NAZWA [argumenty]`,
`driver stop NAZWA` i `driver restart NAZWA` działają tylko wpisane w powłoce
systemowej, tak jak `kill`. Ręczny start zeruje licznik ponownych uruchomień.
`driver autostart NAZWA` i `driver manual NAZWA` zmieniają, czy sterownik
startuje z systemem: jądro dopisuje albo usuwa słowo `MANUAL` w jego linii
`DRIVERS.CFG` (reszta pliku i komentarze zostają).

Sterowniki kart są też w repozytorium SYStore, w `/Store/Drivers/ID`: plik
`DRIVER.CFG` (`Name=`, `Developer=`, `Version=`, `File=PLIK.DRV`,
`Description=` i jedna lub więcej linii `Line=` z linią `DRIVERS.CFG`) oraz
plik sterownika. `driver install ID` kopiuje plik do `/Drivers`, wpisuje linie
do `DRIVERS.CFG` (aktualizacja zastępuje stare) i uruchamia sterowniki, a
`driver remove ID` je zatrzymuje, usuwa linie i plik, gdy żadna inna linia go
nie używa. To robi jądro (`driver_control` z `DRIVER_INSTALL` i
`DRIVER_REMOVE`). Zapisuje przy tym, co zainstalowało, w `/Drivers/STORE.CFG`
(`ID=WERSJA PLIK NAZWA,NAZWA`). Każda linia z repozytorium musi uruchamiać plik
z `File=`, a sterowniki systemu (`RTC`, `PS2`, `CD`, `USB`, `DRVTEST`) nie mogą
być ani zainstalowane w ten sposób, ani usunięte: bez nich nie ma zegara,
klawiatury, płyt i USB. SYtem ma od razu wszystkie sterowniki z repozytorium
(E1000, VIRTIO, R8168, ALC, AC97, HDA, GPU), zapisane w `STORE.CFG`, więc każdy
można zaktualizować albo usunąć. Na pulpicie robi to SYStore w kategorii Drivers.

Na pulpicie to samo robi program **Drivers** (Start → System,
`/GUI/Apps/Drivers.bin`). Karta Drivers pokazuje nazwę, stan, PID, rolę,
porty, IRQ, kartę PCI i sposób startu; przyciski Start, Stop i Restart, pole
Autostart, okno Properties (plik, argumenty, przyczyna ostatniego końca, liczba
przerwań i restartów) i menu pod prawym przyciskiem. Zatrzymanie sterownika z
rolą (zegar, klawiatura i mysz, sieć) wymaga potwierdzenia. Karta Devices
wypisuje urządzenia PCI (producent, klasa, `VVVV:DDDD`, miejsce, IRQ, sterownik)
i dyski ATA. Jak Settings, Drivers dostaje uprawnienie po ścieżce, bez względu na
to, kto go uruchomił: jego plik jest chroniony, a dane wejściowe przyjmuje
tylko od kompozytora, więc robi tylko to, co wybierze użytkownik. Kopia pod
inną ścieżką dostaje odmowę. Uprawnienie dotyczy wyłącznie sterowników: Drivers
nie kończy innych procesów.

`RTC.DRV` włącza w układzie RTC przerwanie po każdej aktualizacji czasu (raz na
sekundę) i przekazuje jądru odczytany czas przez `driver_publish`. Między
odczytami jądro dolicza czas z timera i nie używa wtedy portów 70–71. Bez
sterownika (`driver stop rtc` albo brak wpisu) jądro czyta układ samo, jak
dotąd.

`PS2.DRV` obsługuje klawiaturę i mysz PS/2 oraz mysz VMware, z której korzysta
QEMU. Po przerwaniu urządzenia czyta czekające bajty z portu 60 i przekazuje
jądru kody klawiszy oraz ruchy myszy (`driver_publish`). Jądro zamienia kody na
znaki (układ US) i ustawia wskaźnik na ekranie, więc sterownik nie musi znać
rozdzielczości. Port 64 kontrolera może zresetować komputer, a port VMware w
niektórych maszynach wirtualnych potrafi więcej niż obsługa myszy, dlatego
sterownik prosi o nie jądro. Jądro przepuszcza tylko odczyt stanu, konfigurację
kontrolera, włączanie i wyłączanie urządzeń, polecenia dla myszy i polecenia
myszy VMware. `driver start ps2 selftest` najpierw sprawdza, że reszta jest
odrzucana. Gdy `PS2.DRV` nie działa (`driver stop ps2`, ponowny start po błędzie
albo brak wpisu), jądro obsługuje klawiaturę i mysz samo, jak dotąd. Sterownik
z `ROLE=INPUT` może wpisywać klawisze, więc ma takie zaufanie jak osoba przy
klawiaturze.

`DRVTEST.DRV` sprawdza ochronę: `driver start drvtest ports` (port 71
innego sterownika), `memory` (pamięć jądra), `cli`, `always` (błąd przy każdym
starcie, aż jądro się podda) i `calls` (wywołania, do których nie ma prawa).
Grafika i dysk ATA są jeszcze w jądrze; trafią do sterowników w kolejnych
etapach.

## Napęd CD i folder /CD

`CD.DRV` (`ROLE=CD`, bez portów i przerwań) czyta płyty ISO 9660 w napędzie
ATAPI (CD/DVD, np. `-cdrom` w QEMU; wybiera pierwszy napęd). Kontroler dysków
zostaje w jądrze: przez `driver_device` sterownik wysyła tylko pakiety SCSI,
które czytają (TEST UNIT READY, REQUEST SENSE, INQUIRY, READ CAPACITY,
READ(10), READ TOC, START STOP UNIT i podobne); zapis na płytę jądro odrzuca.
Jądro czeka na napęd samo (przerwanie 15 zostaje zablokowane), a dane trafiają
od razu do pamięci sterownika. Sterownik zna system plików: deskryptor
woluminu, katalogi i pliki, z pamięcią podręczną 32 sektorów.

Płyta jest widoczna jako folder `/CD` w katalogu głównym, dopóki sterownik
działa (bez płyty to pusty folder). `ls`, `cat`, `cd`, `cp` z płyty na dysk,
Files i uruchamianie programów (SYB i ELF) działają jak na
FAT32: jądro przekazuje sterownikowi żądania ścieżek `/CD/...` po jednym
(`KERNEL_MSG_CD`) i czeka na odpowiedź, nie trzymając przy tym woluminu FAT32.
Wszystko w `/CD` jest tylko do odczytu, także dla Ring 0: `rm`, `mkdir`, `mv`
i zapis dają `Permission denied`. Gdy płyta ma deskryptor Joliet, nazwy są
długie (UCS-2 zamienione na UTF-8, np. `A long file name.text`), inaczej
pochodzą z głównego drzewa ISO 9660. Stare wywołania dostają aliasy 8.3 z tyldą,
np. `ALONGF~1.TEX`, numerowane w kolejności folderu; ścieżki mogą używać obu
nazw w dowolnej wielkości liter. Nazw Rock Ridge sterownik nie czyta. Zmianę płyty
wykrywa najwyżej raz na sekundę (UNIT ATTENTION). `driver stop cd` usuwa
folder, a Drivers pokazuje napęd na karcie Devices z rozmiarem płyty.

## USB

`USB.DRV` (`ROLE=USB`, bez portów i przerwań) obsługuje klawiatury, myszy,
tablety i huby USB na kontrolerach UHCI (do czterech; w QEMU `-usb`, a
`make run-usb` dodaje klawiaturę, mysz i tablet), EHCI, czyli USB 2.0 (do
czterech; `make run-ehci` uruchamia EHCI z trzema UHCI jak w ICH9, pendrive i
tablet), oraz xHCI, czyli USB 3 z nowszych komputerów (do czterech; w QEMU
`-device qemu-xhci`, a `make run-xhci` dodaje klawiaturę, tablet i pendrive). Kontroler zapisuje pamięć
sam (DMA), więc jak przy karcie sieciowej listę ramek, kolejki, pierścienie
TRB, konteksty urządzeń i bufory ma jądro: przez `driver_device` sterownik
prosi o reset portu, transfer kontrolny (do 1 KiB danych) albo kanał przerwań,
z którego jądro odbiera raporty, a dane są kopiowane. Adresu w pamięci
sterownik nigdy kontrolerowi nie podaje, a portów ani rejestrów kontrolera nie
dostaje. Jądro przy starcie odbiera kontrolery firmware (bez emulacji
klawiatury i SMI), a po końcu sterownika je zatrzymuje. Bez żadnego
kontrolera sterownik nie startuje (`Driver USB cannot start: no USB
controller (UHCI, EHCI or xHCI).`). Kontrolery UHCI to magistrale 0–3, xHCI 4–7, EHCI 8–11;
na xHCI adresy urządzeniom nadaje sam kontroler (Address Device), a sterownik
dalej wybiera własne numery, które jądro tłumaczy na sloty. Porty USB 3
łączą się same, porty USB 2 sterownik resetuje; urządzenia LS/FS za hubem
USB 2.0 idą przez jego Transaction Translator. Huby USB 3 działają tylko swoją
stroną USB 2, a kontrolerów OHCI system nie obsługuje.

Na EHCI (`src/drivers/ehci.c`) urządzenia wysokiej prędkości (480 Mbit/s) działają
wprost na portach głównych. Jądro odbiera kontroler od firmware (USB legacy support),
ustawia `CONFIGFLAG` i trzyma listę asynchroniczną (transfery kontrolne i masowe) oraz
listę okresową z kanałami przerwań. Na liście asynchronicznej każdy używany punkt
końcowy ma swoją kolejkę (do 15), która zostaje na liście: transfer tylko podwiesza
deskryptory pod bezczynną kolejkę, więc nie czeka na kontroler. Kolejka wychodzi z
listy (z dzwonkiem *async advance*, po którego odpowiedzi kontroler nie trzyma już jej
kopii) tylko wtedy, gdy brakuje miejsca, urządzenie zniknęło albo transfer przekroczył
czas. Emulowany kontroler QEMU nie przechodzi listy, dopóki odpowiedź dzwonka czeka
nieodczytana, więc jądro ją odczytuje (na sprzęcie to bez znaczenia). Urządzenie pełnej albo
niskiej prędkości na porcie głównym jądro oddaje przy resecie towarzyszącemu
kontrolerowi UHCI (bit *port owner*), jak robią to płyty z ICH. Za hubem USB 2.0
(także za hubem wbudowanym w chipsety Intel serii 5 i nowsze, które nie mają już UHCI,
np. laptopy z Pentium P6000) takie urządzenia idą transakcjami *split* przez
Transaction Translator huba: jądro zapamiętuje z `DRIVER_DEVICE_USB_ATTACH` hub i port
każdego urządzenia. Test `ehci_session` w `make smoke` sprawdza na EHCI z
towarzyszącymi UHCI pendrive na magistrali 8 (kopie w obie strony) i tablet przekazany
do UHCI. QEMU nie ma huba USB 2.0, więc transakcji split nie da się w nim sprawdzić i
nie były jeszcze testowane na sprzęcie.

Sterownik co 250 ms sprawdza porty główne i porty hubów, nadaje nowym
urządzeniom adresy, czyta deskryptory i nazwę, ustawia konfigurację i wypisuje
np. `USB: QEMU USB Tablet (tablet) on port 2.1.` albo `... removed from ...`
po odłączeniu. Klawiatura działa w protokole boot: sterownik zamienia jej
raporty na kody klawiszy zestawu 1 (z autopowtarzaniem jak w PS/2) i oddaje je
jak `PS2.DRV`, więc układ klawiatury, skróty i pulpit działają tak samo. Mysz
i tablet sterownik rozpoznaje z deskryptora raportu (przyciski, X, Y, kółko;
ruch względny albo położenie bezwzględne). Klawiatura i mysz PS/2 działają
dalej obok USB. Polecenie `usb` wypisuje urządzenia (port główny, po kropce
port huba, adres, numery producenta i produktu, klasę, nazwę), a Drivers
pokazuje je na karcie Devices (kolumna `BUS` w `usb` to numer kontrolera).

Pamięć masowa USB (pendrive, dysk na USB, czytnik kart: klasa 08,
podklasa SCSI, protokół bulk-only) działa na kontrolerach xHCI, EHCI i UHCI. `USB.DRV`
rozpoznaje urządzenie, ustawia konfigurację i przekazuje jądru jego punkty
końcowe; dalej jądro samo wysyła komendy SCSI (INQUIRY, TEST UNIT READY,
READ CAPACITY, READ(10), WRITE(10), SYNCHRONIZE CACHE) i urządzenie staje się
dyskiem 12 albo 13 (rodzaj `USB` w `fdisk`), z którego woluminy (FAT12/16/32,
exFAT, ext4) montują się od razu pod wolnymi literami, np. `USB: disk 12, 128
MiB, volume D:.`. Po wyjęciu woluminy znikają bez zapisu (bezpieczniej wyjmować po
`mount -u LITERA`, który zapisuje to, co czeka w pamięci podręcznej). Obsługiwane
są bloki 512-bajtowe i pierwsza jednostka (LUN 0). Na UHCI urządzenie działa
z pełną prędkością USB 1.1 (12 Mbit/s): jądro układa transfer w kolejkę do 256
pakietów po 64 bajty we własnych stronach, czeka na nią, śpiąc między taktami
zegara (inne procesy działają w tym czasie), i samo pilnuje przełącznika DATA0/DATA1
każdego punktu końcowego (zeruje go po CLEAR_FEATURE ENDPOINT_HALT, SET_CONFIGURATION,
SET_INTERFACE i SET_ADDRESS). Urządzenia niskiej prędkości nie mają transferów
masowych i jądro je odrzuca. `driver start usb selftest` sprawdza, że jądro odmawia
transferów z buforem w pamięci jądra, za długich, pustych, do adresu 0, do punktu
końcowego 0 i na nieistniejącej magistrali (`USB: dangerous requests are refused.`).
System nie startuje z pendrive'a jako dysku głównego: obraz `make usb`
uruchamia się przez GRUB z dyskiem RAM.

## Sterownik grafiki Intel (GPU.DRV)

`GPU.DRV` obsługuje Intel HD Graphics generacji Ironlake (Gen5): Pentium P6000 i Core
i3/i5 z 2010 roku, `8086:0046` w laptopach i `8086:0042` w komputerach stacjonarnych.
Pulpit dalej rysuje na buforze ramki, który przygotowało oprogramowanie układowe (GOP albo
VESA). Bez tego układu (np. w QEMU) sterownik się nie uruchamia i system nic o tym nie pisze.

Jądro (`src/drivers/igd.c`) mapuje pierwszy MiB rejestrów (BAR 0). Sterownik może czytać
każdy z nich, ale zapisywać tylko rejestry wyświetlania: potoki, płaszczyzny, skalery
panelu, transkodery i porty PCH, zegary PLL wyświetlania i zasilanie panelu, a także GMBUS
i PWM podświetlenia. Rejestrów pierścieni, GTT i ogrodzeń pamięci nie zapisze, bo przez nie
układ mógłby pisać do pamięci. Listę okien rejestrów ma `src/drivers/igd_rules.c`.

Sterownik:
- zapisuje raport w `/SYSTEM/GPU.TXT` (i najważniejsze wiersze w logu systemu): identyfikator
  układu, rozmiar apertury i pamięci zabranej na grafikę, ok. 85 nazwanych rejestrów, tryb
  każdego potoku (rozmiar, sumy, źródło, skaler panelu) oraz EDID każdego ekranu znalezionego
  przez GMBUS (panel LVDS, VGA, HDMI/DP B, C i D) szesnastkowo i opisany: producent, model,
  rok, rozmiar w cm, tryb preferowany z zegarem pikseli;
- ustawia podświetlenie panelu (`BLC_PWM_CPU_CTL` względem okresu z `BLC_PWM_PCH_CTL2`, od 5
  do 100%) na prośbę programów (`gpu_api.h`). Szybkie ustawienia mają suwak **Jasność**, gdy
  sterownik działa. Poziom zapisuje `/SYSTEM/GPU.CFG` (`LEVEL=`);
- przełącza panel na rozdzielczość natywną, gdy oprogramowanie układowe skaluje mniejszy tryb
  (np. VESA 1024x768 na panelu 1366x768). Wyłącza wtedy skaler panelu, ustawia źródło potoku
  na rozmiar panelu i krok płaszczyzny, a jądro opisuje bufor ramki na nowo i pulpit otwiera
  ekran od nowa. Gdy licznik klatek potoku stoi, sterownik przywraca stare rejestry. Działa
  domyślnie (sprawdzone na Pentium P6000); `MODESET=OFF` w `/SYSTEM/GPU.CFG` zostawia tryb
  oprogramowania układowego;
- pozwala jądru przełączać strony (`FLIP=OFF` w `/SYSTEM/GPU.CFG` to wyłącza, opis niżej);
- pozwala jądru używać akceleracji 2D (`ACCEL=OFF` w `/SYSTEM/GPU.CFG` ją wyłącza, opis
  niżej) i dopisuje do `/SYSTEM/GPU.TXT` jej stan, gdy pulpit się otworzy;
- pozwala jądru uruchomić potok 3D (`3D=OFF` w `/SYSTEM/GPU.CFG` go wyłącza, opis niżej) i
  dopisuje do `/SYSTEM/GPU.TXT`, czy jego autotest przeszedł, oraz czy GPU rysuje dla
  programów (`GPU drawing`, z szybkościami kopii i wypełnień w RAM-ie GPU i procesora);
- pokazuje pulpit na monitorze podłączonym do VGA albo HDMI (opis niżej, „Drugi ekran”).

**Drugi ekran (lustro).** Przy starcie sterownik ustala, które porty układ naprawdę ma (VGA
zawsze, HDMI B, C, D tylko gdy ich rejestr portu ma bit „detected”, jak w Linuksie) i zapisuje
je w logu (`looks for a monitor on VGA (GMBUS), HDMI C (hotplug) every 3 s`). Co 3 sekundy
sprawdza tylko te porty: HDMI z włączonym w PCH wykrywaniem podłączenia jednym odczytem bitu
stanu (`SDEISR`), resztę szybkim zapytaniem GMBUS o pierwsze 8 bajtów EDID na pinie portu
(HDMI B, C, D: 5, 4, 6, VGA: 2; `gpu_gmbus_probe`, bez ponowień). Pełny EDID czyta dla nowego
portu i potem co piąte sprawdzenie. Gdy monitor się pojawi, czyta jego EDID, zapisuje w logu wiersz o nim i uruchamia dla niego
potok B w trybie preferowanym z EDID (`apps/drivers/gpu_output.c`, kolejność kroków jak w
`ilk_crtc_enable` Linuksa dla Ironlake): włącza nierozproszony zegar odniesienia PCH, wpisuje
DPLL B (potok bez zegara nie rusza, a odczyt jego rejestrów wtedy stoi, więc zegar jest
pierwszy, jak w Linuksie z czasów Ironlake), port jeszcze wyłączony, czasy potoku B i źródło równe
rozmiarowi pulpitu, M/N łącza FDI (TU 64; liczba linii z zegara
pikseli × 24 bity × 21/20 względem 2,7 GHz linii, zegar łącza z `FDI_PLL_BIOS_0`), włącza
PLL-e FDI (RX z PCDclk, potem TX), skaler panelu B (filtr 3×3), znaczniki wodne (WM0 potoku B
z opóźnienia 0,7 µs, a niskoenergetyczne WM1–3 wyłączone, bo przy dwóch potokach Ironlake ich
nie dopuszcza), potok B (bez czekania na jego bit stanu: na Ironlake zapala się on dopiero, gdy
FDI niesie piksele potoku, więc jak w Linuksie od razu idzie trening), trening FDI (wzór 1 do blokady bitów, wzór 2 do blokady symboli, z
bitami „chicken” zegara FDI), czasy
transkodera B, normalny wzór FDI z ramkowaniem, transkoder B i na końcu port: przetwornik VGA
(`ADPA`) albo HDMI B/C/D w sygnalizacji TMDS jak DVI (bez ramek informacyjnych HDMI, do
165 MHz), oba z biegunowością synchronizacji z EDID. Potem potok B musi liczyć klatki. Dzielniki
DPLL są szukane jak w `g4x_find_best_dpll` (n 1–5, m1 12–22, m2 5–9, p1 1–8, p2 10 albo 5 od
225 MHz, VCO 1,76–3,51 GHz, błąd do 0,585%). Czekanie na potok i transkoder liczy się zegarem
(najwyżej 100 ms), nie liczbą pauz, bo pojedynczy odczyt rejestru potoku bez zegara trwa długo i
wstrzymuje cały system; przy błędzie log dostaje wartości rejestrów potoku B, FDI, DPLL B i
transkodera oraz czas całej próby. Gdy
któryś krok zawiedzie (np. trening FDI), sterownik wyłącza całą drogę potoku B, oddaje
znaczniki wodne i zapisuje w logu, który krok (`Second screen on HDMI B: did not start, FDI
training found no bit lock (1920x1080 at 148 MHz)`); ten sam monitor nie jest próbowany drugi
raz, dopóki się go nie odłączy albo nie zmieni ustawienia. Jeśli oprogramowanie układowe
zostawiło na potoku B klon panelu, sterownik najpierw go zatrzymuje; portu, który pokazuje
potok A, nie zabiera.

Przerwania GPU są wyłączone: jądro przy wyliczaniu PCI ustawia karcie Intela bit „INTx
disable”, a przy podłączeniu sterownika maskuje, wyłącza i czyści przerwania wyświetlania, PCH
i GT (`DEIMR/DEIER/DEIIR`, `GTIMR/GTIER/GTIIR`, `SDEIMR/SDEIER/SDEIIR`, jak `ilk_irq_reset`
Linuksa) i zapisuje w logu, co zostawiło oprogramowanie układowe (`GPU interrupts: off …`).
Nic ich tu nie obsługuje (jądro odpytuje rejestry), a Toshiba zostawia przerwania hotplug
włączone: podłączony kabel HDMI trzymał wtedy linię przerwania, którą dzielą inne urządzenia,
i ich sterowniki budziły się bez końca, przez co animacje szarpały. Stan portów (`SDEISR`)
działa dalej bez przerwań.

Płaszczyznę B włącza jądro (`DRIVER_DEVICE_GPU_MIRROR`, `igd_mirror`): kopiuje format, krok i
przesunięcia płaszczyzny A (bez palety gamma, którą ustawiło oprogramowanie układowe tylko dla
potoku A) i pokazuje ten sam bufor. Przy przełączaniu stron każdy nowy bufor trafia do obu
płaszczyzn. Potok B ma własny vblank, więc może jeszcze pokazywać bufor, który potok A właśnie
opuścił i który jądro chce rysować jako następny; wtedy jądro czeka, aż potok B go puści, ale
najwyżej 4 ms — dłuższe czekanie psułoby płynność obu ekranów, więc w najgorszym razie monitor
pokaże przez jedną klatkę obraz rwany.
Monitor pokazuje pulpit we własnej rozdzielczości: skaler potoku B powiększa go z zachowaniem
proporcji, z pasami po bokach albo u góry i u dołu (`gpu_fit`, jak tryb „aspect” Linuksa).
Tryb monitora mniejszy niż pulpit, z przeplotem albo za szybki dla portu jest odrzucany.

**Monitor podłączony już przy starcie.** Wtedy BIOS Toshiby daje potok A monitorowi (HDMI, u
nas 1024×768) i zostawia panel wyłączony. Sterownik to rozpoznaje (port VGA/HDMI na potoku A,
port `PCH_LVDS` wyłączony; `gpu_port_on_pipe_a`) i przed startem pulpitu oddaje potok A
z powrotem panelowi (`panel_back_to_a`, gdy `MODESET` i `DETECT` są włączone): gasi plane A,
zatrzymuje potok A z portem monitora, uruchamia go na porcie LVDS w natywnym trybie z EDID panelu
(te same kroki co niżej, tylko na rejestrach potoku A: `on_pipe` w `gpu_output.c`), przestawia
PWM podświetlenia na potok A, zmienia rozmiar pulpitu (`DRIVER_DEVICE_GPU_RESIZE`) i pisze w logu
`Screens: the monitor on HDMI C had pipe A at start-up; the laptop's panel has it again`. Dalej
monitor jest zwykłym drugim ekranem na potoku B, jak po podłączeniu w trakcie pracy, więc
działają wszystkie wybory: lustro, rozszerzenie i sam monitor w jego rozdzielczości. Gdy panel
nie ruszy, sterownik odtwarza wyjście firmware z rejestrów (`gpu_output_of_pipe_a`: czasy potoku
A, polaryzacje synchronizacji z portu, zegar z dzielników PCH DPLL A) i oddaje potok A monitorowi.

Gdy to się nie uda (albo `MODESET=OFF`), zostaje dawna droga: sterownik pisze w logu
`the firmware shows the desktop on HDMI C (pipe A); the laptop's panel gets pipe B` i robi z
panelu drugi ekran: potok B w
trybie z EDID panelu (pin 3), DPLL B w trybie LVDS (dzielniki w granicach Linuksa dla paneli
Ironlake: jeden kanał p2 14, dwa kanały p2 7; liczbę kanałów i głębię koloru bierze z bitów,
które BIOS zostawił w `PCH_LVDS`, a gdy ich nie ma, jeden kanał do 112 MHz), port LVDS włączony
przed DPLL (wyjątek od zasady „port na końcu”, jak u Intela i w Linuksie), dalej te same kroki
co dla monitora, a na końcu zasilanie panelu przez sekwencer i PWM podświetlenia przełączony na
potok B. Skaler potoku B wpisuje pulpit w panel z zachowaniem proporcji (4:3 na 16:9 z pasami po
bokach). W tym przypadku **Tylko drugi ekran** zostawia panel ciemny, a **Tylko ekran laptopa**
wyłącza port monitora (wraca po zmianie wyboru); Ustawienia pokazują panel jako „ekran
laptopa”. Innych monitorów sterownik wtedy nie szuka.

**Próby na sprzęcie.** Plik `/SYSTEM/GPUDEBUG.CFG` (czytany przy każdym włączeniu i wyłączeniu
drugiego ekranu) ze słowem `SLOW` sprawia, że `GPU.DRV` zapisuje w logu każdy krok (`Debug: …`)
i czeka po nim 3 sekundy (zmianę układu w jądrze i wiadomość dla kompozytora osobno, bit 9 `DRIVER_DEVICE_GPU_EXTEND`; po każdej z nich przez 10 sekund linia co sekundę; potem przez 20 sekund kompozytor czeka 1,5 s po każdym kroku i obrazie, a jądro zapisuje linie `Trace:` o otwarciu ekranu, obrazach i rysowaniu na GPU), więc zdalny dostęp zdąży pobrać log przed krokiem, który zamraża
komputer; `PLANEAOFF` wyłącza plane A dla samego monitora (dawne zachowanie), `PANELON` zostawia
wtedy panel zasilony, a `NOGPU` przed wiadomością dla kompozytora wyłącza do następnego startu
rysowanie na GPU dla programów i kopie GPU.

**Ustawienia → Ekran → Drugi ekran** (pokazuje się, gdy działa `GPU.DRV`) mówi, jaki monitor
jest podłączony (nazwa z EDID, port, tryb, odświeżanie) i co robi, i daje wybór jak Win+P:
**Oba ekrany** (domyślnie), **Tylko drugi ekran** (pulpit dostaje natywną rozdzielczość monitora,
tym samym szerokim buforem w RAM co rozszerzony pulpit, układ `EXTEND_MONITOR`: plane A dalej czyta
lewy górny róg bufora (wyłączenie go przy działającym potoku zamroziło laptopa), a panel laptopa
wyłącza sekwencer zasilania, najpierw podświetlenie; gdy jądro odmówi, monitor pokazuje pulpit
panelu przeskalowany jak w lustrze; bez potwierdzenia w 15 sekund wracają oba ekrany), **Tylko
ekran laptopa** (potok B wyłączony), **Rozszerz pulpit** i **Rozszerz w lewo**
(niżej). Wybór zapisuje `/SYSTEM/GPU.CFG` jako `DISPLAY=MIRROR`, `EXTERNAL`, `LAPTOP`, `EXTEND`
albo `EXTENDLEFT`; `DETECT=OFF` wyłącza
szukanie monitora całkiem (potok B nie jest wtedy ruszany). Sprawdzenie, które trwa 100 ms albo
dłużej, trafia do logu (`looking for a monitor took … ms`, pierwsze pięć razy). Gdy monitor zniknie (dwa
sprawdzenia z rzędu bez odpowiedzi), sterownik wyłącza potok B i zawsze włącza panel z
powrotem. Testy hosta (`tools/test_gpu.c`) przechodzą całą sekwencję na
symulowanym układzie (stany potoku i transkodera, blokady FDI zależne od wzorów, zasilanie
panelu) i sprawdzają, że każdy zapis mieści się w oknach `igd_rules.c`; QEMU tego układu nie ma.

**Rozszerzony pulpit.** Przy `DISPLAY=EXTEND` jeden pulpit leży na obu ekranach: monitor na
prawo od panelu (`EXTENDLEFT`: na lewo), każdy w swoim trybie. `GPU.DRV` uruchamia potok B w natywnym trybie monitora
(bez skalera), a jądro (`igd_extend`, `DRIVER_DEVICE_GPU_EXTEND`) bierze stronę po stronie RAM
na jeden szeroki bufor liniowy, mapuje go w GTT bez pamięci podręcznej (32 MiB pamięci
wykradzionej laptopa nie mieści szerokiego bufora z wymianą stron) i przez aperturę z
write-combining podaje kompozytorowi. Oba plany pokazują ten sam bufor z jego krokiem, każdy od
swojego przesunięcia `DSPLINOFF` (monitor po prawej: plane A od 0, plane B od szerokości panelu
× 4 bajty; po lewej odwrotnie), więc kompozytor rysuje obie części jako jeden obraz i nic się nie
kopiuje. Wymiana stron i lustro są wtedy
wyłączone. Gdy jądro odmówi (brak RAM, za duży bufor), monitor pokazuje lustro panelu, a log
mówi dlaczego; koniec sesji, odłączenie monitora albo inny wybór oddają planowi A bufor
firmware. Obliczenia bufora (`src/include/gpu_extend.h`, trzy układy) sprawdza `test_gpu`. Na
laptopie (30.12.2026, monitor LG 1920x1080 na HDMI) rozszerzony pulpit działa: wskaźnik i okna
przechodzą między ekranami.

Programy znają ekrany z `app_api->gui_screens` (API w wersji 20, `gui_screens_t`: cały pulpit i
prostokąty ekranów), a `gui_info` podaje rozmiar pierwszego ekranu, więc pasek zadań, Start,
okna wyskakujące i ikony pulpitu zostają na nim bez zmian. Gdy monitor stoi po lewej, pierwszy
ekran nie zaczyna się w 0,0: kompozytor przesuwa wtedy o jego początek wszystkie miejsca, które
programy podają na ekranie (nowe okna, `GUI_REQ_GEOMETRY`, okna wyskakujące bez rodzica, kotwice
menu), więc programy dalej liczą tak, jakby pierwszy ekran leżał w 0,0; pulpit (`wallpaper.c`)
rysuje ikony, zegar i napis przesunięte o ten początek i tak samo odejmuje go od wskaźnika. Kompozytor kładzie na pierwszym
ekranie pasek, powiadomienia, przełącznik Alt+Tab, ekran blokady i nowe okna; okno maksymalizuje
się i przykleja do krawędzi na ekranie, na którym leży jego środek, a **Win+Shift+strzałka w
lewo / w prawo** przenosi je na ekran w tym kierunku (zmaksymalizowane i przyklejone zostają
takie). Gdy monitor zniknie, okna z niego przechodzą na ekran laptopa.
Wskaźnik nie wchodzi w pas pod niższym ekranem. Tapeta z obrazem dopasowuje go do każdego
ekranu osobno. Bez monitora `BOOT.CFG SCREENSIM=SZEROKOŚĆxWYSOKOŚĆ` (z `,LEFT`: po lewej) symuluje drugi ekran
w jednym szerszym trybie (QEMU: `SCREENSIM=640x480` daje 1440x600 przy 800x600); `make smoke`
(`screens_session` i `screens_left_session`) sprawdza tak pasek na pierwszym ekranie, Start, ikony
i menu pulpitu, przeniesienie i maksymalizację okna na obu ekranach.

**Oszczędzanie energii.** Ustawienia → Ekran → **Oszczędzanie energii** (zapis w
`/SYSTEM/GPU.CFG`, komunikaty `GPU_MSG_POWER_*` z `gpu_api.h`):

- **Wyłączanie ekranów** po 1, 2, 5, 10 (domyślnie), 15 albo 30 minutach bez klawiatury i myszy
  (`SCREENOFF=`, `0` nigdy). Jądro pamięta czas ostatniego zdarzenia wejścia (`input_idle_ms`,
  strona 9 `igd_info`), a `GPU.DRV` co pół sekundy sprawdza, ile minęło. Po tym czasie gasi panel
  przez sekwencer (najpierw podświetlenie, potem zasilanie) i wyłącza port każdego monitora,
  który pokazuje pulpit (HDMI albo przetwornik VGA: monitor przechodzi w czuwanie). Wtedy
  sprawdza co 0,1 s, więc ruch myszy albo klawisz po chwili przywraca wszystko; samo zdarzenie
  trafia normalnie do programów. Wraca tylko port, który dalej pokazuje pulpit (monitor
  odłączony w czasie ciemności nie wraca). Film nie gaśnie: Player (MP4 i nagrania `.svr`) i
  przeglądarka (`<video>` z włączonym dźwiękiem; wyciszony film w tle strony nie) co 20 s
  wołają `power(POWER_AWAKE)` (`gui_keep_awake`), co dla jądra liczy się jak klawisz. Wygaszacz
  ekranu przed startem pyta `power(POWER_IDLE)` i też czeka. `PROCTEST.BIN` sprawdza, że
  `POWER_AWAKE` zeruje czas spoczynku.
- **Przyciemnianie na baterii** (`DIM=OFF` wyłącza): bez zasilacza podświetlenie świeci na 70%
  poziomu (`GPU_DIM_PERCENT`, nie mniej niż 5%). Suwak jasności pokazuje to, co widać: ustawienie
  50% na baterii zapisuje poziom 71%, który na zasilaczu jest jaśniejszy (`gpu_dimmed_level`,
  `gpu_undimmed_level`).
- **Zamknięta pokrywa** (`LID=NOTHING` wyłącza): jądro czyta `_LID` urządzenia `PNP0C0D` co
  najwyżej co pół sekundy (`POWER_LID`, `POWER_LID_CLOSED` w `power_api.h`), a `GPU.DRV` gasi
  wtedy panel. Monitor dalej pokazuje pulpit (w lustrze już go ma). Po otwarciu panel wraca, o ile
  drugi ekran go nie wyłączył (`DISPLAY=EXTERNAL`).
- **RC6** (`RC6=ON`, domyślnie wyłączone, bo na Ironlake bywało zawodne: Linux nigdy go tam
  domyślnie nie włączał): uśpienie silnika renderującego, gdy nic nie robi. Po starcie
  akceleracji jądro czyści dwie strony w obszarze akceleracji (kontekst renderowania i kontekst
  zasilania, między stroną stanu a kwadratami testowymi). Potem przez pierścień przełącza silnik
  na kontekst renderowania (`MI_SUSPEND_FLUSH`, `MI_SET_CONTEXT` z `MI_RESTORE_INHIBIT`), czeka
  na numer sekwencji, wpisuje kontekst zasilania do `PWRCTXA` i zdejmuje `RCX_SW_EXIT` z
  `RSTDBYCTL` (`accel_rc6_start` w `gpu_ring.c`). Przy każdym zatrzymaniu pierścienia, końcu
  przełączania stron i zawieszeniu GPU jądro najpierw budzi silnik i zabiera kontekst
  zasilania. Gdy GPU się zawiesi, akceleracja się wyłącza (rysuje procesor), a RC6 zostaje
  wyłączone do następnego startu i log to mówi. Co pół sekundy jądro patrzy w stan `RSTDBYCTL`;
  po 10 s log podaje, w ilu spojrzeniach silnik spał (`RC6 found the render engine asleep in N
  of M looks`).

Ustawienia pokazują też stan: zasilacz albo bateria, przyciemnienie, pokrywa, RC6.
`GPU.CFG` z komentarzami ma ponad 512 bajtów, a `GPU.DRV` czytał go do bufora 512-bajtowego i
`read_file` odmawiał (`FAT32_TOO_LARGE`), więc po pierwszym zapisie ustawienia (jasność,
`DISPLAY=` itd.) nie wracały po ponownym uruchomieniu. Teraz bufor ma 2 KiB. Testy hosta sprawdzają
przełączanie kontekstu na symulowanym silniku (także zawieszenie przy przełączaniu),
przyciemnianie i czas bezczynności; smoke sprawdza pokrywę z testowej tabeli SSDT.

**Write-combining.** Jądro ustawia na każdym procesorze (i po S3) tablicę atrybutów stron
(PAT) tak, że jeden z jej wpisów oznacza write-combining, i tak mapuje bufor ramki pulpitu
oraz programów kl. Procesor zbiera wtedy zapisy w linie po 64 bajty, zamiast wysyłać każdy
piksel osobno do pamięci, którą oprogramowanie układowe zostawia nieprzechowywaną (MTRR).
Przy pierwszym otwarciu ekranu jądro mierzy szybkość zapisu przed włączeniem i po nim i
zapisuje ją w logu: `Video: Display writes: 520 MB/s before, 843 MB/s write-combining`
(liczby z QEMU; na prawdziwym sprzęcie różnica jest zwykle dużo większa). Działa na każdym
komputerze, także bez `GPU.DRV`.

**Przełączanie stron (page flipping).** Gdy sterownik na to pozwala, jądro przy otwarciu
pulpitu sprawdza, czy płaszczyzna potoku pokazuje bufor ramki od jego początku i czy tablica
GTT mapuje za nim pamięć grafiki na jeszcze dwa bufory. Każda strona musi należeć do jednego
ciągu z buforem ramki (pamięć zabrana przez oprogramowanie układowe) i żadna nie może być
RAM-em z mapy pamięci, a inna płaszczyzna ani kursor nie mogą jej używać. Wtedy są trzy
bufory: jeden na ekranie, jeden czeka na vblank, a do trzeciego jądro kopiuje zmienione
prostokąty obrazu kompozytora i wpisuje go do `DSPSURF`. Płaszczyzna bierze nowy bufor w
przerwie między klatkami, więc obraz się nie rwie, a nikt na vblank nie czeka. Każdy bufor
pamięta prostokąty, które zmieniły się, gdy rysowane były inne (`src/drivers/flip.c`), i
dostaje je przy następnym rysowaniu. Log mówi, czy przełączanie ruszyło
(`Page flipping: three buffers in graphics memory, pipe A`) albo dlaczego nie. Gdy
płaszczyzna pokaże coś innego, zmieni się rozmiar albo pulpit się zamknie, jądro wraca do
jednego bufora. QEMU nie ma tego układu, więc tę część sprawdzają tylko testy logiki.

Klawisze Fn jasności idą przez zdarzenia ACPI, których system jeszcze nie obsługuje.

**Akceleracja 2D.** Na Ironlake blitter (wypełnianie i kopiowanie prostokątów) działa w
silniku renderowania i dostaje polecenia przez jego pierścień (ring). Pierścień, stronę
stanu (HWS) i obszar roboczy ma jądro (`src/drivers/gpu_ring.c`, `src/drivers/igd.c`):
leżą w pamięci grafiki zaraz za trzema buforami przełączania stron i przechodzą te same
kontrole co bufory (pamięć zabrana przez oprogramowanie układowe, jeden ciąg w GTT, nie RAM,
nieużywana przez inną płaszczyznę ani kursor). Procesor sięga do tego obszaru przez własne
okno (ostatnie 4 MiB okna obrazu, `DEVICE_GPU_AREA`), nie przez mapowanie obrazu: rozszerzony
pulpit podmienia to mapowanie na swój bufor, a bufor samego monitora 1920x1080 (8100 KiB) jest
mniejszy niż trzy bufory panelu, więc pierścień wypadał poza nie i laptop zamarzał przy
**Tylko drugi ekran** (większy bufor rozszerzonego pulpitu przyjmował polecenia pierścienia
jako piksele). Każde polecenie układa jądro i sprawdza, że
każdy bajt prostokąta leży w buforach albo w tym obszarze, więc GPU nie pisze nigdzie
indziej. Sterownik `GPU.DRV` tylko na to pozwala i nie zapisze rejestrów pierścienia.

Przy pierwszym otwarciu pulpitu jądro zatrzymuje silnik (`STOP_RING`), ustawia pierścień
16 KiB i stronę stanu, sprawdza, czy wraca numer zgłoszenia (seqno), a potem robi samotest:
wypełnia kwadrat 512x512 dwoma kolorami, kopiuje jego część do drugiego kwadratu, odczytuje
siatkę pikseli i brzegi kopii, a na koniec mierzy 16 kopii po 1 MiB. Log mówi wtedy np.
`GPU acceleration: render ring ready, self-test passed, copies 2400 MB/s in graphics memory`.
Gdy coś się nie zgadza (pierścień nie rusza, silnik nie kończy w czasie, piksele są inne),
akceleracja wyłącza się do restartu, a log podaje powód i rejestry silnika (`HEAD`, `TAIL`,
`CTL`, `ACTHD`, `IPEHR`, `INSTDONE`, `EIR`, `ESR`) albo zły piksel. Obraz dalej rysuje
procesor.

Z akceleracją przełączanie stron dzieli pracę: prostokąty, których bufor nie dostał w
poprzednich klatkach, GPU kopiuje z bufora narysowanego ostatnio (ma je wszystkie), a
procesor kopiuje z obrazu kompozytora tylko zmiany bieżącej klatki. Przy ciągłej animacji
procesor zapisuje do pamięci grafiki do trzech razy mniej. Obie kopie idą równolegle: gdy GPU
kopiuje, procesor przepisuje prostokąty klatki, które nie zachodzą na prostokąty GPU, a te,
które zachodzą, dopiero po GPU (nowsze piksele muszą być ostatnie). Przed zmianą `DSPSURF`
jądro czeka na GPU najwyżej 20 ms. Po 600 klatkach log podaje, jaką część pikseli skopiowało
GPU, oraz ile mikrosekund na klatkę procesor kopiował i ile potem czekał na GPU. Gdy GPU nie
zdąży, procesor kopiuje te prostokąty sam, a akceleracja się wyłącza.

**RAM dla GPU (etap G1 planu „GPU rysuje wszystko”).** Pamięć grafiki zabrana przez
oprogramowanie układowe ma tylko kilkadziesiąt MiB, więc powierzchnie okien i stan potoku 3D
muszą leżeć w zwykłym RAM, który jądro wpisuje do GTT za tą pamięcią
(`src/drivers/gtt_space.c`). Robi to tylko jądro: przydziela zakresy GTT, wpisuje ramki i po
zwolnieniu kieruje wpisy na wyzerowaną stronę zapasową (jak i915). Przed pierwszym wpisem kieruje
tam cały ten zakres (oprogramowanie układowe zostawia w nim, co chce; log mówi, ile wpisów było
ważnych), a każde mapowanie dostaje za końcem jedną stronę zapasową: odczyt odrobinę za
powierzchnią trafia w zera zamiast w przypadkowy adres (na Toshibie 42 tysiące z 57 tysięcy
wpisów były ważne).
Blitter może z takiego RAM czytać, ale nie pisać do niego.

Po samoteście jądro sprawdza na 1 MiB RAM dwa sposoby: wpisy z podglądaniem pamięci podręcznej
procesora (snooped) i wpisy bez niego, gdy procesor najpierw odsyła linie przez `clflush`. Za
każdym razem GPU kopiuje ten RAM do kwadratu roboczego, a jądro porównuje piksele. Log mówi np.
`GPU memory: the GPU reads RAM through the GTT: snooped 1500 MB/s, uncached after clflush 900
MB/s (clflush alone 2500 MB/s); using snooped`, a `/SYSTEM/GPU.TXT` ma linię `RAM for the GPU`.
Następne etapy używają sposobu, który zadziałał.

**Listy rysowania (G1).** Żeby GPU mogło rysować za programy, rysowanie musi istnieć jako
polecenia, nie tylko jako piksele. Biblioteka `gfx` (`apps/gui/lib/gfx.c`) umie nagrywać:
po `gfx_record` każde jej wywołanie (wypełnienia, gradienty, tekst w każdej czcionce i
rozmiarze, znaki strony kodowej 437, ikony z liter i kolorowe, obrazy, miękkie kształty,
cienie, soczewki i szkło) dopisuje polecenie do listy (`src/include/draw_list.h`), a cel,
obcinanie i czcionka zmieniają się od razu, jak przy rysowaniu. `gfx_replay` rysuje listę
procesorem piksel w piksel tak samo jak bezpośrednie wywołania. Lista dzieli się na odcinki:
każdy zaczyna się od stanu (cel, obcinanie, czcionka, wskaźnik soczewki), więc da się ją
odtworzyć po kawałku. Gdy lista się zapełni, przy `gfx_record_barrier` i na końcu nagrywania
to, co nagrane, idzie dalej: dziś do procesora, w następnych etapach do jądra i GPU. Kod,
który sam pisze piksele celu albo zmienia pamięć wskazaną przez polecenia, najpierw robi
barierę (tak robi pamięć kolorowych ikon, zanim się wyczyści). Obrazy z pamięci oznaczonej
przez `gfx_record_stable` (pamięć ikon, a później powierzchnie okien) lista tylko wskazuje,
a inne kopiuje, bo mogą zniknąć, zanim lista zostanie narysowana.

**Potok 3D (G2).** Jądro rysuje prostokąty potokiem 3D Ironlake (`src/drivers/gpu_3d.c`):
każdy prostokąt to prymityw RECTLIST, którego piksele program cieniujący bierze z tekstury
przez sampler, a kalkulator kolorów zapisuje albo miesza z celem. Tryby: kopia (też ze
skalowaniem, najbliższy piksel albo dwuliniowo), piksele z własną alfą, piksele
przemnożone przez alfę i jedna alfa dla całego obrazu (zanikanie); jednolity kolor to
tekstura z jednego piksela, więc wszystko robi jeden program. Programy jednostek EU (SF,
który liczy płaszczyznę współrzędnych tekstury, i program pikseli) są napisane w naszym
asemblerze `tools/eu_asm.py` (`tools/eu_programs.py`, wynik w `src/include/gpu_programs.h`;
`make check` sprawdza, że nagłówek jest aktualny, i bity kilku rozkazów policzonych ręcznie).
Polecenia i stany (jednostki VS, SF, WM, CC, samplery, tablice powiązań, stany powierzchni,
wierzchołki, bufor wsadowy) jądro buduje samo w obszarze stanów za kwadratami autotestu, tylko
dla celów w sprawdzonej pamięci grafiki i tekstur tam albo w RAM-ie zmapowanym przez jądro.
Jądro nie ma liczb zmiennoprzecinkowych, więc ich bity liczy z ułamków na liczbach
całkowitych. Po sondzie RAM-u autotest wypełnia, kopiuje, miesza, wygasza i skaluje
prostokąty w kwadratach i porównuje każdy piksel z tym, co liczy procesor (do 2 na kanał);
dziennik dostaje wynik i szybkość wypełniania, a przy błędzie numer sprawdzenia, miejsce i
oba piksele. Zawieszenie wyłącza całą akcelerację do restartu.

**Kompozytor na GPU (G3).** Programy rysują GPU przez `app_api->gpu` (API w wersji 19,
`src/include/gpu_draw.h`): `GPU_INFO` mówi, czy to działa, a `GPU_DRAW` rysuje do 64
prostokątów (kopie, rozciąganie, piksele z alfą, zanikanie, jednolity kolor, każdy z własnym
przycięciem) w pamięci dzielonej i wraca, gdy piksele są w pamięci. Program podaje tylko
identyfikatory pamięci dzielonej, przesunięcia i rozmiary; jądro sprawdza, że ma ją
zmapowaną (cel musi móc zapisywać, czyli nie cudzą publiczną), że powierzchnia mieści się w
niej i jest wyrównana, mapuje jej strony w GTT z podglądaniem pamięci podręcznej procesora
(do 48 powierzchni, najdawniej użyta odpada, pamięć zwolniona znika z GTT, gdy GPU skończy) i
samo buduje polecenia potoku 3D. Ponieważ wywołanie jest synchroniczne, a GPU czyta i pisze
spójnie z pamięcią podręczną procesora, kolejność rysowania GPU i procesora zostaje taka, jak w
kodzie. Przed włączeniem jądro sprawdza zapis: GPU kopiuje megabajt (wiersze po 2036 bajtów,
pierwszy piksel o 4 bajty od początku, jak w oknach o dowolnej szerokości) do pamięci, której
linie procesor trzyma brudne w pamięci podręcznej, a procesor porównuje każdy piksel i to, że
nic obok się nie zmieniło. Potem mierzy kopie i wypełnienia w RAM-ie przez GPU i przez
procesor; dziennik i `/SYSTEM/GPU.TXT` (`GPU drawing: …`) podają obie szybkości. Biblioteka
`gfx` wysyła do GPU duże (od 4096 widocznych pikseli) rozciągnięcia, a zwykłe kopie i
wypełnienia tylko wtedy, gdy GPU okazało się w nich szybsze; cel i źródło muszą leżeć w
pamięci podanej `gfx_gpu_surface`. Kompozytor podaje tak swój bufor pulpitu, powierzchnie okien
i obrazy zamykanych okien, więc okna kopiuje, a animacje okien (otwieranie, zamykanie,
minimalizacja, Alt+Tab) rozciąga i wygasza GPU; procesor rysuje tylko zaokrąglone rogi.
Klatkę na ekran też kopiuje GPU: z bufora pulpitu w RAM-ie prosto do bufora przełączania
stron, razem z tym, czego ten bufor nie miał z wcześniejszych klatek. Cienie, szkło i tekst
rysuje jeszcze procesor (G4–G6). Bez takiego GPU (QEMU, inne karty) albo po błędzie
(`PROCESS_NO_GPU`) wszystko rysuje procesor, jak wcześniej.

Na L655 potok 3D kopiuje i wypełnia w RAM-ie około 1 GB/s, a procesor 8 do 14 razy szybciej,
więc zwykłe kopie i wypełnienia zostają przy procesorze; GPU opłaca się tam, gdzie procesor
liczy dużo na piksel (filtrowanie dwuliniowe, mieszanie, rozmycie, soczewka), i tylko w jednym
przebiegu. `DRAW=ALL` w `/SYSTEM/GPU.CFG` (domyślnie `DRAW=FASTER`) każe programom oddawać GPU
wszystko, co umie narysować, także tam, gdzie jest wolniejsze — do testów.

**Zegar GPU (DRPS).** Linux (`i915`, `gt/intel_rps.c`) na mobilnym Ironlake sam zmienia
taktowanie GPU: przełącza hub pamięci w programowe stany P i przy obciążeniu podnosi
częstotliwość. Bez tego GPU pracuje z taktowaniem zostawionym przez BIOS, często najniższym.
[src/drivers/gpu_clock.c](../src/drivers/gpu_clock.c) robi to samo:
- odczytuje zakres z `MEMMODECTL` (0x11190; FMAX to najszybszy stan, FMIN najwolniejszy,
  a numeracja jest odwrócona: P0 jest najszybszy);
- zapisuje `VIDSTART` i włącza tryb programowy (bit 14);
- stan wybiera poleceniem `CHFREQ` w 16-bitowym `MEMSWCTL` (0x11170), czekając na bit STS;
- odczytuje stan w użyciu z `MEMSTAT_ILK` i MHz każdego stanu z `PXVFREQ(n)`
  (133,333 MHz × dzielnik / (pre << post)).

Jądro robi to raz, przed autotestami GPU (więc pomiary MB/s w dzienniku pokazują już szybki
zegar). Przy każdej pracy dla GPU (rysowanie dla programów, kopie klatek) od razu wybiera
najszybszy stan. GPU.DRV co pół sekundy woła `DRIVER_DEVICE_GPU_CLOCK`, a jądro po sekundzie
bez pracy przechodzi na najwolniejszy. Przerwań i zarządcy obciążenia z Linuksa nie ma, bo
SYtem sam wie, kiedy daje GPU pracę. `CLOCK=FAST` w `/SYSTEM/GPU.CFG` trzyma zawsze najszybszy
stan, a `CLOCK=BIOS` niczego nie rusza (do porównań). Dziennik dostaje wiersz
`GPU clock: software P-states P… (… MHz) fastest to P… (… MHz) slowest; the firmware had P…,
now P…`, a raport GPU.DRV linię `GPU clock: …`. Działa tylko na mobilnym Ironlake (8086:0046),
jak w Linuksie. `tools/test_gpu_clock.c` sprawdza kolejność zapisów, MHz, AUTO/FAST/BIOS,
czekanie na trwające polecenie i polecenie, które się nie kończy (10 ms, potem zostawia
zegar), na modelu rejestrów, bo QEMU nie ma tej karty.

**Szkło na GPU (G4a).** Dwa nowe tryby potoku: `GPU_TINT` (piksele razy kolor, kanał po
kanale) i `GPU_INVERT` (cel razy odwrotność źródła), każdy z własnym sprawdzeniem w autoteście
(sprawdzenie 9; gdy nie przejdzie, wyłącza się tylko ten tryb, a dziennik podaje piksel).
Kompozytor zmniejsza o połowę to, co pod szkłem (GPU próbkuje dwuliniowo dokładnie między
czterema pikselami), szroni szkło (ciągi co najmniej 32 pikseli jednej przezroczystości w
wierszu, złączone w prostokąty przez kolejne wiersze — `gfx_alpha_runs` — GPU rysuje jako
rozmycie rozciągnięte z powrotem i wygaszone tą przezroczystością, a procesor resztę), a filtry
kolorów (ciepły, czyli też światło nocne, i odwrócony) oraz lupę rysuje z ekranu do obrazu
widoku jednym przebiegiem (lupa: rozciągnięcie razem z filtrem). O tym, czy daną pracę robi GPU,
czy procesor, decyduje pomiar na tym komputerze (`gfx_gpu_choice_t`): pierwsze razy na zmianę,
licznikiem cykli procesora (`rdtsc`), a po 16 każdego zostaje szybszy w cyklach na piksel; dziennik
dostaje wiersz `GPU or processor: …` z oboma wynikami. Szary filtr zostaje przy procesorze;
soczewka przeszła na GPU w G4c.

**Rozmycie i kształt menu na GPU (G4b).** Rozmycie szkła to u procesora dwa rozmycia pudełkowe
promienia r wzdłuż wierszy i dwa w dół kolumn (`gfx_blur_pass`). Dwa pudełka jedno po drugim to
trójkąt: piksel to suma 4r + 1 pikseli wokół, ważonych (2r + 1 − odległość) / (2r + 1)².
Nowe tryby `GPU_BLUR_ROWS` i `GPU_BLUR_COLUMNS` (promień w `alpha`, 1 do 12) robią to jednym
przebiegiem w każdą stronę, a próbnik czyta dwa sąsiednie teksele naraz, próbkując dwuliniowo
między nimi w stosunku ich wag — promień r to 2r + 1 próbek. Program cieniujący nie jest stały:
`tools/eu_programs.py` daje w `gpu_programs.h` jego początek, jedną „próbkę” (wiersze albo
kolumny) i koniec, a jądro (`render_blur_program`) składa z nich program dla promienia, wpisując
w każdą próbkę jej przesunięcie (razy zmianę u wzdłuż x z płaszczyzny atrybutu, czyli jeden
teksel) i wagę jako liczby zmiennoprzecinkowe, i trzyma w obszarze stanu programy ostatnio
użytego promienia (0xC000, wiersze i kolumny). Rozmycie nie może czytać tego, co pisze, ani
rozciągać. Autotest dostał sprawdzenie 10 (wiersze promienia 3, kolumny promienia 5, z
krawędzią źródła, tolerancja 4 na niedokładność próbnika 1/64 piksela); gdy nie przejdzie,
wyłącza się tylko rozmycie (`GPU_HAS_BLUR` znika), a `BLUR=OFF` w `/SYSTEM/GPU.CFG` w ogóle go
nie testuje ani nie oferuje — na wypadek, gdyby program zawiesił GPU.

Trzeci nowy tryb, `GPU_OVER_CLEAR`, kładzie piksele okien tak, jak je trzyma pulpit (bajt alfa
mówi, jak bardzo piksel jest przezroczysty): src × (1 − a) + dst × a. Animacja okienek paska
(menu Start i inne wyskakujące, `draw_morph`) na GPU składa kolory kształtu w buforze
roboczym wielkości kształtu: rozmycie rozciągnięte dwuliniowo (albo to, co pod spodem, albo
sam kolor przy wyłączonej przezroczystości), przyciemnienie kolorem paska, a treść okna —
nałożona `GPU_OVER_CLEAR` na kopię i ta kopia wygaszona w miarę animacji. Potem GPU kładzie
wnętrze kształtu (do trzech pasów bez rogów) na pulpit, a procesor tylko cztery zaokrąglone
rogi z tych samych kolorów. Rozmycie i kształt mają własne pomiary (`blurring glass`, `the
popups' glass shape`), więc GPU robi je tylko tam, gdzie okazało się szybsze.

`tools/test_gpu.c` uruchamia teraz same programy cieniujące: symulowany potok ma emulator
jednostki wykonawczej Ironlake (wyrównanie align1, regiony rejestrów, połówki skompresowanych
instrukcji SIMD16 i COMPR4 rejestrów komunikatów, `mov`, `add`, `mul`, `line`, `mac`, `SEND`
do próbnika i do zapisu celu), który wykonuje słowa programów z obszaru stanu dla każdej grupy
16 pikseli. Ten sam emulator rysuje dotychczasowe tryby programem, który działa na laptopie,
a programy rozmycia każdego promienia 1–12 w obie strony muszą dać dwa rozmycia pudełkowe
(różnica co najwyżej 1, a 4 przy próbniku przesuniętym o 1/64 piksela); program używający
rejestrów, których stan WM mu nie daje, zatrzymuje potok.

**Soczewka szkła na GPU (G4c).** Nowe żądanie `gpu(GPU_LENS, gpu_lens_t *)` rysuje jedną
soczewkę płynnego szkła. Mapa soczewki (`glass_lens_texture`: ćwiartka mapy odbita na cały
kształt) staje się teksturą wielkości soczewki: w każdym tekselu czerwony i zielony mówią, o ile
przesunąć próbkę (w 1/4 piksela, 128 to zero, do ±31,75 piksela), a alfa, ile piksela zakrywa
szkło. Program cieniujący (`lens_program` w `tools/eu_programs.py`) czyta teksel mapy drugim,
najbliższym próbnikiem, próbkuje rozmyte tło dwuliniowo tyle obok — przy dyspersji trzy razy,
czerwony dalej, niebieski bliżej — potem nasycenie wokół szarości (przycięte do 0…1, instrukcja
z nasyceniem `.sat`), domieszka odcienia i zapis z alfą = pokrycie, który kalkulator kolorów
miesza jak `GPU_OVER`. Bajt alfa celu się nie zmienia (wyłączony zapis kanału w stanie
powierzchni), bo okna trzymają w nim swoją przezroczystość. Stałe soczewki (skale mapy i
przesunięć, dyspersja, nasycenie, odcień) jądro wpisuje do programu jako liczby
zmiennoprzecinkowe (`render_lens_program`), więc w jednej paczce jest co najwyżej jedna
soczewka. Prostokąt źródła podaje się w 1/16 teksela: tło rozmyte w połowie rozmiaru ekranu leży
wtedy pod soczewką dokładnie tak jak u procesora. Odkształcenie przy dotyku i szum zostają przy
procesorze. Autotest ma sprawdzenie 11 (dwie soczewki, bez dyspersji i z nią, na falach w
każdym kanale po 8–16 poziomów na piksel, z nasyceniem, odcieniem i miękką krawędzią; bajt alfa
musi zostać); gdy nie przejdzie, wyłącza się tylko soczewka, a `LENS=OFF` w `/SYSTEM/GPU.CFG` w
ogóle jej nie testuje. Kompozytor (`gfx_glass_draw` w `apps/gui/lib/glass_gpu.c`) trzyma tekstury
ostatnich kształtów w 4 MiB pamięci dzielonej i mierzy osobno małe i duże soczewki (`small glass
lenses`, `large glass lenses`), bo wywołanie jądra kosztuje mniej więcej tyle, co mała soczewka
procesora. `test_gpu` porównuje program na emulatorze EU z `gpu_sim_lens` (przesunięcia w
ćwiartkach pikseli, źródło w połowie rozmiaru, dyspersja, przycięcie; różnica co najwyżej 3).

**Rysowanie programów na GPU (G5).** Pomiary na laptopie (Ironlake, `/Tests/GPUBENCH.BIN`,
który wypisuje megapiksele na sekundę procesora i GPU dla każdego rodzaju rysowania) dały:
| rysowanie | procesor | GPU |
|---|---|---|
| półprzezroczyste wypełnienie 512x512 | 41 Mpx/s | 200 Mpx/s |
| obraz z alfą 512x512 | 33 Mpx/s | 180 Mpx/s |
| zwykła kopia 1024x768 | 1849 Mpx/s | 323 Mpx/s |
| skalowanie dwuliniowe | 32 Mpx/s | 325 Mpx/s |
| tekst, 64 znaki w wywołaniu | 403 Mpx/s | 92 Mpx/s |
| 64 małe półprzezroczyste prostokąty | 40 Mpx/s | 137 Mpx/s |
| jeden prostokąt 16x16 w wywołaniu | 37 Mpx/s | 13 Mpx/s |

Jedno wywołanie GPU kosztuje ok. 20 µs, więc GPU wygrywa tylko w mieszaniu i skalowaniu
większych części (od ok. 1000 pikseli). Tekst procesor rysuje szybciej, więc znaki przez atlas
na GPU (dawny etap G6) nie mają tu sensu i zostają przy procesorze. Okna programów trzymają w bajcie
alfa przezroczystość piksela, dlatego do G5 doszedł tryb `GPU_OVER_KEEP`: `GPU_OVER`, który nie
zapisuje bajtu alfa celu (wyłączony zapis kanału w stanie powierzchni, jak przy soczewce; własne
sprawdzenie w autoteście 9, bit `GPU_HAS_KEEP`). Biblioteka rejestruje tylny bufor każdego okna
jako powierzchnię GPU, a `gfx_blend` (półprzezroczyste wypełnienie) i `gfx_argb` z pełną alfą
(obraz z pamięci dzielonej danej GPU) idą do GPU, gdy część ma co najmniej 4096 pikseli, wszystkie
piksele pod nią są nieprzezroczyste (nad przezroczystymi tylko procesor liczy przezroczystość
wyniku) i pomiar w tym programie (`translucent fills`, `pictures with alpha` w dzienniku) wskazał
GPU. Procesor miesza czerwony z niebieskim w jednym słowie, a zielony w drugim — te same piksele
co wcześniej, szybciej. `test_draw` sprawdza te same piksele procesora, drogę do GPU i zostanie
przy procesorze nad przezroczystym pikselem; `test_gpu` tryb na symulowanym potoku; `make smoke`
uruchamia `GPUBENCH.BIN` z `GPUSIM=ALL`.

**Wideo na GPU (G7).** Odtwarzacz rejestruje pierścień klatek procesu wideo jako powierzchnię GPU,
a `gfx_stretch_opaque` rozciąga klatkę (alfa 255) na GPU dwuliniowo, w trybie `GPU_OVER_KEEP`,
więc okno zachowuje swój bajt przezroczystości. Którą drogą rysować, mówi pomiar
(`video pictures in the Player` w dzienniku). Na laptopie (film 640x360) w zwykłym oknie, gdzie
klatka jest pomniejszana, obie drogi kosztują tyle samo (1374 i 1365 cykli na 100 pikseli) i
zostaje procesor; na pełnym ekranie 1366x768 GPU wygrywa (1070 wobec 1456) i obraz jest gładki
zamiast schodkowego. Zamiana YUV na RGB zostaje w procesie wideo na procesorze: kosztuje mniej niż
samo dekodowanie H.264, a na GPU wymagałaby własnego programu EU z trzema płaszczyznami.
`test_draw` sprawdza drogę do GPU, zachowany bajt przezroczystości i to, że nad przezroczystym
pikselem, przy małym obrazie i przy obrazie spoza pamięci GPU rysuje wywołujący.
Przeglądarka trzyma obraz strony w pamięci dzielonej danej GPU i rejestruje pierścienie klatek
swoich filmów, a `video_draw` rozciąga klatkę `<video>` na GPU w miejscu, gdzie strona rysuje
film (pasek `controls` i to, co leży nad filmem, rysuje się potem jak dotąd); przy `opacity`
poniżej 1 rysuje strona. Na laptopie film 900x506: GPU 884, procesor 1605 cykli na 100 pikseli,
więc rysuje GPU, a przeglądarka zajmuje ok. 15% procesora zamiast 20%. `make smoke`
(`gpu_sim_session`) odtwarza z `GPUSIM=ALL` stronę z filmem i sprawdza jego ostatnią klatkę.

**Odzyskiwanie po zawieszeniu (G8).** Gdy silnik renderujący nie skończy pracy w czasie (pierścień
nie odda numeru sekwencji), jądro zapisuje do dziennika jego rejestry (`HEAD`, `ACTHD`, `IPEHR`,
`INSTDONE`, `EIR`, `ESR`), zatrzymuje pierścień i wszystko rysuje procesor — tak było dotąd i tak
zostaje przy `RECOVER=OFF` w `/SYSTEM/GPU.CFG`. Domyślnie (`RECOVER=ON`, na laptopie sprawdzone
30.12.2026: GPU wróciło za pierwszą próbą) zawieszenie podczas pracy nie wyłącza GPU na stałe: po 2 s jądro
resetuje domeny renderowania i mediów przez rejestr `GDSR` Ironlake (lustro MCHBAR pod `0x12CA4`,
jak `ironlake_do_reset` w i915), zakłada pierścień od nowa, uruchamia autotest, a jeśli programy
rysowały na GPU, także stany potoku 3D. Gdy próba się nie uda, następna jest po 10 s, potem po
60 s; po trzech próbach od startu GPU zostaje wyłączone. Dziennik opisuje każdy krok
(`GPU recovery: ...`), a strona 11 `igd_info` podaje stan, liczbę zawieszeń, prób i udanych prób.
RC6 po zawieszeniu zostaje wyłączone do następnego startu. Zasady prób (`gpu_recover.h`) i
reset (`accel_recover` w `gpu_ring.c`) sprawdza `test_gpu`: wsad, który skacze sam do siebie, wiesza
symulowany silnik, zwykły start pierścienia wtedy odmawia (silnik zajęty), a reset go zatrzymuje i
autotest znów przechodzi; reset, który się nie kończy, zostawia GPU wyłączone.
Włącza je też przełącznik „Start the GPU again after it hangs” w Ustawieniach (strona Ekran,
Oszczędzanie energii; `GPU_MSG_POWER_SET` z polem `recover`), a wiersz stanu nad przełącznikami
podaje liczbę zawieszeń i udanych powrotów. Przełącznik działa od razu (`GPU.DRV` woła
`DRIVER_DEVICE_GPU_RECOVER`), bo pendrive w trybie live zapomina `GPU.CFG` przy następnym starcie.
Na laptopie wystarczy w Terminalu `/Tests/RECOVER.BIN` (przy wyłączonym odzyskiwaniu program
odmawia i podpowiada przełącznik). Program prosi `GPU.DRV` (`GPU_MSG_HANG_TEST`) o celowe zawieszenie silnika
takim wsadem i wypisuje, co robi jądro, aż GPU wróci (kod 0) albo jądro się podda (1).

**Symulowane GPU.** Bez Intel HD Graphics (np. w QEMU) `GPUSIM=ON` w `BOOT.CFG` sprawia, że
`gpu(GPU_DRAW)` działa: jądro (`src/drivers/gpu_sim.c`) rysuje każdy prostokąt procesorem
dokładnie jak potok 3D — środek piksela celu wybiera punkt źródła, próbnik przycina do krawędzi,
filtr dwuliniowy waży cztery teksele w krokach 1/256, a mieszanie liczy `render_expect`. Przy
`GPUSIM=ALL` programy dostają też `GPU_EVERYTHING`, więc oddają mu wszystko, co umieją (kopie,
wypełnienia, połówkowanie, rozmycie i szron szkła, kształt menu). Dziennik dostaje przy pierwszej prośbie wiersz `GPU
drawing for programs: drawn by the processor as the GPU would`. `make check` porównuje ten
rysunek z symulowanym potokiem (`test_gpu`, różnica co najwyżej 2 na kanał), a `make smoke`
(`gpu_sim_session`) robi zrzuty pulpitu, Plików i menu Start z `GPUSIM=OFF` i `GPUSIM=ALL` i
wymaga, by były takie same — tak błędy ścieżek GPU kompozytora widać bez laptopa. Symulacja jest
wolna, więc `GLASS=AUTO` obniżyłoby jakość szkła; test ustawia `GLASS=FULL`.

`tools/test_gpu.c` (`make check`) sprawdza logikę sterownika na symulowanym układzie:
- odczyt EDID przez GMBUS, NAK na pustej magistrali i ponowne próby po chybionym odczycie DDC
  (do 3 razy, jak w DRM; port bez ekranu poddaje się po ok. 50 ms na próbę);
- rozbiór EDID panelu 1366x768 oraz odrzucenie złej sumy i nagłówka;
- podświetlenie (50%, minimum 5%, brak okresu);
- plan trybu natywnego i jego cofnięcie;
- licznik klatek;
- reguły zapisu rejestrów jądra;
- przełączanie stron: wybór bufora (nigdy pokazywanego ani czekającego na vblank), zaległe
  prostokąty każdego bufora z przycinaniem i łączeniem oraz odczyt wpisów GTT;
- akcelerację 2D na symulowanym silniku renderowania, który wykonuje polecenia z pierścienia
  (wypełnienia i kopie blittera, zapis seqno na stronie stanu): kodowanie poleceń jak w i915,
  odrzucanie prostokątów spoza sprawdzonej pamięci i zbyt dużych, samotest, 300 zgłoszeń z
  zawijaniem pierścienia, pełny pierścień, kopię czytającą złe piksele, zawieszenie (limit
  20 ms, zapamiętane rejestry, zatrzymany pierścień), nieznane polecenie, pierścień, którego
  rejestry nie przyjmują, i silnik, który się nie zatrzymuje;
- RAM dla GPU: wpisy GTT jak w i915, przydział i zwalnianie zakresów GTT (zwolnione strony
  wracają do użytku ostatnie) oraz kopie, które mogą czytać RAM zmapowany przez jądro, ale nigdy
  do niego pisać;
- potok 3D na symulowanym potoku Gen5, który czyta wsady polecenie po poleceniu (długości i
  pola jak w sprzęcie), dekoduje stany z pamięci, sprawdza, że wskazują na nasze programy, i
  rysuje prostokąty jak sprzęt (środki pikseli, filtr i obcinanie samplera, czynniki
  mieszania): autotest przechodzi, złe mieszanie wykrywa, zawieszenie wyłącza pierścień;
  odrzuca cele poza sprawdzoną pamięcią, tekstury, których GPU nie może czytać, puste i nieznane
  prostokąty; liczy bity liczb zmiennoprzecinkowych jak procesor.
