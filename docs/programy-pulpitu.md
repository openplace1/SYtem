# Programy pulpitu

| Program | Działanie |
| --- | --- |
| Files | Przeglądanie i porządkowanie plików: Back i Forward, ścieżka z klikalnymi częściami (Dysk › Docs › Notes: część otwiera swój folder, kliknięcie obok albo Ctrl+L pozwala wpisać ścieżkę), pole Search w pasku (szuka w folderze i podfolderach chwilę po ostatnim klawiszu, Enter od razu, Esc albo × czyści, Ctrl+F przenosi do niego), przycisk na końcu paska przełączający listę i siatkę ikon, miniatury obrazów (BMP, PNG, JPEG, GIF, WebP) w siatce (robione po kilka naraz, więc folder otwiera się od razu), miejsca z boku, sortowane kolumny, zaznaczanie wielu plików, kopiowanie, wycinanie, wklejanie, zmiana nazw, usuwanie, nowe foldery i pliki, właściwości z rozmiarem folderu oraz przeciąganie między folderami, oknami, pulpitem, menu Start i paskiem zadań. Krawędź kolumny Size lub Type w nagłówku zmienia jej szerokość; menu nagłówka ukrywa kolumny, wyłącza Folders first i przywraca Default columns. View as icons w menu nagłówka albo pustego miejsca listy pokazuje duże ikony w siatce: strzałki chodzą po niej we wszystkich kierunkach, przeciągnięcie po pustym miejscu zaznacza prostokątem, a nagłówek sortuje przyciskami Name, Size i Type. Sortowanie, kolumny i widok są zapamiętywane, a zmiana w jednym oknie Files od razu trafia do pozostałych. Ctrl+Z (albo Undo w menu pustego miejsca) cofa ostatnie zmiany okna, do 16 kroków: zmianę nazwy, przeniesienie, przeniesienie do Kosza, kopię i nowy element; kopie i nowe elementy trafiają przy tym do Kosza, a nie są usuwane |
| Notepad | Edytor tekstu do 1 MiB: menu z podpowiedziami skrótów, pasek narzędzi i pasek stanu (wiersz, kolumna, liczba zaznaczonych znaków, końce linii, powiększenie). Zaznaczanie myszą (podwójne kliknięcie zaznacza słowo) i Shift+strzałkami, Ctrl+strzałki po słowach, schowek, cofanie i ponawianie bez limitu kroków w 256 KiB historii (zamień wszystko cofa się jednym krokiem, a cofnięcie do zapisanego stanu zdejmuje gwiazdkę z tytułu), Find, Find next (F3), Replace z Match case, Go to line (Ctrl+G), data i godzina (F5), wcięcie nowej linii jak w poprzedniej, Home najpierw za wcięcie. View: zawijanie słów, numery linii, pasek narzędzi, pasek stanu, powiększenie 100–400% (Ctrl++/−/0, Ctrl+kółko) i szerokość tabulatora 2/4/8, zapamiętywane w `/GUI/NOTEPAD.CFG`. Końce linii CRLF zostają przy zapisie (File → Windows line ends zmienia je). Przy zamknięciu, New, Open i upuszczeniu pliku pyta o niezapisane zmiany. Niezapisany tekst trafia co 1,5 s do `/GUI/Recovery`, a zapis albo zamknięcie dokumentu go usuwa. Gdy Notatnik skończył się bez pytania (awaria, koniec sesji), następne otwarcie tego samego pliku (albo pustego dokumentu) proponuje przywrócenie tekstu |
| Notes | Notatki (zob. [Notatki](pulpit.md#notatki)): lista po lewej, tekst po prawej, każda notatka to plik w `/Docs/Notes`, zapis sam, szukanie i przypinanie |
| Player | Odtwarzacz (zob. [Odtwarzacz](pulpit.md#odtwarzacz)): WAV, MP3, MP4 (H.264 i AAC) i nagrania ekranu `.svr`, lista odtwarzania z folderu (z powtarzaniem i losową kolejnością), postęp, głośność i pełny ekran |
| Downloads | Pobieranie plików (zob. [Pobieranie](pulpit.md#pobieranie)): postęp i prędkość, pauza i wznawianie przez `Range`, lista w `/GUI/DOWNLOADS.CFG` |
| Paint | Rysowanie na obrazach do 1024×768: zaznaczenie (przenoszenie, Ctrl+przeciągnięcie zostawia kopię, strzałki przesuwają o piksel), ołówek, pędzel i gumka w 5 rozmiarach, wiadro, pipeta, spray, tekst w skali 1–5×, linia, prostokąt, elipsa i zaokrąglony prostokąt jako kontur, kontur z wypełnieniem drugim kolorem albo samo wypełnienie (Shift rysuje kwadraty i koła). Lewy przycisk rysuje pierwszym kolorem, prawy drugim; paleta 28 kolorów (dwuklik zmienia kolor palety), a kliknięcie w kwadraty kolorów otwiera pełny wybór koloru. Cofanie i ponawianie do 256 kroków w 8 MiB historii, wytnij/kopiuj/wklej/usuń, przycięcie do zaznaczenia, odbicia, obroty, odwrócenie kolorów, odcienie szarości, zmiana rozmiaru (z rozciąganiem albo samego płótna, z zachowaniem proporcji), powiększenie 100–800% z siatką od 400% (Ctrl+kółko powiększa wokół wskaźnika), litery wybierają narzędzia. Otwiera BMP, PNG, JPEG, GIF i WebP, a zapisuje 24-bitowe BMP (obraz otwarty z innego formatu Save zapisuje jako `.bmp` obok, nigdy na oryginale); większe obrazy zmniejsza do 1024×768. File → Set as wallpaper zapisuje rysunek i robi z niego tapetę |
| Viewer | Pliki tekstowe do 1 MiB zawijane do szerokości okna, z wyszukiwaniem (Ctrl+F, F3), oraz obrazy dopasowane do okna; przy obrazie strzałki w lewo i w prawo (oraz Page Up/Down, Home, End, Spacja) przechodzą po obrazach tego samego folderu, `+`/`-` albo kółko przybliżają (10–1600%, `0` dopasowuje, `1` pokazuje każdy piksel, dwuklik przełącza w miejscu kliknięcia), większy obraz przesuwa się przeciągnięciem, `R` obraca w prawo, Shift+R w lewo, F5 (albo Slideshow w menu) zaczyna pokaz slajdów, który co 4 s pokazuje następny obraz folderu (po ostatnim pierwszy), aż do dowolnego klawisza albo kliknięcia; obraz może zostać tapetą |
| Browser | Strony WWW z HTML, CSS, obrazkami i JavaScriptem przez `http://` i `https://` albo z dysku; opis niżej, w części Przeglądarka |
| Settings | Rozdzielczość, kolory, tapeta, ikony, pasek zadań, menu Start, okna, lista skrótów klawiszowych oraz sieć (strona Internet) |
| System info | Wersja, procesor, pamięć, wolna RAM, liczba procesów, dysk, wolumin FAT32, tryb ekranu i data |
| Drivers | Sterowniki z `DRIVERS.CFG`: stan, PID, rola, porty, IRQ, PCI, start, zatrzymanie, restart i autostart; karta Devices z urządzeniami PCI, dyskami, napędem CD i urządzeniami USB (opis w części o sterownikach) |
| Tasks | Karta Processes: nazwa, PID, stan (także `Not responding`, gdy program od 5 s nie odbiera wiadomości), bieżące CPU % i pamięć, sortowanie po kliknięciu nagłówka, ukrywanie procesów systemowych, okno Properties ze szczegółami procesu. End task (Del) zatrzymuje sam proces, End process tree (Shift+Del) także programy, które uruchomił; obie na zasadach `kill`, więc procesy systemowe i `kl` są chronione. Menu procesu ustawia niski priorytet. Karta Performance: wykresy CPU, pamięci i dysku z ostatniej minuty. View: odświeżanie co 0,5 s, 1 s, 3 s albo wstrzymane (F5 odświeża raz). Ustawienia w `/GUI/TASKS.CFG` |
| Terminal | Powłoka w oknie konsoli z historią przewijaną kółkiem i Shift+PgUp/PgDn. Przeciągnięcie zaznacza tekst (dwuklik słowo, Ctrl+Shift+A wszystko), Ctrl+Shift+C lub Ctrl+Insert kopiuje, Ctrl+Shift+V lub Shift+Insert wkleja, to samo jest w menu prawego przycisku; długie wklejenie idzie do programu kawałkami, tak szybko, jak odbiera klawisze (pseudoterminal mieści 64 naraz, `pty_input` zwraca, ile przyjął), a tabulatory stają się spacjami (Tab wpisany z klawiatury dopełnia nazwy), a inne znaki sterujące poza końcem wiersza są pomijane. Strzałki w górę i w dół przywołują 16 ostatnich wpisanych wierszy (bez haseł i powtórzeń; pamięta je pseudoterminal w jądrze, więc działa to w każdym programie, który czyta wiersz), a inne klawisze bez znaku, np. strzałki w bok, nie trafiają już do wiersza jako śmieci. Tab dopełnia polecenia i nazwy plików (patrz Polecenia). `exit` zamyka okno; `level`, `mount`, `reboot`, `halt` i zatrzymywanie procesów systemowych działają tylko w powłoce systemowej w trybie tekstowym |
| Calculator | Tryb standardowy: liczby dziesiętne o 16 cyfrach (w środku 18 cyfr i wykładnik, więc 0,1 + 0,2 daje dokładnie 0,3), procent, 1/x, kwadrat, pierwiastek, zmiana znaku, pamięć MC/MR/M+/M−/MS, powtarzanie ostatniego działania kolejnym `=`, grupowanie cyfr, kopiowanie i wklejanie liczby. Tryb programisty (Alt+2): liczby 8/16/32/64-bitowe w HEX, DEC, OCT i BIN naraz, And, Or, Xor, Not, przesunięcia, obroty, Mod, klawiatura bitów do klikania. Programy nie mają liczb zmiennoprzecinkowych, więc rachunki idą na liczbach całkowitych 64-bit z potęgami dziesięciu, a dzielenie 64-bit jest własne. Tryb i ustawienia w `/GUI/CALC.CFG` (Start → Accessories) |
| Clock | Zegar analogowy albo cyfrowy z datą i dniem tygodnia, sekundy i format 12/24 h; stoper z okrążeniami (spacja start/stop, L okrążenie), minutnik z paskiem postępu i szybkimi czasami, codzienny alarm, który przy zamkniętym Zegarze dzwoni pulpit (powiadomienie z dźwiękiem, sprawdzane co 10 s; kliknięcie otwiera Zegar). Ustawienia w `/GUI/CLOCK.CFG` (Start → Accessories) |
| Character map | Zakładka System font: wszystkie 256 znaków czcionki systemowej (strona kodowa 437) z powiększeniem, numerem, kodem Unicode i rodzajem znaku; zakładka Emoji: wszystkie emoji z nazwami, przewijane kółkiem. Dwuklik, Enter albo Select dokłada znak (w UTF-8) do pola, Copy kopiuje (Start → Accessories) |
| Minesweeper | Saper: Beginner, Intermediate, Expert i własne pole do 30×24, pierwsze kliknięcie zawsze bezpieczne, flagi i znaki zapytania, otwieranie sąsiadów kliknięciem w liczbę, gra z klawiatury (strzałki wybierają pole, które pokazuje niebieska ramka, Spacja albo Enter otwiera, F stawia flagę; ramka znika, gdy wróci mysz), licznik min i czas, najlepsze czasy w `/GUI/MINES.CFG` (Start → Games) |
| Run | Otwiera program, folder lub plik po nazwie, z historią wpisów (Win+R, Start → System) |
| Calendar | Miesiąc z zaznaczonym dniem dzisiejszym, numerami tygodni ISO i niedzielami na czerwono; notatka do każdego dnia (kropka w kratce), zapisywana sama w `/GUI/CALENDAR.CFG`; notatkę na dziś pulpit pokazuje raz dziennie jako powiadomienie (po starcie i o północy; kliknięcie otwiera Kalendarz), co wyłącza Calendar → Remind me of today's note (`REMIND=0`); strzałki, Page Up/Down, Home, Ctrl+G (idź do daty); tydzień od poniedziałku lub niedzieli (Start → Accessories) |
| 2048 | Łączenie płytek strzałkami, WASD albo przeciągnięciem myszą; plansze 3×3 do 6×6, cofnięcie ruchu (Ctrl+Z), krótkie animacje, najlepszy wynik dla każdego rozmiaru w `/GUI/2048.CFG` (Start → Games) |
| Snake | Wąż sterowany strzałkami lub WASD, trzy prędkości, ściany albo przechodzenie na drugą stronę, złote jabłko co piąte, pauza (P, spacja), najlepsze wyniki w `/GUI/SNAKE.CFG` (Start → Games) |
| SYStore | Sklep z aplikacjami SYtemu; opis niżej, w części SYStore |
| Controls | Pokaz wszystkich kontrolek SDK na pięciu zakładkach z menu, paskiem narzędzi i paskiem stanu, zarazem przykład programu w SDK (Start → Accessories) |

Dwuklik na pliku tekstowym (`.TXT`, `.CFG` i podobne) otwiera go w Notatniku,
obrazy w Viewerze, a strony `.HTM` i `.HTML` w przeglądarce; Open with Viewer w
menu Files nadal pokazuje tekst w Viewerze, a dla obrazów to miejsce zajmuje
Edit in Paint.

Nowy dysk dostaje na pulpicie skróty do programów bez flagi `APP_INFO_MENU`;
programy z tą flagą (akcesoria i gry) są tylko w menu Start, w folderach
Accessories i Games, oraz w All programs. Każdy z nich można przeciągnąć na
pulpit.

## SYStore

SYStore (`/GUI/Apps/Store.bin`, ikona na pulpicie) to sklep z aplikacjami.
SYtem nie ma już aplikacji na dysku: sklep bierze je z podpisanego
repozytorium na GitHubie, [github.com/openplace1/SYStore](https://github.com/openplace1/SYStore),
które `/Store/REPOS.CFG` podaje jako
`SYStore=https://raw.githubusercontent.com/openplace1/SYStore/main/pc/ key=04…`
(niżej, „Repozytorium na GitHubie” i „Repozytoria w sieci”). Bez internetu
Discover pokazuje „Nie udało się połączyć z repozytorium” i przycisk Check
again. Sterowniki zakładki Drivers zostają na dysku w `/Store/Drivers`, bo
bywają potrzebne, zanim zadziała sieć. Sklep czyta też lokalne foldery
`/Store/ID`; ma je dysk testów `build/smoke-disk.img`, więc `make check` i
`make smoke` nie potrzebują internetu. Każda aplikacja (w repozytorium i w
`/Store`) ma swój folder `ID` z plikami:

| Plik | Zawartość |
| --- | --- |
| `APP.CFG` | `Name=`, `Developer=`, `Category=` (`Games`, `Development` albo inna), `Version=`, `Added=RRRR-MM-DD GG:MM`, `Important=yes`, `Tagline=` (jedno zdanie), `Program=` (nazwa pliku programu), `Similar=` (ID innych aplikacji), `Permissions=` (uprawnienia: `network`, `files`, `sound`, `clipboard`, po przecinku; brak linii to brak uprawnień), linie `Changes=` (co nowego w tej wersji, jedna zmiana w linii) i linie `Text=` z opisem: kolejne linie ciągną akapit, pusta `Text=` zaczyna następny |
| `LOGO.BMP` | Logo, najlepiej 128×128; sklep zaokrągla mu rogi |
| `SHOT1.BMP`…`SHOT4.BMP` | Zrzuty ekranu (co najmniej dwa) |
| program | Plik z `Program=`, kopiowany przy instalacji |

Zakładki: **Discover** (pole wyszukiwania, wyróżniona aplikacja na banerze w
kolorach jej logo z przyciskiem Pobierz/Otwórz/Aktualizuj, ważne aplikacje z
`Important=yes`, cztery najnowsze wg `Added=` z datą, kategorie z liczbą
aplikacji, wszystkie aplikacje), **Categories** (kafelki kategorii z gradientem
w kolorze ich aplikacji i ich logo; kliknięcie pokazuje ich aplikacje), **Updates** (zainstalowane aplikacje,
których wersja w repozytorium jest inna niż zapisana przy instalacji, np.
„0.9 → 1.0”, z przyciskiem Update, a przy kilku także Update all; Check again
czyta repozytorium od nowa; przy każdej aktualizacji stoi pierwsza z jej zmian
`Changes=`) i **Installed** (aplikacje ze sklepu na tym
komputerze z wersją, Open i Remove). `Store.bin updates` (albo `discover`,
`categories`, `installed`) otwiera od razu tę zakładkę, `Store.bin ID` stronę
aplikacji.

Aplikacje stoją na kartach z cieniem: logo, nazwa, twórca, kategoria (albo data
przy najnowszych) w kolorowej pigułce i przycisk po prawej: **Pobierz** instaluje
od razu, **Aktualizuj** aktualizuje, **Otwórz** uruchamia; kliknięcie w resztę karty
otwiera stronę aplikacji. Kolor aplikacji sklep bierze z jej logo (najbardziej
nasycone piksele, przyciemnione tak, żeby biały tekst był czytelny), a bez logo z
nazwy. Pisanie w dowolnym miejscu sklepu szuka (także Ctrl+F): nazwy, twórcy,
kategorii, opisu i ID, bez względu na wielkość liter; Backspace poprawia, Esc czyści.
Nad wynikami stoją pigułki kategorii, w których coś znalazł, z liczbą trafień
(kliknięcie zostawia tylko tę kategorię, **All** wszystkie). Wyniki, „All apps”
i listę kategorii można ułożyć: **Featured** (kolejność repozytorium), **Name**,
**Newest** (wg `Added=`) albo **Size** (najmniejsze najpierw); wybór zostaje w
`SYSTORE/STORE.CFG` w folderze domowym (`SORT=`).

Po zalogowaniu pulpit uruchamia `Store.bin check`: po 5 s (najpierw pulpit rysuje ikony i
uruchamia swoje programy) bez okna liczy aktualizacje
tego, co sklep zainstalował, i gdy jakieś są, pokazuje powiadomienie „SYStore —
N updates are ready.”, którego kliknięcie otwiera sklep. Wyłącza się to
przełącznikiem „Tell me about updates when I sign in” na dole zakładki Updates
(`NOTIFY=OFF` w tym samym pliku). Każdy program może pokazać takie
powiadomienie przez `gui_notify(tytuł, tekst, ścieżka)` (`GUI_REQ_NOTIFY`);
trafia ono też na listę powiadomień, a przy „Nie przeszkadzać” tylko tam.
Drugi przełącznik, „Install updates by themselves when I sign in” (`AUTO=ON`, domyślnie
wyłączony), sprawia, że `Store.bin check` sam instaluje aktualizacje aplikacji i wymienia je w
powiadomieniu („Updated: Pairs.”); sterowniki czekają na zakładkę Updates, bo ich aktualizacja
uruchamia sterownik od nowa. Pod przełącznikami **Recent activity** pokazuje sześć ostatnich
instalacji, aktualizacji i usunięć z datą; historia (do 40 wierszy
`RRRR-MM-DD GG:MM|I/U/R|nazwa|wersja`) leży w `SYSTORE/HISTORY.TXT` folderu domowego.
Na stronie aplikacji nagłówek ma tło w jej kolorze, a kategoria, wersja i rozmiar
stoją w pigułkach.

Strona aplikacji ma sekcję **Permissions** z tym, czego aplikacja używa
(sieć, pliki, dźwięk, schowek). Sieć wymusza jądro: program z `/GUI/Apps`,
którego folder w `/Store` ma w `APP.CFG` `Permissions=` bez `network` (albo
nie ma tej linii), nie może wysyłać komunikatów do sterownika sieci, i to
samo dotyczy programów, które on uruchomi. Biblioteka sieciowa zgłasza wtedy
„this program may not use the network (its SYStore permissions)”. Przed
instalacją aplikacji z `network` sklep pyta, czy ją zainstalować. Pozostałe
uprawnienia są na razie tylko informacją.

Sklep zapisuje, co zainstalował, w `/GUI/Apps/STORE.CFG`, w liniach
`ID=PROGRAM.BIN WERSJA`. Aplikacja zainstalowana przed powstaniem tego pliku
ma aktualizację, gdy jej plik ma inny rozmiar niż ten w repozytorium.
Strona aplikacji ma u góry duże logo, obok nazwę i drobniej dewelopera,
kategorię, wersję i rozmiar, a po prawej **Install** albo, gdy program już
jest, **Open** i **Remove**. Niżej zrzuty ekranu (kliknięcie powiększa, Esc
wraca), uprawnienia, „What's new in version …” z liniami `Changes=`, opis,
tabela **Information** (twórca, kategoria, wersja, rozmiar, data dodania, plik
programu i źródło: ten komputer albo repozytorium), komentarze i na dole podobne aplikacje: najpierw te z
`Similar=`, potem z tej samej kategorii, potem pozostałe. Install kopiuje
program do `/GUI/Apps`, więc od razu jest w menu Start, w All programs i na
pulpicie; Remove pyta i go usuwa.

Instalować i usuwać może każdy użytkownik, także bez praw administratora,
ale tylko przez SYStore. Jądro daje programowi `/GUI/Apps/Store.bin` (i
tylko pod tą ścieżką, którą chronią poziomy, tak jak Settings) przepustkę
sklepu, kto by go nie uruchomił. Przepustka pozwala wyłącznie:

- skopiować `/Store/ID/NAZWA.BIN` (albo `/Store/Net/ID/NAZWA.BIN` z
  poprawną sumą SHA-256) do `/GUI/Apps/NAZWA.BIN` pod tą samą
  nazwą, gdy takiego programu jeszcze nie ma, albo w miejsce wersji, którą
  zapis sklepu `/GUI/Apps/STORE.CFG` wymienia (aktualizacja: jądro usuwa
  starą wersję i kopiuje nową w jednym wywołaniu; programu systemowego spoza
  zapisu nie nadpisze),
- zapisać sam plik `/GUI/Apps/STORE.CFG`,
- tworzyć, zapisywać i usuwać pliki i foldery w `/Store/Net` (pobrane
  aplikacje; repozytoria w sieci niżej),
- usunąć `/GUI/Apps/NAZWA.BIN`, gdy któryś folder `/Store` ma `NAZWA.BIN`
  (programów systemowych spoza sklepu nie usunie, samego sklepu też nie).

Ścieżki z `.` i `..` są odrzucane. Do `/Store` piszą tylko administratorzy,
więc zwykły użytkownik zainstaluje tylko to, co administrator umieścił w
repozytorium. Kopia sklepu w innym miejscu nie dostaje przepustki, a
`cp` do `/GUI/Apps` czy `rm` w Terminalu dalej dają „Permission denied”.
Programy uruchomione przez sklep (Open) przepustki nie dziedziczą.

### Repozytorium na GitHubie

Publiczne repozytorium [openplace1/SYStore](https://github.com/openplace1/SYStore)
jest wspólne dla rodziny SYtem: folder `pc/` to aplikacje SYtemu, a `esp32/`
aplikacje SYmbedded (ESP32). Każdy folder ma własny klucz podpisu i własny
skrypt publikacji, który zmienia tylko swój folder, więc publikacje z różnych
komputerów się nie gryzą. Folder `pc/` ma tylko gotowe repozytorium sklepu:
`INDEX.TXT`, `INDEX.SIG`, foldery aplikacji (program, `APP.CFG`, logo, zrzuty)
i `README.md`; w katalogu głównym są wspólne `README.md`, `LICENSE` i
`.gitattributes` (git nie zmienia końców linii, bo popsułby sumy). Źródła aplikacji
zostają w `apps/gui/store/` i `tools/store/` tego repozytorium. `make` buduje
repozytorium w `build/store`, a publikuje je:

    python3 tools/publish_store.py keys/store.key          (commit w build/store-publish)
    python3 tools/publish_store.py keys/store.key --push   (i wypchnięcie na GitHuba)

Skrypt klonuje repozytorium z GitHuba do `build/store-publish` (za każdym
razem od nowa, bez stałej lokalnej kopii), podmienia foldery aplikacji w `pc/`,
zapisuje `INDEX.TXT` z nowym `@serial` i podpisuje go kluczem. Potem sprawdza
podpis kluczem publicznym z `tools/store-repos.cfg` (to ten plik trafia na
dysk jako `/Store/REPOS.CFG`) oraz sumy wszystkich plików. Gdy żadna
aplikacja się nie zmieniła, niczego nie publikuje. Commity mają autora
`openplace1` z adresem no-reply GitHuba, nie tożsamość gita z komputera.
Klucz prywatny `keys/store.key` leży poza repozytoriami (`/keys/` jest w
`.gitignore`, a `make clean` go nie kasuje). Bez niego nie da się wydać nowej
wersji, którą przyjmą istniejące instalacje, więc warto mieć jego kopię.
raw.githubusercontent.com trzyma pliki w pamięci podręcznej do kilku minut,
więc nowa wersja dociera z takim opóźnieniem.
`tools/check_store_disk.py` (część `make check`) sprawdza, że dysk SYtemu
nie ma aplikacji w `/Store`, ma `REPOS.CFG` z GitHubem i sterowniki, a dysk
testów ma wszystkie aplikacje i żadnego repozytorium.

### Repozytoria w sieci

Administrator wpisuje repozytoria do `/Store/REPOS.CFG`, po jednym w linii
`Nazwa=https://serwer/ścieżka/` (linie z `#` to komentarze; adresy `http://`
są pomijane, bo serwer musi pokazać certyfikat, któremu SYtem ufa według
`/Drivers/ROOTS.PEM`). Do `/Store` piszą tylko administratorzy, więc listę
zaufanych repozytoriów zmienia tylko on, a korzystać z nich może każdy
użytkownik.

Repozytorium to zwykły serwer WWW z plikiem `INDEX.TXT`, w którym każda
linia to `ID PROGRAM.BIN SHA256 PLIK...` (linie z `#` są pomijane), oraz z
folderami `ID` z `APP.CFG`, programem i plikami z linii (logo, zrzuty).
`tools/make_store.py` robi taki indeks dla `build/store`, więc ten folder
podany przez dowolny serwer HTTPS jest repozytorium.

**Podpisane repozytoria (format 2).** Pełny opis protokołu jest w
[docs/STORE.TXT](STORE.TXT). Linia `REPOS.CFG` może mieć klucz publiczny
repozytorium: `Nazwa=https://serwer/ścieżka/ key=04…` (punkt P-256, 130 cyfr
szesnastkowych). Wtedy SYStore pobiera też `INDEX.SIG`, czyli podpis ECDSA
P-256/SHA-256 (DER) bajtów `INDEX.TXT`, i sprawdza go kodem kryptografii
systemu. Indeks musi mieć `@format 2` i `@serial N`, a `N` nie może być
mniejsze niż ostatnie przyjęte z tego repozytorium (zapisane w
`/Store/Net/SERIALS.CFG`). Dzięki temu nikt nie podsunie starego indeksu ze
starą, dziurawą wersją programu. Po dniu z `@expires RRRR-MM-DD` (według
zegara komputera) indeks jest odrzucany. W formacie 2 każdy plik ma swoją
sumę: `ID PROGRAM.BIN SHA256 APP.CFG:SHA256 LOGO.BMP:SHA256 …`. Sklep zapisuje
plik tylko wtedy, gdy suma się zgadza, także dla `APP.CFG`, więc uprawnienia,
o które prosi aplikacja, są tymi podpisanymi przez repozytorium. W
repozytorium z kluczem plik bez sumy nie jest pobierany. Gdy coś się nie
zgadza, status sklepu podaje nazwę repozytorium i powód. Strona aplikacji z
podpisanego repozytorium ma dopisek „(podpisane)”. Repozytoria bez klucza i
indeksy formatu 1 działają jak wcześniej. Klucze tworzy i podpisuje
[tools/store_sign.py](../tools/store_sign.py) (czysty Python, nonce z RFC 6979):
`store_sign.py keygen repo.key` raz, a potem
`make_store.py OUT SOURCE ID=PROGRAM.BIN … --key repo.key` zapisuje
`INDEX.TXT` z `@format 2`, `@serial` (czas) i sumami oraz `INDEX.SIG`.
`tools/test_store_repo.c` sprawdza linie `REPOS.CFG`, podpisy (prawdziwy,
cudzy klucz, zmieniony bit, brak), serial, datę ważności i linie aplikacji.
Smoke test stawia trzy repozytoria HTTPS. Z podpisanego SYStore bierze
aplikację i zapisuje serial. Z tego samego repozytorium odrzuca aplikację ze
zmienionym `APP.CFG`, a z trzeciego indeks podpisany innym kluczem.

Sterowniki z `/Store/Drivers` są w SYStore zwykłymi wpisami kategorii
**Drivers**. Widać je w Categories, a wyszukiwarka znajduje je po nazwie, opisie,
nazwach linii (`NETA`) i urządzeniach PCI (`1969:2060` z listy programu Drivers).
Karta ma przycisk Get, Update albo Installed. Strona sterownika pokazuje wersję,
nazwy linii, urządzenia PCI, opis i komentarze oraz przyciski Install, Update
(gdy repozytorium ma inną wersję niż `/Drivers/STORE.CFG`) i Remove (z
potwierdzeniem). Robi to jądro, jak przy `driver install` (opis w części
Sterowniki), i tylko dla SYStore uruchomionego przez administratora.
Zainstalowane sterowniki są też w Installed, a nowsze wersje w Updates (Update
all aktualizuje je razem z programami). Sterowniki systemu (PS2, RTC, CD, USB)
są w tej samej kategorii z oznaczeniem System i bez przycisków, bo nie da się
ich usunąć. Discover nie pokazuje sterowników wśród „All apps”.
`Store.bin drivers` otwiera kategorię od razu, a `Store.bin hda` stronę
sterownika.

Po otwarciu okna (oraz po Check again w Updates i F5) SYStore czyta
`INDEX.TXT` każdego repozytorium i pobiera aplikacje nowe albo te, których
suma SHA-256 się zmieniła, do `/Store/Net/ID`. Program, którego suma nie
zgadza się z indeksem, nie jest zapisywany. Do `APP.CFG` pobranej aplikacji
sklep dopisuje `Sha256=` z indeksu i `Repository=` z nazwą repozytorium,
którą strona aplikacji pokazuje obok dewelopera. ID z lokalnego `/Store`
zostaje lokalne, a przy dwóch repozytoriach z tym samym ID wygrywa pierwsze.
Status sklepu mówi, ile aplikacji pobrał i ilu nie dał rady.

`/Store/Net` może zmieniać tylko przepustka sklepu (i administratorzy):
tworzyć foldery i pliki, zapisywać je i usuwać. Jądro kopiuje program z
`/Store/Net/ID/` (instalacja, aktualizacja, ale też `cp` administratora)
tylko wtedy, gdy jego SHA-256 jest tym z `Sha256=` w `APP.CFG` tego folderu;
inaczej kopiowanie kończy się „Permission denied”, a sklep pisze, że program
nie jest tym z indeksu. Pobrane aplikacje instalują się, aktualizują i
usuwają tak samo jak lokalne, z tymi samymi uprawnieniami (sieć wymusza
jądro także dla nich), i nigdy nie nadpiszą programów systemowych.

Komentarze (Write a comment, Delete) są tylko lokalne: zapisują się w
`SYSTORE/ID.TXT` w folderze domowym (bez kont w `/SYSTORE`) jako linie
`data|autor|tekst`, a autorem jest nazwa konta. Sklep nie pokazuje
wymyślonych opinii ani ocen. Klawisze: strzałki, Page Up/Down, Home, End,
Backspace lub Esc wraca, F5 wczytuje repozytorium od nowa.
`STORE.BIN ID` otwiera od razu stronę aplikacji.

Czternaście aplikacji sklepu (źródła w
[apps/gui/store](../apps/gui/store), opisy i zrzuty PNG w
[tools/store](../tools/store), a logo rysuje i BMP robi
[tools/make_store.py](../tools/make_store.py); logo nowszych to ikony z
[tools/make_icon_svgs.py](../tools/make_icon_svgs.py) przepuszczone przez `rsvg-convert`). Zasady trzech gier są w osobnych nagłówkach
([klondike_rules.h](../apps/gui/store/klondike_rules.h),
[sudoku_rules.h](../apps/gui/store/sudoku_rules.h),
[reversi_rules.h](../apps/gui/store/reversi_rules.h)), które `tools/tests/test_games.c` w `make check`
sprawdza na komputerze budującym: te same numery dają te same rozdania i łamigłówki, każda
łamigłówka 40 numerów na każdym poziomie ma jedno rozwiązanie, prosty gracz rozgrywa 400
pasjansów, nie gubiąc żadnej karty i nie łamiąc kolejności, a w Reversi całe partie komputera
z samym sobą są zgodne z zasadami, Trudny wygrywa ze Średnim, a Średni z Łatwym każdym kolorem):

| Aplikacja | Kategoria | Działanie |
| --- | --- | --- |
| Pairs | Games | Gra w pary (memory) na planszy 4×4 albo 6×6, ruchy i czas, najmniej ruchów w `PAIRS.CFG` w folderze domowym, sterowanie myszą lub klawiaturą, F2 nowa gra |
| Solitaire | Games | Pasjans Klondike: siedem kolumn, stos i cztery miejsca na kolory. Przeciąganie kart (także całych ciągów), podwójne kliknięcie odsyła kartę tam, gdzie pasuje najlepiej, stos daje po jednej albo po trzy karty, cofanie bez limitu (do 200 ruchów), a gdy wszystkie karty leżą odkryte, reszta sama idzie na miejsca. Każde rozdanie ma numer (`KLONDIKE.BIN 1234` rozdaje to samo, Ctrl+R zaczyna je od nowa). Stół zielony, niebieski albo grafitowy; wybór, najlepsze czasy i liczba wygranych w `KLONDIKE.CFG` w folderze domowym. Kolory kart rysuje sam program z kształtów (wygładzone 4×4 próbki na piksel). Spacja dobiera, Ctrl+Z albo Backspace cofa, F2 nowe rozdanie |
| Sudoku | Games | Łamigłówki robione w programie, cztery poziomy (Easy, Medium, Hard, Expert: najwyżej 38, 32, 27 i 24 cyfr na start), każda z dokładnie jednym rozwiązaniem, łatwe do skończenia bez zgadywania (same „single”). Cyfra powtórzona w wierszu, kolumnie albo kwadracie robi się czerwona, wiersz, kolumna i kwadrat wybranej kratki oraz ta sama cyfra gdzie indziej są podświetlone. Notatki (N albo Shift+cyfra, M wypełnia wszystkie), wpisana cyfra znika z notatek wokół, podpowiedź (H), cofanie, klawiatura cyfr pod planszą (skończona cyfra blednie), numer łamigłówki (`SUDOKU.BIN 1234`, Ctrl+R od nowa), najlepszy czas każdego poziomu bez podpowiedzi w `SUDOKU.CFG` |
| Reversi | Games | Reversi z komputerem: grasz czarnymi i zaczynasz, komputer gra białymi po krótkiej przerwie, żeby jego ruch było widać. Poziomy Easy (najwięcej odwróconych pionów), Medium (najlepsza pozycja jeden ruch naprzód) i Hard (cztery ruchy naprzód z alfa-beta: miejsca na planszy, rogi i liczba ruchów każdej strony). Kropki pokazują możliwe ruchy (Show moves), czerwony pierścień ostatni ruch komputera; strona bez ruchu pauzuje, gra kończy się, gdy nikt nie może ruszyć. Cofanie (Ctrl+Z) zabiera twój ruch z odpowiedzią komputera; wygrane, przegrane i poziom w `REVERSI.CFG` w folderze domowym. Strzałki, Enter/Spacja, F2 nowa gra |
| Focus | Productivity | Praca w rundach: 25 minut skupienia, 5 minut przerwy, co czwarta runda 15 minut; pierścień ubywa z czasem, na końcu każdej części powiadomienie (`gui_notify`) mówi, co dalej, a następna czeka na Start. Długości i rundy z dzisiaj w `FOCUS.CFG`; Spacja start/pauza, R od nowa, S dalej |
| To-do | Productivity | Lista zadań: wpisane + Enter dodaje, kółko oznacza zrobione, krzyżyk usuwa, podwójne kliknięcie wraca do pola do poprawki; All, Active, Done i Clear done. Lista to `TODO.TXT` w folderze domowym (`[ ] zadanie` albo `[x] zadanie` w linii), więc da się ją zmienić w Notatniku |
| Colors | Development | Próbnik kolorów: kwadrat nasycenia i jasności, pasek odcienia albo wpisany HEX (`#3E63DD`, `#ABC`); wartość dokładnie taka, jak wpisana. Copy daje HEX, `rgb()` albo `hsl()` do schowka, dwa jaśniejsze i dwa ciemniejsze odcienie, Keep (Enter) dodaje kolor do palety dwunastu w `COLORS.CFG`, prawy klik go zapomina |
| Disk Space | Utilities | Co zajmuje miejsce: pliki i foldery folderu z rozmiarem (folder liczy wszystko w środku, bez dowiązań i innych woluminów), pasek wg największego i udział w procentach; kliknięcie wchodzi do folderu, Up (Backspace) wraca, Open pokazuje go w Files |
| Hex Viewer | Development | Podgląd dowolnego pliku bajt po bajcie (offset, hex, ASCII), wartości u8/u16/u32 zaznaczonego bajtu, Go to i Find (tekst albo bajty hex), czytanie po kawałku, więc i duże pliki |
| Units | Utilities | Przeliczanie jednostek: długość, masa, temperatura, powierzchnia, objętość, prędkość, czas i dane (kB i KiB); lista wartości we wszystkich jednostkach |
| Passwords | Utilities | Losowe hasła z generatora jądra (`app_api->random`, ChaCha20), nie z zegara: długość 8–64, małe i wielkie litery, cyfry, symbole (każdy wybrany rodzaj jest w haśle co najmniej raz), bez podobnych znaków (0 O 1 l I \|) na życzenie; liczby losowane bez przewagi żadnej (odrzucanie bajtów). Cyfry i symbole w kolorze, pasek siły w bitach, Copy do schowka (uprawnienie `clipboard`). W `PASSWORDS.CFG` są tylko wybory, nigdy hasło. Spacja/Enter nowe, Ctrl+C kopiuje |
| Reader | Utilities | Czytnik Markdown (`.md`, np. rozdziały `docs/`): nagłówki, akapity, listy (zagnieżdżone, numerowane), cytaty, bloki kodu, tabele z zawijanymi komórkami, linie, **pogrubienia**, `kod` i linki; układ liczony od nowa przy zmianie szerokości. Link do innego `.md` otwiera go w Readerze (Backspace/Alt+← wraca), `#kotwica` przewija do nagłówka, linki WWW w Przeglądarce. Menu Contents w kapsule tytułu przeskakuje do nagłówków (poziomy 1–3, gdy się mieszczą), File otwiera, wraca i wczytuje ponownie (F5). Zainstalowany (`/GUI/Apps/READER.BIN`) otwiera pliki `.md` z Plików, Win+R i wyszukiwania. Program ELF (tekst i strona na stercie), pliki do 512 KiB |
| Archives | Utilities | Archiwa ZIP: lista plików z rozmiarem, stopniem spakowania i datą. Wypakowuje wszystkie pliki (Extract all, Ctrl+E) albo wybrany (Extract file, Enter, podwójne kliknięcie) do folderu obok archiwum o jego nazwie lub do wpisanego. Czyta pliki zapisane bez kompresji i spakowane DEFLATE i sprawdza CRC-32 każdego. Nazwy wychodzące poza folder (`../`, `/`, `C:`) pokazuje na czerwono i ich nie zapisuje. Czyta archiwum przez `read_at`, więc w pamięci jest tylko spis i rozpakowywany plik ([apps/lib/zip.c](../apps/lib/zip.c); `tools/test_zip.c` sprawdza go na archiwum z `zipfile` Pythona i na wszystkich uciętych i przekłamanych wersjach). Bez ZIP64 i szyfrowania.. Archives jest programem ELF: listę i rozpakowywane pliki trzyma na stercie (`brk`), której płaskie programy `.bin` nie mają — jako `.bin` nie otwierało żadnego archiwum. Zainstalowane (`/GUI/Apps/ARCHIVE.BIN`) otwiera pliki `.zip` z Plików, Win+R, wyszukiwania i ostatnich plików Startu |
| Glass Lab | Utilities | Stół testowy płynnego szkła (zob. „Wygląd szkła”): soczewki różnych rozmiarów i kształtów nad wybranym tłem (paski, tekst, szachownica, kolory, kropki; nieruchome albo przesuwające się), duża soczewka do przeciągania, przyciski, karta i przełącznik do wciskania (działają dopiero po puszczeniu nad nimi), podgląd jakości, załamania, rozszczepienia, światła krawędzi i zmniejszonej przezroczystości tylko w tym oknie obok kontrolek SDK, czas klatki stołu na pasku stanu; ruch wskaźnika rysuje od nowa tylko części stołu w zasięgu jego światła (120 px); „Open Settings...” otwiera Settings → Appearance |

## SDK

[ui.h](../apps/gui/lib/ui.h) to gotowe kontrolki dla programów pulpitu, rysowane
kolorami motywu i obsługiwane tak samo w każdym programie: przycisk, przycisk
paska narzędzi z ikoną 16×16, pole wyboru, przełącznik opcji, pole tekstowe z
zaznaczaniem myszą i Shift+strzałkami, schowkiem (Ctrl+A/C/X/V) i menu pod
prawym przyciskiem, lista z przewijaniem, lista rozwijana, suwak, pole liczbowe
z − i +, pasek postępu, zakładki, ramka grupy, separator, przycisk koloru,
płótno rysowane przez program, pasek przewijania, pasek menu (Alt+litera, F10)
i pasek stanu. Miejsca liczone od prawej lub dolnej krawędzi sprawiają, że
kontrolki podążają za zmianą rozmiaru okna. Tab i Shift+Tab przenoszą fokus,
Enter naciska przycisk domyślny, Esc przycisk Cancel. Standardowe okna
dialogowe to Otwórz i Zapisz plik (lista z ikonami i rozmiarami, filtr
rozszerzenia, folder wyżej, nowy folder, pytanie przed nadpisaniem, długie nazwy do 255
znaków ze spacjami i dłuższymi rozszerzeniami)
oraz wybór koloru (paleta, widmo, suwaki RGB i kod szesnastkowy); własne okna
dialogowe buduje `ui_dialog`. Tekst dłuższy niż jedna wiadomość trafia do
schowka przez plik `/GUI/CLIP.TXT`. Opis z przykładem jest w `/Docs/SDK.txt`.

Program SYB4 bez flagi `APP_INFO_WINDOW` dostaje okno konsoli, w którym działa
tak jak w trybie tekstowym; tekst z takich okien trafia też na COM1. Programy
`kl` mają na pulpicie szare ikony i nie uruchamiają się z
niego, także z Terminala i Files, ale nadal działają w trybie tekstowym.

Settings zapisuje każdą zmianę od razu, poza stroną Internet, gdzie zmiany czekają
na Apply. Nowa rozdzielczość sama wraca do
poprzedniej po 15 sekundach, jeśli nie zostanie potwierdzona. Ekran, który nie
zmienia trybów (framebuffer firmware na prawdziwym komputerze albo natywny tryb
GPU.DRV), ma zawsze swój rozmiar: strona Display pokazuje wtedy ten rozmiar zamiast
listy rozdzielczości. Na stronie
Appearance można zamienić przyciski myszy (dla leworęcznych) i przyspieszyć
kółko. Settings obsługuje też klawiaturę: Tab przechodzi między polami, strzałki
po opcjach grupy, a spacja lub Enter wybiera; Ctrl+Tab zmienia stronę.

Do wyboru jest 12 motywów: Blue, Dark, Light, Green, Purple, Ember, Ocean,
Rose, Graphite, Sand, Midnight i Contrast (wysoki kontrast: czarne tło, biały
tekst, żółty akcent). Motywy, kolory Terminala i próbki kolorów akcentu i
tapety leżą w `/GUI/THEMES.CFG`, więc można dopisać własne (do 16 motywów);
opis 28 części motywu jest na początku pliku, a brakujące części bierze z
pierwszego motywu. Bez pliku zostaje sam motyw Blue. Kolor akcentu można wziąć z motywu, z 13 gotowych albo
dowolny przez Other color...; jaśniejszy i ciemniejszy odcień oraz kolor
tekstu na nim liczą się same. **Kolor akcentu z tapety**: ostatnia próbka (z
pejzażem) bierze akcent z samej tapety i zmienia go razem z nią, także przy
każdym obrazie pokazu slajdów. Wallpaper.bin patrzy na najwyżej 64×64 punkty
obrazu (albo dwa kolory gradientu), liczy wagę każdego odcienia (24 przedziały
po 15°, waga to nasycenie razy jasność, blade i ciemne punkty się nie liczą) i
bierze najcięższy z sąsiednimi, jeśli kolorowe punkty to choć 3% obrazu; kolor
dostaje dość nasycenia i jasności, a żółte i zielone są przyciemniane, aż biały
tekst da się na nich czytać (kontrast co najmniej ok. 3). Szary obraz daje akcent
motywu. Znaleziony kolor zapisuje się w `/GUI/SETUP.CFG` jako `WALLACCENT=`,
więc każdy program zna go od startu
([vivid.c](../apps/gui/lib/vivid.c), `tools/test_vivid.c` w `make check`).
**Ciemny motyw wieczorem** (przełącznik pod motywami, domyślnie wyłączony): w
godzinach nocnego światła (`NIGHTFROM` do `NIGHTTO`, domyślnie od 20:00 do 7:00)
okna, pasek i menu biorą motyw Dark, a wybrany motyw wraca rano; zostaje on
zapisany jako `THEME=`, a wieczorny jako `EVENINGTHEME=` (dowolna nazwa motywu z
`THEMES.CFG` albo `OFF`). Kompozytor co pół minuty patrzy na zegar i gdy wieczór się
zaczyna albo kończy, każe wszystkim programom wybrać motyw na nowo; motyw Contrast z
Ułatwień dostępu zostaje o każdej porze. Test `evening_session` w `make smoke`
sprawdza godziny 0–24, godziny, które nigdy nie przychodzą, i przejście o 20:00 (zegar
QEMU ustawiony na 19:58:50). Na tej samej stronie są kolory Terminala (Dark,
Light, Green, Amber, Blue, Solar) i duży kursor. W Settings → Windows można
wyłączyć cienie okien. Taskbar ma zegar 12-godzinny z AM/PM, sekundy i cztery formaty
daty pod godziną. Menu Start może
być szersze i mieć własny napis w górnej linii, a ikony na pulpicie mogą
otwierać się jednym kliknięciem (Shift i Ctrl przy kliknięciu tylko
zaznaczają).

W Settings → Desktop można włączyć wygaszacz ekranu: Stars (lot przez gwiazdy),
Lines (dwa odbijające się czworokąty ze smugą), Bubbles albo Clock (dryfujący
zegar z datą). Startuje po 1–30 minutach bez ruchu myszy i klawiatury, a
Preview pokazuje go od razu. Rysuje go sam kompozytor (moduł
`apps/gui/lib/screensaver.c`), więc nie potrzeba do tego okna ani dostępu do
sprzętu. Ruch myszy albo klawisz (same Shift, Ctrl i Alt nie wysyłają
zdarzeń) kończy wygaszacz, a zdarzenie, które go zakończyło, nie trafia do
programów.

Na tej samej stronie są gorące narożniki: dotknięcie wskaźnikiem rogu ekranu
otwiera menu Start, pokazuje pulpit, włącza wygaszacz, Files albo Run
(osobno dla każdego rogu), oraz duży zegar z datą na pulpicie, w górnym
rogu po stronie przeciwnej do ikon. Strona Programs wybiera, czym otwierają
się pliki tekstowe (Notepad lub Viewer), obrazy (Viewer lub Paint) i inne
pliki (Viewer lub Notepad) — dotyczy to pulpitu, Files, Start, Run i
skrótów, a prawy przycisk w Files proponuje wtedy drugi program. Archiwa `.zip`
i pliki Markdown `.md` otwierają się w Archives i Readerze, gdy SYStore je
zainstalował (`/GUI/Apps/ARCHIVE.BIN`, `/GUI/Apps/READER.BIN`). Jest tam też
lista programów startujących razem z pulpitem: Add a program... dodaje
program z `/GUI/Apps` albo dowolny inny z argumentami, a odznaczony znika z
pliku, choć do zamknięcia Settings można go zaznaczyć z powrotem.

Settings →
Appearance → Mouse może ukrywać wskaźnik myszy, gdy klawisze piszą w oknie;
wraca przy ruchu myszy, przycisku albo kółku.

W QEMU i VMware pulpit korzysta z absolutnego wskaźnika VMware (vmmouse), więc
kursor podąża za myszą bez przechwytywania. Bez niego działa zwykła mysz PS/2.
W QEMU trzeba wtedy kliknąć w okno, aby przechwycić kursor, a Ctrl+Alt+G go
zwalnia. Zegar RTC trzyma czas UTC (cele `make run*` uruchamiają QEMU z
`-rtc base=utc`), a pulpit i przeglądarka liczą z niego czas strefy wybranej
w Settings → Region, z czasem letnim. Bez wybranej strefy zegar pokazuje UTC.

Tekst jądra, który nie należy do żadnego okna konsoli, trafia w czasie pracy
pulpitu do kopii ekranu i pojawia się po powrocie do konsoli. Gdy program
pulpitu zostanie zatrzymany po błędzie procesora, kompozytor usuwa jego okna;
po awarii samego `DESKTOP.BIN` jądro kończy sesję i przywraca tryb tekstowy,
więc komunikat o wyjątku jest widoczny.
