# Programy `.bin` i ELF

## Programy `.bin`

Format `SYB4` obsługuje 64-bitowe programy C i ASM, sekcję BSS oraz kontrolę
adresu ładowania. Jądro ładuje program pod adres z nagłówka: powłokę pod
`0x700000`, a polecenia i programy pulpitu pod `0x400000`. Dzięki temu powłoka
może uruchomić kolejną powłokę. Starsze, 32-bitowe `SYB1`–`SYB3` są odrzucane.
Obraz programu w pamięci razem z BSS (a więc i sam plik) ma najwyżej 2 MiB,
a okno programu łącznie ze stosem — 3 MiB. Jądro czyta plik od razu do stron
nowego procesu, bez bufora pośredniego, z zablokowanym systemem plików, więc
plik nie może się zmienić w połowie ładowania. Większe dane, np. obrazy, programy trzymają
w pamięci współdzielonej. Nagłówek `SYB4` zawiera:

| Offset | Zawartość |
| --- | --- |
| 0 | ASCII `SYB4` |
| 4 | `uint32_t` wersja (`4`) |
| 8 | `uint32_t` offset punktu wejścia |
| 12 | `uint32_t` rozmiar pliku |
| 16 | `uint32_t` rozmiar obrazu w pamięci (z BSS) |
| 20 | `uint32_t` wymagany adres ładowania |

Za nagłówkiem, od offsetu 24, może leżeć blok `SYAI` z
[app_info.h](../src/include/app_info.h): flagi, nazwa programu (do 23 znaków) i
ikona 32×32 zapisana znakami z paletą do 16 kolorów. Pulpit pokazuje tę nazwę
i ikonę; plik bez bloku dostaje nazwę pliku i ikonę domyślną. Flaga
`APP_INFO_WINDOW` oznacza program, który sam otwiera okna. Inne programy SYB4
uruchomione z pulpitu działają w oknie konsoli `/GUI/Core/Console.bin`;
`APP_INFO_CLOSE` zamyka je po zakończeniu programu, a bez tej flagi okno
zostaje z dopiskiem `(ended)`, aż użytkownik je zamknie. W C blok tworzy makro `APP_INFO` z
[gui.h](../apps/gui/lib/gui.h), a [app.ld](../apps/app.ld) sprawdza, czy trafił pod
offset 24.

Program C używa funkcji `app_start()` z [user_api.c](../apps/user_api.c), która
przekazuje do `app_entry(const app_api_t *)` API wersji `11` z
[app.h](../src/include/app.h). ASM może bezpośrednio wywoływać `int 0x80`, jak w
[hello.asm](../apps/tests/hello.asm) (`BITS 64`).

Wersja 5 dodaje grafikę, wejście i czas:

| Funkcja API | Działanie |
| --- | --- |
| `video_open(width, height, &info)` | Tylko dla programów `kl`: włącza tryb 32-bitowy i udostępnia pamięć karty od adresu `info.framebuffer`. `info.size` obejmuje widoczną stronę i zapasową pamięć karty. Programy Ring 3 rysują w oknach pulpitu (wersja 8) |
| `video_close()` | Wraca do trybu tekstowego. Jądro robi to też samo, gdy program, który włączył grafikę, kończy pracę lub zostaje zatrzymany po błędzie |
| `video_font(glyphs)` | Kopiuje font VGA 8×16 (4096 bajtów) zapisany przy starcie jądra |
| `input_poll(&event)` | Zwraca jedno zdarzenie: klawisz (ASCII albo `KEY_*` z [input.h](../src/include/input.h)) lub stan myszy (pozycja w pikselach, przyciski, kółko). W czasie pracy pulpitu program dostaje tylko klawisze wpisane w jego okno konsoli |
| `milliseconds()` | Czas od startu w milisekundach, z licznika cykli procesora skalibrowanego zegarem PIT (albo HPET) |
| `rtc_read(&time)` | Data i godzina z zegara RTC |

Odpowiadają im wywołania `int 0x80` od `SYS_VIDEO_OPEN` do `SYS_RTC_READ` z
[syscall.h](../src/include/syscall.h). Mysz działa tylko w trybie graficznym.
Pamięć karty jest mapowana tylko do procesu, który włączył tryb graficzny, i
tylko do jego zamknięcia.

Wersja 6 dodaje procesy (wywołania od `SYS_SPAWN` do `SYS_EXPORT`, typy w
[process_api.h](../src/include/process_api.h)):

| Funkcja API | Działanie |
| --- | --- |
| `spawn(path, args, flags)` | Uruchamia program obok wywołującego i zwraca jego PID albo ujemny kod błędu. `SPAWN_DETACHED` oznacza proces, na który nikt nie czeka; jądro zwalnia go samo |
| `wait(pid, &code)` | Czeka na zakończenie procesu potomnego (`pid` ≤ 0: dowolnego) i zwraca jego PID oraz kod wyjścia |
| `kill(pid)` | Zatrzymuje proces i jego potomków, jeśli pozwalają na to uprawnienia |
| `get_pid()`, `process_next(after, &info)` | Własny PID i kolejne wpisy listy procesów |
| `sleep(ms)`, `yield()` | Uśpienie procesu i oddanie procesora |
| `memory_info(&info)` | Całkowita i wolna pamięć oraz liczba procesów |
| `export_state()` | Po zakończeniu oddaje katalog i zmienne programowi, który uruchomił proces i na niego czeka |

`run_program()` uruchamia program jako proces potomny i czeka na niego. Programy
`level` i `mount` nie dają się uruchomić przez `spawn()`. Z flagą
`SPAWN_NOTIFY` rodzic dostaje wiadomość `KERNEL_MSG_CHILD`, gdy proces potomny
się kończy; kod wyjścia nadal odbiera przez `wait`.

Wersja 8 zastępuje okna jądra z wersji 7 wiadomościami, pamięcią współdzieloną,
pseudoterminalami i kompozytorem w Ring 3 (wywołania od `SYS_MSG_SEND` do
`SYS_DISPLAY_PRESENT`, typy w [gui_api.h](../src/include/gui_api.h)):

| Funkcja API | Działanie |
| --- | --- |
| `msg_send(pid, data, size)` | Wysyła procesowi wiadomość do 2048 bajtów (mieści ścieżkę 1023 bajtów); odbiorca dostaje PID nadawcy |
| `msg_receive(buffer, capacity, &sender, timeout_ms)` | Czeka na wiadomość (`MSG_WAIT`: bez limitu). Nadawca 0 to jądro: wejście dla kompozytora (nieodebrany ruch myszy zastępuje poprzedni ruch, ale nie naciśnięcie ani zwolnienie przycisku), koniec procesu potomnego, tekst pseudoterminala |
| `shm_create(size, peer, &address)` | Tworzy obiekt pamięci współdzielonej do 16 MiB i mapuje go u siebie; `peer` to jedyny inny proces, który może go zmapować (0: obiekt prywatny) |
| `shm_map(id, &address, &size)`, `shm_unmap(id)` | Mapuje obiekt udostępniony temu procesowi i usuwa własne mapowanie |
| `pty_open()`, `pty_read(id, ...)`, `pty_input(id, keys, count)` | Pseudoterminal: proces, który go otworzył, i jego programy potomne piszą do niego; właściciel czyta ten tekst i przekazuje im klawisze |
| `display_open(width, height)`, `display_present(shm, rects, count)` | Tylko kompozytor `/GUI/Core/Compositor.bin`: ustawia tryb ekranu i kopiuje prostokąty swojego obrazu na ekran |
| `gui_start()`, `gui_stop()`, `gui_end()`, `gui_info(&info)` | Start i koniec sesji (tylko `/GUI/Desktop.bin` i `/GUI/Core`) oraz jej stan |
| `read_at(path, offset, buffer, capacity, &count)` | Odczyt części pliku od podanego miejsca; bufor może leżeć w pamięci współdzielonej |

Wersja 9 dodaje `process_stats(pid, &stats)` (`SYS_PROCESS_STATS`, typ
`process_stats_t` w [process_api.h](../src/include/process_api.h)): pamięć, czas
procesora, chwilę startu, liczbę przydziałów procesora i stron dostanych przy
pierwszym użyciu, odczyty i zapisy dysku, wiadomości czekające w skrzynce i wiek
najstarszej z nich. Dane może odczytać każdy program, tak jak listę `ps`;
zmienne środowiskowe zostają prywatne. Dodaje też `brk(end)` (`SYS_BRK`) dla
sterty programów ELF (opis niżej), `kill_one(pid)` (`SYS_KILL_ONE`), które
zatrzymuje sam proces na zasadach `kill`, a uruchomione przez niego programy
działają dalej, `set_priority(pid, priority)` (`SYS_PRIORITY`) i
`system_stats(&stats)` (`SYS_SYSTEM_STATS`, typ `system_stats_t`): czas od
startu, czas pracy procesora, przełączenia, strony dostane przy pierwszym
użyciu, odczyty i zapisy dysku, pamięć i liczbę procesów.

Wersja 10 dodaje sterowniki (typy w [driver_api.h](../src/include/driver_api.h)).
`driver_info(index, &info)` (`SYS_DRIVER_INFO`) opisuje sterownik z
`DRIVERS.CFG`. `driver_control(name, action, args)` (`SYS_DRIVER_CONTROL`)
uruchamia, zatrzymuje i restartuje sterownik, ale tylko dla polecenia `driver`
wpisanego w powłoce systemowej. `irq_enable(irq)` (`SYS_IRQ_ENABLE`),
`driver_publish(kind, data, size)` (`SYS_DRIVER_PUBLISH`) i
`driver_device(request, a, b, result)` (`SYS_DRIVER_DEVICE`) są tylko dla
sterowników: pierwsze odblokowuje ich przerwanie, drugie przekazuje jądru dane
urządzenia (czas od roli `CLOCK`, klawisze i ruchy myszy od roli `INPUT`),
trzecie wykonuje sprawdzone polecenie na urządzeniu, którego sterownik nie
dostaje wprost. Rola `NETWORK` dostaje polecenia karty `DRIVER_DEVICE_NIC_*`, a
`driver_info` podaje też kartę PCI (`pci_vendor`, `pci_device`); programy
zbudowane przed tymi polami dostają strukturę bez nich. Wersja 12 dodaje
`device_info(index, &info)` (`SYS_DEVICE_INFO`): urządzenia PCI, potem dyski,
z nazwą sterownika z `DRIVERS.CFG`, który je obsługuje; `driver_control`
przyjmuje też `DRIVER_AUTOSTART` i `DRIVER_MANUAL`, a oprócz polecenia
`driver` może go używać Drivers. Programy rozmawiają ze
stosem sieciowym zwykłymi wiadomościami (`msg_send` do PID sterownika z rolą
`NETWORK`, typy w [net_api.h](../src/include/net_api.h));
[apps/net/client.c](../apps/net/client.c) robi to za program w C, także dla
połączeń TCP (`net_tcp_open`, `net_tcp_send`, `net_tcp_receive`,
`net_tcp_close`), dla IPv6 (`net_resolve6`, `net_tcp_open6`, a najprościej
`net_tcp_connect` z nazwą; opis w [docs/SDK.TXT](SDK.TXT)), a [apps/net/http.c](../apps/net/http.c) pobiera adresy HTTP i
HTTPS w programach ELF; sesja (`http_session_fetch`) trzyma połączenie otwarte
między prośbami do tego samego serwera. Stos ma 48 połączeń TCP na cały system
(po 8 na program) i 16 jednoczesnych zapytań DNS; gdy wszystkie są zajęte,
odpowiada `NET_BUSY`, a przeglądarka zamyka wtedy swoje bezczynne połączenia
i ponawia prośbę do 8 razy co 250 ms.

Wersja 11 dodaje `random(buffer, size)` (`SYS_RANDOM`): losowe bajty na klucze,
np. TLS. Jądro zapisuje w puli SHA-256 chwilę każdego przerwania (licznik TSC),
a każde żądanie miesza pulę z poprzednim kluczem w klucz strumienia ChaCha20,
który daje bajty i następny klucz, więc z późniejszego stanu nie da się odtworzyć
wcześniejszych bajtów. Jedno wywołanie systemowe wypełnia do 256 bajtów;
biblioteka dzieli większe prośby sama. Z tych bajtów biorą się też porty,
identyfikatory DNS i numery sekwencyjne TCP stosu sieciowego.

Programy nie widzą pamięci karty. Ekran składa kompozytor
`/GUI/Core/Compositor.bin`, zwykły proces Ring 3: każde okno to obiekt pamięci
współdzielonej, który program tworzy dla kompozytora, a kompozytor składa okna
we własnym obrazie i zgłasza jądru zmienione prostokąty. Jądro wysyła
kompozytorowi zdarzenia klawiatury i myszy, a ten przekazuje je programowi,
którego okno ma fokus. Protokół wiadomości opisuje
[protocol.h](../apps/gui/lib/protocol.h). Biblioteka [apps/gui/lib](../apps/gui/lib)
daje okna, rysowanie, widżety, menu, okna dialogowe, obrazy, ustawienia,
skróty `.LNK` i listę programów.

Obrazy to BMP (24 i 32 bity, bez kompresji), a w programach, które pokazują
obrazy (Viewer, Files, Paint, Settings, tło, kompozytor i ekrany logowania), także
PNG, JPEG (również progresywny), GIF (pierwsza klatka) i WebP. Te programy mają
dołączone dekodery przeglądarki ([apps/lib/picture.c](../apps/lib/picture.c)); ponieważ
programy pulpitu nie mają własnej sterty, dekodery biorą pamięć z pamięci
współdzielonej ([picture_heap.c](../apps/gui/lib/picture_heap.c)) i oddają ją po
każdym obrazie (`tools/test_picture_heap.c` w `make check` dekoduje tak ziarna
fuzzera i sprawdza, że po obrazie nie zostaje żaden blok). Przezroczyste miejsca
leżą na jasnej szachownicy, a obraz może mieć do 4 mln pikseli i boki do 4096.

## Programy ELF

Jądro uruchamia też statyczne 64-bitowe pliki wykonywalne ELF (x86-64,
`ET_EXEC`), np. zbudowane zwykłym `ld -m elf_x86_64 -static`. Rodzaj programu
rozpoznaje po zawartości (`0x7F ELF` albo `SYB`), nie po rozszerzeniu, więc
powłoka uruchamia każde słowo zawierające `/` lub `.` jako ścieżkę, a pulpit
otwiera taki plik jak program. Programy ELF działają zawsze w Ring 3 (`level
PLIK kl` odmawia), w trybie tekstowym i na pulpicie, i nie mają limitu 2 MiB.

Pamięć programu ELF:

| Obszar | Adresy |
| --- | --- |
| Segmenty `PT_LOAD` | od `0x00400000` do `0x2FEF8000`; prawa stron według flag segmentu: kod (`PF_X`) tylko do odczytu i wykonania, dane (`PF_W`) bez wykonania; zapis do kodu kończy program |
| Sterta | od końca ostatniego segmentu (z ASLR o losowe 0–16 MiB dalej), rośnie przez `brk(end)` do 384 MiB; obniżenie oddaje strony, a `discard(address, size)` (`SYS_DISCARD`, API w wersji 21) oddaje całe strony w środku, które po dotknięciu wracają wyzerowane (`heap_give_back` w `apps/lib/heap.c` dla wolnych bloków od 64 KiB); bez prawa wykonania |
| Stos | 1 MiB pod `0x30000000` (z ASLR losowo do 64 MiB niżej), strony przy pierwszym użyciu; niżej 32 KiB stron ochronnych (`Stack overflow`); bez prawa wykonania |

Gdy program kończy się przez wyjątek procesora, konsola jądra podaje też
adres instrukcji i adres, którego dotyczył błąd (`at 0x…, address 0x…`).

Na starcie stos zawiera `argc`, wskaźniki `argv` (cudzysłów łączy słowa w jeden
argument), pusty `envp` i wektor pomocniczy (`AT_PAGESZ`), jak w System V x86-64.
Jądro zapisuje do bufora programu tylko wtedy, gdy strona jest zapisywalna, więc
np. `read_at` do kodu programu zwraca błąd. [elf_start.c](../apps/elf_start.c)
wywołuje `main(argc, argv)` z dostępem do całego `app_api`. Nazwę i ikonę program
trzyma w sekcji `.app_info` (blok `SYAI`); pulpit i `elfinfo` czytają ją z
tabeli sekcji. Pliki 32-bitowe, dynamicznie łączone (`PT_INTERP`/`PT_DYNAMIC`),
z TLS i `ET_DYN` dostają osobne, jasne komunikaty. Przykład i test:
[elftest.c](../apps/tests/elftest.c) (`/Tests/ELFTEST.ELF`, ok. 320 KiB); opis
budowania jest w `/Docs/SDK.txt`.
