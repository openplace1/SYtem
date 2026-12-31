CC := gcc
LD := ld
NASM := nasm
OBJCOPY := objcopy
GRUB_MKRESCUE := grub-mkrescue
GRUB_DIR ?= /usr/lib/grub/i386-pc
QEMU := qemu-system-x86_64

BUILD := build
ISO_ROOT := $(BUILD)/iso
KERNEL := $(BUILD)/kernel.elf
ISO := $(BUILD)/sytem.iso

# x86-64: the kernel uses general registers only (programs own the SSE state, which the
# scheduler saves) and no red zone, since interrupts arrive on the same stack in Ring 0.
COMMON_CFLAGS := -m64 -std=c11 -O2 -Wall -Wextra -Werror -ffreestanding -mno-red-zone -mcmodel=small \
          -fno-pie -fno-stack-protector -fno-builtin -fno-asynchronous-unwind-tables -Isrc/include
CFLAGS := $(COMMON_CFLAGS) -mgeneral-regs-only
APP_CFLAGS := $(COMMON_CFLAGS) -Wno-stringop-overflow -ffunction-sections -fdata-sections -Iapps -Iapps/command -Iapps/shell
KERNEL_SOURCES := $(wildcard src/*.c src/drivers/*.c src/storage/*.c src/fs/*.c src/mm/*.c src/proc/*.c) \
                  src/crypto/sha2.c src/crypto/chacha.c
KERNEL_OBJECTS := $(patsubst src/%.c,$(BUILD)/kernel/%.o,$(KERNEL_SOURCES)) $(BUILD)/kernel/console_font.o
# 8x16 console font of a UEFI start, from the host's kbd fonts (not kept in the repository)
CONSOLE_FONT ?= /usr/share/kbd/consolefonts/default8x16.psfu.gz

COMMANDS := help pwd cd ls cat touch mkdir rm rmdir edit cp mv run disks mount mem about echo clear reboot halt set unset atstart level ps kill elfinfo driver usb cpu power log find grep wc head tail date
COMMAND_BINS := $(addprefix $(BUILD)/programs/,$(addsuffix .bin,$(COMMANDS)))
SHELL_BIN := $(BUILD)/programs/shell.bin
APP_COMMON_OBJECTS := $(BUILD)/apps/runtime.o $(BUILD)/apps/shell/path.o $(BUILD)/apps/user_api.o $(BUILD)/apps/elf_info.o $(BUILD)/apps/lib/region.o
C_TESTS := proctest stress
# ELF programs for /TESTS: static x86-64 executables linked by ld's own script.
ELF_TESTS := elftest fstest sectest speed maptest smptest
# Drivers for /DRIVERS, built like the ELF tests; DRIVERS.CFG gives them their ports and IRQs.
DRIVERS := rtc ps2 e1000 virtio r8168 alc cd usb ac97 hda gpu drvtest
# The TCP/IP stack runs in the network driver; net, ping and host are /BIN programs that ask
# it. fetch is an ELF program, so whole answers fit into its heap.
NET_CLIENT_OBJECTS := $(BUILD)/apps/net/client.o $(BUILD)/apps/net/settings.o $(BUILD)/apps/gui/lib/memory.o
NET_STACK_OBJECTS := $(addprefix $(BUILD)/apps/net/,$(addsuffix .o,util inet arp ip ip6 udp tcp dns dhcp service)) $(NET_CLIENT_OBJECTS)
NET_DRIVER_OBJECTS := $(BUILD)/apps/drivers/netdrv.o $(NET_STACK_OBJECTS)
DRIVER_LIBRARY_e1000 := $(NET_DRIVER_OBJECTS)
DRIVER_LIBRARY_virtio := $(NET_DRIVER_OBJECTS)
DRIVER_LIBRARY_r8168 := $(NET_DRIVER_OBJECTS)
DRIVER_LIBRARY_alc := $(NET_DRIVER_OBJECTS)
DRIVER_LIBRARY_ac97 := $(BUILD)/apps/drivers/sounddrv.o
DRIVER_LIBRARY_hda := $(BUILD)/apps/drivers/sounddrv.o
DRIVER_LIBRARY_cd := $(BUILD)/apps/gui/lib/memory.o # structure copies of the long names
NET_COMMANDS := net ping host
LIB_OBJECTS := $(BUILD)/apps/lib/heap.o $(BUILD)/apps/lib/inflate.o
# src/crypto serves the kernel's random numbers and, whole, TLS in programs.
CRYPTO_OBJECTS := $(addprefix $(BUILD)/apps/crypto/,$(addsuffix .o,sha2 aes chacha x25519 bignum ecdsa rsa))
TLS_OBJECTS := $(BUILD)/apps/tls/tls.o $(BUILD)/apps/tls/x509.o $(CRYPTO_OBJECTS)
HTTP_OBJECTS := $(BUILD)/apps/net/http.o $(TLS_OBJECTS) $(LIB_OBJECTS) $(NET_CLIENT_OBJECTS)
# Programs play through the sound driver's mixer; volume is the /BIN command for its settings.
SOUND_CLIENT_OBJECTS := $(BUILD)/apps/sound/client.o $(BUILD)/apps/gui/lib/memory.o
SOUND_COMMANDS := volume
# Disk tools (apps/disk): partition tables, formatting and checks; DISKS ticket at the system prompt.
DISK_COMMANDS := fdisk format fsck install
DISK_OBJECTS := $(BUILD)/apps/disk/disk.o $(BUILD)/apps/disk/installer.o $(BUILD)/apps/lib/mkfs.o $(BUILD)/apps/lib/mkfs_ext4.o
NET_COMMAND_BINS := $(addprefix $(BUILD)/programs/,$(addsuffix .bin,$(NET_COMMANDS) fetch $(SOUND_COMMANDS) $(DISK_COMMANDS) zip unzip user))
NET_OPTION := -nic user,model=e1000
# AC'97 sound through the host's PipeWire; make run SOUND=pa (or alsa, sdl, none) picks another.
SOUND ?= pipewire
SOUND_OPTION := -audiodev $(SOUND),id=sound -device AC97,audiodev=sound
EHCI_OPTIONS := -device ich9-usb-ehci1,id=ehci,addr=1d.7,multifunction=on -device ich9-usb-uhci1,masterbus=ehci.0,firstport=0,addr=1d.0,multifunction=on -device ich9-usb-uhci2,masterbus=ehci.0,firstport=2,addr=1d.1,multifunction=on -device ich9-usb-uhci3,masterbus=ehci.0,firstport=4,addr=1d.2,multifunction=on
COMMAND_SHARED_OBJECTS := $(BUILD)/apps/command/main.o $(BUILD)/apps/command/startup.o $(BUILD)/apps/shell/files.o $(BUILD)/apps/shell/editor.o $(BUILD)/apps/shell/tools.o
GUI_LIB_OBJECTS := $(patsubst apps/%.c,$(BUILD)/apps/%.o,$(wildcard apps/gui/lib/*.c))
GUI_OBJECTS := $(patsubst apps/%.c,$(BUILD)/apps/%.o,$(wildcard apps/gui/*.c apps/gui/*/*.c))
# Desktop programs and their place on the disk: /GUI, /GUI/CORE and /GUI/APPS.
GUI_PROGRAMS := desktop core/composit core/login core/welcome core/console core/wallpapr core/taskbar core/start core/saver core/emoji core/volume core/search core/quick core/clips core/chime core/record core/remote core/crash \
                apps/sysinfo apps/files apps/viewer apps/terminal apps/tasks apps/setup apps/drivers \
                apps/controls apps/notepad apps/notes apps/player apps/paint apps/calc apps/clock apps/mines apps/charmap apps/run apps/2048 apps/snake apps/calendar \
                apps/browser apps/disks apps/install apps/accounts apps/store apps/downloads apps/tour media
GUI_BINS := $(addprefix $(BUILD)/gui/,$(addsuffix .bin,$(GUI_PROGRAMS)))
GUI_PLACED := $(foreach program,$(GUI_PROGRAMS),GUI/$(program).bin=$(BUILD)/gui/$(program).bin)
# Data of the desktop for /GUI: themes, screen sizes, names of months and days, kinds of
# documents and other names of programs.
GUI_DATA := $(wildcard apps/gui/data/*)
GUI_DATA_PLACED := $(foreach file,$(GUI_DATA),GUI/$(notdir $(file))=$(file))
GUI_THEME_FILES := $(wildcard apps/gui/themes/*.CFG)
GUI_DATA_PLACED += $(foreach file,$(GUI_THEME_FILES),GUI/THEMES/$(notdir $(file))=$(file))
# System sounds, made by tools/make_sounds.py, for /GUI/Sounds.
SYSTEM_SOUNDS := START LOCK UNLOCK NOTIFY ERROR SHUTTER
GUI_DATA_PLACED += $(foreach sound,$(SYSTEM_SOUNDS),GUI/SOUNDS/$(sound).WAV=$(BUILD)/sounds/$(sound).WAV)
# The text of the shell's help command, for /SYSTEM.
SHELL_DATA := apps/shell/data/HELP.TXT
SHELL_DATA_PLACED := SYSTEM/HELP.TXT=apps/shell/data/HELP.TXT SYSTEM/BOOTLOGO.DAT=$(BUILD)/BOOTLOGO.DAT \
                     SYSTEM/LANG/PL.TXT=lang/PL.TXT SYSTEM/LANG/HELP_PL.TXT=lang/HELP_PL.TXT \
                     $(foreach code,DE FR ES IT,SYSTEM/LANG/$(code).TXT=lang/$(code).TXT)
# Icons of toolbars, Paint's tools and programs without their own, for /GUI/ICONS.
ICON_FILES := $(wildcard apps/gui/icons/*.ICN)
ICON_PLACED := $(foreach file,$(ICON_FILES),GUI/ICONS/$(notdir $(file))=$(file))
# Icon sets: a folder of apps/gui/icons each, such as FLAT (README: Zestawy ikon).
ICON_SET_FILES := $(wildcard apps/gui/icons/*/*.ICN apps/gui/icons/*/*.SIC)
# Sample media for the Player: a melody, a sound and a short video
MEDIA_FILES := apps/gui/media/DEMO.MP3 tools/smoke/smoke-video.mp4
MEDIA_PLACED := MUSIC/DEMO.MP3=apps/gui/media/DEMO.MP3 MUSIC/START.WAV=$(BUILD)/sounds/START.WAV VIDEOS/SAMPLE.MP4=tools/smoke/smoke-video.mp4
ICON_PLACED += $(foreach file,$(ICON_SET_FILES),GUI/ICONS/$(notdir $(patsubst %/,%,$(dir $(file))))/$(notdir $(file))=$(file))
# The JavaScript engine of the browser; its Unicode tables come from Python's unicodedata.
JS_OBJECTS := $(patsubst apps/%.c,$(BUILD)/apps/%.o,$(wildcard apps/js/*.c))
# The web browser is an ELF program: its page engine, TrueType fonts, HTTP and TLS and the GUI
# library. Its fonts come from the build machine (FONT_DIR), its data files from apps/browser/web.
BROWSER_OBJECTS := $(addprefix $(BUILD)/apps/browser/,$(addsuffix .o,browser page html css layout paint svg fonts dom store frames transform anim video)) \
                   $(BUILD)/apps/lib/truetype.o $(BUILD)/apps/lib/picture.o $(BUILD)/apps/lib/webp.o \
                   $(BUILD)/apps/lib/webp_tables.o $(JS_OBJECTS)
# The media process of the browser: MP4 and H.264 (/GUI/MEDIA.BIN, apps/browser/media.h)
VIDEO_LIB_OBJECTS := $(addprefix $(BUILD)/apps/lib/,$(addsuffix .o,h264 h264_mb h264_pred h264_tables mp4 aac aac_tables))
MEDIA_OBJECTS := $(BUILD)/apps/browser/mediaproc.o $(VIDEO_LIB_OBJECTS) $(BUILD)/apps/lib/heap.o $(BUILD)/apps/sound/client.o
FONT_DIR ?= /usr/share/fonts/noto
# Chinese, Japanese and Korean characters (Droid Sans Fallback, Apache 2.0, kept in the repository)
CJK_FONT ?= fonts/DroidSansFallbackFull.ttf
FONT_FILES := SANS.TTF=NotoSans-Regular.ttf SANSB.TTF=NotoSans-Bold.ttf SANSI.TTF=NotoSans-Italic.ttf \
              SANSBI.TTF=NotoSans-BoldItalic.ttf SERIF.TTF=NotoSerif-Regular.ttf SERIFB.TTF=NotoSerif-Bold.ttf \
              SERIFI.TTF=NotoSerif-Italic.ttf SERIFBI.TTF=NotoSerif-BoldItalic.ttf \
              MONO.TTF=NotoSansMono-Regular.ttf MONOB.TTF=NotoSansMono-Bold.ttf
FONT_SOURCES := $(foreach font,$(FONT_FILES),$(FONT_DIR)/$(word 2,$(subst =, ,$(font))))
FONT_PLACED := $(foreach font,$(FONT_FILES),GUI/FONTS/$(word 1,$(subst =, ,$(font)))=$(FONT_DIR)/$(word 2,$(subst =, ,$(font)))) \
               GUI/FONTS/OFL.TXT=apps/browser/OFL.TXT GUI/FONTS/CJK.TTF=$(CJK_FONT) GUI/FONTS/APACHE.TXT=fonts/APACHE.TXT \
               GUI/FONTS/UI.TTF=fonts/Inter-Regular.ttf GUI/FONTS/UIB.TTF=fonts/Inter-Bold.ttf \
               GUI/FONTS/UII.TTF=fonts/Inter-Italic.ttf GUI/FONTS/UIBI.TTF=fonts/Inter-BoldItalic.ttf \
               GUI/FONTS/INTEROFL.TXT=fonts/OFL-INTER.TXT GUI/FONTS/MONOOFL.TXT=fonts/OFL-JBMONO.TXT \
               GUI/FONTS/EMOJI.DAT=$(BUILD)/fonts/EMOJI.DAT \
               GUI/FONTS/GLYPHS.DAT=$(BUILD)/fonts/GLYPHS.DAT GUI/EMOJI.TXT=$(BUILD)/fonts/EMOJI.TXT
# Emoji: the color pictures of Noto Color Emoji, halved (tools/make_emoji.py), and for the
# desktop at 16 pixels with Inter, Inter SemiBold and the cells of JetBrains Mono (fonts/, SIL OFL; Noto
# for the characters they lack) (tools/make_glyphs.c, built for the
# build machine with the system's TrueType and PNG code)
EMOJI_FONT ?= $(FONT_DIR)/NotoColorEmoji.ttf
HOST_CC ?= cc
# The tools that run on the build machine: warnings are errors there too (tools/check_consistency.py)
HOST_CFLAGS := -O2 -Wall -Wextra -Werror
WEB_FILES := $(wildcard apps/browser/web/*) $(BUILD)/web/ENTITIES.TXT $(BUILD)/web/UNICODE.DAT
WEB_PLACED := $(foreach file,$(WEB_FILES),GUI/WEB/$(notdir $(file))=$(file))
APP_OBJECTS := $(APP_COMMON_OBJECTS) $(COMMAND_SHARED_OBJECTS) $(BUILD)/apps/shell/main.o \
               $(addprefix $(BUILD)/apps/command/,$(addsuffix _impl.o,$(COMMANDS))) $(GUI_OBJECTS) \
               $(addprefix $(BUILD)/apps/tests/,$(addsuffix .o,$(C_TESTS) $(ELF_TESTS))) \
               $(addprefix $(BUILD)/apps/drivers/,$(addsuffix .o,$(DRIVERS))) $(BUILD)/apps/elf_start.o \
               $(NET_STACK_OBJECTS) $(addprefix $(BUILD)/apps/net/,$(addsuffix .o,$(NET_COMMANDS) fetch http)) \
               $(SOUND_CLIENT_OBJECTS) $(addprefix $(BUILD)/apps/sound/,$(addsuffix .o,$(SOUND_COMMANDS))) \
               $(LIB_OBJECTS) $(TLS_OBJECTS) $(BROWSER_OBJECTS) $(MEDIA_OBJECTS) \
               $(addprefix $(BUILD)/apps/disk/,$(addsuffix .o,$(DISK_COMMANDS))) $(DISK_OBJECTS)

DISK_IMAGE ?=
DISK_OPTION = $(if $(DISK_IMAGE),-drive file=$(DISK_IMAGE),format=raw,if=ide,index=0,)
DEMO_DISK := $(BUILD)/demo-disk.img
# The demo disk with SYStore's apps in /Store and no repository: for make check and smoke
SMOKE_DISK := $(BUILD)/smoke-disk.img

.PHONY: all check smoke fuzz fuzz-check run run-headless run-demo run-demo-headless run-usb run-ehci run-xhci disk-speed run-live run-live-efi usb demo-disk clean

all: $(ISO) $(DEMO_DISK)

$(BUILD)/kernel/boot.o: src/boot.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 $< -o $@

$(BUILD)/kernel/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

-include $(KERNEL_OBJECTS:.o=.d)
-include $(APP_OBJECTS:.o=.d)

$(BUILD)/kernel/arch_asm.o: src/arch.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 $< -o $@

$(BUILD)/kernel/console_font.c: tools/make_console_font.py $(wildcard $(CONSOLE_FONT))
	python3 tools/make_console_font.py $(CONSOLE_FONT) $@

$(BUILD)/kernel/console_font.o: $(BUILD)/kernel/console_font.c
	$(CC) $(CFLAGS) -c $< -o $@

$(KERNEL): $(BUILD)/kernel/boot.o $(BUILD)/kernel/arch_asm.o $(KERNEL_OBJECTS) linker.ld
	$(LD) -m elf_x86_64 -T linker.ld -nostdlib -o $@ $(BUILD)/kernel/boot.o $(BUILD)/kernel/arch_asm.o $(KERNEL_OBJECTS)

$(ISO): $(KERNEL) grub/grub.cfg
	@mkdir -p $(ISO_ROOT)/boot/grub
	cp $(KERNEL) $(ISO_ROOT)/boot/kernel.elf
	cp grub/grub.cfg $(ISO_ROOT)/boot/grub/grub.cfg
	$(GRUB_MKRESCUE) -d $(GRUB_DIR) --fonts= --locales= -o $@ $(ISO_ROOT)

$(BUILD)/apps/runtime.o: apps/runtime.c apps/runtime.h src/include/app.h
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/apps/user_api.o: apps/user_api.c src/include/app.h src/include/syscall.h
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/apps/elf_info.o: apps/elf_info.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/apps/elf_start.o: apps/elf_start.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/apps/shell/%.o: apps/shell/%.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/apps/command/main.o: apps/command/main.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/apps/command/startup.o: apps/command/startup.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/apps/header_command.o: apps/header.asm
	@mkdir -p $(dir $@)
	$(NASM) -DAPP_BASE=0x400000 -f elf64 $< -o $@

# The address is set here, so the header is built again when the Makefile changes
$(BUILD)/apps/header_shell.o: apps/header.asm Makefile
	@mkdir -p $(dir $@)
	$(NASM) -DAPP_BASE=0x700000 -f elf64 $< -o $@

$(BUILD)/programs/shell.elf: $(BUILD)/apps/header_shell.o $(BUILD)/apps/shell/main.o $(APP_COMMON_OBJECTS) apps/app.ld
	@mkdir -p $(dir $@)
	$(LD) -m elf_x86_64 -T apps/app.ld --defsym=APP_BASE=0x700000 --gc-sections -nostdlib -o $@ $(filter %.o,$^)

$(BUILD)/programs/shell.bin: $(BUILD)/programs/shell.elf
	$(OBJCOPY) -O binary $< $@

$(BUILD)/apps/gui/%.o: apps/gui/%.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -Iapps/gui/lib -MMD -MP -c $< -o $@

# PNG, JPEG, GIF and WebP for desktop programs that show pictures (image_load, apps/gui/lib/
# image.c): copies of the decoders whose heap_* calls go to gui_heap_* (picture_heap.c), as SYB
# programs have no heap of their own.
GUI_PICTURE_OBJECTS := $(addprefix $(BUILD)/apps/gui/pictures/,picture.o webp.o webp_tables.o inflate.o)
$(BUILD)/apps/gui/pictures/%.o: $(BUILD)/apps/lib/%.o
	@mkdir -p $(dir $@)
	$(OBJCOPY) --redefine-sym heap_alloc=gui_heap_alloc --redefine-sym heap_free=gui_heap_free \
		--redefine-sym heap_resize=gui_heap_resize --redefine-sym heap_shrink=gui_heap_shrink $< $@

# Each desktop program is one source file linked with the GUI library and, given a third
# argument, more objects.
define gui_rule
$(BUILD)/gui/$(1).elf: $(BUILD)/apps/header_command.o $(BUILD)/apps/gui/$(2).o $(3) $(GUI_LIB_OBJECTS) $(APP_COMMON_OBJECTS) apps/app.ld
	@mkdir -p $$(dir $$@)
	$$(LD) -m elf_x86_64 -T apps/app.ld --defsym=APP_BASE=0x400000 --gc-sections -nostdlib -o $$@ $$(filter %.o,$$^)
endef
$(eval $(call gui_rule,desktop,desktop))
$(eval $(call gui_rule,core/composit,core/composit,$(GUI_PICTURE_OBJECTS)))
$(eval $(call gui_rule,core/console,core/console))
$(eval $(call gui_rule,core/login,core/login,$(GUI_PICTURE_OBJECTS)))
$(eval $(call gui_rule,core/crash,core/crash))
# A window that crashes on purpose, for the crash window's test
$(eval $(call gui_rule,tests/crashwin,tests/crashwin))
$(eval $(call gui_rule,tests/gpubench,tests/gpubench))
$(eval $(call gui_rule,tests/recover,tests/recover))
$(eval $(call gui_rule,core/welcome,core/welcome,$(GUI_PICTURE_OBJECTS)))
$(eval $(call gui_rule,apps/setup,apps/setup,$(NET_CLIENT_OBJECTS) $(SOUND_CLIENT_OBJECTS) $(GUI_PICTURE_OBJECTS)))
$(eval $(call gui_rule,apps/controls,apps/controls))
$(eval $(call gui_rule,apps/notepad,apps/notepad))
# Notes is Notepad's editor with a list of notes (README: Notatki)
$(BUILD)/apps/gui/apps/notes.o: apps/gui/apps/notepad.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -Iapps/gui/lib -DNOTES_APP -MMD -MP -c $< -o $@
$(eval $(call gui_rule,apps/notes,apps/notes))
# The Player with the MP3 decoder (README: Odtwarzacz)
$(eval $(call gui_rule,apps/player,apps/player,$(BUILD)/apps/lib/mp3.o $(BUILD)/apps/lib/mp3_tables.o $(SOUND_CLIENT_OBJECTS)))
$(eval $(call gui_rule,apps/paint,apps/paint,$(GUI_PICTURE_OBJECTS)))
$(eval $(call gui_rule,apps/calc,apps/calc))
$(eval $(call gui_rule,apps/clock,apps/clock))
$(eval $(call gui_rule,apps/mines,apps/mines))
$(eval $(call gui_rule,apps/charmap,apps/charmap))
$(eval $(call gui_rule,apps/run,apps/run))
$(eval $(call gui_rule,apps/2048,apps/2048))
$(eval $(call gui_rule,apps/snake,apps/snake))
$(eval $(call gui_rule,apps/calendar,apps/calendar))
$(eval $(call gui_rule,core/wallpapr,core/wallpaper,$(GUI_PICTURE_OBJECTS)))
$(eval $(call gui_rule,core/taskbar,core/taskbar,$(SOUND_CLIENT_OBJECTS)))
$(eval $(call gui_rule,core/volume,core/volume,$(SOUND_CLIENT_OBJECTS)))
$(eval $(call gui_rule,core/chime,core/chime,$(SOUND_CLIENT_OBJECTS)))
$(eval $(call gui_rule,core/record,core/record))
$(eval $(call gui_rule,core/remote,core/remote,$(NET_CLIENT_OBJECTS)))
$(eval $(call gui_rule,core/start,core/start))
$(eval $(call gui_rule,core/saver,core/saver))
$(eval $(call gui_rule,core/emoji,core/emoji))
$(eval $(call gui_rule,core/search,core/search))
$(eval $(call gui_rule,core/quick,core/quick))
$(eval $(call gui_rule,core/clips,core/clips))
$(eval $(call gui_rule,apps/sysinfo,apps/sysinfo))
$(eval $(call gui_rule,apps/tour,apps/tour))
$(eval $(call gui_rule,apps/files,apps/files,$(GUI_PICTURE_OBJECTS)))
$(eval $(call gui_rule,apps/viewer,apps/viewer,$(GUI_PICTURE_OBJECTS)))
$(eval $(call gui_rule,apps/tasks,apps/tasks))
$(eval $(call gui_rule,apps/drivers,apps/drivers))
$(eval $(call gui_rule,apps/disks,apps/disks,$(DISK_OBJECTS)))
$(eval $(call gui_rule,apps/install,apps/install,$(DISK_OBJECTS)))
$(eval $(call gui_rule,apps/accounts,apps/accounts))
# The apps of SYStore: built into the repository build/store, which tools/publish_store.py
# signs and publishes on GitHub (github.com/openplace1/SYStore). SYtem's disk has none of them:
# /Store/REPOS.CFG names that repository. The smoke disk has them in /Store, so the tests need
# no internet.
STORE_APPS := pairs hexview units glasslab archive klondike sudoku focus todo colors space reversi passwords reader
$(foreach app,$(filter-out archive reader,$(STORE_APPS)),$(eval $(call gui_rule,store/$(app),store/$(app))))
# Archives keeps the list and the unpacked files on its heap, which only ELF programs have
$(BUILD)/gui/store/archive.bin: $(BUILD)/apps/elf_start.o $(BUILD)/apps/gui/store/archive.o $(BUILD)/apps/lib/zip.o \
                                $(BUILD)/apps/lib/heap.o $(BUILD)/apps/lib/inflate.o $(GUI_LIB_OBJECTS) $(APP_COMMON_OBJECTS)
	@mkdir -p $(dir $@)
	$(LD) -m elf_x86_64 -static -nostdlib --build-id=none -o $@ $^
# Reader keeps the file and its laid-out page on the heap too
$(BUILD)/gui/store/reader.bin: $(BUILD)/apps/elf_start.o $(BUILD)/apps/gui/store/reader.o $(BUILD)/apps/lib/heap.o \
                               $(GUI_LIB_OBJECTS) $(APP_COMMON_OBJECTS)
	@mkdir -p $(dir $@)
	$(LD) -m elf_x86_64 -static -nostdlib --build-id=none -o $@ $^
STORE_BINS := $(foreach app,$(STORE_APPS),$(BUILD)/gui/store/$(app).bin)
STORE_IDS := PAIRS HEXVIEW UNITS GLASSLAB ARCHIVE KLONDIKE SUDOKU FOCUS TODO COLORS SPACE REVERSI PASSWORD READER
STORE_APP_PLACED := $(foreach id,$(STORE_IDS),STORE/$(id)=$(BUILD)/store/$(id))
# Drivers of SYStore's Drivers tab (tools/make_store_drivers.py): /Store/Drivers/ID and the
# record /Drivers/STORE.CFG of the ones SYtem comes with
STORE_DRIVER_IDS := $(notdir $(wildcard tools/store-drivers/*))
STORE_PLACED += $(foreach id,$(STORE_DRIVER_IDS),STORE/DRIVERS/$(id)=$(BUILD)/store-drivers/$(id)) \
                DRIVERS/STORE.CFG=$(BUILD)/store-drivers/STORE.CFG

$(BUILD)/store-drivers/.made: tools/make_store_drivers.py $(wildcard tools/store-drivers/*/*) $(addprefix $(BUILD)/drivers/,$(addsuffix .drv,$(DRIVERS)))
	@mkdir -p $(dir $@)
	python3 tools/make_store_drivers.py $(BUILD)/store-drivers tools/store-drivers $(BUILD)/drivers
	touch $@

$(BUILD)/store/.made: tools/make_store.py tools/store_sign.py $(wildcard tools/store/*/*) $(STORE_BINS)
	@mkdir -p $(dir $@)
	python3 tools/make_store.py $(BUILD)/store tools/store PAIRS=$(BUILD)/gui/store/pairs.bin \
		HEXVIEW=$(BUILD)/gui/store/hexview.bin UNITS=$(BUILD)/gui/store/units.bin \
		GLASSLAB=$(BUILD)/gui/store/glasslab.bin ARCHIVE=$(BUILD)/gui/store/archive.bin \
		KLONDIKE=$(BUILD)/gui/store/klondike.bin SUDOKU=$(BUILD)/gui/store/sudoku.bin \
		FOCUS=$(BUILD)/gui/store/focus.bin TODO=$(BUILD)/gui/store/todo.bin \
		COLORS=$(BUILD)/gui/store/colors.bin SPACE=$(BUILD)/gui/store/space.bin \
		REVERSI=$(BUILD)/gui/store/reversi.bin PASSWORD=$(BUILD)/gui/store/passwords.bin \
		READER=$(BUILD)/gui/store/reader.bin
	touch $@

# The Terminal is the shell with an app info block.
$(BUILD)/gui/apps/terminal.elf: $(BUILD)/apps/header_command.o $(BUILD)/apps/gui/apps/terminal.o $(BUILD)/apps/shell/main.o $(APP_COMMON_OBJECTS) apps/app.ld
	@mkdir -p $(dir $@)
	$(LD) -m elf_x86_64 -T apps/app.ld --defsym=APP_BASE=0x400000 --gc-sections -nostdlib -o $@ $(filter %.o,$^)

$(BUILD)/gui/%.bin: $(BUILD)/gui/%.elf
	$(OBJCOPY) -O binary $< $@

$(BUILD)/apps/browser/%.o: apps/browser/%.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -Iapps/gui/lib -MMD -MP -c $< -o $@

# ELF programs keep their sections (see the ELF tests below); $^ lists memory.o only once.
$(BUILD)/gui/apps/browser.bin: $(BUILD)/apps/elf_start.o $(BROWSER_OBJECTS) $(GUI_LIB_OBJECTS) $(HTTP_OBJECTS) $(APP_COMMON_OBJECTS)
	@mkdir -p $(dir $@)
	$(LD) -m elf_x86_64 -static -nostdlib --build-id=none -o $@ $^

# Downloads gets files over HTTP(S) into its heap, an ELF program as SYStore
$(BUILD)/gui/apps/downloads.bin: $(BUILD)/apps/elf_start.o $(BUILD)/apps/gui/apps/downloads.o $(GUI_LIB_OBJECTS) $(HTTP_OBJECTS) $(APP_COMMON_OBJECTS)
	@mkdir -p $(dir $@)
	$(LD) -m elf_x86_64 -static -nostdlib --build-id=none -o $@ $^

# SYStore downloads from HTTPS repositories, so it is an ELF program with a heap
$(BUILD)/gui/apps/store.bin: $(BUILD)/apps/elf_start.o $(BUILD)/apps/gui/apps/store.o $(BUILD)/apps/gui/apps/store_repo.o $(GUI_LIB_OBJECTS) $(HTTP_OBJECTS) $(APP_COMMON_OBJECTS)
	@mkdir -p $(dir $@)
	$(LD) -m elf_x86_64 -static -nostdlib --build-id=none -o $@ $^

$(BUILD)/gui/media.bin: $(BUILD)/apps/elf_start.o $(MEDIA_OBJECTS) $(APP_COMMON_OBJECTS)
	@mkdir -p $(dir $@)
	$(LD) -m elf_x86_64 -static -nostdlib --build-id=none -o $@ $^

$(BUILD)/web/ENTITIES.TXT: tools/make_entities.py
	@mkdir -p $(dir $@)
	python3 $< $@

$(BUILD)/web/UNICODE.DAT: tools/make_unicode.py
	@mkdir -p $(dir $@)
	python3 $< $@

$(BUILD)/fonts/EMOJI.DAT $(BUILD)/fonts/EMOJI.TXT &: tools/make_emoji.py $(EMOJI_FONT) tools/emoji-test.txt
	@mkdir -p $(BUILD)/fonts
	python3 $< $(EMOJI_FONT) $(BUILD)/fonts/EMOJI.DAT $(BUILD)/fonts/EMOJI.TXT tools/emoji-test.txt

$(BUILD)/tools/make_glyphs: tools/make_glyphs.c apps/lib/truetype.c apps/lib/picture.c apps/lib/inflate.c apps/lib/webp.c apps/lib/webp_tables.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iapps -o $@ $^

# The video decoders on the build machine, for make check
VIDEO_SOURCES := apps/lib/h264.c apps/lib/h264_mb.c apps/lib/h264_pred.c apps/lib/h264_tables.c apps/lib/mp4.c
$(BUILD)/tools/test_h264: tools/tests/test_h264.c $(VIDEO_SOURCES) apps/lib/h264.h apps/lib/h264_internal.h apps/lib/mp4.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iapps -o $@ tools/tests/test_h264.c $(VIDEO_SOURCES)

WEBP_SOURCES := apps/lib/picture.c apps/lib/inflate.c apps/lib/webp.c apps/lib/webp_tables.c
$(BUILD)/tools/mkfs_image: tools/mkfs_image.c apps/lib/mkfs.c apps/lib/mkfs_ext4.c apps/lib/mkfs.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ tools/mkfs_image.c apps/lib/mkfs.c apps/lib/mkfs_ext4.c

$(BUILD)/tools/test_webp: tools/tests/test_webp.c $(WEBP_SOURCES) apps/lib/picture.h apps/lib/webp.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iapps -o $@ tools/tests/test_webp.c $(WEBP_SOURCES) -lm

# Wi-Fi without a card: WPA2 keys and handshakes, CCMP, 802.11 frames (docs/WIFI.TXT)
$(BUILD)/tools/test_wpa: tools/tests/test_wpa.c apps/wifi/wpa.c apps/wifi/wpa.h src/crypto/sha2.c src/crypto/aes.c src/include/crypto.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Isrc/include -Iapps/wifi -o $@ tools/tests/test_wpa.c apps/wifi/wpa.c src/crypto/sha2.c src/crypto/aes.c

# AR8152's chip logic (src/drivers/alc_hw.c) against a model of the chip: QEMU has none
$(BUILD)/tools/test_alc: tools/tests/test_alc.c src/drivers/alc_hw.c src/include/alc.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Isrc/include -o $@ tools/tests/test_alc.c src/drivers/alc_hw.c

$(BUILD)/tools/test_gpu: tools/tests/test_gpu.c apps/drivers/gpu_core.c apps/drivers/gpu_output.c apps/drivers/gpu.h src/drivers/igd_rules.c src/include/igd.h src/include/gpu_extend.h src/include/gpu_recover.h \
                         src/drivers/flip.c src/include/flip.h src/drivers/gpu_ring.c src/include/gpu_ring.h \
                         src/drivers/gtt_space.c src/include/gtt_space.h src/drivers/gpu_3d.c src/include/gpu_3d.h \
                         src/include/gpu_programs.h src/drivers/gpu_sim.c src/include/gpu_sim.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iapps -Isrc/include -o $@ tools/tests/test_gpu.c apps/drivers/gpu_core.c apps/drivers/gpu_output.c src/drivers/igd_rules.c \
	    src/drivers/flip.c src/drivers/gpu_ring.c src/drivers/gtt_space.c src/drivers/gpu_3d.c src/drivers/gpu_sim.c -lm

$(BUILD)/tools/test_mp3: tools/tests/test_mp3.c apps/lib/mp3.c apps/lib/mp3_tables.c apps/lib/mp3.h apps/lib/mp3_internal.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iapps -o $@ tools/tests/test_mp3.c apps/lib/mp3.c apps/lib/mp3_tables.c -lm

AUDIO_SOURCES := apps/lib/aac.c apps/lib/aac_tables.c apps/lib/mp4.c
$(BUILD)/tools/test_aac: tools/tests/test_aac.c $(AUDIO_SOURCES) apps/lib/aac.h apps/lib/aac_internal.h apps/lib/mp4.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iapps -o $@ tools/tests/test_aac.c $(AUDIO_SOURCES) -lm

# The network driver's TCP/IP stack on the build machine, with a simulated network and clock
NET_TEST_SOURCES := $(addprefix apps/net/,$(addsuffix .c,util inet arp ip ip6 udp tcp dns dhcp service client settings))
$(BUILD)/tools/test_net: tools/tests/test_net.c $(NET_TEST_SOURCES) $(wildcard apps/net/*.h) src/include/net_api.h
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/include -Iapps -o $@ tools/tests/test_net.c $(NET_TEST_SOURCES)

# ACPI tables of the tests (tools/acpi), made by iasl of the ACPICA tools. aml_bad.asl is wrong
# on purpose: -f makes its AML anyway, for the errors test_aml expects at run time.
IASL ?= iasl
ACPI_TEST_TABLES := $(addprefix $(BUILD)/acpi/,aml_test.aml aml_bad.aml aml_rev1.aml)
$(BUILD)/acpi/%.aml: tools/acpi/%.asl
	@mkdir -p $(dir $@)
	$(IASL) $(if $(filter aml_bad,$*),-f) -p $(basename $@) $< > $(basename $@).log 2>&1 || \
		{ cat $(basename $@).log; exit 1; }

# The AML interpreter of the kernel on the build machine, with AddressSanitizer and UBSan
$(BUILD)/tools/test_aml: tools/tests/test_aml.c src/drivers/aml.c src/include/aml.h
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		-Isrc/include -o $@ tools/tests/test_aml.c src/drivers/aml.c

# The liquid glass core of the desktop (apps/gui/lib/glass.c) on the build machine
# The animation engine of the desktop (apps/gui/lib/motion.c) on the build machine
$(BUILD)/tools/test_motion: tools/tests/test_motion.c apps/gui/lib/motion.c apps/gui/lib/motion.h
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all 		-Iapps/gui/lib -o $@ tools/tests/test_motion.c apps/gui/lib/motion.c

# Sums of Start's search (apps/gui/lib/calc.c) on the build machine
$(BUILD)/tools/test_calc: tools/tests/test_calc.c apps/gui/lib/calc.c apps/gui/lib/calc.h
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		-Iapps/gui/lib -o $@ tools/tests/test_calc.c apps/gui/lib/calc.c

$(BUILD)/tools/test_draw: tools/tests/test_draw.c apps/gui/lib/gfx.c apps/gui/lib/glass.c apps/gui/lib/glass.h \
                          apps/gui/lib/gui.h apps/gui/lib/gui_internal.h src/include/draw_list.h
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		-Isrc/include -Iapps -Iapps/gui/lib -o $@ tools/tests/test_draw.c apps/gui/lib/gfx.c apps/gui/lib/glass.c -lm

$(BUILD)/tools/test_keyboard: tools/tests/test_keyboard.c src/drivers/keyboard.c src/include/keyboard.h src/include/input.h
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		-Isrc/include -o $@ tools/tests/test_keyboard.c src/drivers/keyboard.c

# The picture decoders on the heap of desktop programs (picture_heap.c), over the fuzz seeds
$(BUILD)/tools/test_picture_heap: tools/tests/test_picture_heap.c apps/gui/lib/picture_heap.c apps/lib/picture.c apps/lib/webp.c \
		apps/lib/webp_tables.c apps/lib/inflate.c
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		-Dheap_alloc=gui_heap_alloc -Dheap_free=gui_heap_free -Dheap_resize=gui_heap_resize -Dheap_shrink=gui_heap_shrink \
		-Isrc/include -Iapps -Iapps/gui/lib -o $@ $(filter %.c,$^)

# The heap of ELF programs: blocks keep their bytes, a free end goes back to the system. It keeps
# 32-bit addresses, so the test is no PIE and maps its memory below 4 GiB.
$(BUILD)/tools/test_heap: tools/tests/test_heap.c apps/lib/heap.c apps/lib/heap.h
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 $(HOST_CFLAGS) -no-pie -Isrc/include -Iapps -o $@ $(filter %.c,$^)

# Tab completion of the kernel's line editing over a made-up tree
$(BUILD)/tools/test_complete: tools/tests/test_complete.c src/proc/complete.c src/include/complete.h
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		-D_DEFAULT_SOURCE -Isrc/include -o $@ tools/tests/test_complete.c src/proc/complete.c

# Every line of the language files through tr() of apps/lib/region.c
$(BUILD)/tools/test_region: tools/tests/test_region.c apps/lib/region.c apps/lib/region.h
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		-Isrc/include -Iapps -o $@ tools/tests/test_region.c apps/lib/region.c

$(BUILD)/tools/test_vivid: tools/tests/test_vivid.c apps/gui/lib/vivid.c apps/gui/lib/vivid.h
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		-Iapps/gui/lib -o $@ tools/tests/test_vivid.c apps/gui/lib/vivid.c -lm

$(BUILD)/tools/test_games: tools/tests/test_games.c apps/gui/store/klondike_rules.h apps/gui/store/sudoku_rules.h apps/gui/store/reversi_rules.h
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		-Iapps/gui/store -o $@ tools/tests/test_games.c

$(BUILD)/tools/test_glass: tools/tests/test_glass.c apps/gui/lib/glass.c apps/gui/lib/glass.h
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		-Iapps/gui/lib -o $@ tools/tests/test_glass.c apps/gui/lib/glass.c -lm

$(BUILD)/fonts/GLYPHS.DAT: $(BUILD)/tools/make_glyphs fonts/JetBrainsMono-Regular.ttf fonts/Inter-Regular.ttf \
                          fonts/Inter-SemiBold.ttf $(BUILD)/fonts/EMOJI.DAT $(CJK_FONT) \
                          $(FONT_DIR)/NotoSansMono-Regular.ttf $(FONT_DIR)/NotoSans-Regular.ttf $(FONT_DIR)/NotoSans-Bold.ttf
	$< $(word 2,$^) $(word 3,$^) $(word 4,$^) $(word 5,$^) $(word 6,$^) $@ $(word 7,$^) $(word 8,$^) $(word 9,$^)

$(BUILD)/apps/js/%.o: apps/js/%.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

# Test programs written in C.
define c_test_rule
$(BUILD)/apps/tests/$(1).o: apps/tests/$(1).c
	@mkdir -p $$(dir $$@)
	$$(CC) $$(APP_CFLAGS) -MMD -MP -c $$< -o $$@

$(BUILD)/tests/$(1).elf: $(BUILD)/apps/header_command.o $(BUILD)/apps/tests/$(1).o $(APP_COMMON_OBJECTS) apps/app.ld
	@mkdir -p $$(dir $$@)
	$$(LD) -m elf_x86_64 -T apps/app.ld --defsym=APP_BASE=0x400000 --gc-sections -nostdlib -o $$@ $$(filter %.o,$$^)

$(BUILD)/tests/$(1).bin: $(BUILD)/tests/$(1).elf
	$$(OBJCOPY) -O binary $$< $$@
endef
$(foreach test,$(C_TESTS),$(eval $(call c_test_rule,$(test))))

# ELF programs keep their sections, .app_info among them, so no --gc-sections; the kernel tells
# them from SYB programs by their content.
define elf_test_rule
$(BUILD)/apps/tests/$(1).o: apps/tests/$(1).c
	@mkdir -p $$(dir $$@)
	$$(CC) $$(APP_CFLAGS) -MMD -MP -c $$< -o $$@

$(BUILD)/tests/$(1).elf: $(BUILD)/apps/elf_start.o $(BUILD)/apps/tests/$(1).o $(APP_COMMON_OBJECTS)
	@mkdir -p $$(dir $$@)
	$$(LD) -m elf_x86_64 -static -nostdlib --build-id=none -o $$@ $$^
endef
$(foreach test,$(ELF_TESTS),$(eval $(call elf_test_rule,$(test))))

$(BUILD)/apps/drivers/netdrv.o: apps/drivers/netdrv.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/apps/drivers/sounddrv.o: apps/drivers/sounddrv.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

# GPU.DRV's logic, also built for the host test (tools/tests/test_gpu.c)
DRIVER_LIBRARY_gpu := $(BUILD)/apps/drivers/gpu_core.o $(BUILD)/apps/drivers/gpu_output.o
$(BUILD)/apps/drivers/gpu_core.o: apps/drivers/gpu_core.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@
$(BUILD)/apps/drivers/gpu_output.o: apps/drivers/gpu_output.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

define driver_rule
$(BUILD)/apps/drivers/$(1).o: apps/drivers/$(1).c
	@mkdir -p $$(dir $$@)
	$$(CC) $$(APP_CFLAGS) -MMD -MP -c $$< -o $$@

$(BUILD)/drivers/$(1).drv: $(BUILD)/apps/elf_start.o $(BUILD)/apps/drivers/$(1).o $(DRIVER_LIBRARY_$(1)) $(APP_COMMON_OBJECTS)
	@mkdir -p $$(dir $$@)
	$$(LD) -m elf_x86_64 -static -nostdlib --build-id=none -o $$@ $$^
endef
$(foreach driver,$(DRIVERS),$(eval $(call driver_rule,$(driver))))
DRIVER_FILES := $(addprefix $(BUILD)/drivers/,$(addsuffix .drv,$(DRIVERS))) apps/drivers/DRIVERS.CFG \
                apps/drivers/NETWORK.CFG apps/drivers/HOSTS apps/drivers/ROOTS.PEM
DRIVER_PLACED := $(foreach file,$(DRIVER_FILES),DRIVERS/$(notdir $(file))=$(file))

$(BUILD)/apps/disk/%.o: apps/disk/%.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

define disk_command_rule
$(BUILD)/programs/$(1).elf: $(BUILD)/apps/header_command.o $(BUILD)/apps/disk/$(1).o $(DISK_OBJECTS) $(APP_COMMON_OBJECTS) apps/app.ld
	@mkdir -p $$(dir $$@)
	$$(LD) -m elf_x86_64 -T apps/app.ld --defsym=APP_BASE=0x400000 --gc-sections -nostdlib -o $$@ $$(filter %.o,$$^)
endef
$(foreach command,$(DISK_COMMANDS),$(eval $(call disk_command_rule,$(command))))

$(BUILD)/apps/net/%.o: apps/net/%.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

define net_command_rule
$(BUILD)/programs/$(1).elf: $(BUILD)/apps/header_command.o $(BUILD)/apps/net/$(1).o $(NET_CLIENT_OBJECTS) $(APP_COMMON_OBJECTS) apps/app.ld
	@mkdir -p $$(dir $$@)
	$$(LD) -m elf_x86_64 -T apps/app.ld --defsym=APP_BASE=0x400000 --gc-sections -nostdlib -o $$@ $$(filter %.o,$$^)
endef
$(foreach command,$(NET_COMMANDS),$(eval $(call net_command_rule,$(command))))

$(BUILD)/apps/sound/%.o: apps/sound/%.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

define sound_command_rule
$(BUILD)/programs/$(1).elf: $(BUILD)/apps/header_command.o $(BUILD)/apps/sound/$(1).o $(SOUND_CLIENT_OBJECTS) $(APP_COMMON_OBJECTS) apps/app.ld
	@mkdir -p $$(dir $$@)
	$$(LD) -m elf_x86_64 -T apps/app.ld --defsym=APP_BASE=0x400000 --gc-sections -nostdlib -o $$@ $$(filter %.o,$$^)
endef
$(foreach command,$(SOUND_COMMANDS),$(eval $(call sound_command_rule,$(command))))

$(BUILD)/apps/lib/%.o: apps/lib/%.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/apps/crypto/%.o: src/crypto/%.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/apps/tls/%.o: apps/tls/%.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

# zip and unzip: one source, ELF programs with a heap in /BIN
$(BUILD)/apps/zip/zip.o: apps/zip/zip.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/apps/zip/unzip.o: apps/zip/zip.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -DUNZIP -MMD -MP -c $< -o $@

$(BUILD)/programs/zip.bin $(BUILD)/programs/unzip.bin: $(BUILD)/programs/%.bin: $(BUILD)/apps/elf_start.o $(BUILD)/apps/zip/%.o $(LIB_OBJECTS) $(APP_COMMON_OBJECTS)
	@mkdir -p $(dir $@)
	$(LD) -m elf_x86_64 -static -nostdlib --build-id=none --gc-sections -o $@ $^

# user: the accounts, an ELF program in /BIN
$(BUILD)/apps/user/user.o: apps/user/user.c
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/programs/user.bin: $(BUILD)/apps/elf_start.o $(BUILD)/apps/user/user.o $(LIB_OBJECTS) $(APP_COMMON_OBJECTS)
	@mkdir -p $(dir $@)
	$(LD) -m elf_x86_64 -static -nostdlib --build-id=none --gc-sections -o $@ $^

$(BUILD)/programs/fetch.bin: $(BUILD)/apps/elf_start.o $(BUILD)/apps/net/fetch.o $(HTTP_OBJECTS) $(APP_COMMON_OBJECTS)
	@mkdir -p $(dir $@)
	$(LD) -m elf_x86_64 -static -nostdlib --build-id=none -o $@ $^

# ELF files SYtem refuses with a message each: 32-bit, dynamically linked, thread-local storage.
BAD_ELFS := $(BUILD)/tests/elf32.elf $(BUILD)/tests/elfdyn.elf $(BUILD)/tests/elftls.elf
$(BAD_ELFS) &: tools/make_test_elfs.py
	python3 $< $(BUILD)/tests

ELF_FILES := $(addprefix $(BUILD)/tests/,$(addsuffix .elf,$(ELF_TESTS))) $(BAD_ELFS)
ELF_PLACED := $(foreach elf,$(ELF_FILES),TESTS/$(notdir $(elf))=$(elf))

# Each command is compiled with one enabled handler; unused handlers are discarded at link time.
define command_rule
$(BUILD)/apps/command/$(1)_impl.o: apps/shell/commands.c apps/command/ids.h
	@mkdir -p $$(dir $$@)
	$$(CC) $$(APP_CFLAGS) -MMD -MP -DAPP_COMMAND_ID=$(2) -DAPP_COMMAND_NAME=$(1) -c $$< -o $$@
endef
$(eval $(call command_rule,help,1))
$(eval $(call command_rule,pwd,2))
$(eval $(call command_rule,cd,3))
$(eval $(call command_rule,ls,4))
$(eval $(call command_rule,cat,5))
$(eval $(call command_rule,touch,6))
$(eval $(call command_rule,mkdir,7))
$(eval $(call command_rule,rm,8))
$(eval $(call command_rule,rmdir,9))
$(eval $(call command_rule,edit,10))
$(eval $(call command_rule,cp,11))
$(eval $(call command_rule,mv,12))
$(eval $(call command_rule,run,13))
$(eval $(call command_rule,disks,14))
$(eval $(call command_rule,mount,15))
$(eval $(call command_rule,mem,16))
$(eval $(call command_rule,about,17))
$(eval $(call command_rule,echo,18))
$(eval $(call command_rule,clear,19))
$(eval $(call command_rule,reboot,20))
$(eval $(call command_rule,halt,21))
$(eval $(call command_rule,set,22))
$(eval $(call command_rule,unset,23))
$(eval $(call command_rule,atstart,24))
$(eval $(call command_rule,level,25))
$(eval $(call command_rule,ps,26))
$(eval $(call command_rule,kill,27))
$(eval $(call command_rule,elfinfo,28))
$(eval $(call command_rule,driver,29))
$(eval $(call command_rule,usb,30))
$(eval $(call command_rule,cpu,31))
$(eval $(call command_rule,power,32))
$(eval $(call command_rule,log,33))
$(eval $(call command_rule,find,34))
$(eval $(call command_rule,grep,35))
$(eval $(call command_rule,wc,36))
$(eval $(call command_rule,head,37))
$(eval $(call command_rule,tail,38))
$(eval $(call command_rule,date,39))

$(BUILD)/programs/%.elf: $(BUILD)/apps/header_command.o $(BUILD)/apps/command/main.o $(BUILD)/apps/command/%_impl.o $(APP_COMMON_OBJECTS) $(COMMAND_SHARED_OBJECTS) apps/app.ld
	@mkdir -p $(dir $@)
	$(LD) -m elf_x86_64 -T apps/app.ld --defsym=APP_BASE=0x400000 --gc-sections -nostdlib -o $@ $(filter %.o,$^)

$(BUILD)/programs/%.bin: $(BUILD)/programs/%.elf
	$(OBJCOPY) -O binary $< $@

# Test programs and examples of the old formats go to /TESTS on the demo disk.
$(BUILD)/tests/%.bin: apps/tests/%.asm
	@mkdir -p $(dir $@)
	$(NASM) -f bin $< -o $@

TESTS := hello ring ioprobe memprobe leveltry legacy1 legacy2 $(C_TESTS)
TEST_BINS := $(addprefix $(BUILD)/tests/,$(addsuffix .bin,$(TESTS))) $(BUILD)/gui/tests/crashwin.bin $(BUILD)/gui/tests/gpubench.bin $(BUILD)/gui/tests/recover.bin
TEST_PLACED := $(foreach test,$(TESTS),TESTS/$(test).bin=$(BUILD)/tests/$(test).bin) TESTS/WINCRASH.BIN=$(BUILD)/gui/tests/crashwin.bin TESTS/GPUBENCH.BIN=$(BUILD)/gui/tests/gpubench.bin TESTS/RECOVER.BIN=$(BUILD)/gui/tests/recover.bin

# Wallpapers for /PICTURES/WALLPAPR, drawn again only when their script changes.
WALLPAPERS := $(BUILD)/wallpapers
$(WALLPAPERS)/.made: tools/make_wallpapers.py
	@rm -rf $(WALLPAPERS)
	python3 $< $(WALLPAPERS)
	@touch $@

# Documents for /DOCS.
DOCS := $(wildcard docs/*.TXT)
DOCS_PLACED := $(foreach doc,$(DOCS),DOCS/$(notdir $(doc))=$(doc)) DOCS/LICENSE.TXT=LICENSE

# GRUB for the USB image and for the installer (/BOOT of the system volume): core.img for
# BIOS (in a BIOS boot partition; its configuration on the EFI partition with /boot/sytem.id,
# found by grub/early-bios.cfg, else GPT partition 2)
# and loaders for 64- and 32-bit UEFI.
GRUB_MODULES := normal configfile multiboot part_gpt part_msdos fat ext2 exfat search search_fs_file test echo boot ls
GRUB_IMAGES := $(BUILD)/grub/boot.img $(BUILD)/grub/core.img $(BUILD)/grub/BOOTX64.EFI $(BUILD)/grub/BOOTIA32.EFI
GRUB_LIB ?= /usr/lib/grub

$(BUILD)/grub/boot.img: $(GRUB_LIB)/i386-pc/boot.img
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/grub/core.img: grub/early-bios.cfg
	@mkdir -p $(dir $@)
	grub-mkimage -d $(GRUB_LIB)/i386-pc -O i386-pc -o $@ -c grub/early-bios.cfg -p '(,gpt2)/boot/grub' $(GRUB_MODULES) biosdisk ntldr

$(BUILD)/grub/BOOTX64.EFI:
	@mkdir -p $(dir $@)
	grub-mkimage -d $(GRUB_LIB)/x86_64-efi -O x86_64-efi -o $@ -p /boot/grub $(GRUB_MODULES) efi_gop all_video chain

$(BUILD)/grub/BOOTIA32.EFI:
	@mkdir -p $(dir $@)
	grub-mkimage -d $(GRUB_LIB)/i386-efi -O i386-efi -o $@ -p /boot/grub $(GRUB_MODULES) efi_gop all_video

BOOT_PLACED := BOOT/KERNEL.ELF=$(KERNEL) BOOT/BOOT.IMG=$(BUILD)/grub/boot.img BOOT/CORE.IMG=$(BUILD)/grub/core.img \
               BOOT/BOOTX64.EFI=$(BUILD)/grub/BOOTX64.EFI BOOT/BOOTIA32.EFI=$(BUILD)/grub/BOOTIA32.EFI

# SYboot (README: SYboot): SYtem's own boot loader for 64-bit UEFI, position independent C and
# a trampoline into 32-bit protected mode, made into a PE32+ image without relocations
SYBOOT := $(BUILD)/syboot/SYBOOT.EFI
SYBOOT_CFLAGS := -m64 -std=c11 -O2 -Wall -Wextra -Werror -ffreestanding -fno-stack-protector -fno-stack-check -fpie \
                 -fshort-wchar -mno-red-zone -mgeneral-regs-only -fno-asynchronous-unwind-tables \
                 -fno-tree-loop-distribute-patterns -Iboot/syboot

$(BUILD)/syboot/%.o: boot/syboot/%.c $(wildcard boot/syboot/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(SYBOOT_CFLAGS) -c $< -o $@

$(BUILD)/syboot/trampoline.o: boot/syboot/trampoline.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 $< -o $@

$(BUILD)/syboot/syboot.elf: boot/syboot/syboot.ld $(BUILD)/syboot/syboot.o $(BUILD)/syboot/syboot_core.o $(BUILD)/syboot/trampoline.o
	$(LD) -pie --no-dynamic-linker -z norelro -z noexecstack -T boot/syboot/syboot.ld -o $@ $(filter %.o,$^)

$(SYBOOT): $(BUILD)/syboot/syboot.elf tools/make_efi.py
	python3 tools/make_efi.py $< $@

# SYboot for BIOS: SYBOOT.BIN, 32-bit code at 0x20000 that calls the BIOS from protected mode
# (GRUB's ntldr or SYboot's own MBR loads it), and the MBR (mbr.asm)
SYBOOT_BIN := $(BUILD)/syboot-bios/SYBOOT.BIN
SYBOOT_MBR := $(BUILD)/syboot-bios/MBR.BIN
SYBOOT_BIOS_CFLAGS := -m32 -march=i686 -std=c11 -O2 -Wall -Wextra -Werror -ffreestanding -fno-pie -fno-stack-protector -mno-red-zone \
                      -fno-stack-check -mgeneral-regs-only -fno-asynchronous-unwind-tables \
                      -fno-tree-loop-distribute-patterns -Iboot/syboot -Iapps/drivers -Isrc/include

$(BUILD)/syboot-bios/%.o: boot/syboot/%.c $(wildcard boot/syboot/*.h) apps/drivers/gpu.h
	@mkdir -p $(dir $@)
	$(CC) $(SYBOOT_BIOS_CFLAGS) -c $< -o $@

# GPU.DRV's native mode and the kernel's GTT check, for Intel panels that VBE only scales
$(BUILD)/syboot-bios/gpu_core.o: apps/drivers/gpu_core.c apps/drivers/gpu.h
	@mkdir -p $(dir $@)
	$(CC) $(SYBOOT_BIOS_CFLAGS) -c $< -o $@

$(BUILD)/syboot-bios/flip.o: src/drivers/flip.c src/include/flip.h
	@mkdir -p $(dir $@)
	$(CC) $(SYBOOT_BIOS_CFLAGS) -c $< -o $@

$(BUILD)/syboot-bios/bios_entry.o: boot/syboot/bios_entry.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf32 $< -o $@

$(BUILD)/syboot-bios/syboot.elf: boot/syboot/bios.ld $(BUILD)/syboot-bios/bios_entry.o $(BUILD)/syboot-bios/bios.o \
                                 $(BUILD)/syboot-bios/bios_core.o $(BUILD)/syboot-bios/syboot_core.o $(BUILD)/syboot-bios/gpu_core.o $(BUILD)/syboot-bios/flip.o
	$(LD) -m elf_i386 -nostdlib -z noexecstack --no-warn-rwx-segments -T boot/syboot/bios.ld -o $@ $(filter %.o,$^)

$(SYBOOT_BIN): $(BUILD)/syboot-bios/syboot.elf
	$(OBJCOPY) -O binary $< $@

$(SYBOOT_MBR): boot/syboot/mbr.asm
	@mkdir -p $(dir $@)
	$(NASM) -f bin $< -o $@

# The clock of the Ironlake GPU (src/drivers/gpu_clock.c) against a model of the hub's registers
$(BUILD)/tools/test_gpu_clock: tools/tests/test_gpu_clock.c src/drivers/gpu_clock.c src/include/gpu_clock.h
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Isrc/include -o $@ tools/tests/test_gpu_clock.c src/drivers/gpu_clock.c

# ZIP archives (apps/lib/zip.c, the Archives app) with an archive Python's zipfile writes
$(BUILD)/tools/test_zip: tools/tests/test_zip.c apps/lib/zip.c apps/lib/zip.h apps/lib/inflate.c
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Iapps/lib -o $@ tools/tests/test_zip.c apps/lib/zip.c apps/lib/inflate.c

$(BUILD)/tools/test.zip: tools/make_test_zip.py
	@mkdir -p $(dir $@)
	python3 tools/make_test_zip.py $@

# SYStore's repositories: REPOS.CFG lines, signed indexes and app lines (docs/STORE.TXT)
$(BUILD)/tools/test_store_repo: tools/tests/test_store_repo.c apps/gui/apps/store_repo.c apps/gui/apps/store_repo.h src/crypto/ecdsa.c \
                                src/crypto/bignum.c src/crypto/sha2.c
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Isrc/include -Iapps/gui/apps -o $@ tools/tests/test_store_repo.c apps/gui/apps/store_repo.c src/crypto/ecdsa.c \
	    src/crypto/bignum.c src/crypto/sha2.c

$(BUILD)/tools/test_syboot: tools/tests/test_syboot.c boot/syboot/syboot_core.c boot/syboot/syboot_core.h
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Iboot/syboot -o $@ tools/tests/test_syboot.c boot/syboot/syboot_core.c

$(BUILD)/tools/test_syboot_bios: tools/tests/test_syboot_bios.c boot/syboot/bios_core.c boot/syboot/bios_core.h boot/syboot/syboot_core.c \
                                 apps/drivers/gpu_core.c apps/drivers/gpu.h src/drivers/flip.c src/include/flip.h
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Iboot/syboot -Iapps/drivers -Isrc/include -o $@ tools/tests/test_syboot_bios.c boot/syboot/bios_core.c \
	    boot/syboot/syboot_core.c apps/drivers/gpu_core.c src/drivers/flip.c

# A GPT and an MBR disk with FAT32 for test_syboot_bios
$(BUILD)/tools/syboot-gpt.img: tools/make_syboot_disk.py tools/make_demo_disk.py tools/make_usb_image.py
	@mkdir -p $(dir $@)
	python3 tools/make_syboot_disk.py $@ $(BUILD)/tools/syboot-mbr.img

# UEFI firmware for run-live-efi and make check (skipped when missing)
OVMF_CODE ?= /usr/share/edk2/x64/OVMF_CODE.4m.fd
OVMF_VARS ?= /usr/share/edk2/x64/OVMF_VARS.4m.fd

# The live USB image (GPT, GRUB on BIOS and UEFI, the system volume as a RAM disk)
# The word of the boot screen for the compositor, from the kernel's copy (tools/make_boot_logo.py)
$(BUILD)/BOOTLOGO.DAT: src/drivers/boot_logo.h tools/make_boot_logo.py
	@mkdir -p $(dir $@)
	python3 tools/make_boot_logo.py --dat $< $@

USB_IMAGE := $(BUILD)/sytem-usb.img
usb: $(USB_IMAGE)

$(USB_IMAGE): tools/make_usb_image.py tools/make_demo_disk.py $(KERNEL) $(DEMO_DISK) $(GRUB_IMAGES) $(SYBOOT) $(SYBOOT_BIN)
	python3 tools/make_usb_image.py $@ $(KERNEL) $(DEMO_DISK) $(BUILD)/grub $(SYBOOT) $(SYBOOT_BIN)

# The same image whose MBR starts SYboot on BIOS instead of GRUB (README: SYboot)
USB_SYBOOT_IMAGE := $(BUILD)/sytem-usb-syboot.img
usb-syboot: $(USB_SYBOOT_IMAGE)

$(USB_SYBOOT_IMAGE): tools/make_usb_image.py tools/make_demo_disk.py $(KERNEL) $(DEMO_DISK) $(GRUB_IMAGES) $(SYBOOT) $(SYBOOT_BIN) $(SYBOOT_MBR)
	python3 tools/make_usb_image.py $@ $(KERNEL) $(DEMO_DISK) $(BUILD)/grub $(SYBOOT) $(SYBOOT_BIN) $(SYBOOT_MBR)

$(BUILD)/sounds/.made: tools/make_sounds.py
	python3 tools/make_sounds.py $(BUILD)/sounds
	@touch $@

DISK_INPUTS := tools/make_demo_disk.py $(KERNEL) $(GRUB_IMAGES) $(wildcard tools/disk/*.* tools/disk/*/*.*) $(SHELL_BIN) $(TEST_BINS) $(ELF_FILES) $(DRIVER_FILES) $(COMMAND_BINS) $(NET_COMMAND_BINS) $(GUI_BINS) $(WALLPAPERS)/.made $(BUILD)/store/.made $(BUILD)/store-drivers/.made $(DOCS) \
              $(WEB_FILES) $(FONT_SOURCES) apps/browser/OFL.TXT $(CJK_FONT) $(wildcard fonts/*.ttf fonts/*.TXT) $(BUILD)/fonts/EMOJI.DAT $(BUILD)/fonts/GLYPHS.DAT $(BUILD)/fonts/EMOJI.TXT $(GUI_DATA) $(ICON_FILES) $(ICON_SET_FILES) $(SHELL_DATA) $(wildcard lang/*.TXT) $(BUILD)/BOOTLOGO.DAT $(GUI_THEME_FILES) $(BUILD)/sounds/.made $(MEDIA_FILES)

$(DEMO_DISK): $(DISK_INPUTS) tools/store-repos.cfg
	@mkdir -p $(dir $@)
	python3 $< $@ $(SHELL_BIN) -- $(COMMAND_BINS) $(NET_COMMAND_BINS) -- $(TEST_PLACED) $(ELF_PLACED) $(DRIVER_PLACED) $(GUI_PLACED) $(DOCS_PLACED) \
		$(WEB_PLACED) $(FONT_PLACED) $(GUI_DATA_PLACED) $(ICON_PLACED) $(SHELL_DATA_PLACED) $(BOOT_PLACED) PICTURES/WALLPAPR=$(WALLPAPERS) \
		$(STORE_PLACED) $(MEDIA_PLACED) STORE/REPOS.CFG=tools/store-repos.cfg

$(SMOKE_DISK): $(DISK_INPUTS) tools/smoke/SETUP.CFG
	@mkdir -p $(dir $@)
	python3 $< $@ $(SHELL_BIN) -- $(COMMAND_BINS) $(NET_COMMAND_BINS) -- $(TEST_PLACED) $(ELF_PLACED) $(DRIVER_PLACED) $(GUI_PLACED) $(DOCS_PLACED) \
		$(WEB_PLACED) $(FONT_PLACED) $(GUI_DATA_PLACED) $(ICON_PLACED) $(SHELL_DATA_PLACED) $(BOOT_PLACED) PICTURES/WALLPAPR=$(WALLPAPERS) \
		$(STORE_PLACED) $(MEDIA_PLACED) $(STORE_APP_PLACED) GUI/SETUP.CFG=tools/smoke/SETUP.CFG

check: $(ISO) $(DEMO_DISK) $(SMOKE_DISK) $(BUILD)/tools/test_h264 $(BUILD)/tools/test_aac $(BUILD)/tools/test_mp3 $(BUILD)/tools/test_gpu $(BUILD)/tools/test_alc $(BUILD)/tools/test_wpa $(BUILD)/tools/test_webp $(BUILD)/tools/mkfs_image $(USB_IMAGE) \
       $(BUILD)/tools/test_net $(BUILD)/tools/test_aml $(ACPI_TEST_TABLES) $(BUILD)/tools/test_glass $(BUILD)/tools/test_draw $(BUILD)/fonts/GLYPHS.DAT $(BUILD)/tools/test_motion $(BUILD)/tools/test_calc $(BUILD)/tools/test_games $(BUILD)/tools/test_vivid $(BUILD)/tools/test_keyboard $(BUILD)/tools/test_region $(BUILD)/tools/test_picture_heap $(BUILD)/tools/test_heap $(BUILD)/tools/test_complete fuzz-check \
       $(BUILD)/tools/test_syboot $(SYBOOT) $(BUILD)/tools/test_store_repo $(BUILD)/tools/test_zip $(BUILD)/tools/test.zip $(BUILD)/tools/test_gpu_clock \
       $(BUILD)/tools/test_syboot_bios $(BUILD)/tools/syboot-gpt.img $(SYBOOT_BIN) $(SYBOOT_MBR)
	python3 tools/check_consistency.py --self-test
	python3 tools/eu_programs.py --check src/include/gpu_programs.h
	python3 tools/translations.py
	$(BUILD)/tools/test_glass
	$(BUILD)/tools/test_draw $(BUILD)/fonts/GLYPHS.DAT
	$(BUILD)/tools/test_motion
	$(BUILD)/tools/test_calc
	$(BUILD)/tools/test_games
	$(BUILD)/tools/test_vivid
	$(BUILD)/tools/test_keyboard
	$(BUILD)/tools/test_region lang
	$(BUILD)/tools/test_complete
	$(BUILD)/tools/test_heap
	$(BUILD)/tools/test_picture_heap $(BUILD)/fuzz/seeds/picture tools/fuzz/regress/picture
	$(BUILD)/tools/test_mp3 apps/gui/media/DEMO.MP3
	$(BUILD)/tools/test_gpu
	$(BUILD)/tools/test_alc
	$(BUILD)/tools/test_wpa
	$(BUILD)/tools/test_net
	$(BUILD)/tools/test_aml $(ACPI_TEST_TABLES)
	python3 tools/check_fs.py $(ISO) $(DEMO_DISK) $(BUILD)/tools/mkfs_image $(BUILD)/fs-check
	python3 tools/check_install.py $(USB_IMAGE) $(BUILD)/install-check $(OVMF_CODE) $(OVMF_VARS)
	$(BUILD)/tools/test_syboot
	$(BUILD)/tools/test_syboot_bios $(BUILD)/tools/syboot-gpt.img $(BUILD)/tools/syboot-mbr.img
	$(BUILD)/tools/test_store_repo
	$(BUILD)/tools/test_zip $(BUILD)/tools/test.zip
	$(BUILD)/tools/test_gpu_clock
	python3 tools/check_syboot.py $(SYBOOT) $(KERNEL) $(DEMO_DISK) $(BUILD)/syboot-check $(OVMF_CODE) $(OVMF_VARS) \
	    $(SYBOOT_BIN) $(SYBOOT_MBR) $(BUILD)/grub
	python3 tools/check_store_disk.py $(DEMO_DISK) $(SMOKE_DISK)
	python3 tools/check_accounts.py $(ISO) $(SMOKE_DISK) $(BUILD)/accounts-check
	python3 tools/disk_speed.py $(ISO) $(DEMO_DISK) $(BUILD)/tools/mkfs_image $(BUILD)/speed-check 4
	tools/check_video.sh $(BUILD)/tools/test_h264 $(BUILD)/video-check
	tools/check_audio.sh $(BUILD)/tools/test_aac $(BUILD)/audio-check
	python3 tools/check_webp.py $(BUILD)/tools/test_webp $(BUILD)/webp-check
	grub-file --is-x86-multiboot $(KERNEL)
	@echo "Multiboot header OK: $(KERNEL)"
	python3 tools/smoke --stress $(ISO) $(SMOKE_DISK)

# IDE with DMA and PIO, NVMe with interrupts and polled, without KVM (README: Sterownik IDE)
disk-speed: $(ISO) $(DEMO_DISK) $(BUILD)/tools/mkfs_image
	python3 tools/disk_speed.py $(ISO) $(DEMO_DISK) $(BUILD)/tools/mkfs_image $(BUILD)/speed-check 8

smoke: $(ISO) $(SMOKE_DISK) $(DEMO_DISK) $(BUILD)/acpi/battery.aml $(BUILD)/acpi/lowbatt.aml $(BUILD)/acpi/critbatt.aml
	python3 tools/smoke $(ISO) $(SMOKE_DISK)

run: $(ISO)
	$(QEMU) -cdrom $(ISO) $(DISK_OPTION) -m 1G -accel kvm -accel tcg -rtc base=utc -boot d $(NET_OPTION) $(SOUND_OPTION)

run-headless: $(ISO)
	$(QEMU) -cdrom $(ISO) $(DISK_OPTION) -m 1G -accel kvm -accel tcg -rtc base=utc -boot d $(NET_OPTION) $(SOUND_OPTION) -nographic -serial mon:stdio

run-demo: $(ISO) $(DEMO_DISK)
	$(QEMU) -cdrom $(ISO) -drive file=$(DEMO_DISK),format=raw,if=ide,index=0 -m 1G -accel kvm -accel tcg -rtc base=utc -boot d $(NET_OPTION) $(SOUND_OPTION)

# USB keyboard, mouse and tablet on a UHCI controller (the mouse and tablet on QEMU's hub)
run-usb: $(ISO) $(DEMO_DISK)
	$(QEMU) -cdrom $(ISO) -drive file=$(DEMO_DISK),format=raw,if=ide,index=0 -m 1G -accel kvm -accel tcg -rtc base=utc -boot d $(NET_OPTION) $(SOUND_OPTION) -usb -device usb-kbd -device usb-tablet -device usb-mouse

# xHCI (USB 3) with a keyboard, a tablet and a USB stick: a copy of the demo disk in build/
# EHCI with UHCI companions (as in ICH9): a pendrive at high speed, a tablet handed to UHCI
run-ehci: $(ISO) $(DEMO_DISK)
	cp -n $(DEMO_DISK) $(BUILD)/usb-stick.img
	$(QEMU) -cdrom $(ISO) -drive file=$(DEMO_DISK),format=raw,if=ide,index=0 -m 1G -accel kvm -accel tcg -rtc base=utc -boot d $(NET_OPTION) $(SOUND_OPTION) $(EHCI_OPTIONS) -device usb-tablet,bus=ehci.0,usb_version=1 -drive if=none,id=stick,file=$(BUILD)/usb-stick.img,format=raw -device usb-storage,bus=ehci.0,drive=stick

run-xhci: $(ISO) $(DEMO_DISK)
	cp -n $(DEMO_DISK) $(BUILD)/usb-stick.img
	$(QEMU) -cdrom $(ISO) -drive file=$(DEMO_DISK),format=raw,if=ide,index=0 -m 1G -accel kvm -accel tcg -rtc base=utc -boot d $(NET_OPTION) $(SOUND_OPTION) -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 -device usb-tablet,bus=xhci.0 -drive if=none,id=stick,file=$(BUILD)/usb-stick.img,format=raw -device usb-storage,bus=xhci.0,drive=stick

run-demo-headless: $(ISO) $(DEMO_DISK)
	$(QEMU) -cdrom $(ISO) -drive file=$(DEMO_DISK),format=raw,if=ide,index=0 -m 1G -accel kvm -accel tcg -rtc base=utc -boot d $(NET_OPTION) $(SOUND_OPTION) -nographic -serial mon:stdio

demo-disk: $(DEMO_DISK)

clean:
	rm -rf $(BUILD)

# Fuzzing (tools/fuzz/README.TXT, README: Fuzzing). make fuzz builds each parser with libFuzzer,
# AddressSanitizer and UBSan (clang) and runs it FUZZ_TIME seconds from the seeds of
# make_seeds.py and the regression inputs of tools/fuzz/regress; inputs that make a target
# fail land in build/fuzz/crash-TARGET-*. make check builds the same targets with HOST_CC and
# the standalone driver and replays the regression inputs and seeds (fuzz-check).
FUZZ_CC ?= clang
FUZZ_TIME ?= 60
FUZZ_TARGETS := picture h264 elf js html fs tls aml font audio
FUZZ_FLAGS := -std=c11 -g -O1 -Wall -Wextra -Werror -fno-sanitize-recover=undefined -fno-omit-frame-pointer
FUZZ_INCLUDES := -Itools/fuzz -Iapps -Isrc/include -Iapps/gui/lib
FUZZ_HEADERS := $(wildcard tools/fuzz/*.h apps/lib/*.h apps/browser/*.h apps/js/*.h apps/tls/*.h apps/net/*.h \
                  src/include/*.h src/fs/*.h)
FUZZ_SOURCES_picture := tools/fuzz/heap_host.c $(WEBP_SOURCES)
FUZZ_SOURCES_h264 := tools/fuzz/heap_host.c $(VIDEO_SOURCES)
FUZZ_SOURCES_elf := apps/elf_info.c
FUZZ_SOURCES_js := tools/fuzz/heap_host.c $(wildcard apps/js/*.c)
FUZZ_SOURCES_html := tools/fuzz/heap_host.c apps/browser/html.c apps/browser/css.c apps/browser/page.c
FUZZ_SOURCES_fs := tools/fuzz/fs_host.c src/fs/fat.c src/fs/exfat.c src/fs/ext4.c src/fs/vfs.c
FUZZ_SOURCES_tls := tools/fuzz/heap_host.c tools/fuzz/tls_client.c apps/tls/tls.c apps/tls/x509.c $(wildcard src/crypto/*.c)
FUZZ_SOURCES_aml := src/drivers/aml.c
FUZZ_SOURCES_font := tools/fuzz/heap_host.c apps/lib/truetype.c
FUZZ_SOURCES_audio := tools/fuzz/heap_host.c apps/lib/mp3.c apps/lib/mp3_tables.c apps/lib/aac.c apps/lib/aac_tables.c
FUZZ_EXTRA_fs := -include tools/fuzz/fs_vmm.h -Isrc/fs
FUZZ_LIBS_picture := -lm
FUZZ_LIBS_audio := -lm

define fuzz_rule
$(BUILD)/fuzz/fuzz_$(1): tools/fuzz/fuzz_$(1).c $$(FUZZ_SOURCES_$(1)) $$(FUZZ_HEADERS)
	@mkdir -p $$(dir $$@)
	$$(FUZZ_CC) $$(FUZZ_FLAGS) -fsanitize=fuzzer,address,undefined $$(FUZZ_INCLUDES) $$(FUZZ_EXTRA_$(1)) \
		-o $$@ $$< $$(FUZZ_SOURCES_$(1)) $$(FUZZ_LIBS_$(1))
$(BUILD)/fuzz-check/fuzz_$(1): tools/fuzz/fuzz_$(1).c tools/fuzz/standalone.c $$(FUZZ_SOURCES_$(1)) $$(FUZZ_HEADERS)
	@mkdir -p $$(dir $$@)
	$$(HOST_CC) $$(FUZZ_FLAGS) -D_DEFAULT_SOURCE -fsanitize=address,undefined $$(FUZZ_INCLUDES) $$(FUZZ_EXTRA_$(1)) \
		-o $$@ $$< tools/fuzz/standalone.c $$(FUZZ_SOURCES_$(1)) $$(FUZZ_LIBS_$(1))
endef
$(foreach target,$(FUZZ_TARGETS),$(eval $(call fuzz_rule,$(target))))

$(BUILD)/fuzz/seeds/.done: tools/fuzz/make_seeds.py $(ISO) $(BUILD)/tools/mkfs_image $(ACPI_TEST_TABLES) $(BUILD)/acpi/battery.aml \
                          tools/smoke/smoke-video.mp4 tools/smoke/smoke-mse.mp4 apps/drivers/ROOTS.PEM fonts/Inter-Regular.ttf
	python3 tools/fuzz/make_seeds.py $(BUILD)/fuzz/seeds $(BUILD)
	@touch $@

fuzz: $(addprefix $(BUILD)/fuzz/fuzz_,$(FUZZ_TARGETS)) $(BUILD)/fuzz/seeds/.done
	@for target in $(FUZZ_TARGETS); do \
		mkdir -p $(BUILD)/fuzz/corpus/$$target; \
		echo "fuzz_$$target: $(FUZZ_TIME) s"; \
		$(BUILD)/fuzz/fuzz_$$target -max_total_time=$(FUZZ_TIME) -timeout=20 -rss_limit_mb=2560 -print_final_stats=1 \
			-artifact_prefix=$(BUILD)/fuzz/crash-$$target- $(BUILD)/fuzz/corpus/$$target \
			$(BUILD)/fuzz/seeds/$$target $$(test -d tools/fuzz/regress/$$target && echo tools/fuzz/regress/$$target) \
			2> $(BUILD)/fuzz/$$target.log || { tail -40 $(BUILD)/fuzz/$$target.log; exit 1; }; \
		grep -h "stat::number_of_executed_runs\|stat::new_units_added" $(BUILD)/fuzz/$$target.log; \
	done

# The fuzz targets without libFuzzer, built like the other host tools: every seed and
# regression input once, then FUZZ_CHECK_RUNS changed inputs (a fixed random seed)
FUZZ_CHECK_RUNS ?= 300
fuzz-check: $(addprefix $(BUILD)/fuzz-check/fuzz_,$(FUZZ_TARGETS)) $(BUILD)/fuzz/seeds/.done
	@for target in $(FUZZ_TARGETS); do \
		$(BUILD)/fuzz-check/fuzz_$$target -runs=$(FUZZ_CHECK_RUNS) $(BUILD)/fuzz/seeds/$$target \
			$$(test -d tools/fuzz/regress/$$target && echo tools/fuzz/regress/$$target) || exit 1; \
	done

# The live USB image on a copy, with SeaBIOS or with UEFI firmware (OVMF_CODE, OVMF_VARS)
run-live: $(USB_IMAGE)
	cp $(USB_IMAGE) $(BUILD)/live-run.img
	$(QEMU) -drive file=$(BUILD)/live-run.img,format=raw -m 1G -accel kvm -accel tcg -rtc base=utc $(NET_OPTION) $(SOUND_OPTION)

run-live-efi: $(USB_IMAGE)
	cp $(USB_IMAGE) $(BUILD)/live-run.img
	cp $(OVMF_VARS) $(BUILD)/ovmf-vars.fd
	qemu-system-x86_64 -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) -drive if=pflash,format=raw,file=$(BUILD)/ovmf-vars.fd \
		-drive file=$(BUILD)/live-run.img,format=raw -m 1G -accel kvm -accel tcg -rtc base=utc $(NET_OPTION) $(SOUND_OPTION)
