# Fuzzing i kontrole

Parsery, które czytają dane z zewnątrz, są budowane także na komputer budujący
i sprawdzane fuzzingiem (`tools/fuzz/`, opis w `tools/fuzz/README.TXT`). Każdy
cel to ten sam kod co w systemie, z małymi zaślepkami reszty jądra albo
programu:

| Cel | Co sprawdza |
| --- | --- |
| `fuzz_picture` | PNG, JPEG, GIF i WebP (`apps/lib/picture.c`, `webp.c`), także zmniejszanie obrazu |
| `fuzz_h264` | H.264 jako strumień Annex B i w pudełkach MP4 (`moov`, `moof`) |
| `fuzz_elf` | sprawdzenia programu ELF przez loader jądra (`elf.h`) i odczyt nazwy i ikony (`elf_info.c`) |
| `fuzz_js` | silnik JavaScriptu: skrypt z limitem 32 MiB pamięci i 200 ms czasu, potem zadania obietnic |
| `fuzz_html` | parser HTML, arkusze CSS, nadawanie stylów, selektory i zapytania `@media` |
| `fuzz_fs` | sterowniki FAT12/16/32, exFAT i ext4 jądra na dysku 64 MiB w pamięci: `fsck` z naprawą, montowanie, czytanie wszystkich plików, zapis, przenoszenie i usuwanie |
| `fuzz_tls` | rekordy i uzgadnianie TLS 1.3 (wejście jako odpowiedź serwera) oraz łańcuchy X.509 z kotwicami z `ROOTS.PEM` |
| `fuzz_aml` | interpreter AML jądra: wczytanie tablicy i wykonanie jej metod |
| `fuzz_font` | czcionki TrueType, które strony przynoszą przez `@font-face` (`apps/lib/truetype.c`): metryki, znaki z `cmap` w formacie 4 i 12, kontury proste i złożone w dwóch rozmiarach |
| `fuzz_audio` | MP3 (z tagiem ID3, MPEG-1, 2 i 2.5) oraz AAC w ramkach ADTS (`apps/lib/mp3.c`, `aac.c`) |

`make fuzz` buduje je `clang`-iem z libFuzzerem, AddressSanitizerem i UBSan i
uruchamia każdy na `FUZZ_TIME` sekund (domyślnie 60), zaczynając od ziaren z
`tools/fuzz/make_seeds.py` (obrazy z Pillow, systemy plików z `mkfs_image`,
programy testowe, tablice ACPI, certyfikaty z `ROOTS.PEM`, czcionka Inter) i wejść
regresyjnych z `tools/fuzz/regress/`. Wejście, na którym cel się wywraca,
zostaje w `build/fuzz/crash-CEL-*`. `make check` buduje te same cele zwykłym
kompilatorem (GCC) z sanitizerami i własnym `main` (`tools/fuzz/standalone.c`)
i puszcza je na wszystkich ziarnach i wejściach regresyjnych oraz 300 losowo
zmienionych wejściach (stałe ziarno losowania, więc wynik się powtarza).

Błędy znalezione fuzzingiem i naprawione (wejścia w `tools/fuzz/regress/`):

- WebP: przy błędzie kanału alfa dekoder nie zwalniał pikseli całego obrazu
  (wyciek przy każdym takim pliku).
- H.264: predykcja wewnątrz klatki czytała piksele nad obrazem (poza buforem),
  gdy strumień wybierał tryb wymagający sąsiada, którego nie ma; blok
  dostaje wtedy wartość 128, jak w specyfikacji dla braku sąsiadów.
- H.264: przesunięcia w lewo liczb ujemnych przy odwrotnej kwantyzacji i w
  filtrze deblokującym (zachowanie niezdefiniowane w C, część zdarzała się
  także w zwykłych filmach); teraz mnożenie.
- JavaScript: błąd składni wewnątrz nazwy `#prywatnej`, identyfikatora z
  `\u`, napisu lub szablonu zostawiał niezwolniony bufor leksera.
- CSS: liczby w arkuszach (`parse_thousandths`) przepełniały `int32` przy
  wielu cyfrach (np. `width: 44444444px`), a bardzo długi wykładnik (`1e999…`)
  mógł kręcić pętlę miliardy razy; liczby powyżej 1999999 są teraz obcinane.
  To samo przepełnienie było w `:nth-child(an+b)` i `<font size>`.
- CSS: niedomknięty napis w selektorze atrybutu albo `:lang()` (np. `[a="]`)
  dawał długość −1, a skopiowanie wartości czytało 4 GiB poza bufor; długość
  wnętrza napisu liczy teraz `string_inside`, a urwany napis jest pusty.
- TrueType: wyszukiwanie binarne w `cmap` formatu 12 brało liczbę grup z pliku;
  przy liczbie bliskiej 2^32 suma `low + high` się przekręcała i pętla mogła się
  nie kończyć (czcionka z `@font-face` zawieszała kartę). Liczba grup jest teraz
  ograniczona do tego, co mieści się w pliku, a środek liczony bez przepełnienia.

`make check` uruchamia też `tools/check_consistency.py`: każde polecenie
kompilacji C, jakie wykonałyby `make`, `make check`, `make smoke` i `make fuzz`
(odczytane przez `make -n -B`, bez budowania), musi mieć `-Wall -Wextra
-Werror`, jądro także `-mgeneral-regs-only` i `-mno-red-zone`, a programy
`-mno-red-zone`. Narzędzia gospodarza (`make_glyphs`, testy dekoderów,
`mkfs_image`) też budują się teraz z `-Werror`. Skrypt porównuje README,
`docs/SDK.TXT` i teksty `help` z kodem tam, gdzie to łatwo sprawdzić: wersję
API programów, ustawienia `BOOT.CFG` czytane przez jądro, listę poleceń, cele
`make` i cele fuzzingu. Na początku sam sprawdza, że wykrywa celowo
wprowadzone błędy (`--self-test`).

CI (`.github/workflows/ci.yml`, GitHub Actions) w kontenerze `archlinux:base-devel`
instaluje potrzebne paczki i uruchamia `make check` i `make smoke`, a osobne zadanie
`make fuzz` z `FUZZ_TIME=120`; po błędzie zachowuje logi i wejścia, które go wywołały.
QEMU używa KVM, gdy maszyna CI daje `/dev/kvm`, a bez niego emuluje procesor,
co jest wolniejsze. Plik CI nie był jeszcze uruchomiony na GitHubie (zmiany
nie zostały wypchnięte); sprawdzono lokalnie jego składnię i te same polecenia
`make`.
