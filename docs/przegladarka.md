# Przeglądarka

Browser (`/GUI/Apps/Browser.bin [adres]`) pokazuje strony HTML z arkuszami
CSS i uruchamia ich skrypty (JavaScript, opis niżej). Przychodzą
przez `http://` i `https://` (TLS 1.3 jak w `fetch`) albo z dysku (ścieżka jak
`/Docs/X.HTM`). `about:start` to strona startowa z wyszukiwaniem i
odnośnikami, `about:blank` pusta strona. Wpis w pasku adresu ze spacją albo
bez kropki idzie do wyszukiwarki (domyślnie Wikipedia), a inne wpisy bez
`://` dostają `https://`. Tekst artykułu Wikipedii o Polsce pojawia się w QEMU
po około 2 s, a jego 102 obrazki po około 11 s; okno zajmuje wtedy około
44 MiB pamięci, a pomocnik opisany niżej 4 MiB.

Strona zajmuje całe okno, także górny wiersz z kapsułkami okna. Nad nią
lewitują szklane, całkiem zaokrąglone przyciski z miękkim cieniem: Back i
Forward (kółka), kapsułka adresu z Reload (podczas wczytywania Stop, ×) przy
prawym brzegu i kółko menu (`…`); przy co najmniej dwóch kartach pod spodem
lewituje rząd kart. Każdy przycisk, a także kapsułka z nazwą i kapsułka
przycisków okna, to matowe szkło: rozmyta strona pod spodem, rozjaśniona (na
ciemnym motywie przyciemniona). Na górze strony jej początek stoi tuż pod
paskiem. Przewinięcie w dół choćby o piksel chowa przyciski i karty, a pasek adresu kurczy się
i odlatuje na sprężynie (z lekkim przeskokiem) do małej kapsułki z domeną
(i kłódką przy `https://`) na środku górnego wiersza, między kapsułkami
okna. Przewinięcie w górę choćby o piksel przywraca wszystko na miejsce;
kliknięcie małej kapsułki rozwija pasek i zaznacza adres do wpisania. Treść
strony przewija się pod kapsułkami okna, ale elementy przyklejone do góry
strony (`position: fixed`, np. pasek wyszukiwania YouTube) zawsze stoją tuż
pod paskiem: pod rozwiniętym paskiem przeglądarki albo pod wierszem kapsułek,
gdy pasek jest zwinięty, i przesuwają się razem z jego animacją. Wysokość
widoku dla układu strony (`innerHeight`, `vh`) to okno bez wiersza kapsułek. Pasek
stanu stał się nakładką: adres odnośnika pod wskaźnikiem, wczytywanie i
komunikaty pokazują się w szklanej kapsułce w lewym dolnym rogu i znikają
po 4 s. Paski przewijania to cienkie nakładki przy krawędzi, widoczne przy
przewijaniu i pod wskaźnikiem (wtedy grubsze); można je przeciągać, a
kliknięcie obok suwaka przewija o stronę.

Wywołania sieci czekają na odpowiedź, więc pliki pobiera druga kopia programu
uruchomiona z `-loader`. Bierze polecenia tylko od swojego okna, a strony
oddaje przez pamięć współdzieloną. Trzyma otwarte połączenia z trzema ostatnimi
serwerami (HTTP keep-alive), więc obrazki strony idą jednym połączeniem, a
nieużywane zamyka po 30 s; gdy serwer zamknął połączenie w międzyczasie,
prośba idzie jeszcze raz nowym. Okno w tym czasie odpowiada, Esc albo Stop
(× w miejscu Reload na czas wczytywania) przerywa wczytywanie, a pomocnik kończy
się razem z oknem. Silnik stron:

- HTML według standardu z uproszczeniami: domyślne `html`, `head`, `body` i
  `tbody`, domykanie `p`, `li` i części tabel, 2231 nazwanych encji. Kodowanie
  bierze z nagłówka `Content-Type` albo `<meta charset>`: UTF-8 i 16
  jednobajtowych (Windows-1250…1257, ISO-8859, KOI8, CP852, CP437).
- CSS z `<style>`, `<link rel=stylesheet>`, `@import` i `style=""`: selektory
  z atrybutami, kombinatorami i pseudoklasami (`:not()`, `:is()`, `:where()`,
  `:has()`, `:nth-child()` i inne), kaskada z `!important`, `inherit`,
  `initial`, `unset` i `revert`, `var()`, `calc()`, `@media` i `@supports`
  (`prefers-reduced-motion: reduce` pasuje, gdy animacje systemu są wyłączone).
  Puste `:is()` i `:where()` (albo z samymi nieznanymi selektorami) nie pasują
  do niczego, jak w innych przeglądarkach.
  Stany `:hover`, `:active`, `:focus`, `:focus-within` i `:target` zmieniają
  style na bieżąco: przeglądarka liczy na nowo tylko elementy, które o stan
  pytają, i przemalowuje stronę, a układa ją od nowa tylko wtedy, gdy zmienił
  się układ (np. `display` po najechaniu).
- Układ: bloki ze zwijaniem marginesów, linie, `float`, `inline-block`,
  `relative`, `absolute` i `fixed`, tabele, listy, flexbox i grid
  (`grid-template-columns/rows/areas`, `fr`, `minmax()`, `fit-content()`,
  `repeat()` z `auto-fill` i `auto-fit`, `span`, linie i nazwane obszary,
  automatyczne układanie z `dense`, `gap`, `place-items`, `justify-self` i
  inne), `aspect-ratio`. Rysowanie: tła z gradientami (liniowe, radialne,
  stożkowe, powtarzane) i obrazkami (`background-size` z `cover`/`contain`,
  `-position`, `-repeat`; tło `body` przechodzi na całą stronę), zaokrąglone
  rogi, cienie `box-shadow` (też `inset`) i `text-shadow`, `outline`,
  `text-overflow: ellipsis`, ramki, tekst fontami Noto z wygładzaniem (a `system-ui`,
  `-apple-system`, Segoe UI i Inter fontem systemu, Interem), `backdrop-filter`
  (`blur()`, `saturate()` i `brightness()`: matowe szkło nad tym, co pod spodem), kolorowe
  emoji (też sekwencje ZWJ, odcienie skóry, flagi i keycapy),
  podkreślenia, znaczniki list i `<summary>`, pola formularzy i obrazki z
  `object-fit` i `object-position`. `mask-image` z gradientami ściemnia
  element tak jak w innych przeglądarkach (np. zanikający tekst przed
  „…więcej”), a maska z obrazkiem (pierwszym w `mask-image`, z `mask-size`,
  `mask-position` i `mask-repeat` albo skrótem `mask`) wycina kształt
  elementu, np. ikony Wikipedii; dopóki obrazek się nie wczyta, elementu nie
  widać, jak w innych przeglądarkach.
- Przewijane elementy (`overflow: auto`/`scroll`, osobno w poziomie i w
  pionie) z kółkiem myszy i własnym paskiem przewijania; `overflow` elementów
  `html` i `body` przechodzi na okno, więc `overflow: hidden` na nich blokuje
  przewijanie strony. `position: fixed` zostaje w oknie przy przewijaniu,
  a `sticky` działa jak `relative`. `z-index` z kontekstami stosu ustala
  kolejność rysowania (element `relative` albo `absolute` z `z-index: auto`
  nie tworzy własnego kontekstu, więc okno dialogowe w nim staje nad
  przyciemnieniem w `body`) i to, w który element trafia kliknięcie; wartości
  sięgają 2147483647 (okna zgody na cookies stoją dzięki temu nad nagłówkami
  z `z-index: 1000001`). Element
  `absolute`, którego blok odniesienia leży poza przycinanym albo przewijanym
  przodkiem, nie jest przez niego przycinany. CSS `all` (`initial`, `unset`,
  `revert`) przywraca wszystkie właściwości naraz.
- Przekształcenia i animacje: `transform` (`translate`, `scale`, `rotate`,
  `skew`, `matrix`; z funkcji 3D zostaje to, co widać od przodu, więc
  `rotateY` ściska element w poziomie, a `translateZ(0)` nic nie zmienia) z
  `transform-origin`. Przesunięty element jest rysowany w nowym miejscu, a
  obrócony albo przeskalowany najpierw do osobnego obrazka, który przeglądarka
  obraca z wygładzaniem. Kliknięcia trafiają w element tam, gdzie go widać.
  `@keyframes` z `animation` (czas, opóźnienie, liczba powtórzeń, kierunek,
  `fill-mode`, `paused`, funkcje `ease`, `cubic-bezier()` i `steps()`) oraz
  `transition` animują przezroczystość, przekształcenia, kolory, położenie
  tła, widoczność, a także rozmiary, marginesy i położenie elementów. Strona
  dostaje zdarzenia `animationstart`, `animationiteration`, `animationend` i
  `transitionend`. Gdy coś się animuje, przeglądarka liczy klatkę co 33 ms i
  maluje na nowo tylko zmienione wiersze strony; animacje rozmiarów układają
  stronę od nowa najwyżej co 120 ms. Skrypty mają też Web Animations:
  `element.animate()`, `Animation` (`play`, `pause`, `reverse`, `finish`,
  `cancel`, `commitStyles`, obietnice `ready` i `finished`), `KeyframeEffect`,
  `document.timeline` i `getAnimations()`; wartości z liczbami są
  interpolowane, a pozostałe zmieniają się w połowie.
- Okno przeglądarki nie miga: obszar strony nie jest już najpierw zamalowywany
  tłem okna (szara klatka przed każdym przerysowaniem), bo rysuje się prosto z
  gotowej klatki strony. `document.all` jest, tak jak w przeglądarkach,
  fałszywe i ma `typeof` `"undefined"` (biblioteka Closure po nim rozpoznaje
  brak wartości; bez tego YouTube chował wyniki wyszukiwania). Elementy z
  atrybutem `popover` są ukryte, dopóki strona nie wywoła `showPopover()`
  (`:popover-open`). YouTube: strona główna, menu boczne, wyszukiwanie z
  miniaturami, komentarze pod filmem i strona logowania Google działają;
  logowanie wykonuje się samodzielnie. Odtwarzacz YouTube odtwarza filmy
  (360p), a po końcu sam przechodzi do następnego, jak w zwykłej przeglądarce.
  Znane ograniczenia: po 20–60 s serwer YouTube przestaje wysyłać film i
  odtwarzacz pokazuje „Coś poszło nie tak” (`ump.spsrejectfailure`: strumień
  wymaga tokenu, który daje skrypt antybotowy Google, a ten nie uznaje tej
  przeglądarki). Zielone bloki w dłuższych filmach brały się z powtórzonego
  SPS (przychodzi z każdym fragmentem i zmianą jakości) przed końcem klatki:
  dekoder tracił wtedy swoje ustawienia i źle oznaczał klatki odniesienia.
  To jest naprawione. Dekoder zastępuje też zgubione fragmenty i klatki
  obrazem poprzedniej klatki zamiast zer, które w YUV dają zieleń.
- `Intl` (`DateTimeFormat`, `NumberFormat`, `Collator`, `PluralRules`,
  `RelativeTimeFormat`, `ListFormat`, `Locale`, `Segmenter`, `DisplayNames`)
  z formami polskimi i angielskimi, wyniki jak w Chrome dla `pl-PL` i `en-US`.
  Jest w `/GUI/Web/INTL.JS` i wczytuje się dopiero, gdy skrypt sięgnie po
  `Intl`, więc strony bez niego nie płacą pamięcią. Ramka bez adresu
  (`about:blank`, pusty `src`, `srcdoc`) ma od razu `contentWindow` i
  `contentDocument` tego samego pochodzenia, z własnym dokumentem, także w
  korzeniu cienia (`attachShadow`) i w dokumencie innej takiej ramki; dostaje
  zdarzenie `load` zaraz po wstawieniu. `write` po `open` w jej dokumencie
  buduje drzewo tego dokumentu (bez uruchamiania skryptów), a `close` kończy je
  zdarzeniem `load` ramki. `isConnected` jest prawdą dla węzłów każdego
  dokumentu, także przez gospodarzy korzeni cienia.
- Szybkość. Arkusze CSS strony są parsowane raz i zostają w pamięci, dopóki
  strona nie zmieni listy arkuszy ani rozmiaru okna; nowy układ tylko ponownie
  przypisuje style. Reguły CSS są indeksowane po najrzadszym identyfikatorze,
  klasie albo znaczniku, a filtr Blooma przodków pomija reguły, których
  przodków na pewno nie ma. Zmiana atrybutu, od którego zależą tylko style
  (np. `class`, `aria-*`, `style`), przelicza style samego elementu i jego
  rodzeństwa, a układ robi tylko wtedy, gdy zmieniły się rozmiary.
  `matchMedia` nie wymusza układu, a zapisanie tego samego tekstu czy
  atrybutu niczego nie zmienia. `IntersectionObserver` z
  `IntersectionObserverEntry` sprawia, że strony (np. YouTube) nie podmieniają
  go skryptem, który śledzi każdą zmianę dokumentu. Klikanie omija elementy z
  `visibility: hidden` (np. schowany panel boczny YouTube nad polem
  wyszukiwania). Strona filmu YouTube wczytuje się w około 15 s zamiast 51 s.
- Obrazki PNG (wszystkie rodzaje, z przeplotem i przezroczystością), JPEG
  (zwykły i progresywny, w szarości albo YCbCr), GIF (pierwsza klatka) i WebP
  (stratny VP8 i bezstratny VP8L, z kanałem alfa, z animowanego pierwsza
  klatka; tak przychodzą miniatury YouTube) z
  `<img>` (`src`, a bez niego pierwszy adres ze `srcset`), `<input type=image>`
  i adresów `data:`. Przychodzą po tekście strony, najpierw te widoczne w
  oknie, a pasek stanu je liczy. Obrazek, którego wymiarów nie podał atrybut
  ani CSS, przestawia stronę (najwyżej co 1,5 s). Na obrazki strony jest 16 MiB
  (do 4 Mpx na jeden), a na ich kopie przeskalowane do wymiarów na
  stronie 4 MiB; pomniejszanie uśrednia piksele, powiększanie miesza sąsiednie.
  Adres albo plik z samym obrazkiem pokazuje na ciemnym tle, zmniejszony do
  szerokości okna.
- SVG wpisane w stronę (`<svg>`): ścieżki (`path` ze wszystkimi poleceniami,
  też łukami), `rect` z zaokrągleniem, `circle`, `ellipse`, `line`,
  `polyline`, `polygon`, grupy, zagnieżdżone `svg`, `use` i `symbol`,
  `transform`, `viewBox` z `preserveAspectRatio`, wypełnienie (`nonzero`,
  `evenodd`) i obrys (grubość, końce, złącza) z wygładzaniem i
  przezroczystością. Kolory biorą z atrybutów i CSS (`fill`, `stroke`,
  `currentColor`, `fill-opacity`…). Gradienty mają jeden, środkowy kolor.
  `image` rysuje obrazki z adresów `data:` (innych nie pobiera), a
  `clip-path` przycina kształtami `clipPath`; tekst, maski i filtry SVG nie
  są rysowane. Bez atrybutu `width` SVG zajmuje szerokość bloku, a wysokość
  bierze z proporcji `viewBox`. Pliki SVG w `<img>` (np. logo Google na
  stronie logowania) są rysowane tak samo w swoim rozmiarze, ze stylami tylko
  z arkusza domyślnego i własnych atrybutów `style` (bez bloków `<style>`
  pliku i bez reguł strony).

Odnośniki otwiera kliknięcie, a środkowy przycisk otwiera je w nowym oknie.
Formularze mają pola tekstowe, pola wyboru, przełączniki i listy rozwijane;
działają też `<label>` i rozwijane `<details>`. Enter w polu wysyła formularz
metodą GET albo POST (`application/x-www-form-urlencoded`,
`multipart/form-data` bez treści plików i `text/plain`; przycisk może to
zmienić przez `formaction`, `formmethod` i `formenctype`). Formularza POST z
hasłem przeglądarka nie wysyła. Przekierowania (do 10) śledzi sama, a po 301,
302 i 303 POST zamienia się w GET. `<meta http-equiv=refresh>` do 60 s
przenosi na nową stronę.

Ciasteczka działają według RFC 6265 (`Domain`, `Path`, `Expires`, `Max-Age`,
`Secure`, `HttpOnly`, przedrostki `__Secure-` i `__Host-`); trwałe trzyma
`/GUI/COOKIES.TXT` (zapis co kilka sekund i przy zamknięciu okna), sesyjne
tylko pamięć okna. Ciasteczka innych witryn niż strona (third-party) nie są ani
wysyłane, ani zapisywane; granice witryn wyznacza lista sufiksów publicznych
`/GUI/Web/SUFFIXES.TXT` (np. `co.uk`, `com.pl`; można ją uzupełniać). Atrybut
`SameSite` jest zapamiętywany, ale przy zablokowanych ciasteczkach innych
witryn nie zmienia działania. Menu, Clear cookies and site data, usuwa
ciasteczka i `localStorage` wszystkich stron. Gdy otwartych jest kilka okien,
plik zapisuje to, które zrobi to ostatnie.
Strona może mieć do 12 MiB, historia do 50 stron z miejscem przewinięcia.
Przeglądarka przedstawia się jako `Mozilla/5.0 (X11; SYtem x86_64; rv:128.0)
Gecko/20100101 Firefox/128.0 SYtemBrowser/0.7`: znacznik Firefoksa jest
potrzebny, bo bez niego Google podaje starą, uproszczoną stronę.
W miejscu obrazków zbyt dużych i tych, które się nie wczytały, stoi ramka
z tekstem `alt`. Z obrazków tła wczytuje pierwszy adres elementu (do 256
różnych na stronę) i pierwszy obrazek maski (`mask-image`). Zmienna CSS,
która odwołuje się do siebie (cykl), jest nieważna i `var()` bierze wtedy
wartość zapasową, jak w innych przeglądarkach.

Fonty stron (`@font-face`) są wczytywane, gdy tekst strony ich potrzebuje:
pliki WOFF i TrueType (WOFF2 i obrysy CFF nie, więc reguła bierze inny plik
z listy `src`). Do czasu ich przyjścia tekst ma font wbudowany (jak przy
`font-display: swap`). Wybór kroju idzie po grubości i kursywie, a krój,
którego `unicode-range` nie obejmuje liter łacińskich, jest pomijany.
Przeglądarka trzyma do 24 fontów (12 MiB) i używa ich ponownie na
kolejnych stronach. Elementy `<link rel=stylesheet>` dostają `load` lub
`error`, gdy arkusz przyjdzie, więc działa sztuczka `media="print"
onload="this.media='all'"`.

Czas w skryptach (`Date`, `Intl.DateTimeFormat`, `toLocaleString`) idzie
według strefy wybranej w Settings → Region, z czasem letnim. Na potrzeby
diagnostyki plik `/System/JSLOG.TXT` (dowolna treść) włącza dziennik na
porcie szeregowym: komunikaty konsoli JS, czasy żądań (`NET>`, `NET<`,
`NET!`), skryptów (`JSRUN`, `DYNRUN`) i etapów układu (`LAYOUT`), co 10 s
podział czasu głównej pętli (`LOOP`), przy dłuższych przebiegach profil
najczęściej wykonywanych funkcji (`PROFILE`), a przy `console.error` i
nieobsłużonych błędach także stos wywołań. Skrypt przerwany po 20 s pracy
wypisuje do konsoli swój stos wywołań.

## JavaScript

Skrypty stron wykonuje własny silnik (`apps/js`) w procesie okna
przeglądarki, osobny dla każdej strony i zwalniany razem z nią. To ES2020+
w możliwie pełnym zakresie: `let`/`const`, klasy z polami i metodami
prywatnymi (`#x`, `#x in o`), blokami `static`, getterami i `super`,
destrukturyzacja, rest/spread, parametry domyślne, funkcje strzałkowe,
szablony (też tagowane), generatory, `async`/`await`, `for await`, async
generatory, `?.`, `??`, `??=`, `||=`, `&&=`, `**`, etykiety, BigInt, Symbol,
Proxy i Reflect, Map, Set, WeakMap, WeakSet, WeakRef i
FinalizationRegistry, Promise z `all`/`allSettled`/`any`/`race`/`try`/
`withResolvers`, tablice typowane, ArrayBuffer (też zmiennego rozmiaru),
DataView, JSON, Date, Math, wyrażenia regularne z flagami `dgimsuyv`,
nazwanymi grupami, lookbehind i `\p{...}`, helpery iteratorów
(`Iterator.prototype.map` i inne), metody zbiorów (`union`, `intersection`…),
`Object.groupBy`, `Array.prototype.toSorted`/`with`/`findLast` i inne nowe
metody, `eval` i `new Function`, a także moduły ES (`import`/`export`,
`import.meta`, `await` na najwyższym poziomie, `import()`; `module.c`). Liczby to własna programowa implementacja
IEEE 754 double (FPU nie jest używane), z poprawnym zaokrąglaniem przy
parsowaniu, wypisywaniu i w `Math`. Pamięcią zarządza odśmiecacz mark-and-sweep.
Zmienne domknięć dużych funkcji silnik szuka w tablicy zamiast w liście, a
łańcuch doklejany po jednym znaku (`s += c`) kopiuje raz na 4096 doklejeń
zamiast raz na 48. `TextEncoder` koduje UTF-8 w kodzie natywnym.
Parser zapamiętuje nawiasy, które nie zaczynają funkcji strzałkowej, i oddaje
pamięć nieudanych prób, a nazwy, które już zna, czyta bez nowych łańcuchów.
Dzięki temu skrypt reCAPTCHA (850 KB) kompiluje się w około 31 MiB zamiast
80 MiB.

Duże paczki skryptów też się mieszczą. Skrypt może mieć do 32 MiB tekstu.
Zasięgi z dziesiątkami tysięcy nazw (paczka aplikacji YouTube ma 9,7 MB) mają
indeks, więc kompilują się w ułamku sekundy zamiast pół minuty. Węzeł drzewa
składni zajmuje 56 bajtów, a drzewo i robocza pamięć każdej funkcji są
zwalniane zaraz po jej skompilowaniu. Ta paczka potrzebuje dzięki temu w
szczycie 131 MiB zamiast 179 MiB. Wyrażenia regularne mogą mieć dowolnie dużo
alternatyw (YouTube buduje jedno z ponad 2000 encji HTML), a kod nieścisły może
mieć funkcję jako treść `if` (Annex B). W konsoli długie adresy skryptów tracą
środek, żeby wiersz i kolumna błędu zostały widoczne.

Funkcje dostają `length`, `name` i `prototype` (z obiektem prototypu) dopiero
przy pierwszym użyciu, jak w innych silnikach: komponenty YouTube tworzą setki
tysięcy funkcji, z których mało która tego potrzebuje. Tablica własności obiektu
jest jednym blokiem z nagłówkiem, a odśmiecacz oddaje jej nieużywane miejsca.
Strona wyników i strona filmu YouTube razem mieszczą się dzięki temu w około
240 MiB zamiast wypełniać limit, przy którym odśmiecacz pracował bez przerwy
(przeglądarka nie odpowiadała).

Każda strona ma na skrypty od 48 do 432 MiB pamięci (do połowy wolnego RAM-u i do 3/4 sterty programu, 576 MiB) i 20 s na każde zadanie (skrypt,
timer, obsługę zdarzenia, rundę zadań obietnic); po przekroczeniu zadanie
kończy się błędem, którego skrypt nie może złapać, a strona działa dalej.
Na zdjęcia strona dostaje 1/8 wolnej pamięci (od 16 do 96 MiB), więc
strony z dziesiątkami zdjęć (np. onet.pl) pokazują je wszystkie. Wiadomości
`postMessage` z ramek czekają w kolejce i trafiają do strony porcjami w
taktach okna. Po przerwanym zadaniu przeglądarka wznawia timery i kolejki strony (bloki
`finally` przerwanego zadania się nie wykonują). Wiadomości z ramek
(`postMessage`) przeglądarka obsługuje porcjami najwyżej po 50 ms, a pętla
okien w bibliotece GUI przerywa serię zdarzeń po 100 ms, żeby okno zdążyło
się odrysować i przyjąć klawisze. Zdarzenia, które pętla okna wysyła stronie
sama (`load`/`error` zdjęć i arkuszy, zdarzenia animacji), idą porcjami najwyżej
po 50 ms na takt, a reszta czeka do następnego. Wywołania funkcji z kodu
wbudowanego (`forEach`, `map`, `sort`, `call`) też liczą się do limitu czasu. Kolejka pobierania przeplata skrypty z
obrazkami (po dwóch skryptach obrazek), więc strony, które ciągle dociągają
skrypty, też pokazują zdjęcia.
Workery nie mają limitu czasu, tak jak w innych przeglądarkach: nic nie
rysują, więc nie blokują okna, a strona kończy ich proces przez `terminate`,
przejście na inną stronę albo zamknięcie okna. Kliknięcia i klawisze z czasu
działania skryptu czekają na jego koniec, tak jak w innych przeglądarkach.
Głęboka rekurencja kończy się `RangeError`, nie awarią. Gdy w systemie kończy
się pamięć, przeglądarka (jak każdy program z `apps/lib/heap.c`) zostawia
4 MiB wolnego RAM-u i zgłasza skryptowi brak pamięci, zamiast zostać
zatrzymana. Przy przejściu na inną stronę pamięć starej wraca do systemu
(`heap_give_back`: wolny koniec sterty przez `brk`, strony dużych wolnych bloków
w środku przez wywołanie `discard`), więc po onet.pl przeglądarka zajmuje
ok. 24 MB zamiast ponad 300 MB (`tools/test_heap.c` w `make check`). Skrypty
wykonują się w kolejności dokumentu po arkuszach CSS:
wewnętrzne od razu, zewnętrzne (`<script src>`) po pobraniu, pasek stanu je
liczy; skrypty z `async` i `defer` też idą w tej kolejności. Skrypty
`type="module"` działają po klasycznych, w kolejności dokumentu i przed
`DOMContentLoaded`, a z `async` od razu, gdy ich moduły są gotowe; zdarzenie
`load` czeka na wszystkie. Skrypty `nomodule` są pomijane. Moduły mają
`import` i `export` we wszystkich formach, `import.meta` (`url`, `resolve`),
`await` na najwyższym poziomie, `import()` (również ze zwykłych skryptów) i
moduły JSON (`with { type: "json" }`). Przeglądarka pobiera je przez `fetch` w
trybie CORS, każdy adres raz na stronę, a `<script type="importmap">` mapuje
nazwy pakietów (`imports` i `scopes`). Adresy mogą mieć do 8000 bajtów (reddit
pobiera paczki skryptów adresami dłuższymi niż 2000); dłuższe niż jeden komunikat
idą do procesu pobierającego w pamięci współdzielonej. Gdy pobranie się nie uda, element
dostaje zdarzenie `error`; błędy składni, linkowania i wykonania trafiają do
`window.onerror` i do konsoli.

Strony mają DOM (`/GUI/Web/DOM.JS` na natywnych funkcjach z
`apps/browser/dom.c`): `window`, `document` z wyszukiwaniem po selektorach
CSS, tworzeniem, wstawianiem i usuwaniem węzłów, `innerHTML`/`outerHTML`/
`insertAdjacentHTML`, `textContent`, atrybutami, `dataset`, `classList`,
`style` i `getComputedStyle` (także `min-`/`max-width`/`height` i
`z-index`), elementami własnymi (`customElements`: `define`, ulepszanie
istniejących elementów, `connected`/`disconnected`/`attributeChanged`
callbacki, `whenDefined`; zawartość `<template>` należy do osobnego,
bezczynnego dokumentu), `getBoundingClientRect` i rozmiarami z układu
strony, `DOMParser`, `MutationObserver`, `ShadowRoot`, `location` i
`history` (`pushState`), `navigator`, `screen`, `performance`, timery
(`setTimeout`, `setInterval`, `requestAnimationFrame`, `queueMicrotask`),
zdarzenia (`addEventListener` z indeksem słuchaczy, więc tysiące słuchaczy
jednego elementu nie spowalniają dodawania, atrybuty `on*`, bąbelkowanie i
`preventDefault`; tak jak w DOM okno nie leży na drodze zdarzeń `load`, więc
`load` zdjęć nie trafia do słuchaczy `load` okna z fazą przechwytywania) myszy, klawiatury, fokusu, formularzy, przewijania i
zmiany rozmiaru, `DOMContentLoaded` i `load`, a także `URL`,
`URLSearchParams`, `TextEncoder`/`TextDecoder`, `atob`/`btoa`, `Blob` i
`FileReader`. Zmiany DOM przerysowują stronę zbiorczo, najwyżej co 100 ms.
Dynamicznie dodane `<script>` są pobierane i uruchamiane, `<style>` działa od
razu, a nowe `<link rel=stylesheet>` są pobierane i dostają `load` albo
`error`; zmiana ich atrybutu `media` (np. z `none` na `all`) włącza arkusz,
a `link.sheet` i `document.styleSheets` pokazują wczytane arkusze. Obrazki
`<img>` w dokumencie dostają `load` albo `error`, gdy przyjdą. Są też
`IntersectionObserver` (z `root`, `rootMargin` i progami; sprawdza zmiany co
100 ms) i `ResizeObserver`, przewijanie elementów ze skryptu (`scrollTop`,
`scrollLeft`, `scrollTo`, `scrollBy`, `scrollIntoView`, zdarzenie `scroll`) oraz
`<canvas>` z kontekstem 2D, który przyjmuje wywołania, ale niczego nie rysuje.
Skrypty ze wstawianego `innerHTML` się nie wykonują (jak w standardzie), a z
`document.write` tak. Adresy `javascript:` w odnośnikach działają, a wpisane
w pasek adresu wykonują się na bieżącej stronie. Wywołanie metody, której nie
ma, kończy się błędem `TypeError: nazwa is not a function (it is undefined)`.

Shadow DOM jest pełny: korzeń cienia (`attachShadow` w trybie `open` i
`closed`, z `delegatesFocus`, `clonable`, `serializable` i
`slotAssignment: "manual"`) pokazuje się zamiast dzieci gospodarza, a sloty
pokazują przypisane do nich dzieci (po atrybucie `slot`, albo ręcznie przez
`slot.assign()`), a gdy nie ma żadnego, własną zawartość. Rysowanie, układ,
dziedziczenie stylów, `:hover` i `:focus-within` idą po drzewie spłaszczonym.
Arkusze drzewa cienia (`<style>`, `<link rel=stylesheet>` i
`adoptedStyleSheets`) działają tylko w nim, a arkusze dokumentu nie wchodzą do
środka; są `:host`, `:host()`, `:host-context()`, `::slotted()`, `::part()`
z `exportparts` i `:defined`, a kolejność kaskady między drzewami jest jak w
standardzie (zwykłe deklaracje drzewa zewnętrznego wygrywają, `!important`
wewnętrznego). Korzenie o tym samym zestawie arkuszy (np. setki elementów lit
jednego rodzaju) dzielą jeden zestaw reguł, parsowany raz. Parser zamienia
`<template shadowrootmode>` w korzeń cienia (deklaratywny Shadow DOM), tak
samo `setHTMLUnsafe`; `getHTML()` zapisuje korzenie jako takie szablony.
Zdarzenia idą przez sloty i gospodarzy: słuchacz poza drzewem cienia widzi
gospodarza jako `target` (także `relatedTarget`), zdarzenia bez `composed`
kończą się na korzeniu, a `composedPath()` ukrywa zamknięte drzewa. Są
`assignedNodes`/`assignedElements` (z `flatten`), `assignedSlot`,
zdarzenie `slotchange`, `getRootNode({composed})`, `activeElement` i
`elementFromPoint` widziane z dokumentu i z korzenia.

Strona otwarta z linku, formularza, skryptu albo jako ramka dostaje nagłówek
`Referer` i `document.referrer` jak w innych przeglądarkach
(`strict-origin-when-cross-origin`): w tym samym pochodzeniu pełny adres bez
fragmentu, do innego samo pochodzenie, z `https` do `http` nic; link z
`rel=noreferrer` go nie daje. Odtwarzacze osadzone YouTube bez tego pokazują
„Błąd 153”. Jest też Trusted Types (`trustedTypes.createPolicy`,
`TrustedHTML`, `TrustedScript`, `TrustedScriptURL`, `isHTML`, `emptyHTML`,
`getPropertyType` i inne); bez CSP, która ich wymaga, miejsca biorące tekst
biorą też te wartości.

Hosty `m.*` (np. `m.youtube.com`) dostają identyfikator przeglądarki
z Androida, więc serwują wersję mobilną. Mobilny YouTube działa: strona
główna, wyniki wyszukiwania, kanały z zakładkami, strona filmu z opisem,
komentarzami i odpowiedziami oraz okno zgody na ciasteczka. Filmów nie da się
odtworzyć: w miejscu odtwarzacza YouTube pokazuje własny komunikat, że
przeglądarka tego nie obsługuje. Do tych stron potrzeba 256 MiB RAM-u i KVM.
Obrazki tworzone przez `new Image()` poza dokumentem nie są pobierane.

Ograniczenia bezpieczeństwa: `window.open` działa tylko po kliknięciu lub
klawiszu użytkownika (inaczej konsola pokazuje ostrzeżenie o zablokowanym
oknie), strona z sieci nie może przejść do plików z dysku ani wczytać z nich
skryptu, a `alert`/`confirm`/`prompt` (okna z nazwą hosta w tytule) można
pokazać najwyżej 30 razy na stronę.

Sieć skryptów: `XMLHttpRequest` (asynchroniczny; `responseType` `text`,
`json`, `arraybuffer`, `blob` i `document`, nagłówki, `timeout`, `abort`,
zdarzenia postępu), `fetch` z `Headers`, `Request`, `Response` i
`AbortController`, adresy `data:`, `navigator.sendBeacon`, `document.cookie`,
`localStorage` (na dysku w `/GUI/STORAGE`, plik na pochodzenie strony) i
`sessionStorage` (dopóki okno jest otwarte), po 1 MiB na pochodzenie, potem
`QuotaExceededError`. Zapytania czekają w kolejce i idą do loadera po kolei,
przed obrazkami. Do innego pochodzenia obowiązuje CORS: przeglądarka wysyła
`Origin`, dla zapytań nieprostych najpierw `OPTIONS` (preflight), a odpowiedź
oddaje stronie tylko, gdy serwer zezwala (`Access-Control-Allow-Origin`, z
ciasteczkami także `-Allow-Credentials`); stronie nie pokazuje `Set-Cookie`
ani nagłówków, których serwer nie odsłonił. Strona z sieci nie czyta plików z
dysku, a strona z dysku czyta swoje pliki. Zabronionych nagłówków
(`Cookie`, `Host`, `Origin`, `Sec-*`…) strona nie ustawi. Synchroniczny
`XMLHttpRequest` kończy się `NetworkError`, a strumieni (`response.body`) nie
ma. Przejście na inną stronę przerywa bieżące pobieranie od razu.

Ramki `<iframe>` (do 8 na stronę) działają w osobnych procesach: każdą stronę
w ramce wczytuje, układa i wykonuje kolejna kopia przeglądarki
(`BROWSER.BIN -frame`) z własną pamięcią i limitem czasu skryptów. Jej okno
jest osadzone (`gui_embed`), więc strona-rodzic rysuje piksele ramki w jej
prostokącie i przekazuje jej mysz i klawisze. Skrypty ramki i rodzica nie
widzą nawzajem swoich obiektów; łączy je `postMessage` z kontrolą
`targetOrigin` i `event.origin`, `parent`, `top`, `frames[nazwa]` (też ramki
rodzeństwa) i `window.name`. Wiadomości przenoszą klon strukturalny (obiekty,
tablice, `Map`, `Set`, `Date`, `ArrayBuffer`, tablice typowane, `Blob`) i
porty `MessageChannel`, również przekazane dalej, do trzeciego okna.
Ciasteczka ramek trzyma okno główne, więc są wspólne. `Worker` (z tego samego
pochodzenia albo z adresu `blob:` utworzonego przez stronę, także z
`{ type: "module" }`) to też osobny proces, bez widocznego okna, z
`postMessage`, `importScripts` (w zwykłym Workerze) i `terminate`. Ramki i Workery kończą się razem ze stroną
albo z oknem, także gdy proces okna zostanie zabity. W czasie długiego skryptu
okno nadal odpowiada na wiadomości ramek, a komunikaty konsoli ramek trafiają
do konsoli okna z nazwą hosta. Jest też `crypto.subtle.digest` (SHA-1,
SHA-256, SHA-384, SHA-512), a CSS `pointer-events: none` przepuszcza
kliknięcia do elementu pod spodem.

Strona Google `/sorry` pokazuje pole reCAPTCHA, a kliknięcie uruchamia jego
ramki i Workera; w czasie ładowania kręci się jego kółko z animacji CSS.
CAPTCHA rozwiązuje człowiek, przeglądarka tego nie automatyzuje. Interpreter jest jednak wolniejszy od przeglądarek z JIT, a
reCAPTCHA ma 15-sekundowe limity na wymianę wiadomości, więc może zgłosić
„reCAPTCHA Timeout”, a Google może też odmówić z innych powodów. Do tych
stron warto uruchamiać QEMU z 256 MiB RAM-u (`-m 256M`) i z KVM: skrypt
reCAPTCHA w Workerze nie skompiluje się przy 128 MiB.

Strony chronione przez Anubis (np. Invidious) też się otwierają. Moduł
Anubisa liczy dowód pracy (SHA-256) w Workerze z adresu `blob:`, pod KVM
z prędkością ok. 1 kH/s, a pasek postępu pokazuje szansę na wynik. Zależnie
od trudności i szczęścia po kilkudziesięciu sekundach do kilku minut
przechodzi do właściwej strony.

`console.log`, `info`, `warn`, `error`, `debug` i `trace` (z `%s`, `%d`, `%i`,
`%f`, `%o`, `%O`) piszą do konsoli strony w formacie Node.js; nieobsłużone
błędy i odrzucone obietnice też tam trafiają. Pasek stanu po wczytaniu podaje
liczbę błędów, a `about:console` (menu, Console) pokazuje ostatnie 200
komunikatów ostatniej strony, ostrzeżenia na żółto, błędy na czerwono.
JavaScript wyłącza i włącza menu (JavaScript) albo `scripts=` w
`/GUI/BROWSER.CFG`; przy wyłączonych skryptach widać zawartość `<noscript>`,
a przy włączonych jest ona surowym tekstem jak w standardzie HTML, a
`@media (scripting: enabled)` pasuje.

Uproszczenia silnika: bezpośredni `eval` w funkcji trybu nieścisłego trzyma
swoje `var` dla siebie; `normalize()` zwraca tekst bez zmian; `localeCompare`
i `toLocale*` znają tylko angielski (en-US); właściwość Script w `\p{...}`
pochodzi z nazw znaków, więc obejmuje litery popularnych pism, nie każdy znak;
`Function.prototype.toString` funkcji z `new Function` zaczyna się od
`function anonymous`; nie ma `Atomics`, `Intl` ani `Float16Array`; zegar
systemu chodzi w czasie lokalnym, więc `Date` widzi go jako UTC i nie zna nazwy
strefy.

| Klawisz | Działanie |
| --- | --- |
| Ctrl+L, F6 | Pasek adresu (zwinięty najpierw się rozwija); Enter otwiera adres, Esc wraca do strony |
| Alt+Left (Backspace), Alt+Right, Alt+Home | Wstecz, dalej, strona domowa |
| F5, Ctrl+R / Esc | Wczytaj ponownie / przerwij wczytywanie |
| Ctrl+F, F3 | Szukanie na stronie, następne trafienie |
| Ctrl++, Ctrl+−, Ctrl+0 | Powiększenie 30–300% i powrót do 100% |
| Ctrl+N, Ctrl+O | Nowe okno, otwarcie pliku z dysku |
| Ctrl+T, Ctrl+W, Ctrl+Tab (Shift+Ctrl+Tab) | Nowa karta, zamknięcie karty, następna (poprzednia) karta |
| Ctrl+D | Dodanie albo usunięcie zakładki bieżącej strony |
| Ctrl+B, Ctrl+H, Ctrl+J | Zakładki, historia, pobrane pliki |
| Strzałki, PgUp, PgDn, spacja (Shift+spacja w górę), Home, End | Przewijanie strony |

Menu pod prawym przyciskiem ma Back, Forward, Reload, otwarcie i kopiowanie
odnośnika, kopiowanie adresu strony i Find. Menu na końcu paska narzędzi
dokłada powiększenie, font szeryfowy dla stron bez własnego fontu, wyłączenie
stylów stron, wyłączenie JavaScriptu, konsolę skryptów i ustawienie bieżącej
strony jako domowej, a także stronę domową (Home page), karty, zakładki,
historię i pobrane pliki.

Karty: rząd szklanych kapsułek kart pojawia się pod paskiem adresu, gdy są co
najmniej dwie (bieżąca ma odcień akcentu). Kliknięcie wybiera kartę, `×` ją
zamyka, `+` otwiera nową, a środkowy przycisk na odnośniku
otwiera go w karcie w tle (do 12 kart, potem w nowym oknie). Karta w tle
pamięta tylko swoje adresy i przewinięcie, a strona wczytuje się na nowo po
jej wybraniu, więc karty w tle nie zajmują pamięci. Zakładki, historia (z
datą) i lista pobranych plików to strony `about:bookmarks`, `about:history` i
`about:downloads`, tworzone z plików `BRMARKS.TXT`, `BRHIST.TXT` i
`BRDOWN.TXT`. Przy kontach leżą one w folderze domowym (`HOME`), bez kont w
`/GUI`. Odpowiedzi, których przeglądarka nie pokazuje (inny typ niż tekst,
HTML i obrazy, albo `Content-Disposition: attachment`), pobiera okno
[Pobieranie](pulpit.md#pobieranie). Gdy nie da się go uruchomić, przeglądarka zapisuje je sama do
`DOWNLOADS` w folderze domowym (bez kont `/DOWNLOADS`) i dopisuje do `about:downloads`.

Ustawienia są w `/GUI/BROWSER.CFG`:

```
home=about:start                                        # strona domowa
search=https://en.wikipedia.org/w/index.php?search=     # początek adresu wyszukiwania
zoom=100                                                # powiększenie w procentach
font=sans                                               # sans albo serif
styles=yes                                              # no: bez stylów stron
scripts=yes                                             # no: bez JavaScriptu
```

Dane przeglądarki są plikami na dysku, nie w kodzie. W `/GUI/Web` leżą:
`DEFAULT.CSS` (domyślny wygląd elementów HTML), `ENTITIES.TXT` (encje,
generowane przy budowaniu z danych Pythona), `UNICODE.DAT` (tablice Unicode
silnika JavaScript: wielkość liter, identyfikatory i właściwości `\p{...}`,
też z danych Pythona), `COLORS.TXT` (nazwane kolory),
`FONTS.TXT` (które nazwy fontów to serif, sans i mono), `CHARSETS.TXT`
(kodowania jednobajtowe), `START.HTM` (strona startowa), `ERROR.HTM` (strona
błędu z `$ADDRESS` i `$MESSAGE`) i `PICTURE.HTM` (strona samego obrazka z `$NAME`,
`$WIDTH` i `$HEIGHT`; obrazek trafia do pierwszego `img`). Fonty Noto są w `/GUI/Fonts` razem z ich
licencją SIL Open Font License (`OFL.TXT`). Znaki chińskie, japońskie i koreańskie, których Noto
nie ma, przeglądarka bierze z `CJK.TTF` (Droid Sans Fallback, licencja w `APACHE.TXT`),
czytanego dopiero przy pierwszym takim znaku; ma jedną grubość, więc pogrubiony tekst CJK
wygląda jak zwykły. `EMOJI.DAT` (6 MB) to obrazki Noto Color Emoji
zmniejszone o połowę (64 px wysokości) przez `tools/make_emoji.py`; przeglądarka wczytuje go
przy pierwszym emoji na stronie. Znak, który ma też zwykły font (cyfra, `#`, `©`, `®`), jest
rysowany jako emoji tylko z U+FE0F albo w sekwencji.

Tekst na pulpicie jest w UTF-8 i ma wygładzoną czcionkę Inter 13 pikseli (font zrobiony
dla ekranów i interfejsów) z własną szerokością każdej litery, a pogrubiony tekst (nagłówki,
cyfry Sapera) Inter SemiBold; wysokość wiersza zostaje 16 pikseli. Terminal, okna konsoli,
Notatnik, Viewer i Hex Viewer piszą w kolumnach wygładzoną czcionką JetBrains Mono w
komórkach 8x16. Znaki, których Inter i JetBrains Mono nie mają, pochodzą z Noto Sans i Noto
Sans Mono. Linie i bloki ramek (U+2500–U+259F) oraz znaki sterujące rysuje
czcionka VGA, tak samo bajt, który nie jest UTF-8 (znak CP437). Emoji są kolorowymi
obrazkami 16x16, tak jak znaki chińskie, japońskie i koreańskie (Droid Sans Fallback w
komórkach 16x16, 16 odcieni). Duży tekst (powiększenie Notatnika, 2048, zegar na pulpicie,
tekst w Paint) ma litery łacińskie (z polskimi), greckie, cyrylicę i popularne znaki
wyrenderowane z góry w powiększeniach 2×–5× z Intera i JetBrains Mono, a pozostałe znaki
są powiększane z wygładzaniem, więc nie widać pikseli. Wszystko to jest w
`/GUI/Fonts/GLYPHS.DAT` (13,8 MB, robi go
`tools/make_glyphs.c`), który kompozytor trzyma w pamięci współdzielonej tylko do odczytu
dla każdego programu. Kursor w polach, Notatniku i Terminalu przeskakuje całe znaki, a
Backspace usuwa całe emoji (także sekwencje i flagi). Win+. otwiera panel emoji: grupy i
kolejność z Unicode, szukanie po angielskich nazwach i ostatnio użyte (`/GUI/EMOJI.CFG`);
wybrany emoji trafia do okna, które miało klawiaturę — pola dialogów, Notatnika,
Terminala i pól stron w przeglądarce (ze zdarzeniem `input`). Tryb tekstowy pozostaje w
ASCII/CP437.

`apps/lib` ma też dekoder wideo H.264 (`h264.c`, `h264_mb.c`, `h264_pred.c`,
`h264_tables.c`: profile Baseline i Main oraz High bez transformaty 8x8, CAVLC i CABAC,
ramki P i B, ważona predykcja, do 16 referencji) i czytnik plików MP4 (`mp4.c`: ścieżki,
próbki całego pliku i fragmentów `moof`, konfiguracja H.264 i AAC). `make check` porównuje
każdą klatkę z ffmpeg na klipach z libx264 (`tools/check_video.sh`, `tools/test_h264.c`).
Klip `denom7` pilnuje błędu, który dawał zielone i ciemne bloki w dłuższych filmach: przy
mianowniku wag 2^7 domyślna waga 128 referencji bez własnych wag mieściła się w 8 bitach jako
−128 (wagi są teraz 16-bitowe).
Tablice CABAC, CAVLC i filtra są wzięte z openh264 (licencja BSD).

Dźwięk AAC dekoduje `apps/lib/aac.c` (z `aac_tables.c`): profil AAC-LC (mp4a.40.2, z
HE-AAC brany jest rdzeń LC przy połowie częstotliwości), mono i stereo, wszystkie
częstotliwości od 7350 do 96000 Hz, krótkie okna, okna sinusowe i KBD, M/S i intensity
stereo, PNS, TNS i impulsy. Liczy tylko na liczbach całkowitych (widmo w Q4, IMDCT przez
FFT, które połowi wartości w każdym kroku). `make check` porównuje go z dekoderem ffmpeg
na dźwięku z jego kodera AAC (`tools/check_audio.sh`, `tools/test_aac.c`): stosunek
sygnału do szumu wynosi 81–92 dB. Książki kodowe Huffmana i pasma współczynników skali
(dane normy ISO/IEC 14496-3) są odczytane z tablic dekodera AAC PacketVideo z Android Open
Source Project (licencja Apache 2.0); okna, obroty IMDCT i współczynniki TNS są policzone.

Przeglądarka odtwarza `<video>` z plikami MP4 (H.264; do 4 filmów na stronę), także na stronie
bez żadnego skryptu: filmy obsługuje DOM.JS, więc strona z `<video>` albo `<audio>` dostaje
silnik skryptów (gdy skrypty są włączone), jak strona z atrybutami `onclick`. Każdy film ma
osobny proces `/GUI/Media.bin`, który dostaje dane pliku przez pamięć współdzieloną,
dekoduje je i oddaje gotowe klatki w pierścieniu we wspólnej pamięci; przeglądarka trzyma
zegar, pokazuje klatkę na bieżący czas (z zachowaniem proporcji w polu elementu) i
sprawdza każdą liczbę, którą czyta z pierścienia. Uszkodzony plik może więc zakończyć
tylko proces filmu. Skrypty mają `play()`, `pause()`, `currentTime` (przewijanie),
`duration`, `paused`, `ended`, `loop`, `autoplay`, `readyState`, `buffered`,
`videoWidth`/`videoHeight`, `canPlayType`, `error` (`MediaError`) i zdarzenia
`loadstart`, `loadedmetadata`, `loadeddata`, `canplay`, `play`, `playing`, `waiting`,
`timeupdate`, `seeking`, `seeked`, `pause`, `ended` i `error`; wybierany jest `src` albo
pierwszy pasujący `<source>`. Atrybut `controls` rysuje pasek: klik w obraz włącza i
zatrzymuje film, klik w pasek przewija. W QEMU z KVM film 854x480 przy 30 klatkach na
sekundę idzie w czasie rzeczywistym. Proces filmu dekoduje też ścieżkę AAC i gra ją przez
sterownik dźwięku (program „Browser” w ustawieniach głośności); zegar filmu idzie wtedy za
dźwiękiem, czyli za tym, co już usłyszał słuchacz, a gdy dźwięku brak, czeka. `volume` i
`muted` elementu działają. `<audio>` gra pliki M4A/MP4 z AAC-LC i WAV (PCM 8, 16 i 24 bity,
mono albo stereo, 8–48 kHz); MP3 i Ogg nie są obsługiwane. Bez `controls` element jest
niewidoczny, z nim rysuje pasek, w który klik przewija. Bez sterownika dźwięku filmy idą
dalej według zegara systemu, a `<audio>` kończy się od razu.

Media Source Extensions działają tak, jak używa ich YouTube: `MediaSource` (także jako
`srcObject` i przez `URL.createObjectURL`), `isTypeSupported` (MP4 z H.264 Baseline/Main
i AAC-LC; WebM, VP9 i H.264 High są zgłaszane jako nieobsługiwane, więc strony wybierają
H.264), do dwóch `SourceBuffer` (obraz i dźwięk) z `appendBuffer`, `remove`, `abort`,
`timestampOffset`, `changeType`, `buffered` i zdarzeniami `updatestart`/`update`/`updateend`,
oraz `duration` i `endOfStream`. Segmenty fMP4 (`moof` + `mdat`) zastępują próbki, na które
nachodzą, a nowy segment inicjujący w trakcie (zmiana jakości) zmienia rozdzielczość od
swojej klatki kluczowej. Przewinięcie poza bufor czeka (`waiting`) na dane strony.

Proces filmu dekoduje najpierw dźwięk, tyle, ile mieści pierścień sterownika (2 sekundy), a
dopiero potem następną klatkę obrazu; klatka, która przyszła ponad 60 ms po usłyszanym już
dźwięku, nie jest przeliczana na RGB, tylko liczona jako zgubiona, jak w innych
przeglądarkach. Dźwięk się więc nie urywa, gdy obraz nie nadąża, a
`getVideoPlaybackQuality()` (`VideoPlaybackQuality`) podaje prawdziwe liczby klatek
zdekodowanych i zgubionych; YouTube na ich podstawie sam obniża jakość. Jest też
`navigator.mediaCapabilities` (`decodingInfo`, `encodingInfo`): `supported` jak
`isTypeSupported`, `smooth` do 854x480 przy 30 klatkach na sekundę, `powerEfficient`
nigdy (dekoder działa w procesorze). YouTube po 20–60 sekundach zwykle przestaje wysyłać
dane (StreamProtectionStatus 3, „wymagana atestacja”), mimo że skrypt BotGuard działa
bez błędów i token PO jest dołączany: to decyzja serwera Google, której przeglądarka nie
obchodzi.
