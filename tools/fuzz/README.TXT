Fuzzing the parsers of SYtem on the build machine
=================================================

Each fuzz_TARGET.c defines LLVMFuzzerTestOneInput and runs one family of parsers of the
system, compiled for the host from the same sources:

  fuzz_picture  PNG, JPEG, GIF, WebP (apps/lib/picture.c, inflate.c, webp.c)
  fuzz_h264     H.264 and its MP4 boxes (apps/lib/h264*.c, mp4.c)
  fuzz_elf      the loader's ELF checks (src/include/elf.h) and apps/elf_info.c
  fuzz_js       the JavaScript engine (apps/js)
  fuzz_html     HTML and CSS of the browser (apps/browser/html.c, css.c, page.c)
  fuzz_fs       FAT12/16/32, exFAT and ext4 drivers of the kernel (src/fs) with fsck
  fuzz_tls      TLS 1.3 records and handshake, X.509 chains (apps/tls)
  fuzz_aml      the kernel's AML interpreter (src/drivers/aml.c)
  fuzz_font     TrueType fonts, as @font-face brings them (apps/lib/truetype.c)
  fuzz_audio    MP3 and ADTS AAC streams (apps/lib/mp3.c, aac.c)

Kernel code runs with small stand-ins for the rest of the kernel (fs_host.c, fs_vmm.h);
programs' code with heap_host.c (the C library's malloc) and, for TLS, a socket that hands
over the input (fuzz_tls.c, tls_client.c).

make fuzz        builds them with clang, libFuzzer, AddressSanitizer and UBSan and runs each
                 FUZZ_TIME seconds (default 60), starting from the seeds make_seeds.py writes
                 to build/fuzz/seeds and the inputs in regress/. The corpus grows in
                 build/fuzz/corpus; an input that fails is kept as build/fuzz/crash-TARGET-*.
make fuzz-check  (part of make check) builds them with HOST_CC and standalone.c instead of
                 libFuzzer: every seed and regression input once, then FUZZ_CHECK_RUNS (300)
                 inputs changed at random from a fixed seed, so a run repeats.

A failing input: build/fuzz-check/fuzz_TARGET FILE shows the fault again. After the fix,
put the input (minimized with fuzz_TARGET -minimize_crash=1 when it is large) in
regress/TARGET/ under a name that says what it tests; make check then keeps it fixed.

Inputs of fuzz_fs may be sparse: "SPRS" and records of a sector number (4 bytes), a count
(2 bytes) and the sectors (see load() in fuzz_fs.c); the seeds are written so, because ext4
keeps its metadata megabytes apart.

What the targets do not reach: certificates inside a TLS 1.3 handshake (they are encrypted
with keys the input cannot know; fuzz_tls parses them directly instead), the browser's
layout and painting (they need the fonts), and parts that only run with devices (the kernel's
disk drivers, USB, the network card).
