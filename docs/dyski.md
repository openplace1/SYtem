# Dyski i zapis plików

Sterownik IDE przenosi sektory przez DMA (bus master IDE, PCI klasy 01:01, porty
z BAR 4). Tablica PRD wskazuje bufor pośredni jądra o rozmiarze 128 KiB:
ciągły, poniżej 4 GiB i wyrównany do 64 KiB, więc kontroler nie widzi pamięci
programów. Polecenia to READ/WRITE DMA EXT z adresami LBA48 (dyski powyżej
128 GiB, do 2 TiB przy 32-bitowych numerach sektorów), a dla dysków bez LBA48
READ/WRITE DMA. Dysk bez DMA, kontroler bez bus mastera albo opcja startowa
`pio` (np. `-fw_cfg name=opt/sytem/cmdline,string=pio` w QEMU) daje PIO jak
dawniej. Nieudany transfer DMA resetuje kanał i przełącza ten dysk na PIO na
stałe. Obsługiwane są cztery urządzenia na kanałach IDE primary/secondary,
partycje MBR i GPT oraz woluminy bez tablicy partycji.

Pomiar `make disk-speed` (`tools/disk_speed.py`, QEMU bez KVM, `SPEED.ELF` zapisuje i czyta plik
8 MiB; KiB/s, wyniki różnią się między uruchomieniami o kilkanaście procent):

| Dysk | Zapis | Odczyt |
|---|---|---|
| IDE, DMA | 136 533 | 70 017 |
| IDE, PIO (`pio`) | 21 557 | 22 382 |
| NVMe, przerwania MSI-X (565 przerwań) | 227 555 | 69 423 |
| NVMe, odpytywanie (`polled`) | 199 804 | 46 545 |

DMA przyspiesza IDE ok. 6 razy przy zapisie i 3 razy przy odczycie (odczyt
ogranicza tu program, który czyta plik po 64 KiB). Przerwania NVMe nie
zmieniają przepustowości jednego strumienia, ale w czasie oczekiwania
procesor jest wolny dla innych procesów. Skrypt sprawdza też w śladzie QEMU
(`-trace pci_nvme_irq_msix`), że przy przerwaniach przychodzą komunikaty MSI-X,
a przy `polled` żaden.
Sektory FAT, mapy bitowej exFAT i katalogów zostają w pamięci podręcznej
(oznaczone woluminem, do którego należą). Długie nazwy VFAT i exFAT można
czytać i zapisywać. Dyski NVMe obsługuje osobny sterownik `nvme.c` (opis wyżej).
FAT i exFAT nie mają dziennika zmian, więc operacji zapisu nie należy
przerywać wyłączeniem maszyny w trakcie ich wykonywania.

Zapis idzie seriami: sąsiednie klastry pliku zapisuje jedno polecenie ATA
(do 256 sektorów), `rep outsw`/`rep insw` przenoszą cały sektor naraz, a
zmiany FAT czekają w pamięci, aż operacja przejdzie do innego sektora FAT.
Klastry pliku nie są wcześniej zerowane, bo dane od razu je nadpisują (resztę
ostatniego klastra wypełniają zera); zerowane są tylko nowe klastry katalogów.
Dysk dostaje FLUSH CACHE w kilku punktach operacji, a nie po każdym sektorze:
zanim wpis katalogu wskaże nowe klastry, zanim zwolnione zostaną klastry, na
które wpis już nie wskazuje, i na końcu. Dzięki temu wyłączenie maszyny między
krokami najwyżej gubi wolne klastry, a wpis nigdy nie wskazuje na niezapisane
dane. Kopia pliku 2,3 MB na dysku demo (klastry po 512 B) zajmuje 256 zapisów
i 2 FLUSH zamiast 27 655 zapisów z FLUSH; w QEMU z obrazem na btrfs trwa to
0,4 s zamiast 39 s, a zrzut ekranu 800×600 zapisuje się w 0,3 s.
