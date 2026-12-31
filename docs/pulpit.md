# Pulpit graficzny

Powłoka systemowa uruchamia `/GUI/Desktop.bin` sama przy starcie (w trybie
tekstowym robi to polecenie `desktop`; powłoka szuka poleceń najpierw w `/BIN`,
potem w `/GUI`). Program otwiera sesję pulpitu, uruchamia kompozytor, ekran
logowania (gdy są konta), tło z ikonami i pasek zadań oraz wznawia je po awarii.
Na prośbę programów z `/GUI/Core` (menu Start, ekran logowania) wylogowuje,
uruchamia ponownie albo wyłącza komputer. W menu Start ostatnia pozycja to „Log out”
(w trybie tekstowym „Exit to shell”). Po zakończeniu sesji startu do pulpitu
wraca ekran startowy i zaczyna się następna; w trybie tekstowym jądro przywraca
konsolę razem z jej treścią. Rozdzielczość, od 640×480 do
1920×1080, wybiera się w Settings. Tryb graficzny jest ustawiany przez interfejs
karty Bochs/QEMU (BGA): QEMU (domyślna karta `VGA`), Bochs i VirtualBox. Po
starcie przez UEFI na komputerze bez takiej karty (np. prawdziwy laptop) pulpit
używa liniowego framebuffera, który zostawił firmware (GOP, 32 albo 24 bity na
piksel). Ten ma jeden tryb, więc pulpit ma rozdzielczość wybraną przez firmware
i GRUB-a, a ustawienie w Settings nie ma wtedy wpływu. W QEMU można to sprawdzić
kartą `-vga none -device ramfb`. Bez żadnego z nich (np. `virtio-gpu` bez
framebuffera albo start przez BIOS na prawdziwym sprzęcie) program wypisuje
komunikat, a powłoka zostaje w trybie tekstowym.

Podwójne kliknięcie liczy się od chwil, w których jądro przyjęło oba naciśnięcia
(`kernel_input_t.time`, przekazywane programom w `gui_mouse_t.time`), a nie od chwili, w której
program je obsłużył. Program zajęty rysowaniem po pierwszym kliknięciu (na wolnym komputerze, albo
pod `GPUSIM=ALL`, gdzie pulpit obsługiwał drugie naciśnięcie ponad 450 ms po pierwszym) nie gubi
więc podwójnego kliknięcia.

| Plik | Działanie |
| --- | --- |
| `/GUI/Desktop.bin` | Otwiera sesję, uruchamia kompozytor, tło i pasek zadań, wznawia je po awarii i kończy sesję |
| `/GUI/Core/Compositor.bin` | Kompozytor: tryb ekranu, składanie okien, kursor, przesuwanie i zmiana rozmiaru okien, Alt+Tab, przeciąganie elementów między programami, zrzuty ekranu i powiadomienia |
| `/GUI/Core/Wallpaper.bin` | Tło (gradient, kolor albo obraz BMP, PNG, JPEG, GIF lub WebP) i ikony z folderu `/GUI/Desktop` |
| `/GUI/Core/Taskbar.bin` | Pływający pasek zadań z zaokrąglonych części (albo płaski, `TASKSTYLE=FLAT`): Start, wyszukiwanie, ikony programów, głośnik oraz zegar z pokazaniem pulpitu |
| `/GUI/Core/Search.bin` | Wyszukiwarka paska (Win+S): programy, strony Settings, pliki z folderu domowego i wynik działania |
| `/GUI/Core/Start.bin` | Szklane menu Start: wyszukiwanie, siatka przypiętych z folderami z `/GUI/START.CFG`, Wszystkie programy, konto i zasilanie |
| `/GUI/Core/Console.bin` | Okno konsoli z pseudoterminalem dla programów tekstowych |
| `/GUI/Core/Saver.bin` | Zapisuje w tle zrzut ekranu przekazany przez kompozytor; pisze tylko do `/Pictures` |
| `/GUI/Apps/*.BIN` | Zwykłe programy, widoczne w menu Start pod All programs |

Programy pulpitu same zapisują swoje ustawienia w plikach tekstowych:

| Plik | Zawartość |
| --- | --- |
| `/GUI/SETUP.CFG` | Ustawienia z Settings w postaci `KLUCZ=WARTOŚĆ`, np. `WALLCOLORS=THEME` albo `RRGGBB,RRGGBB` (góra i dół tła), `FIT=STRETCH`, `CENTER`, `TILE`, `FILL` lub `FIT`, `SLIDESHOW=0` albo co ile minut zmienia się obraz (1, 5, 15, 30, 60), `SHUFFLE=ON`, `ACCENT=THEME`, `RRGGBB` albo `WALLPAPER` (z tapety; znaleziony kolor w `WALLACCENT=`), `EVENINGTHEME=OFF` albo nazwa motywu na godziny nocnego światła (zob. „Ciemny motyw wieczorem”), `DATEFORMAT=ISO`, `DMY`, `MDY` lub `SHORT`, `TERMINAL=DARK`…, `SCREENSAVER=NONE`, `STARS`, `LINES`, `BUBBLES` lub `CLOCK`, `SAVERWAIT=` minuty, `CORNERS=` cztery akcje rogów (`NONE`, `START`, `DESKTOP`, `SAVER`, `FILES`, `RUN`, `LOCK`), `DESKCLOCK=ON`, `OPENTEXT=`, `OPENPICTURES=`, `OPENOTHER=`, `TASKSIZE=SMALL`, `NORMAL`, `LARGE` lub `HUGE`, `TASKSTYLE=FLOAT` albo `FLAT` (zob. „Płaski pasek zadań”), `TASKBARCOLORS=THEME`, `WALLPAPER` lub `DARK`, `HIDEPOINTER=ON`, `STARTTITLE=` oraz klucze szkła `GLASS=`, `GLASSBEND=`, `GLASSRAINBOW=`, `GLASSLIGHT=`, `GLASSTINT=`, `GLASSREDUCE=ON` i `GLASSSTATS=ON` (zob. „Wygląd szkła”), `ANIMATIONS=` szybkość animacji w procentach (0 wyłącza, domyślnie 100) i `FPS=ON` licznik klatek (zob. „Animacje”), `RECENT=OFF` (Start nie pamięta ostatnich plików), `SAVERLOCK=ON` (wygaszacz blokuje ekran), `QUIET=ON` (Nie przeszkadzać), `CLIPHISTORY=OFF` (bez historii schowka), klucze `LIQUIDGLASS=`, `GLASSPOWER=`, `GLASSREFRACT=`, `GLASSBEVEL=`, `GLASSDISPERSE=`, `GLASSSHINE=`, `GLASSTINTING=`, `BLUR=`, `BLURRADIUS=` i `EFFECTS=` (zob. „Wygląd szkła”), `ZOOM=` lupa po zalogowaniu (100, 150, 200, 300 lub 400), `SMOOTHZOOM=OFF` i `COLORFILTER=NONE`, `INVERT`, `GRAY` lub `WARM`, `NIGHTLIGHT=ON` oraz godziny `NIGHTFROM=` (0–23, domyślnie 20) i `NIGHTTO=` (0–24, domyślnie 7) (zob. „Ułatwienia dostępu”); brak klucza albo zła wartość daje domyślną |
| `/GUI/START.CFG` | Menu Start: wiersze `Nazwa=/ścieżka [argumenty]`; `[Folder]` zaczyna folder |
| `/GUI/PINS.CFG` | Programy przypięte do paska zadań, po jednym w wierszu |
| `/GUI/STARTUP.CFG` | Programy uruchamiane razem z pulpitem: wiersze `/ścieżka [argumenty]`, `#` zaczyna komentarz |

Dane pulpitu, które dawniej były w kodzie, też są plikami tekstowymi w `/GUI`
(z katalogu `apps/gui/data` repozytorium); każdy program czyta je przy starcie:

| Plik | Zawartość |
| --- | --- |
| `/GUI/THEMES.CFG` | Motywy (`theme NAZWA` i pary `część=RRGGBB`), kolory Terminala (`terminal NAZWA TŁO TEKST PRZYGASZONY`), próbki akcentu (`accent`) oraz tapety (`gradient`, `solid`) w Settings |
| `/GUI/Themes/*.cfg` | Kolejne motywy, każdy w swoim pliku (np. `Mint.cfg`, z `apps/gui/themes`): plik `NAZWA.CFG` to motyw `NAZWA` z tymi samymi parami `część=RRGGBB` co w `THEMES.CFG` (może też zaczynać się od `theme NAZWA`); Settings pokazuje je po motywach z `THEMES.CFG`, razem do 16 |
| `/GUI/SOUNDS.CFG` | Dźwięki systemowe: `ON=YES` lub `NO` (domyślnie wyłączone), `VOLUME=0..100` i `ZDARZENIE=PLIK` (zob. [Dźwięki systemowe](#dźwięki-systemowe)); pisze go Settings → Sound |
| `/GUI/Sounds/*.wav` | Pliki dźwięków systemowych (`Start.wav`, `Lock.wav`, `Unlock.wav`, `Notify.wav`, `Error.wav`, `Shutter.wav`), tworzone przy budowaniu przez `tools/make_sounds.py`; można dokładać własne |
| `/GUI/KEYS.CFG` | Skróty z Win, wiersze `WIN+KLAWISZ=CO` (zob. [Skróty](#skróty)); pisze go Settings → Shortcuts |
| `/GUI/MODES.CFG` | Rozdzielczości na stronie Display, np. `1024x768` (do 8; ekran przyjmuje szerokości 320–1920 podzielne przez 8 i wysokości 200–1200) |
| `/GUI/DATES.CFG` | Nazwy miesięcy i dni (`MONTHS=`, `SHORTMONTHS=`, `DAYS=`, `SHORTDAYS=`) dla zegarów, kalendarza, paska zadań i wygaszacza |
| `/GUI/TYPES.CFG` | Rozszerzenia dokumentów: `TEXT=` (Notepad), `PICTURE=` (Viewer), `WEB=` (Browser), `MEDIA=` (Player) |
| `/GUI/ALIASES.CFG` | Inne nazwy programów dla okna Run: `NAZWA=program` |
| `/GUI/Icons/ZESTAW/*.ICN` | Zestawy ikon (zob. [Zestawy ikon](#zestawy-ikon)), np. `Flat` z `apps/gui/icons/FLAT` |
| `/GUI/Icons/*.ICN` | Ikony jako tekst (z `apps/gui/icons`): `TOOLS.ICN` przyciski pasków narzędzi 16×16, `PAINT.ICN` narzędzia Painta, `PROGRAM.ICN` ikona 32×32 programów bez własnej. `icon NAZWA` zaczyna ikonę, `color ZNAK RRGGBB` nadaje znakowi kolor, a wiersze obrazka stoją między znakami `\|` |
| `/GUI/ICONS.CFG` | Położenie ikon pulpitu osobno dla każdej rozdzielczości: sekcja `[800x600]`, a w niej wiersze `NAZWA=x,y` |
| `/GUI/WINDOWS.CFG` | Ostatnie położenie i rozmiar okien każdego programu |
| `/GUI/PLACES.CFG` | Dodatkowe miejsca na pasku bocznym Files |
| `/GUI/FILES.CFG` | Sortowanie, szerokość i widoczność kolumn oraz widok Files (`VIEW=DETAILS` albo `ICONS`), wspólne dla wszystkich okien Files |

Brak któregoś z tych plików albo linia, której program nie rozumie, nie
psuje pulpitu: program bierze wartości domyślne (motyw Light z tapetą Silk,
jak na pierwszej stronie ekranu powitalnego, 800x600,
angielskie nazwy miesięcy…) albo pomija tę linię i zapisuje to w logu
systemowym, np. `/GUI/Themes/Test.cfg line 3: a color is not understood
(PART=RRGGBB); the theme keeps the color it had`.

### Zestawy ikon

Zestaw ikon to folder w `/GUI/Icons`, np. dołączony `Flat`. Wybiera go Settings →
Desktop → Icons. W `SETUP.CFG` wybór zapisuje się jako `ICONSET=Flat`, a
wbudowane ikony jako `ICONSET=NONE`. `ICONS=ON` i `ICONS=OFF` pokazują albo chowają
ikony pulpitu. Starsze wersje zapisywały zestaw też jako `ICONS=`, przez co zapisane
`ICONS=ON` zostawiało stare ikony; teraz `ICONS=` z inną wartością niż ON/OFF nadal
czyta się jako zestaw.

Domyślny jest zestaw **Color**: kolorowe ikony wszystkich programów i rodzajów
plików w stylu folderu `icons/` (zaokrąglony kwadrat z ukośnym gradientem, białe
symbole, szklany połysk w górnej połowie i cienka jasna krawędź). Źródła to pliki
SVG w `icons/` (rysuje je `tools/make_icon_svgs.py`; `Files.svg` i `logo.svg` są
wycięte z `File Manager.svg` i `SYtem Logo.svg`). `tools/make_sic.py` zamienia je
na pliki `.SIC` w `apps/gui/icons/COLOR`: nagłówek `SYIC`, liczba rozmiarów, a dla
16, 32 i 64 pikseli rozmiar i piksele ARGB. Plik nazywa się pierwszymi 8 literami
i cyframi nazwy programu (`Glass Lab` → `GLASSLAB.SIC`), a rodzaj pliku literą T i
rodzajem (`TFOLDER`, `TTEXT`, `TIMAGE`, `TPROGRAM`, `TLINK`, `TFILE`). Pliki `.SIC`
są w repozytorium, więc budowanie nie potrzebuje `rsvg-convert`. Ikona programu
z `.SIC` zastępuje jego ikonę z pliku programu wszędzie: na pulpicie, w Starcie,
na pasku zadań, w wyszukiwarce, w Files, w przełączniku okien i w kapsułach okien;
loga aplikacji SYStore pochodzą z tych samych rysunków. Program czyta tylko
potrzebny rozmiar (mniejszy powstaje przez uśrednianie pikseli) i trzyma ikony w
bloku 128 KiB pamięci współdzielonej. Programy bez pliku `.SIC` mają dalej swoje
ikony 32×32.

- Pliki `.ICN` z folderu zestawu mają pierwszeństwo przed plikami z `/GUI/Icons`
  o tej samej nazwie (`TOOLS.ICN`, `PAINT.ICN`, `PROGRAM.ICN`).
- `FILES.ICN` zestawu rysuje foldery i pliki w Files, na pulpicie i w oknach
  wyboru pliku. Ikony mają nazwy `folder`, `text`, `image`, `link`, `program`
  i `file`.
- Ta sama ikona może wystąpić w kilku rozmiarach (np. 32×32 dla ikon i 16×16 dla
  list). Brakujący rozmiar powstaje przez skalowanie najbliższego.
- To, czego zestaw nie ma, rysuje się jak zwykle.
- Linie `.ICN`, których SYtem nie rozumie, trafiają do logu systemowego (np.
  `/GUI/Icons/Flat/FILES.ICN line 4: a color is not understood`), a reszta pliku
  działa.

### Notatki

Notes (`/GUI/Apps/Notes.bin`) to edytor Notepada z listą notatek. Każda notatka jest
osobnym plikiem tekstowym w `/Docs/Notes` (`NOTE0001.TXT`, `NOTE0002.TXT`…), a jej
tytułem na liście jest pierwsza niepusta linia.

- Kolejność listy: najpierw przypięte, potem najnowsze.
- Pole nad listą szuka w tytułach i w treści.
- Notatka zapisuje się sama sekundę po ostatniej zmianie, a także przy wyborze innej
  notatki i przy zamknięciu okna. Ctrl+S zapisuje od razu.
- File → New note (Ctrl+N), Delete note (z pytaniem) oraz Pin to the top. Przypięte
  wypisuje `/Docs/Notes/PINNED.TXT`, a przypięta notatka ma na liście pasek w kolorze
  akcentu.
- Ustawienia widoku zapisuje `/GUI/NOTES.CFG`.

Notes i Notepad mają jeden kod źródłowy (`apps/gui/apps/notepad.c`); Notes powstaje
z niego z `-DNOTES_APP`.

### Nagrywanie ekranu

Win+Alt+R (akcja `record` w `/GUI/KEYS.CFG`) albo przełącznik „Record the screen” w
szybkich ustawieniach rozpoczyna nagrywanie, a drugi raz je kończy. Podczas nagrywania
przy zegarze na pasku zadań świeci czerwona kropka. Dźwięku nie ma.

Nagrywa osobny program `/GUI/Core/Record.bin`:
- kompozytor co 100 ms przekazuje mu obraz ekranu przez pamięć współdzieloną;
- program trzyma w pamięci tylko zmiany i przy zatrzymaniu zapisuje
  `/Pictures/Recordings/RECnnnn.SVR`;
- plik może mieć najwyżej 6 MB; po jego zapełnieniu nagranie kończy się samo i zostaje
  zapisane;
- powiadomienie po zapisie otwiera plik.

Format `.svr`:
- nagłówek ma 32 bajty: `SVR1`, szerokość i wysokość (po 16 bitów), klatki na sekundę,
  liczba klatek i długość w ms (po 32 bity), potem zera;
- każda klatka to rozmiar, czas od początku w ms i przebiegi po pikselach wiersz po
  wierszu: liczba pikseli bez zmian, liczba zmienionych (obie jako liczby LEB128) i
  zmienione piksele jako bajty R, G, B;
- pierwsza klatka zmienia wszystkie piksele.

Kod formatu: `apps/gui/lib/svr.c`.

### Zdalny dostęp

Settings → Network → „Remote access” (`REMOTE=ON` w `/GUI/SETUP.CFG`, domyślnie wyłączone)
pozwala sterować tym komputerem z innego komputera w tej samej sieci. Sesja uruchamia
wtedy `/GUI/Core/Remote.bin` (przełącznik w Settings robi to od razu). Program pokazuje
okno z adresem komputera, portem 7070 i sześciocyfrowym kodem:
- nasłuchuje na porcie TCP 7070 tylko komputerów z sieci lokalnej, osiągalnych bez
  routera (`NET_LISTEN_NEARBY`);
- przyjmuje jedno połączenie naraz, a kolejne dostają `ERR busy`;
- połączenie musi najpierw podać kod; zły kod kosztuje 2 s i kończy połączenie, a po
  pięciu złych kodach okno pokazuje nowy;
- `CODE=123456` w `/GUI/REMOTE.CFG` ustala stały kod (wtedy pięć złych kodów zamyka
  dostęp na 5 minut);
- połączony komputer widzi ekran (zmiany od poprzedniego zrzutu jak klatka `.svr`),
  porusza myszą, naciska klawisze, wpisuje tekst UTF-8, uruchamia polecenia we własnej
  powłoce i kopiuje pliki w obie strony;
- tytuł okna i przycisk na pasku zadań mówią „Remote access - connected”, dopóki ktoś jest
  połączony;
- „End remote access” albo zamknięcie okna kończy dostęp i zapisuje `REMOTE=OFF`.

Dane idą przez sieć bez szyfrowania, więc dostęp jest przeznaczony dla sieci domowej.
Kompozytor daje obraz ekranu i przyjmuje zdarzenia wejścia (`GUI_REQ_REMOTE*`) tylko od
tego jednego programu.

Drugą stroną jest `tools/remote.py`:

```
python3 tools/remote.py 192.168.1.23 314159 shot ekran.png
python3 tools/remote.py 192.168.1.23 314159 click 63 232 double key r win type "Notepad" key enter
python3 tools/remote.py 192.168.1.23 314159 run "ls /Docs" get /System/LOG.TXT log.txt
```

Sesja `remote_session` w `make smoke` łączy się przez przekierowanie portu QEMU. Sprawdza
odrzucenie złego kodu, zgodność obrazu z ekranem, polecenie, plik w obie strony, Win+R z
tekstem, drugie połączenie i zakończenie przyciskiem okna.

### Odtwarzacz

Player (`/GUI/Apps/Player.bin [plik albo folder]`; z folderem gra jego pierwszy plik) odtwarza:
- WAV (PCM 8 i 16 bitów, mono i stereo);
- MP3 (MPEG-1, 2 i 2.5 Layer III) własnym dekoderem `apps/lib/mp3.c`;
- MP4 z H.264 i AAC przez proces mediów `/GUI/Media.bin`, ten sam co w przeglądarce, do 64 MB;
- nagrania ekranu `.svr` (zob. [Nagrywanie ekranu](#nagrywanie-ekranu)).

Pliki tych typów (`MEDIA=` w `/GUI/TYPES.CFG`) otwierają się w nim z Files i z
powiadomienia po nagraniu. Pozostałe pliki multimedialne z folderu tworzą listę
odtwarzania po prawej, a po końcu pliku gra następny. Na dole są pasek postępu (kliknięcie
albo przeciągnięcie przewija), przyciski poprzedni / odtwarzaj / następny, czas, głośność,
lista i pełny ekran. Menu pod prawym przyciskiem ma Repeat all (po ostatnim pliku znów
pierwszy), Repeat one (ten sam plik od nowa) i Shuffle (następny jest dowolnym innym plikiem
listy); wybrany sposób widać małym napisem w nagłówku listy, a razem z głośnością i
widocznością listy zostaje w `/GUI/PLAYER.CFG` (`REPEAT=0`, `1` lub `2`, `SHUFFLE=0` lub `1`).

| Klawisz | Działanie |
|---|---|
| Spacja, K, kliknięcie obrazu | Odtwarzaj / pauza |
| ← / → | 5 s wstecz / naprzód |
| ↑ / ↓ | Głośność ±5 |
| F, F11, dwuklik obrazu | Pełny ekran; Esc go zamyka |
| Page Up / Page Down (P / N) | Poprzedni / następny plik z listy |
| L | Pokaż lub ukryj listę |
| R | Powtarzanie: wyłączone → wszystko → jeden plik → wyłączone |
| S | Losowa kolejność włącz / wyłącz |
| Ctrl+O | Otwórz plik |

Na pełnym ekranie (`WINDOW_FULLSCREEN`) okno zakrywa cały ekran bez ramki i kapsuł, a pasek
zadań chowa się, dopóki to okno jest na wierzchu. Elementy sterujące znikają po 2,5 s bez
ruchu myszy.

Głośność i widoczność listy zapisuje `/GUI/PLAYER.CFG`. W `/Music` są `Demo.mp3` (melodia,
10 s) i `Start.wav`, a w `/Videos` jest `Sample.mp4`.

Dekoder MP3 obsługuje:
- rezerwuar bitów, wszystkie rodzaje bloków, M/S i intensity stereo (także MPEG-2);
- Huffmana, requantyzację, IMDCT 36 i 12 punktów oraz wielofazowy bank filtrów syntezy
  (zmiennoprzecinkowo).

Na gospodarzu wynik zgadza się z `mpg123` co do zaokrąglenia (SNR ok. 104 dB dla plików
MPEG-1, 2 i 2.5, mono, joint stereo i VBR z `lame`). `tools/test_mp3.c` w `make check`
sprawdza nuty melodii z `Demo.mp3`, długość z nagłówka Info oraz uszkodzone i ucięte dane.

Liczby tablic normy (kody Huffmana B.7, pasma współczynników skali B.8 i okno syntezy D[]
B.3) odczytano jako dane z [minimp3](https://github.com/lieff/minimp3) (CC0, domena
publiczna). Kod dekodera powstał osobno.

### Ułatwienia dostępu

Settings → Accessibility (kategoria System) zbiera to, co pomaga widzieć i używać ekranu:

- **Lupa** (Magnifier): Off, 150%, 200%, 300% albo 400% po zalogowaniu (`ZOOM=`).
  Win+= (także Win+Shift+= i + z klawiatury numerycznej) powiększa o krok, Win+- zmniejsza,
  Win+Esc wyłącza lupę; skróty działają do wylogowania. Kompozytor rysuje klatkę jak
  zwykle, a potem powiększa cały ekran wokół wskaźnika tak, że punkt pod wskaźnikiem
  zostaje na miejscu, a reszta rośnie wokół niego. Dzięki temu wskaźnik i kliknięcia
  trafiają tam, gdzie widać, bez przeliczania współrzędnych, a ruch wskaźnika przesuwa
  powiększony obraz. „Smooth magnified edges” (`SMOOTHZOOM=`, domyślnie włączone)
  wygładza piksele interpolacją dwuliniową; wyłączone zostawia ostre kwadraty.
- **Kolory**: True colors, Inverted, Grayscale albo Night light (`COLORFILTER=`)
  zmieniają kolory całego ekranu, także razem z lupą. Night light (`WARM`) zabiera
  część niebieskiego (zostaje 62%) i trochę zielonego (91%), na wieczór.
- **Night light in the evening** (`NIGHTLIGHT=ON`) włącza Światło nocne samo od
  `NIGHTFROM` do `NIGHTTO` (domyślnie od 20:00 do 7:00, także przez północ; równe
  godziny to nigdy), o ile wybrane są prawdziwe kolory. Kompozytor sprawdza godzinę co
  pół minuty, więc nic nie przełącza się w trakcie ruchu, a filtr wybrany ręcznie
  zawsze wygrywa. Zrzuty ekranu zapisują prawdziwe kolory.
- **High contrast theme** przełącza na motyw Contrast (czarne okna, biały tekst, żółte
  zaznaczenia); wyłączenie przywraca poprzedni motyw.
- Duży wskaźnik, ukrywanie wskaźnika przy pisaniu, ograniczenie przezroczystości i ruchu
  oraz szybkość animacji: te same ustawienia co na stronach Appearance.

Test `access` w `tools/smoke/` uruchamia pulpit z `ZOOM=200` i `COLORFILTER=INVERT`,
sprawdza Win+Esc, to, że przy 200% punkt oddalony o 2n pikseli od wskaźnika pokazuje
to, co było n pikseli od niego, powrót obrazu po Win+-, wyłączenie filtra i włączenie
Światła nocnego w szybkich ustawieniach (mniej niebieskiego, ta sama czerwień,
`COLORFILTER=WARM`) oraz brak błędów `KEYS.CFG` w logu. Test `night` uruchamia pulpit
z `NIGHTLIGHT=ON`, `NIGHTFROM=0` i `NIGHTTO=24` i sprawdza, że ekran już jest ciepły:
ręczne włączenie Światła nocnego niczego na nim nie zmienia.

### Przewodnik

`/GUI/Apps/Tour.bin` (w menu Start: **Przewodnik**) to sześć kart o tym, co warto
wiedzieć: Start i wyszukiwanie (Win, Win+S), okna (kapsuła, Win+Strzałka w górę,
Alt+Tab), pulpity i schowek (Ctrl+Win+Strzałki, Win+V), szybkie ustawienia (zegar,
Win+L) oraz SYStore i Settings. Każda karta ma rysowaną ilustrację w swoim kolorze, a
zmiana karty przesuwa je w bok (bez animacji przy „Reduce transparency and motion”).
Klawisze: Strzałka w prawo, Enter albo Spacja dalej, Strzałka w lewo wstecz, Home i
End pierwsza i ostatnia karta, Esc zamyka; kropki pod kartą przechodzą do wybranej.
Powitanie po instalacji zapisuje `/System/TOUR.TXT`, więc pierwszy pulpit nowego
konta uruchamia `Tour.bin first`, a zamknięcie przewodnika usuwa ten plik. Test
`welcome` w `tools/check_accounts.py` sprawdza, że przewodnik otwiera się po
powitaniu, Esc go zamyka i pliku już nie ma.

### Okno błędu programu

Gdy program kończy się błędem procesora (np. zapis pod adres, którego nie ma), brakiem
pamięci albo stosu, pulpit zapisuje wiersz w logu systemu (`/SYSTEM/LOG.TXT`, polecenie
`log`) i otwiera okno `/GUI/Core/Crash.bin`. Okno podaje nazwę programu i przyczynę z
adresem oraz ma trzy przyciski:
- **Uruchom ponownie** (Enter) startuje program od nowa;
- **Pokaż log** otwiera log w Notatniku;
- **Zamknij** (Esc) zamyka okno.

`/Tests/WINCRASH.BIN` to okno, które celowo pisze pod adres 0 po półtorej sekundy. Test
`crash_session` sprawdza na nim okno, ponowne uruchomienie i wiersz w logu (ten sam tekst log zapisuje raz na
start systemu, więc dwie awarie dają jeden wiersz).

### Pobieranie

Downloads (`/GUI/Apps/Downloads.bin [adres]`) pobiera pliki do `/Downloads`.
Przeglądarka oddaje mu każdą odpowiedź, której nie pokazuje: inny typ niż tekst, HTML i
obrazy albo `Content-Disposition: attachment`. Strona zostaje wtedy na miejscu. Adres można
też dodać prawym przyciskiem albo przez Ctrl+V lub Ctrl+N. Uruchomiony drugi raz z adresem
przekazuje go oknu, które już działa.

Plik przychodzi kawałkami po 256 KB, o które program prosi nagłówkiem `Range`. Dzięki temu
okno pokazuje:
- postęp, rozmiar i prędkość;
- przyciski Wstrzymaj / Wznów i Anuluj;
- po końcu Otwórz i Pokaż w Files.

Wstrzymane albo przerwane pobieranie, także po zamknięciu okna, idzie dalej od bajtu, na
którym stanęło: pobrane bajty czekają w `NAZWA.part` (zapisywanym co 1 MB i przy pauzie).
Serwer, który nie obsługuje `Range`, wysyła cały plik od razu. Nazwa pochodzi z
`Content-Disposition` albo z adresu, a powtórzona dostaje `(2)`. Pliki mają najwyżej 8 MB.

Lista jest w `/GUI/DOWNLOADS.CFG`, po jednym wierszu na plik:
`STAN<TAB>pobrane bajty<TAB>wszystkie bajty<TAB>plik<TAB>adres`. Stany to `QUEUED`,
`ACTIVE`, `PAUSED`, `DONE`, `FAILED` i `CANCELLED`. Niezrozumiały wiersz trafia do logu i
jest pomijany.

| Klawisz | Działanie |
|---|---|
| ↑ / ↓ | Wybór pliku |
| Spacja | Wstrzymaj / wznów |
| Delete | Anuluj (albo usuń z listy ukończony) |
| Enter, dwuklik | Otwórz pobrany plik |

### Dźwięki systemowe

Pulpit może zagrać krótki dźwięk, gdy:
- startuje (`start`);
- blokuje i odblokowuje ekran (`lock`, `unlock`);
- pokazuje powiadomienie (`notification`), chyba że włączone jest „Nie przeszkadzać”;
- program kończy się błędem (`error`);
- zapisuje zrzut ekranu (`screenshot`).

Domyślnie dźwięki są wyłączone. Włącza je Settings → Sound → System sounds. Na tej
samej stronie wybiera się zdarzenie, a potem jego dźwięk: jeden z plików WAV w
`/GUI/Sounds` albo None (cisza). Przycisk Play odtwarza wybrany dźwięk.

Wybory zapisuje `/GUI/SOUNDS.CFG`, np.:

```
ON=YES
VOLUME=70
start=Start.wav
screenshot=/Docs/Click.wav
lock=none
```

Dźwięk gra osobny program `/GUI/Core/Chime.bin`, więc pulpit nie czeka na kartę
dźwiękową. Przyjmuje on WAV z próbkami PCM 8- lub 16-bitowymi, mono albo stereo,
od 8 do 48 kHz, do 1 MB. W panelu głośności widać go jako „System sounds”. Gdy
pliku brakuje, nie jest takim WAV-em albo nie działa sterownik dźwięku, panuje
cisza, a log systemowy podaje powód, np. `/GUI/Sounds/Nope.wav is missing or
cannot be read`.

### Log systemowy

Jądro prowadzi log systemowy: linie `RRRR-MM-DD GG:MM:SS PROGRAM: tekst`,
gdzie czas i nazwę programu (nazwę pliku bez `.BIN`) dopisuje samo jądro, więc
program nie podszyje się pod inny. Log trzyma w pamięci do 16 KiB najnowszych
linii i po każdej nowej zapisuje go do `/SYSTEM/LOG.TXT`; przy starcie wczytuje
stamtąd połowę i dopisuje linię `system: SYtem started`. Ten sam tekst trafia
do logu tylko raz na start, więc gdy wszystkie programy pulpitu trafią na ten
sam uszkodzony plik, w logu jest jedna linia. Polecenie `log` wypisuje log
(najnowsze linie na końcu), `log TEKST` dopisuje linię (programy robią to przez
`app_api->log`, API w wersji 18, [docs/SDK.TXT](SDK.TXT)), a Settings ma stronę
**System › Log** z 40 najnowszymi liniami (najnowsze na górze). Wpisują się
tam pliki danych brakujące albo z liniami, których program nie rozumie.

Pulpit i wszystkie jego programy działają w Ring 3. Tylko kompozytor może
ustawić tryb ekranu i pisać na ekran; każdy inny program widzi wyłącznie piksele
własnych okien. `/GUI/Desktop.bin` i programy z `/GUI/Core` są procesami
systemowymi (`[system]` w `ps`): tylko one mogą tworzyć okna specjalne (tło,
panel, menu), sterować cudzymi oknami i kończyć sesję. Zwykły program nie może
ich zatrzymać, a ich plików nie da się usunąć, nadpisać ani przenieść. Gdy
któryś z nich zatrzyma się więcej niż 3 razy w ciągu minuty, pulpit wraca do
powłoki z komunikatem `keeps stopping; returning to the shell.`

## Pulpit i ikony

Ikony pulpitu to zawartość folderu `/GUI/Desktop`; przy pierwszym starcie
powstają w nim skróty do dysku i wszystkich programów. Na pulpit można
przeciągnąć dowolny plik, folder albo program z Files, z menu Start lub z paska
zadań. Programy stają się skrótami `.LNK` (wiersze `NAME=`, `TARGET=`, `ARGS=`),
a pliki i foldery są przenoszone, z wciśniętym Ctrl kopiowane. Upuszczenie na
ikonę folderu przenosi do niego, a na ikonę programu otwiera upuszczony plik w
tym programie. Drugi skrót o tej samej nazwie dostaje numer, np. `Viewer 2`.

Ikony przesuwa się myszą; układają się w siatce albo, po wyłączeniu siatki,
zostają tam, gdzie je upuszczono. Ramka zaznaczenia i Ctrl wybierają wiele ikon.
Ctrl+strzałka przesuwa zaznaczone ikony o jedno pole siatki (bez siatki o 8
pikseli, z Shift o 1), a ikona stojąca na drodze zamienia się z nimi miejscami.
Ctrl+Z cofa ostatnie przesunięcia i porządkowanie. Układ ikon jest zapamiętywany
osobno dla każdej rozdzielczości, więc po powrocie do poprzedniej wraca dawny
układ; przy pasku zadań u góry ikony przesuwają się razem z obszarem pulpitu. W
Settings można wybrać, czy ikony zaczynają się przy lewej, czy przy prawej
krawędzi i czy wypełniają kolumny, czy wiersze.

Tłem jest gradient, jeden kolor albo obraz (BMP, PNG, JPEG, GIF, WebP). Dla gradientu Settings proponuje
kilkanaście par kolorów, a dla jednego koloru 15 barw; pierwsza próbka (T)
wraca do kolorów motywu. Dysk demonstracyjny ma w `/Pictures/Wallpapers` 10 tapet
1920×1080 w JPEG: Alpine, Aurora, City, Dunes, Dusk, Forest, Lagoon, Nebula, Rings i
Silk, oraz małą `Hills.bmp` do prób dopasowania. Rysuje je `tools/make_wallpapers.py`
z warstw szumu, światła i sylwetek (gwiazdy, okna, zmarszczki wody, skały i śnieg), każdą
ze stałego ziarna, więc każde budowanie daje te same pliki; bez bibliotek Pillow i numpy
powstaje tylko `Hills.bmp`. Settings pokazuje je jako miniatury. Miniatury (Settings,
ekran powitalny, Files) dekodują duże pliki JPEG w 1/8 boku, ze średnich bloków 8×8: dekoder
trzyma wtedy tylko współczynnik DC każdego bloku i pomija skany AC, więc tapeta 1920×1080
zajmuje ok. 100 KB zamiast ponad 20 MB i miniatury powstają także przy 64 MB RAM. Obraz można
rozciągnąć (Stretch), wyśrodkować (Center), powielić (Tile), powiększyć do
wypełnienia ekranu z przycięciem brzegów (Fill) albo zmieścić w całości (Fit);
przy Center, Tile i Fit wolne miejsce ma wybrany kolor. Pokaz slajdów zmienia
obraz co 1, 5, 15 lub 30 minut albo co godzinę, po kolei według nazw albo
losowo, i przechodzi przez obrazy z folderu wybranego obrazu.

Menu pod prawym przyciskiem tworzy foldery i pliki, wkleja, cofa przesunięcia,
porządkuje ikony według nazwy lub typu, stale utrzymuje ten porządek (Keep
arranged), blokuje ikony (Lock icons), ukrywa je (Show icons) i otwiera Settings.
Przy tapecie z obrazu ma też Next picture, które od razu ustawia następny obraz
z tego samego folderu.
Działają strzałki, Enter, Delete, F2 (zmiana nazwy), F5, Ctrl+A/C/X/V oraz
litery, które wyszukują ikonę.

## Menu Start i pasek zadań

Menu Start to jedna karta z matowego szkła nad przyciskiem Start (klawisz Win
też ją otwiera). Wyrasta sprężyście znad paska zadań, a jej szkło płynnie
gęstnieje. Od góry:

- pole wyszukiwania: pisanie gdziekolwiek w menu szuka programów (po nazwie
  angielskiej i przetłumaczonej) i wpisów; Enter otwiera pierwszy wynik, Esc
  czyści pole. Szuka też stron Settings (np. „szkło”, „tapeta”, „głośność”:
  wiersz z dopiskiem „Ustawienia” otwiera właściwą stronę) i liczy działania:
  `12*7+1` daje wiersz „= 85”, a Enter kopiuje wynik do schowka. Działania:
  `+ - * x / : %` i nawiasy, liczby z kropką albo przecinkiem, sześć cyfr po
  przecinku, do około czterech miliardów (`apps/gui/lib/calc.c`,
  test `tools/test_calc.c`);
- **Przypięte**: siatka ikon z folderami i wpisami z `/GUI/START.CFG`. Folder
  pokazuje cztery pierwsze ikony i otwiera się wewnątrz karty (strzałka
  wstecz, Esc albo Backspace wraca), a nowy widok wsuwa się z prawej.
  Przeciąganie przestawia wpisy (pionowa kreska pokazuje miejsce), upuszczenie
  na środek folderu wkłada wpis do niego, a przytrzymanie nad folderem go
  otwiera. Foldery przestawia się, przeciągając jeden na drugi. Wpis
  przeciągnięty na pulpit albo pasek zadań staje się skrótem albo przypiętym
  programem, a programy i pliki upuszczone na kartę albo na przycisk Start
  stają się wpisami;
- **Wszystkie programy** (przycisk po prawej albo Tab): programy z
  `/GUI/Apps` w kolejności nazw, pogrupowane pierwszymi literami;
- **Ostatnie** (pod Przypiętymi): pliki, foldery i programy otwarte ostatnio
  z pulpitu, Plików, Startu albo Uruchom (a także przez Open w Notatniku i Paincie), po dwa w wierszu: zawsze do czterech,
  a gdy Przypiętych jest mało, do ośmiu w wierszach, które zostają wolne. Lista leży
  w `/GUI/RECENT.CFG` (ścieżka w każdym wierszu, najnowsza pierwsza, do 4 KB);
  pliki, których już nie ma, są pomijane. Settings → Start menu → Recent wyłącza
  ją (`RECENT=OFF`) i czyści;
- siatka i listy przesuwają się kółkiem płynnie i lekko odbijają na końcach,
  a podświetlenie pod wskaźnikiem przepływa sprężyście od ikony do ikony;
- na dole konto (okrągły obrazek z pierwszą literą i nazwa; menu: Konta,
  Ustawienia, Wyloguj) i przycisk zasilania (Wyłącz, Uruchom ponownie,
  Uśpij, gdy działa S3, Wyloguj; z pulpitu uruchomionego w powłoce: Wyjdź do
  powłoki). Wyłączenie
  i restart prosi o nie `/GUI/Desktop.bin`.

Strzałki wybierają ikonę albo wiersz, Enter otwiera; strzałka w górę bez
wybranej ikony przechodzi do przycisku zasilania. Prawy przycisk na wpisie
zmienia jego nazwę, przenosi go do folderu, usuwa, tworzy skrót na pulpicie
albo przypina program do paska zadań; na folderze zmienia nazwę, usuwa go
albo przesuwa w lewo lub w prawo; na pustym miejscu tworzy nowy folder (nazwa
do 24 znaków) albo układa całe menu alfabetycznie. Na programie z Wszystkich
programów przypina go do Startu.

Pasek zadań unosi się nad krawędzią ekranu jako osobne, całkowicie
zaokrąglone części z matowego szkła (półprzezroczyste, z rozmytym tym, co pod
nimi, i miękkim cieniem). Ich brzegi są wygładzane, więc nie widać schodków
pikseli. Od lewej są to:

- okrągły przycisk Start ze znakiem SYtemu z `icons/logo.svg` (trzy zaokrąglone
  kwadraty schodzące w prawo w dół, dwa tylne półprzezroczyste) w kolorze akcentu
  motywu, więc zmienia się razem z motywem i akcentem; przy otwartym menu przycisk
  jest w kolorze akcentu, a znak biały,
- pole Search, które otwiera nad sobą wyszukiwarkę (także Win+S): programy z
  `/GUI/Apps`, strony Settings (także po słowach, np. „wallpaper” prowadzi do
  Desktop) i pliki z folderu domowego (bez kont z dysku poza folderami
  systemowymi), do trzech poziomów w głąb, a działanie, np. `12*7+1`, jak w Start
  daje na górze wynik, który Enter kopiuje. Strzałki wybierają, Enter otwiera
  pierwszy albo wybrany wynik, a Esc lub kliknięcie obok zamyka wyszukiwarkę,
- część z programami, zawsze na całej wolnej szerokości: od lewej przypięte
  programy, a za nimi pozostałe uruchomione, jako same ikony. Krótka kreska pod
  ikoną oznacza działający program, a dłuższa w kolorze akcentu program z
  aktywnym oknem. Nazwa pokazuje się w etykiecie,
- okrągły przycisk głośnika, gdy działa sterownik dźwięku (kliknięcie otwiera
  suwak, kółko zmienia głośność, środkowy przycisk wycisza),
- bateria z procentami, gdy jądro ją znalazło przez ACPI (ikona pokazuje
  ładowanie; patrz „Zasilanie”),
- po prawej część o stałej szerokości (156 pikseli przy każdej rozdzielczości)
  z godziną nad datą (kliknięcie otwiera Calendar) i przyciskiem Show the
  desktop.

Kolory paska zadań, Startu i menu wybiera się w Settings → Taskbar → Colors
(`TASKBARCOLORS=` w `/GUI/SETUP.CFG`):

- **`THEME`** (domyślnie) „Jak motyw”: jasne przy motywie z jasnymi oknami,
  ciemne przy ciemnym. Jasny pasek powstaje z kolorów samego motywu (panel,
  linie, tekst), więc zachowuje jego odcień, np. zielonkawy w Green,
- `WALLPAPER` „Jak tapeta”: szkło jest jasne nad jasnym obrazem i ciemne nad
  ciemnym (zob. „Odcień szkła” w „Wygląd szkła”),
- `DARK` „Zawsze ciemne”: ciemne także przy jasnym motywie.

Podświetlenia przycisków paska (pod wskaźnikiem albo otwartego okienka) są tak
samo całkowicie zaokrąglone.

Przerwy między częściami są przezroczyste: kliknięcia trafiają w okna i pulpit
pod nimi. Kompozytor rysuje szkło sam: piksele okna paska mają bajt
przezroczystości (`PANEL_CLEAR`), a to, co pod nimi, jest zmniejszane o połowę,
dwa razy rozmywane i mieszane z powrotem. Menu Start, okienko głośności,
wyszukiwarka i panel emoji mają zaokrąglone, wygładzone rogi i miękki cień.

### Płaski pasek zadań

Settings → Taskbar → Style ma dwa wybory: **Floating** (domyślny, opisany wyżej)
i **Flat** (`TASKSTYLE=FLAT` w `/GUI/SETUP.CFG`). Płaski pasek wygląda jak w
Windows 10: leży na samej krawędzi ekranu, na całej szerokości, bez przerw i bez
zaokrągleń, a wszystkie jego części są tak wysokie jak on (32, 40, 48 albo 56
pikseli przy rozmiarach Small–Extra large; 40 przy Normal). Od lewej:
kwadratowy Start (znak SYtemu w kolorze akcentu, przy otwartym menu biały
znak na akcencie), pole wyszukiwania zabarwione kolorem tekstu paska (widać je
na jasnym i na ciemnym pasku), programy w polach 48-pikselowych z kreską w
kolorze akcentu u dołu pod działającymi (na całą szerokość pola i z
podświetlonym polem dla okna na wierzchu), głośnik, bateria, zegar z godziną
nad datą i na samym końcu wąski pasek Show the desktop.

Pasek jest jednym szkłem: kompozytor rozmywa to, co pod nim, a soczewka Liquid
Glass (zob. „Wygląd szkła”) daje zagięcie światła i połysk krawędzi tak samo jak
na częściach pływającego paska, z tymi samymi ustawieniami jakości, odcienia i
kolorów (`TASKBARCOLORS=`). Płaski pasek nie ma żadnych obramowań: ani linii
wzdłuż krawędzi, ani obwódki pola wyszukiwania, ani kreski przed Show the
desktop; tak samo menu Start (karta, pole wyszukiwania i foldery bez obwódek,
wpisywanie pokazuje kreska w kolorze akcentu pod polem). Podświetlenia pod
wskaźnikiem są prostokątne, na całą wysokość paska.

Menu Start, wyszukiwarka, szybkie ustawienia i okienko głośności otwierają się
przy samym pasku, z kwadratowymi rogami: Start w rogu ekranu przy przycisku
Start, szybkie ustawienia przy prawej krawędzi. Szkło zostaje, a każde z nich
wysuwa się z paska jak szuflada (zob. „Animacje”). Działają też położenie u góry ekranu (`TASKBAR=TOP`),
automatyczne chowanie i wszystkie skróty paska. Zmaksymalizowane okna i
przyciąganie sięgają do krawędzi paska. Test `flat` w `tools/smoke/`
uruchamia pulpit z `TASKSTYLE=FLAT` i sprawdza kwadratowy Start oraz to, że
Start, wyszukiwarka i szybkie ustawienia dotykają paska i krawędzi ekranu.

Kliknięcie ikony programu uruchamia go, przywołuje albo minimalizuje jego
jedyne okno, a przy kilku oknach pokazuje ich listę. Prawy przycisk daje okna
programu, New window, Pin to taskbar albo Unpin from taskbar, Move left i Move
right oraz zamykanie okien. Program lub plik upuszczony na pasek (także między
jego częściami) zostaje przypięty. Każdą ikonę paska przestawia się
przeciąganiem: przypięte między przypiętymi, a działające między działającymi
(kolejność trafia też do Alt+Tab i kółka). Działający, nieprzypięty program
upuszczony między przypiętymi zostaje przypięty w tym miejscu. Przypięta ikona
wyciągnięta z paska staje się skrótem. Gdy ikony się nie
mieszczą, reszta trafia do menu pod przyciskiem z trzema kropkami. Kółko myszy
nad paskiem przełącza okna. Przeciągany element przytrzymany nad przyciskiem
Start otwiera menu, a nad ikoną działającego programu — jego okno.

Hide automatically w menu paska albo w Settings → Taskbar chowa pasek za krawędź
ekranu; zostaje z niego linia grubości 2 pikseli. Pasek wysuwa się, gdy wskaźnik
dotknie krawędzi ekranu (także podczas przeciągania) albo gdy otwarte jest menu
Start lub menu paska, a chowa się chwilę po tym, jak wskaźnik go opuści.
Zmaksymalizowane okna zajmują wtedy cały ekran poza tą linią i nie zmieniają
rozmiaru, gdy pasek się pojawia. Taskbar at the top przenosi pasek pod górną
krawędź.

Win+1 … Win+9 przywołują okno jednego z pierwszych dziewięciu przypiętych
programów albo go uruchamiają, gdy nie ma okien. Kolejne naciśnięcia przechodzą
między jego oknami, a jedyne aktywne okno minimalizują; z Shift program zawsze
otwiera nowe okno. Środkowy przycisk na ikonie otwiera kolejne okno programu, a
po zmianie w Settings → Taskbar zamyka jego okna.

Size w Settings → Taskbar ustawia wysokość części paska: Small (36 pikseli, ikony
16), Normal (44, ikony 24), Large (52, ikony 32) albo Extra large (64, ikony
40). Pasek zajmuje pas ekranu o 16 pikseli wyższy, bo części unoszą się 8
pikseli nad krawędzią.

## Animacje rozciągania

Przyciski i kontrolki reagują jak miękki żel:

- wciśnięty przycisk (i narzędzie paska) kurczy się do 0,95 swojej wielkości,
  a jego soczewka wybrzusza się pod wskaźnikiem jak lupa; puszczony wraca
  sprężyście (zob. „Wygląd szkła”);
- przytrzymany i wyciągnięty wskaźnikiem poza swój obszar rozciąga się w jego
  stronę jak guma i trochę zwęża w poprzek: coraz mniej, im dalej wskaźnik,
  najwyżej o 7 pikseli (sprężystość 0,15);
- wybrana zakładka, podświetlenie pod narzędziami stojącymi obok siebie i
  zaznaczona strona w Settings przepływają na nowe miejsce jak kropla: przedni
  brzeg biegnie pierwszy, tylny dogania, po drodze kropla się wydłuża i lekko
  zwęża;
- gałka przełącznika (Settings, powitanie) przesuwa się, w połowie drogi
  rozciąga i spłaszcza po dojściu; przytrzymana gałka suwaka rozszerza się
  w pigułkę, a przesuwana szybko rozciąga mocniej.

Pola wyboru w Settings są teraz przełącznikami; przyciski opcji zostały kołami.

Strony Settings są pogrupowane w kategorie na szklanym pasku bocznym: System
(Display, Sound, Region, Accessibility, Log), Look (Appearance, Desktop, Taskbar, Start menu),
Windows and programs (Windows, Programs, Shortcuts) i Network (Internet).
Otwarta jest kategoria pokazywanej strony (trójkąt w dół); kliknięcie innej
otwiera ją z jej pierwszą stroną. Strzałki w górę i w dół (bez zaznaczonej
kontrolki) oraz Ctrl+Tab idą po stronach w tej kolejności. Okno węższe niż
640 pikseli pokazuje jeden poziom naraz: listę kategorii, strony jednej
kategorii (pierwszy wiersz ze strzałką wraca do kategorii) albo samą stronę
ze strzałką przed nazwą. Kliknięcie strzałki, Esc albo Backspace cofa o
poziom.

Na końcu stron z własnymi ustawieniami (Appearance, Desktop, Taskbar, Sound,
Start menu, Windows, Programs) jest przycisk „Restore the defaults of this
page”. Przywraca przełączniki, wybory, suwaki, kolory, pola i rogi ekranu tej
strony, a jedno Ctrl+Z cofa całość. Język, klawiatura, strefa czasowa,
rozdzielczość i sieć zostają bez zmian. Przycisk na stronie Display wciąż
przywraca wszystkie ustawienia pulpitu naraz.

Wyszukiwanie w Settings: litery wpisane poza polem tekstowym szukają we
wszystkich stronach naraz (nagłówki, przełączniki, opcje, suwaki, przyciski).
W miejscu nazwy strony pojawia się pole wyszukiwania, a każdy wynik pokazuje,
gdzie leży (np. „Look › Appearance › Blur”), z podświetlonymi znalezionymi literami.
Enter albo kliknięcie otwiera stronę z tą opcją u góry i zaznaczoną, Esc
zamyka wyszukiwanie. Ctrl+Z cofa ostatnią zmianę ustawień pulpitu (przesunięty
suwak liczy się jako jedna zmiana), a ponowne Ctrl+Z ją przywraca. Kółko myszy
przewija stronę płynnie, a na końcu strona lekko odbija.

Menu (kontekstowe, programów i okna; menu okna i powiadomienia kompozytora
mówią teraz po polsku): podświetlenie płynie sprężyście od
pozycji do pozycji, a tekst zmienia kolor dokładnie na jego krawędzi. Litera
przeskakuje do następnej pozycji zaczynającej się od niej; gdy pasuje tylko
jedna, od razu ją wybiera.

## Szybkie ustawienia i powiadomienia

Kliknięcie zegara na pasku otwiera nad nim szybkie ustawienia
(`/GUI/Core/Quick.bin`): duży zegar z datą, przełączniki Ciemne kolory (motyw
Dark albo Blue), Liquid Glass, Animacje, Nie przeszkadzać, Nagrywanie ekranu, Lupa
(200% albo wyłączona, `ZOOM=`), Odwrócone kolory (`COLORFILTER=INVERT`) i Światło nocne (`COLORFILTER=WARM`), przyciski
Zablokuj, Kalendarz i Settings, a pod nimi ostatnie powiadomienia pulpitu z
godziną i przyciskiem Wyczyść. Przełączniki od razu zapisują `/GUI/SETUP.CFG`.
Każde powiadomienie kompozytora (zrzut ekranu, program, który przestał
działać, mało pamięci) trafia najpierw do `/GUI/NOTICES.TXT` (ostatnie 12,
najnowsze na górze, wiersze `GG:MM<TAB>tytuł<TAB>tekst`). Przy Nie przeszkadzać
(`QUIET=ON`) powiadomienie nie pojawia się w rogu, czeka tylko na liście.

## Pulpity wirtualne

Są cztery pulpity. Ctrl+Win+Strzałka w prawo/lewo przechodzi do następnego albo
poprzedniego; na chwilę u góry ekranu pokazuje się kapsułka „Pulpit 2” z
czterema kropkami. Okna innych pulpitów znikają z ekranu, z paska zadań i z
Alt+Tab, a nowe okna otwierają się na pulpicie, który jest widoczny. Z Shift
(Ctrl+Shift+Win+Strzałka) okno, które ma klawiaturę, przechodzi razem z Tobą.
Menu okna (Alt+Spacja albo prawy przycisk na tytule) ma też Przenieś na
poprzedni/następny pulpit: okno odchodzi, a widok zostaje.
Okno włączone z innego pulpitu (np. przez program, który je przywołuje) przenosi
widok na swój pulpit.

## Historia schowka

Win+V otwiera na środku ekranu historię schowka (`/GUI/Core/Clips.bin`):
ostatnie 8 skopiowanych tekstów, najnowszy na górze, z pierwszym wierszem i
liczbą kolejnych. Strzałki albo mysz wybierają, Enter albo kliknięcie wkleja
wybrany tekst do okna, które miało klawiaturę (trafia też na schowek, więc
Ctrl+V wkleja go ponownie). Wybrany tekst wraca na górę listy. Delete czyści historię, Esc zamyka. Historia jest
tylko w pamięci kompozytora: nie trafia na dysk i znika po wylogowaniu. Settings →
Windows → Clipboard wyłącza ją (`CLIPHISTORY=OFF`); wtedy to, co było, znika
przy następnym kopiowaniu, a Win+V pokazuje pustą listę.

## Przełączanie okien

Alt+Tab pokazuje zaokrągloną kartę z żywym podglądem każdego okna (obraz okna
pomniejszony z zachowaniem proporcji, ikona programu na jego rogu, tytuł pod
spodem; zminimalizowane są przygaszone). Wybrane okno otacza pierścień w
kolorze akcentu. Przy wielu oknach miejsca się zmniejszają, aż wszystkie się
zmieszczą.

## Blokada ekranu

Win+L, „Zablokuj” w menu konta w Starcie, róg ekranu z akcją Lock (Settings →
Desktop → Hot corners) albo wygaszacz z zaznaczonym „Lock the screen when the
screen saver starts” (`SAVERLOCK=ON`) blokują pulpit. Kompozytor sam rysuje
blokadę: tapetę rozmytą i przyciemnioną, duży zegar z datą, a przy kontach
okrągły obrazek z literą konta, nazwę i szklane pole hasła. Wszystkie klawisze
i kliknięcia trafiają wtedy do blokady, nie do okien, a zrzut ekranu pokazuje
tylko ją. Hasło sprawdza jądro (`ACCOUNT_UNLOCK`, tylko dla programów
`/GUI/Core`); po złym pole drga, pojawia się „Wrong password. Try again.”, a
każda kolejna próba czeka dłużej, jak przy logowaniu. Bez kont odblokowuje
kliknięcie albo dowolny klawisz.

## Animacje

Wszystkie animacje pulpitu liczy jeden silnik (`apps/gui/lib/motion.c`,
`motion.h`):

- **sprężyny** ze sztywnością i tłumieniem (`spring_t`, `spring_style_t`):
  nowy cel w połowie ruchu zachowuje wartość i prędkość, więc przerwana
  animacja zawraca bez skoku;
- **przejścia** (`tween_t`) z krzywymi ease out, ease in, ease in-out
  i liniową, z wartościami liczbowymi, kolorami (`motion_color`)
  i prostokątami (`motion_rect`); `tween_retarget` zaczyna od miejsca,
  w którym przejście jest teraz;
- **płynięcie list** (`glide_t`): kółko przesuwa listę o piksele, kolejny
  krok w trakcie ruchu dokłada się do celu, a na końcu listy lista odbija się
  jak guma i wraca; silnik umie też przeciąganie z rzutem, po którym lista
  sunie dalej z tarciem (na razie bez widżetu, który by go używał);
- jedno źródło czasu (milisekundy systemu) i stały krok 4 ms: ruch wygląda
  tak samo przy 30, 60 i 144 klatkach na sekundę.

Długości i sprężyny są w `motion_theme` (otwarcie okna 220 ms, zamknięcie
170 ms, minimalizacja 260 ms, panel 240 ms, strona 220 ms). Settings →
Wygląd → **Szybkość animacji** ustawia mnożnik: Wyłączone (0), Wolno (60%),
Normalnie (100%) albo Szybko (160%); w pliku `ANIMATIONS=` od 0 do 400
procent. Przy 0 albo przy „Zmniejsz przezroczystość i animacje” wszystko od
razu jest na miejscu.

Co się rusza:

- **okno otwiera się** z miejsca ostatniego kliknięcia (ikony, kafelka Start,
  przycisku na pasku), rośnie i nabiera krycia;
- **minimalizacja** zmniejsza okno w stronę paska zadań i je wygasza,
  **przywrócenie** wyprowadza je z paska; przerwane w połowie zawraca od
  miejsca, w którym jest;
- **zamknięte okno** znika z obrazka (pomniejszonej kopii, którą kompozytor
  robi przed zwolnieniem pamięci okna), lekko się kurcząc;
- **Start, wyszukiwarka, okienko głośności i szybkie ustawienia** wyrastają ze
  swojego przycisku na pływającym pasku: szklany kształt płynnie (bez
  odbicia, ok. 300 ms) rośnie od pigułki przycisku do karty, rogi przechodzą
  od półkola pigułki do zaokrąglenia karty, a od jednej trzeciej drogi przez
  szkło prześwituje zawartość, która na końcu zastępuje odcień pigułki. Przy
  zamknięciu szkło kurczy się z powrotem do przycisku. Na płaskim pasku te
  same okienka wysuwają się z paska jak szuflada (widać tylko to, co już jest
  nad paskiem). Okienko podaje przycisk kompozytorowi przez `gui_set_anchor`
  (`GUI_REQ_ANCHOR`); test `animation` w `tools/smoke/` sprawdza przy
  spowolnionych animacjach, że szkło stoi już nad przyciskiem, gdy góra karty
  jest jeszcze pulpitem, i że po Esc kurczy się do przycisku;
- inne szklane wyskakujące panele wsuwają się od dołu na miejsce;
- **strony kart** (zakładki programów) wsuwają się z boku wybranej karty
  i pojawiają;
- **listy** płyną po kółku i odbijają się na końcach.

Rysowanie: kompozytor rysuje tylko zmienione prostokąty (każda klatka
przejścia uszkadza to, co okno zajmowało i zajmuje), przejście rysuje
zawartość okna przeskalowaną (najbliższy piksel) zamiast pełnej ramki,
a wejście z klawiatury i myszy jest obsługiwane przed każdą klatką. Program
rysuje okno we własnej kopii pikseli, a do pamięci, którą czyta kompozytor,
trafia dopiero gotowy, zmieniony prostokąt: kompozytor nie pokaże więc okna
narysowanego w połowie (na wolnym komputerze dawało to miganie SYStore
i „wybuchające” soczewki w Glass Lab). Settings →
Wygląd → **Pokaż licznik klatek** (`FPS=ON`) pokazuje w prawym górnym rogu
klatki na sekundę i czas ostatniej klatki kompozytora.

Ograniczenia: przełączanie okien (Alt+Tab) i rozmiary okien przy
maksymalizacji nie mają jeszcze animacji przejścia; płynie tylko lista
widżetu `UI_LIST` (widoki tekstu i własne płótna przewijają się jak dotąd);
ciężka praca programów nadal odbywa się w ich własnym wątku, więc program
zajęty liczeniem nie odświeża się płynnie, choć pulpit tak.

## Wygląd szkła

Settings → Wygląd → **Liquid Glass** (od etapu 3):

- podgląd na górze rysuje prawdziwe szkło pulpitu (`glass.c`, `gfx_lens`) nad
  kolorową sceną i zmienia się od razu przy każdym suwaku;
- **Liquid Glass** włącza i wyłącza soczewki (`LIQUIDGLASS=OFF`: panele są
  zwykłym matowym szkłem);
- **Moc** 0–100% (`GLASSPOWER=`) zmienia naraz załamanie, rozszczepienie,
  połysk i zabarwienie w proporcji; 100% to wygląd domyślny;
- **Zaawansowane** pokazuje osobne suwaki: Załamanie (`GLASSREFRACT=`, 0–200%),
  Szerokość fazy (`GLASSBEVEL=`, 20–200%), Rozszczepienie (`GLASSDISPERSE=`,
  0–100, czyli 0–0,5), Połysk krawędzi (`GLASSSHINE=`, 0–200%) i Zabarwienie
  (`GLASSTINTING=`, 0–200%); bez tych kluczy obowiązują dawne poziomy
  `GLASSBEND=`, `GLASSRAINBOW=` i `GLASSLIGHT=`;
- **Rozmycie** (`BLUR=OFF` wyłącza) z promieniem 1–12 (`BLURRADIUS=`, domyślnie 3)
  działa także przy wyłączonym Liquid Glass;
- **Bez efektów** (`EFFECTS=OFF`): pełne panele bez szkła i rozmycia, najszybsze
  rysowanie; animacje zostają (wyłącza je „Szybkość animacji”);
- jakość Automatyczna/Pełna/Średnia/Prosta i „Zmniejsz przezroczystość
  i animacje” działają jak dotąd.

Suwak zmienia wygląd okna Settings od razu, a cały pulpit dostaje nowe ustawienia
najwyżej co 150 ms podczas przesuwania i raz jeszcze po puszczeniu.

Szybkość szkła: kompozytor pamięta dla każdego szklanego okna rozmyte tło pod
nim. Dopóki pod oknem nic się nie zmienia, okno, które samo się przerysowuje
(podświetlenie w Starcie, zegar paska), dostaje gotowe rozmycie i rysuje tylko
zmieniony fragment. Światło krawędzi idące za wskaźnikiem odświeża tylko
brzegi soczewki. Rozmycie pionowe idzie wiersz po wierszu, bez dzielenia, a
matowienie pomija piksele, które soczewka i tak zamaluje. Pomiar w KVM przy
1280×720 (Start z ruchem wskaźnika, przeciąganie okna, menu, pełne szkło):
średnio 22,5 ms na klatkę przed zmianami, 15,3 ms po nich.
Połówkowanie dodaje czerwony z niebieskim i osobno zielony czterech pikseli naraz w jednym
słowie (`gfx_halve`), rozmycie trzyma sumy trzech kanałów w jednym 64-bitowym słowie
(`gfx_blur_pass`, `gfx_blur_columns`; wynik bit w bit ten sam), a animacja menu (Start,
okienka) miesza rozmycie w pionie i z odcieniem raz na wiersz, po czym tylko rozciąga je w
poziomie, i rozmywa tło raz na klatkę, choćby klatkę dzieliło kilka prostokątów (wskaźnik,
zegar). Pomiar na komputerze budującym dla menu 460×504: połówkowanie 11,3 → 1,3 cykla na
piksel, dwa przejścia rozmycia 27,5 → 20,7, mieszanie 40–54 → 23–35; klatka animacji menu po
stronie procesora jest mniej więcej o połowę krótsza. Wartości
spoza zakresu są przycinane, a nieczytelne zostawiają wartość domyślną.


Pasek zadań, Start, kapsuły tytułu i przycisków okien, przyciski, przełączniki,
suwaki, menu, podpowiedzi i powiadomienia są z „płynnego szkła”: każda ich
część to soczewka, która przy krawędzi załamuje to, co pod nią (rozmyte),
lekko rozszczepia tam barwy i łapie światło. Duże powierzchnie (okna
Terminala, karty i paski w Files czy Settings) zostają zwykłym, matowym szkłem.

- **Soczewka.** Kształt to zaokrąglony prostokąt (kapsuła, gdy promień to pół
  krótszego boku) opisany funkcją odległości ze znakiem. Wzdłuż krawędzi biegnie
  pas o szerokości B, w którym piksel pokazuje to, co pod nim, przesunięte
  wzdłuż normalnej o `h · g(x)`, gdzie `g(x) = (1 + x/k)^-p` z `k = B/4`.
  Mapa przesunięć danego kształtu liczy się raz i trafia do pamięci podręcznej
  (ćwiartka kształtu, reszta jest lustrzana; najdawniej użyte mapy odpadają).
  Rysowanie tylko z niej czyta: próbki dwuliniowe, trzy przy rozszczepieniu,
  nasycenie, odcień, drobny szum przeciw pasmom i światło krawędzi.
  Rdzeń to `apps/gui/lib/glass.c` bez zależności od systemu; sprawdza go test
  na hoście `tools/test_glass.c` (część `make check`).
- **Listy rysowania.** Test na hoście `tools/test_draw.c` (część `make check`, z
  AddressSanitizer i UBSan) rysuje scenę ze wszystkimi wywołaniami `gfx` raz od razu, a raz
  przez nagranie i odtworzenie, z dużą listą i z listami tak małymi, że opróżniają się co
  kilka poleceń: obrazy muszą się zgadzać co do piksela. Sprawdza też zapis poleceń, pomijanie
  nieznanych i uciętych oraz obrazy za duże na listę (rysowane od razu, w kolejności).
  Na końcu udaje GPU (`app_api->gpu`): duże wypełnienia i kopie między podanymi
  powierzchniami idą do niego i dają te same piksele co procesor, małe, z innej pamięci i
  podczas nagrywania nie idą, rozciąganie jest kopią albo zanikaniem, a po `PROCESS_NO_GPU`
  rysuje już tylko procesor. Sprawdza też wybór między GPU a procesorem (najpierw na zmianę,
  potem szybszy na piksel, z wierszem w dzienniku), rysowanie do dowolnej podanej powierzchni z
  przycięciem oraz ciągi jednej przezroczystości dla szronu: każdy przezroczysty piksel
  długiego ciągu poza soczewką dokładnie raz, rozdzielenie soczewką, limit ciągów w wierszu i
  łączenie wierszy w prostokąty.
- **Odcień adaptacyjny.** Kompozytor mierzy jasność pod paskiem zadań i Startem
  (8 × 8 próbek). Poniżej 80 robią się ciemne, powyżej 165 jasne, a pomiędzy
  zostają, jakie były (histereza), więc nie migają. Kolory paska i menu
  pochodzą wtedy z motywu Light lub Dark, akcent zostaje. Gdy tekst na szkle
  słabo odcinałby się od tła, szkło gęstnieje pod nim, aż po pełny kolor.
- **Światło** pada z góry: połysk leży tylko na górnej krawędzi (w pełnej
  jakości słabszy także na dolnej) i zanika ku zaokrąglonym bokom, więc boki
  kapsuł nie błyszczą, zostaje na nich tylko cienki brzeg. Gdy wskaźnik
  podchodzi do soczewki (bliżej niż 220 pikseli, w pełni od 24), światło idzie
  za nim: wskaźnik pod soczewką przenosi połysk na dolną krawędź (64 kierunki,
  więc soczewka rysuje się znów tylko przy zmianie).
- **Dotyk.** Przytrzymany przycisk kurczy się do 0,95, rozciąga ku wyciągniętemu
  wskaźnikowi (sprężystość 0,15) i wybrzusza pod nim jak lupa. Przyciski
  działają dopiero po puszczeniu nad nimi; wciśnięty i zsunięty nie robi nic.
  Tak samo Start i Search na pasku, przyciski okien dialogowych, pozycje menu,
  zakładki, plus i minus pól liczbowych, kontrolki i strony Settings, wstecz,
  dalej, w górę, miejsca i sortowanie w Files, wiersze wyszukiwania, emoji,
  przyciski logowania, Open w Viewer, przyciski SYStore, buźka w Saperze,
  pola kolorów w Paint i systemy liczbowe w Calculator.
- **Przelewanie.** Start wyrasta z przycisku Start (zob. „Animacje”), menu
  (pod prawym przyciskiem i z nazw menu programów) wyrastają ze szklanej
  kropli w miejscu, w którym je otwarto, i kurczą się do niej po zamknięciu
  (przy obu paskach zadań; `GUI_REQ_ANCHOR_POINT`), a w grupach narzędzi zaznaczenie
  przelewa się z jednego w drugie (gładkie minimum dwóch kształtów).

Settings → Appearance → **Glass look** (zapis w `/GUI/SETUP.CFG`, działa od razu):

| Opcja | Klucz | Wartości (domyślna pogrubiona) |
|---|---|---|
| Jakość | `GLASS=` | **`AUTO`**, `FULL` (pełna: załamanie, rozszczepienie, światło górnej i dolnej krawędzi), `MEDIUM` (bez rozszczepienia, światło tylko u góry), `SIMPLE` (tylko rozmycie, jak dawniej) |
| Załamanie | `GLASSBEND=` | `OFF`, `LOW`, **`NORMAL`**, `STRONG` (0, 50, 100, 150%) |
| Rozszczepienie barw | `GLASSRAINBOW=` | `OFF`, **`LOW`** (0,1), `MEDIUM` (0,25), `HIGH` (0,5: tęcza) |
| Światło krawędzi | `GLASSLIGHT=` | `OFF`, `SOFT`, **`NORMAL`**, `BRIGHT` |
| Odcień szkła | `GLASSTINT=` | **`AUTO`** (jak wyżej), `LIGHT`, `DARK`; działa przy `TASKBARCOLORS=WALLPAPER` |
| Zmniejsz przezroczystość i animacje | `GLASSREDUCE=ON` | szkło pełne, bez soczewek i rozmycia; kapsuły, Start i menu bez animacji |

`AUTO` zaczyna od pełnej jakości. Gdy średni czas klatki kompozytora ze szkłem
(średnia krocząca) przekracza 28 ms, schodzi o poziom (najwyżej raz na 1,5 s).
Gdy klatki są ponad dwa i pół raza szybsze, po 8 s wraca o poziom wyżej.
Wybrany poziom dostają wszystkie programy (`GUI_EVT_GLASS`).

Podczas przesuwania i zmiany rozmiaru okien oraz przeciągania szkło jest
zawsze proste (samo rozmycie), a po upuszczeniu rysuje się znów w całości.
Kompozytor rysuje tylko zmienione prostokąty. Szkło liczy w jednym procesie
na jednym rdzeniu, bo kompozytor nie dzieli pracy między procesory.

`GLASSSTATS=ON` (tylko w pliku) każe kompozytorowi co 2 s zapisywać
`/GUI/GLASS.TXT`:

- liczbę klatek ze szkłem;
- średni i najgorszy czas klatki w ms;
- bieżący poziom;
- ile razy `AUTO` obniżył lub podniósł jakość;
- klatki i ich łączny czas na każdym poziomie;
- liczbę zrobionych map.

Czas to składanie i wysłanie klatki w kompozytorze, bez rysowania w programach.

Pomiary (1280×720, Files, Start otwierany trzy razy, wskaźnik nad Startem
i paskiem, menu pulpitu, przeciąganie okna):

| Jakość | QEMU + KVM: średnio / najgorzej | QEMU bez KVM (`make smoke`, 800×600) |
|---|---|---|
| Pełna | 9,2 ms / 25 ms | 25,5 ms |
| Średnia | 9,2 ms / 27 ms | 30,1 ms |
| Prosta | 6,8 ms / 22 ms | 19,7 ms |
| Auto | 9,3 ms / 26 ms (zostaje pełna) | przy 1280×720 schodzi do prostej |

Średnio to ponad 100 klatek na sekundę pod KVM. `make smoke` uruchamia
pulpit z każdą jakością i z `GLASSREDUCE=ON`. Sprawdza, że szkło rysuje się na
żądanym poziomie, że średni czas klatki nie przekracza 400 ms (limit dla
emulacji bez KVM) i że pulpit działa dalej.

**Źródła.** Algorytmy (nie kod, shadery ani obrazy) pochodzą z dwóch projektów
na licencji MIT.

Z [QWEA0/Liquid-Glass-Android](https://github.com/QWEA0/Liquid-Glass-Android):

- funkcja odległości zaokrąglonego prostokąta i profil `(1 + x/k)^-p`
  z `k = B/4`;
- parametry załamania, próbkowanie do środka i na zewnątrz;
- mniejsza soczewka dla kształtów poniżej ok. 110 (tam dp, u nas piksele);
- rozszczepienie 0–1 z uwagą, że powyżej 0,25 wygląda jak tęcza;
- płaty światła krawędzi (u nas tylko na górnej i dolnej krawędzi, bez boków);
- odcień adaptacyjny z histerezą;
- `pressScale` 0,95 i `elasticity` 0,15;
- łączenie kształtów gładkim minimum;
- tryb ograniczenia przezroczystości;
- pamięć podręczna.

Z [nikdelvin/liquid-glass](https://github.com/nikdelvin/liquid-glass) pochodzi
pomysł gotowych map przesunięć i światła liczonych raz na kształt.

Własne są:

- odjęcie ogona profilu, żeby kończył się zerem na końcu pasa;
- granica wysokości bez „zawinięcia” krawędzi;
- prawo zmniejszania soczewki (pas do 40%, wysokość liniowo);
- mapy w ćwiartkach i pamięć LRU;
- progi 80 i 165;
- warstwa kontrastu (od różnicy jasności 64, pełna 96 dalej);
- światło wskaźnika (24 i 220 pikseli, 64 kierunki);
- wybrzuszenie lupy `(1 − d²/R²)² · 0,4`;
- kształty początkowe Startu (44 px) i menu (pigułka 90 px);
- progi `AUTO`;
- prosta ścieżka przy ruchu;
- stopnie ustawień w Settings;
- połysk tylko pionowy (boki kapsuł bez połysku);
- działanie przycisków po puszczeniu i program Glass Lab.

## Okna

Okna mają zaokrąglone, wygładzone rogi (promień 10 pikseli; zmaksymalizowane i
przyciągnięte do połowy lub ćwiartki ekranu są prostokątne) i nie mają osobnego
paska tytułu: górny wiersz i brzeg okna mają kolor górnej części samego programu
(np. paska narzędzi Notatnika albo ciemnego tła Terminala), a aktywne okno ma
cienki obrys w kolorze akcentu. W górnym wierszu stoją dwie kapsułki:

- po lewej ikona i nazwa programu. Kliknięcie kapsułki w programie z menu (albo
  F10 czy Alt+litera) płynnie rozsuwa ją w prawo i pokazuje menu programu (File,
  Edit, View, Help…). Kliknięcie nazwy menu otwiera jego pozycje pod kapsułką;
  gdy któreś menu jest otwarte, najechanie na inną nazwę albo strzałki w lewo i
  w prawo przechodzą do sąsiedniego. Wybór pozycji, Esc albo kliknięcie obok
  zwijają kapsułkę. W programach bez menu kapsułka się nie rozsuwa,
- po prawej wspólna, lekko półprzezroczysta kapsułka przycisków: minimalizacja
  (−), maksymalizacja (zaokrąglony kwadrat; w zmaksymalizowanym oknie dwa
  nachodzące na siebie kwadraty) i zamknięcie (×). Pod wskaźnikiem przycisk
  płynnie dostaje kolorowe tło: żółto-pomarańczowe, zielone albo czerwone, a
  wciśnięty przygasa i lekko się zmniejsza; działa po puszczeniu przycisku myszy
  nad nim.

Programy systemowe (Files, Settings, Notepad, Terminal, Tasks, Paint, Viewer, Disks i
SYStore) wypełniają całe okno, także górny wiersz, a kapsułki unoszą się nad nimi jak
matowe szkło. Ich paski narzędzi, zakładki, pole adresu i przyciski unoszą się na
szklanej pigułce na środku górnego wiersza, między kapsułkami (gdy okno jest za wąskie,
tuż pod nim). Gdy menu w kapsułce się rozsuwa, a miejsca brakuje, nazwa programu ustępuje
menu. Panele boczne (Miejsca w Files, strony Settings, narzędzia Painta) są szklanymi kartami
z boku okna, a pasek stanu szklaną pigułką na dole. Treść przewija się pod nimi rozmyta:
tekst Notatnika pod górnym wierszem i paskiem narzędzi, rysunek w Paincie pod narzędziami
i paletą. Terminal jest cały z matowego szkła: przez ciemne tło widać rozmyte to, co jest
pod oknem (Settings → Windows → „Terminal windows of frosted glass”, `TERMGLASS` w
`SETUP.CFG`, dotyczy nowych okien). Przyciski, pola, listy, zakładki i suwaki są
zaokrąglone: przyciski to pigułki (domyślny wypełniony kolorem akcentu), zakładki to
segmenty jednej pigułki, a okna dialogowe i menu to zaokrąglone karty bez paska tytułu.

Okno przesuwa się za puste miejsce górnego wiersza (w Terminalu za cały górny
wiersz, także jego środek), za kapsułkę z nazwą albo z
wciśniętym Alt za dowolne miejsce, a jego rozmiar zmienia się za krawędzie i
rogi albo z wciśniętym Alt prawym przyciskiem od najbliższego rogu. Dwuklik
górnego wiersza albo przycisk maksymalizacji maksymalizuje okno.
Okno przeciągnięte do górnej krawędzi ekranu się maksymalizuje, do lewej lub
prawej zajmuje połowę ekranu, a do rogu ćwiartkę. Środkowy przycisk na tytule
przenosi okno pod pozostałe. W wąskich oknach programy przestawiają przyciski,
chowają mniej ważne kolumny i skracają tekst. Okna otwierają się tam, gdzie je
ostatnio zamknięto.

Program, który od 5 sekund nie odebrał czekających wiadomości, nie odpowiada:
jego okno ma w kapsułce z nazwą dopisek „(Not responding)”, a zamknięcie okna (przycisk ×,
Alt+F4 albo End task w menu okna) kończy program. Gdy program zakończy się
błędem (wyjątek procesora, brak pamięci, przepełnienie stosu), w rogu ekranu
pojawia się powiadomienie z tytułem jego okna i przyczyną.

Prawy przycisk na górnym wierszu albo Alt+Spacja otwiera menu okna: Restore, Move,
Size, Minimize, Maximize, Roll up, Always on top, Przenieś na poprzedni/następny
pulpit i Close (litera wybiera jak w innych menu, np. C zamyka). Move i Size
przesuwają i zmieniają okno strzałkami o 8 pikseli (z Ctrl o 1), Enter
zatwierdza, a Esc przywraca poprzednie położenie. Okno „Always on top” zostaje
nad zwykłymi oknami, pod paskiem zadań i menu.

| Skrót | Działanie |
| --- | --- |
| Alt+Tab, Alt+Shift+Tab | Przełączanie okien w kolejności ostatniego użycia |
| Alt+F4 | Zamknięcie okna |
| Alt+Spacja | Menu okna |
| Win, Ctrl+Esc | Menu Start; klawisze wpisane, zanim się pokaże, trafiają do niego |
| Ctrl+Shift+Esc | Tasks; gdy już działa, jego okno wychodzi na wierzch |
| Win+D | Pokazanie pulpitu i powrót okien |
| Win+E | Files |
| Win+R | Okno Run: program, folder lub plik po nazwie |
| Win+. lub Win+; | Panel emoji dla okna z klawiaturą |
| Win+V | Historia schowka: ostatnie skopiowane teksty, Enter wkleja |
| Win+L | Blokada ekranu |
| Ctrl+Win+Left, Ctrl+Win+Right | Poprzedni lub następny pulpit wirtualny; z Shift okno idzie razem |
| Win+Shift+S | Zrzut całego ekranu do `/Pictures/Screenshots` |
| Win+Alt+S | Zrzut aktywnego okna razem z ramką |
| Win+Alt+R | Nagrywanie ekranu; drugi raz kończy (zob. [Nagrywanie ekranu](#nagrywanie-ekranu)) |
| Win+= (Win++), Win+- | Lupa: bliżej, dalej; Win+Esc ją wyłącza (zob. [Ułatwienia dostępu](#ułatwienia-dostępu)) |
| Win+1 … Win+9 | Przypięte programy; z Shift nowe okno |
| Win+Home | Minimalizacja pozostałych okien; drugi raz je przywraca |
| Win+Up, Win+Down | Maksymalizacja, przywrócenie, minimalizacja; z połowy ekranu górna lub dolna ćwiartka |
| Win+Shift+Up | Pełna wysokość ekranu |
| Win+Left, Win+Right | Lewa lub prawa połowa ekranu; ćwiartka przechodzi na drugą stronę |

### Skróty

Skróty z Win i literą (Win+D, Win+E, Win+L, Win+R, Win+S, Win+V, Win+. i Win+;,
Win+Shift+S, Win+Alt+S, Win+Alt+R, Win+= i Win+-) zapisuje `/GUI/KEYS.CFG`, po jednym wierszu
`WIN+KLAWISZ=CO` na skrót. KLAWISZ to litera albo jeden ze znaków `. ; , / - ' [ ] =`,
a przed nim może stać `SHIFT+` lub `ALT+`. CO to jedno ze słów `nothing`, `desktop`,
`lock`, `files`, `run`, `emoji`, `clipboard`, `search`, `screenshot`,
`window-screenshot`, `start`, `tasks`, `setup`, `terminal`, `browser`, `record`, `zoom-in`,
`zoom-out` albo pełna
ścieżka programu z argumentami po spacji, np. `WIN+N=/GUI/Apps/Notepad.bin`.
`nothing` wyłącza wbudowany skrót. Win z cyframi i strzałkami zostaje bez zmian. Klawisz `=`
zapisuje się jak inne: `WIN+==zoom-in`.

Settings → Shortcuts (kategoria Windows and programs) pokazuje listę skrótów. Po wybraniu
jednego można ustawić niżej, co robi. „Add a shortcut” czeka na literę, a
„Restore the defaults of this page” przywraca zwykłe skróty. Kompozytor czyta plik
od nowa przy każdej zmianie ustawień. Linia, której nie rozumie, trafia do logu
systemowego (np. `/GUI/KEYS.CFG line 2: an unknown action…`) i wtedy zostaje
zwykły skrót.

Run (`/GUI/Apps/Run.bin`, także Start → System) przyjmuje nazwę programu z
`/GUI/Apps` albo polecenia z `/BIN` bez ścieżki (np. `calc`, `paint`), znane
zamienniki z `/GUI/ALIASES.CFG` (`cmd`, `explorer`, `control`, `taskmgr`,
`mspaint`, `winver`; wiersze `NAZWA=program` można dopisywać),
ścieżkę do folderu lub pliku, a słowa po nazwie programu dostaje on jako
argument, np. `notepad /Docs/Guide.txt`. Ostatnie 12 wpisów pamięta
`/GUI/RUN.CFG`: wracają strzałkami w górę i w dół oraz z listy obok pola.

Zrzuty ekranu są zapisywane jako 24-bitowe BMP `SHOT0001.BMP`, `SHOT0002.BMP`…
bez kursora. Kompozytor przekazuje gotowy obraz przez pamięć współdzieloną
procesowi `/GUI/Core/Saver.bin`, który zapisuje plik w tle, więc pulpit nie
zamiera na czas zapisu. Potem w rogu ekranu pojawia się powiadomienie;
kliknięcie w nie otwiera obraz w Viewer.

Jeśli środowisko gospodarza przechwytuje klawisz Win, w QEMU włącz
przechwytywanie wejścia skrótem Ctrl+Alt+G. Start → Exit to shell kończy
wszystkie programy pulpitu i wraca do trybu tekstowego.
