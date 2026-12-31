# SYtem

A 64-bit (x86-64) operating system written from scratch: its own kernel, drivers, file
systems, network stack, desktop, web browser and app store. It is not Linux, not BSD and
not a theme on top of something else.

![The SYtem desktop with the Start menu](docs/screenshots/desktop.png)

| | |
| --- | --- |
| ![The browser showing Wikipedia](docs/screenshots/browser.png) | ![SYStore, the app store](docs/screenshots/store.png) |

## What it has

- **Kernel**: preemptive multitasking with processes and their own address spaces, SMP,
  Ring 0/Ring 3 with NX, SMEP, SMAP and ASLR, ACPI (AML interpreter, battery, sleep), APIC and
  HPET timers, user accounts.
- **Drivers in Ring 3**: PS/2, USB (UHCI, EHCI, xHCI; keyboards, mice, USB disks), AHCI,
  NVMe, IDE, CD-ROM, e1000, virtio-net, Realtek and Atheros network cards, AC97 and HD Audio,
  an Intel Ironlake GPU driver with page flipping and external monitors.
- **File systems**: FAT12/16/32 with long names, exFAT and ext4 (with its journal), read and
  write; MBR and GPT.
- **Network**: IPv4 and IPv6, TCP, UDP, DHCP, DNS, TLS 1.3 with certificate checks, HTTP/1.1.
- **Desktop**: a compositor with Liquid Glass (refraction, blur, shine), animations, virtual
  desktops, a lock screen and settings for nearly everything. The desktop and every window
  program run in Ring 3.
- **Browser**: HTML and CSS (flexbox, grid, transforms, animations), Shadow DOM and web
  components, SVG, its own JavaScript engine (ES2020+, modules, workers), PNG, JPEG, GIF and WebP pictures, H.264 and AAC video.
- **Apps**: files, terminal, notepad, paint, player, settings, disks, the installer and more;
  more apps in **SYStore**, signed and served from
  [openplace1/SYStore](https://github.com/openplace1/SYStore).
- **Boot**: GRUB (BIOS and UEFI) or its own boot loader, SYboot; a live USB image with an
  installer.

It runs in QEMU and on real hardware; it is tested on a Toshiba Satellite L655 laptop
(Pentium P6000).

## How it is made

SYtem is written with the help of AI (Claude Code by Anthropic). I design it, decide what it
does and how it looks, and test every stage in QEMU and on the real laptop; the AI writes
most of the code. Every change has to pass `make check` and `make smoke`, a few hundred
automated tests on the host and in QEMU.

## Build and run

On Arch Linux the build needs `make`, `gcc`, `nasm`, `grub`, `libisoburn`, `mtools`,
`dosfstools`, `qemu-system-x86`, `python`, `python-numpy`, `python-pillow`, `noto-fonts` and
`noto-fonts-emoji`; the full list is in [docs/budowanie.md](docs/budowanie.md).

```sh
make run-demo                 # build everything and start it in QEMU with the demo disk
make usb                      # USB stick image build/sytem-usb.img (BIOS and UEFI)
make run-live                 # that image in QEMU (on a copy)
make check                    # host tests, -Werror build, video and audio decoders, fuzz replays
make smoke                    # the QEMU test suite: system, drivers, desktop, store, browser
make fuzz                     # fuzzing of the parsers with libFuzzer
```

Writing the USB image to a stick (`dd if=build/sytem-usb.img of=/dev/sdX`) erases it. The
installer on the stick erases the disk or partition it is given: try it on a spare computer
or in QEMU first.

## Documentation

The documentation is in Polish, in [docs/](docs/): building and booting
([budowanie](docs/budowanie.md), [start](docs/start.md)), commands
([polecenia](docs/polecenia.md)), drivers ([sterowniki](docs/sterowniki.md)), network and
sound ([siec-i-dzwiek](docs/siec-i-dzwiek.md)), programs
([programy-bin-elf](docs/programy-bin-elf.md), [programy-pulpitu](docs/programy-pulpitu.md)),
the desktop ([pulpit](docs/pulpit.md)), the browser ([przegladarka](docs/przegladarka.md)),
64-bit and memory ([64-bity](docs/64-bity.md)), disks ([dyski](docs/dyski.md)), tests
([kontrole](docs/kontrole.md)) and the source tree ([struktura](docs/struktura.md)). The app
SDK is described in English in [docs/SDK.TXT](docs/SDK.TXT).

## License

SYtem © 2026 openplace1. The system is under the [GNU GPL 3.0 or later](LICENSE). The SDK that
programs are built with (`apps/gui/lib/`, `apps/lib/`, the network client, TLS, crypto,
program start-up and `src/include/`) is under the [MIT license](LICENSE.SDK), so programs for
SYtem may have any license. Fonts, decoder tables, certificates and GRUB have their own
licenses, listed in [docs/NOTICES.TXT](docs/NOTICES.TXT).
