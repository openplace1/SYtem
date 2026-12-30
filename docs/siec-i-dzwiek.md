# Sieć i dźwięk

## Sieć

Są cztery sterowniki kart sieciowych:

| Sterownik | Karta | W QEMU |
| --- | --- | --- |
| `E1000.DRV` (`NET`) | Intel 82540EM | `-nic user,model=e1000` (domyślna) |
| `VIRTIO.DRV` (`NETV`) | virtio-net (interfejs legacy, porty I/O) | `-nic user,model=virtio-net-pci` |
| `R8168.DRV` (`NETR`) | Realtek RTL8168/8111 (PCI Express) | brak modelu karty |
| `ALC.DRV` (`NETA`, `NETB`) | Atheros AR8152 v1.1 (`1969:2060`) i v2.0 (`2062`), rodzina L1c | brak modelu karty |

Karty same zapisują pamięć (DMA), a QEMU nie ma IOMMU, więc pierścienie
deskryptorów (dla virtio kolejki virtqueue) i bufory ramek należą do jądra i
tylko jądro wpisuje do karty ich adresy
([nic_model.h](../src/include/nic_model.h): każdy model karty to zestaw funkcji
jądra). Sterownik ustawia kartę przez `driver_device`: jądro przepuszcza
rejestry z listy, a odrzuca adresy, długości i wskaźniki pierścieni, reset
(zeruje je), zmianę układu buforów, zapis EEPROM, a dla virtio każdy zapis
(sterownik czyta tylko cechy karty, MAC, stan łącza i przerwania). Ramki
sterownik wysyła i odbiera jako kopie. `driver start net selftest` (albo
`netv`, `netr`) najpierw sprawdza te odmowy (`NET: dangerous requests are
refused.`). Naraz działa jedna karta sieciowa: sterownik, którego karty nie
ma, mówi o tym tylko wtedy, gdy żaden inny sterownik sieciowy nie znalazł
swojej. `R8168.DRV` jest napisany według układu rejestrów Realteka (tego
samego, którego używa linuksowy r8169), ale nie był uruchomiony na prawdziwej
karcie, bo QEMU jej nie emuluje. `ALC.DRV` powstał tak samo, według układu
rejestrów AR8152 (pomocą był sterownik DOS autora projektu, AR8152-DOS, tylko
jako opis układu): jądro ([nic_alc.c](../src/drivers/nic_alc.c)) ustawia
pierścienie i bufory, a sterownik czyta MAC, łącze z PHY (BMSR, ANAR i ANLPAR)
i ustawia dupleks. `tools/test_alc.c` sprawdza go na modelu karty w `make check`
(53 kontrole), na prawdziwej karcie jeszcze nie działał.

Sterownika karty Wi-Fi jeszcze nie ma; projekt jest w
[docs/WIFI.TXT](WIFI.TXT). Gotowa jest część niezależna od karty,
[apps/wifi](../apps/wifi/wpa.h): klucz WPA2-Personal z hasła (PBKDF2-HMAC-SHA1),
4-way handshake i wymiana klucza grupowego (z licznikami powtórzeń i ochroną
przed ponowną instalacją klucza, KRACK), szyfrowanie CCMP (AES-CCM), ramki
skanowania, uwierzytelnienia i asocjacji oraz zamiana ramek danych 802.11 na
Ethernet i z powrotem. `tools/test_wpa.c` sprawdza ją w `make check` na
wektorach z IEEE 802.11 i z bibliotek Pythona (52 kontrole). Laptop Toshiba
Satellite L655 ma kartę Broadcom BCM4313 (`14E4:4727`), która potrzebuje
firmware'u Broadcoma; WIFI.TXT opisuje, co z tego wynika.

W sterowniku działa też stos sieciowy: ARP, IPv4, ICMP, IPv6 z ICMPv6, UDP,
TCP oraz klienci DHCP i DNS. Programy pytają go wiadomościami
([net_api.h](../src/include/net_api.h)), więc nie dotykają karty. Połączenie TCP
należy do programu, który je otworzył (najwyżej 8 naraz); inny program nie
może go użyć, a połączenia programu, który się zakończył, sterownik zamyka sam.
Dane, których program jeszcze nie odebrał, czekają w sterowniku (do 32 KiB na
połączenie, potem nadawca czeka). Ustawienia są w `/Drivers/NETWORK.CFG`:

```
MODE=DHCP                  # albo STATIC
ADDRESS=10.0.2.20/24       # STATIC: adres i liczba bitów sieci
GATEWAY=10.0.2.2           # STATIC: brama do innych sieci
DNS=10.0.2.3,[fec0::3]:53  # do dwóch serwerów, z portem albo bez; bez linii podaje je DHCP i router IPv6
IPV6=ON                    # albo OFF: bez adresów IPv6
```

DHCP odnawia dzierżawę w czasie T1 u tego samego serwera, a od T2 pyta
rozgłoszeniem każdy serwer (opcje 58 i 59, bez nich połowa i 7/8 dzierżawy);
powtarza co połowę pozostałego czasu, nie częściej niż co 10 s, a gdy dzierżawa
się skończy, oddaje adres i zaczyna od nowa. Bez kabla adres zostaje i nic nie
jest wysyłane; po podłączeniu sterownik pyta serwer, czy adres jest nadal dobry
(INIT-REBOOT): ACK go zostawia, NAK zaczyna od nowa, a cisza zostawia go do
końca dzierżawy. Dzierżawa, która skończy się bez kabla, przepada.

IPv6 sterownik ustawia sam: adres lokalny łącza `fe80::` z MAC (EUI-64), a z
ogłoszeń routera (RA) prefiks, bramę i serwery DNS (RDNSS) oraz adres
globalny (SLAAC). Każdy adres przed użyciem przechodzi wykrywanie duplikatów
(DAD), a karta dołącza do grup multicast swoich adresów (MLDv2). Sąsiadów
znajduje wykrywanie sąsiadów (ND), a krótki czas życia z ogłoszenia nie skraca
istniejącego adresu poniżej dwóch godzin (RFC 4862). Ogłoszenia z licznikiem
skoków innym niż 255 (spoza łącza) są odrzucane. Po powrocie kabla adresy
IPv6 są sprawdzane od nowa. W QEMU (`-nic user`) router to `fe80::2`, prefiks
`fec0::/64`, komputer gospodarza `fec0::2`, a DNS `fec0::3`.

Program podaje sterownikowi nazwę albo kilka adresów (`NET_TCP_OPEN6`, do
czterech), a sterownik łączy się jak w RFC 8305 („happy eyeballs”): najpierw
IPv6, następny adres po 250 ms albo od razu, gdy poprzedni zawiódł, i zostaje
połączenie, które pierwsze odpowie. Zapytania DNS o rekordy AAAA i A idą
naraz. Starsze żądania (`NET_RESOLVE`, `NET_TCP_OPEN`) działają jak dawniej i
znają tylko IPv4, więc stare programy nie wymagają zmian.

Program może też przyjmować połączenia (`NET_TCP_LISTEN` i `NET_TCP_ACCEPT`,
w [docs/SDK.TXT](SDK.TXT)): na SYN do portu, którego słucha, sterownik
odpowiada SYN-ACK, a połączenie po potwierdzeniu czeka na odebranie przez
program (najwyżej cztery na port; kolejne SYN zostają bez odpowiedzi, więc
druga strona ponawia). Z opcją `NET_LISTEN_NEARBY` przyjmowane są tylko
komputery z sieci lokalnej, osiągalne bez routera. `tools/test_net.c`
sprawdza uzgadnianie, zgubiony SYN-ACK, kolejkę, zamknięcie nasłuchu i
odrzucanie adresów spoza sieci lokalnej.

Nazwy komputerów są w `/Drivers/HOSTS`: adres i jego nazwy w każdej linii (na
dysku demo `localhost`, `gateway` i `dns`). Pozostałe nazwy sterownik zamienia
na adresy przez serwery DNS i pamięta odpowiedzi tak długo, jak pozwala
serwer, najwyżej godzinę.

| Polecenie | Działanie |
| --- | --- |
| `net` | Karta i łącze, adres (z DHCP z czasem dzierżawy albo stały), brama, DNS i liczniki ramek, a pod nimi adresy IPv6 ze stanem i czasem życia, router IPv6 i jego DNS |
| `net arp` | Sąsiedzi w sieci lokalnej (tablica ARP) |
| `net dhcp`, `net static 10.0.2.20/24 10.0.2.2 [DNS]` | Adres z DHCP albo stały; `NETWORK.CFG` zapisuje się, a sterownik wczytuje go od nowa |
| `net dns 10.0.2.3`, `net dns [fec0::3]:53`, `net dns auto` | Własne serwery DNS (IPv6 z portem w nawiasach) albo te z DHCP i od routera |
| `net ipv6 off`, `net ipv6 on` | Wyłącza albo włącza IPv6 (`IPV6=` w `NETWORK.CFG`) |
| `net renew` | Prośba do serwera DHCP o przedłużenie dzierżawy |
| `ping gateway`, `ping 10.0.2.2 10`, `ping fec0::2`, `ping -6 example.com` | Pakiety ICMP albo ICMPv6 echo co sekundę (domyślnie 4) i podsumowanie strat; nazwa idzie przez IPv4, gdy ma taki adres, chyba że podano `-6` |
| `host pl.wikipedia.org` | Adresy IPv4 i IPv6 nazwy i nazwa, której jest aliasem |
| `fetch https://pl.wikipedia.org/`, `fetch -h http://10.0.2.2:8000/` | Strona przez HTTP/1.1, dla `https://` przez TLS 1.3; tekst na ekran, z `-h` także nagłówki i przekierowania |
| `fetch http://10.0.2.2:8000/a.zip A.ZIP` | Odpowiedź zapisana do pliku bez zmian (do 8 MiB) |
| `fetch http://[fec0::2]:8000/` | Adres IPv6 w nawiasach; nazwę z adresami IPv6 i IPv4 `fetch` i przeglądarka próbują na obu |

Ustawienia zmienia `net` wpisany w powłoce systemowej, tak jak `kill` i
`driver`, oraz strona Internet w Settings. W oknie Terminal albo wywołany ścieżką
`/BIN/NET.BIN` program dostaje `Network settings change only when net is typed
at the system shell prompt.`, a stan i `ping` działają wszędzie.

Strona Internet w Settings (`/GUI/Apps/Setup.bin internet`) pokazuje co sekundę
kartę, adres z czasem dzierżawy DHCP, bramę, serwery DNS, adres MAC i ruch, a
przycisk Renew the address prosi serwer DHCP o adres. Niżej wybiera się adres
automatyczny (DHCP) albo stały z bramą oraz serwery DNS z DHCP albo własne
(jeden lub dwa, z portem albo bez). Stały adres zaczyna się od tego, który jest
w użyciu. Zmiany czekają na przycisk Apply, który sprawdza pola, zapisuje
`NETWORK.CFG` (komentarze i inne linie zostają) i każe sterownikowi wczytać go
od nowa; Undo changes przywraca zapisane ustawienia. Jądro pozwala zapisać ten
plik tylko programowi z pliku `/GUI/Apps/Setup.bin`, niezależnie od tego, kto
go uruchomił. Ten plik jest chroniony jak `/GUI/Core`, a Settings przyjmuje
klawisze i kliknięcia tylko od kompozytora, więc inny program nie zmieni
ustawień jego rękami. Kopia Settings w innym miejscu pokazuje `Only
/GUI/Apps/Setup.bin may save them.` Bez kabla (`set_link e1000.0 off`
w monitorze QEMU) `net` pokazuje `none: the cable is out`, a konsola
`NET: link down.`; po podłączeniu (`NET: link up.`) adres wraca bez nowego
DHCP, jeśli serwer go potwierdzi. Otwarte połączenia kończą się, gdy ich adres
znika albo się zmienia. Odpowiedzi ping wysyła tylko na własny adres, nie na
adresy rozgłoszeniowe ani multicast.

`fetch` idzie za najwyżej 5 przekierowaniami, składa odpowiedzi `chunked` i
rozpakowuje `gzip`. Tekst wypisuje na ekran, a UTF-8 zamienia na znaki, które
ma czcionka konsoli (polskie litery bez ogonków, poza „ó”). Odpowiedź, która nie
jest tekstem, trzeba zapisać do pliku. `fetch` jest programem ELF, więc całą
odpowiedź mieści w swojej stercie.

Adresy `https://` idą przez TLS 1.3 z własnej biblioteki
([apps/tls](../apps/tls), kryptografia w [src/crypto](../src/crypto)): wymiana kluczy
X25519, szyfry AES-128-GCM, ChaCha20-Poly1305 i AES-256-GCM, podpisy ECDSA
(P-256, P-384) i RSA od 2048 do 4096 bitów (PKCS #1 i PSS). Certyfikat serwera
musi prowadzić do certyfikatu głównego z `/Drivers/ROOTS.PEM` (lista Mozilli,
118 certyfikatów), być ważny i wymieniać nazwę hosta; `*.example.com` obejmuje
dokładnie jedną etykietę. Inaczej połączenie się kończy, a `fetch` mówi
dlaczego, np. `the certificate is for another name.`, `the certificate is not
signed by an authority in /Drivers/ROOTS.PEM.` albo `the certificate has
expired or is not valid yet; check the clock.`. Zegar SYtem chodzi w czasie
lokalnym, więc daty mają dobę zapasu. Programy nie piszą do `/Drivers`, więc
nie dopiszą sobie certyfikatu głównego. Serwer, który zna tylko TLS 1.2 lub
starsze, dostaje odmowę (`the server shares no TLS settings with SYtem; it may
lack TLS 1.3.`), a unieważnień certyfikatów (OCSP, CRL) SYtem nie sprawdza.
Gdy serwer prosi o certyfikat klienta, SYtem odsyła pusty. Klucze sesji
pochodzą z wywołania `random` jądra.

## Dźwięk

`AC97.DRV` obsługuje karty Intel AC'97 (82801AA, którą QEMU daje przez
`-device AC97`, oraz pokrewne z chipsetów ICH). Karta czyta pamięć sama (DMA),
więc listę deskryptorów i 32 bufory po 20 ms należą do jądra: sterownik czyta i
zapisuje rejestry miksera i odtwarzania z listy dozwolonych, a dźwięk oddaje
kopiami, okres po okresie. Rejestry nagrywania, adres listy i reset kanału są
odrzucane (`driver start sound selftest` to sprawdza). Karta AC97 i karta
sieciowa dzielą w QEMU przerwanie 11; jądro przekazuje wspólne przerwanie PCI
każdemu sterownikowi na tej linii i odblokowuje je, gdy wszystkie skończą.

Sterownik jest serwerem dźwięku: miesza do 16 strumieni naraz (najwyżej 4 na
program), każdy w 8–48 kHz, mono albo stereo, i wysyła wynik do karty w stałym
48 kHz, zmieniając częstotliwość liniowo. Głośność to iloczyn głośności
ogólnej, głośności programu i strumienia (krzywa kwadratowa, więc suwak brzmi
równo). Ustawienia (`MASTER=`, `MUTE=`, `APP=nazwa,głośność,wyciszony`) zapisuje w
`/GUI/SOUND.CFG` sekundę po zmianie. Gdy nic nie gra, karta stoi.

Polecenie `volume` pokazuje głośności, `volume 0-100` ustawia ogólną,
`volume mute`/`unmute` wycisza wszystko, `volume NAZWA 0-100` i
`volume NAZWA mute` ustawiają program (nazwa może mieć spacje),
`volume forget NAZWA` usuwa go z listy, a `volume test` gra 1 kHz przez sekundę.
`HDA.DRV` obsługuje karty Intel High Definition Audio (ICH6 i nowsze, w tym
`8086:3B56` z chipsetów serii 5 i QEMU `-device intel-hda -device hda-output`).
Jądro ([hda.c](../src/drivers/hda.c)) resetuje kontroler, prowadzi pierścienie
komend CORB i odpowiedzi RIRB oraz listę 32 buforów strumienia (48 kHz, 16 bit,
stereo); sterownik wysyła tylko komendy kodeka (`verb`) i czyta stan strumienia
przez wirtualne rejestry, a adresy, pierścienie i reset są odrzucane
(`driver start soundq selftest`). Sterownik przechodzi węzły kodeka, wybiera
wyjścia (głośniki, wyjście liniowe, słuchawki według ustawień pinów), szuka
drogi pin → DAC przez miksery i selektory, włącza wzmacniacze (0 dB), EAPD i
piny, a co 250 ms sprawdza gniazdo: włożone słuchawki wyłączają głośniki. Co
znalazł, zapisuje w `/SYSTEM/SOUND.TXT`. AC97 i HDA mają wspólny mikser
(`apps/drivers/sounddrv.c`), więc wszystko wyżej działa tak samo dla obu kart.

Na pulpicie obok zegara stoi głośnik (gdy działa sterownik dźwięku): kółko nad
nim zmienia głośność o 5, środkowy przycisk wycisza, a kliknięcie otwiera okno z
suwakami głośności ogólnej i programów. Settings → Sound ma te same ustawienia, dźwięk
testowy i przycisk usuwający programy, które nie grają; ikonę wyłącza się tam albo w
menu paska (Volume).
