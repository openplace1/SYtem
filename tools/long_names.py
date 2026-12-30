"""The long names of system files and folders, which older versions wrote as 8.3 names.

make_demo_disk.py gives files these names; a path keeps the components the table does not
name. Most names only change case, which the file systems ignore when they look names up. The
few that changed more (LEGACY) are also known to the kernel (legacy_names in src/fs/vfs.c): an old path
that names nothing opens the new one, so settings, shortcuts and pins of older systems still
work. Protected files only change case: the kernel compares their paths in upper case."""

# Upper case 8.3 path (without the leading slash) -> its new last component
RENAMES = {
    "DOCS": "Docs",
    "DOCS/README.TXT": "ReadMe.txt",
    "DOCS/GUIDE.TXT": "Guide.txt",
    "DOCS/PORT64.TXT": "Port64.txt",
    "DOCS/SDK.TXT": "SDK.txt",
    "DOCS/WIFI.TXT": "WiFi.txt",
    "DRIVERS": "Drivers",
    "GUI/APPS": "Apps",
    "GUI/CORE": "Core",
    "GUI/FONTS": "Fonts",
    "GUI/ICONS": "Icons",
    "GUI/ICONS/FLAT": "Flat",
    "GUI/ICONS/COLOR": "Color",
    "GUI/THEMES": "Themes",
    "GUI/SOUNDS": "Sounds",
    "GUI/WEB": "Web",
    "GUI/DESKTOP": "Desktop",
    "GUI/DESKTOP.BIN": "Desktop.bin",
    "GUI/MEDIA.BIN": "Media.bin",
    "MUSIC": "Music",
    "VIDEOS": "Videos",
    "PICTURES": "Pictures",
    "PICTURES/WALLPAPR": "Wallpapers",
    "PICTURES/SCREENS": "Screenshots",
    "STORE": "Store",
    "SYSTEM": "System",
    "SYSTEM/LANG": "Languages",
    "SYSTEM/HELP.TXT": "Help.txt",
    "SYSTEM/BOOTLOGO.DAT": "BootLogo.dat",
    "SYSTEM/SHELL.BIN": "Shell.bin",
    "TESTS": "Tests",
}
for _name in ("2048", "Accounts", "Browser", "Calendar", "Clock", "Controls", "Disks", "Drivers",
              "Files", "Install", "Downloads", "Mines", "Notepad", "Notes", "Paint", "Player", "Run", "Setup", "Snake", "Store",
              "Tasks", "Terminal", "Viewer"):
    RENAMES[f"GUI/APPS/{_name.upper()}.BIN"] = f"{_name}.bin"
for _name in ("Console", "Emoji", "Login", "Saver", "Search", "Start", "Taskbar", "Volume", "Welcome"):
    RENAMES[f"GUI/CORE/{_name.upper()}.BIN"] = f"{_name}.bin"
# Names that changed more than their case: old path -> new path, as the kernel maps them
LEGACY = {
    "GUI/APPS/CALC.BIN": "GUI/Apps/Calculator.bin",
    "GUI/APPS/CHARMAP.BIN": "GUI/Apps/CharacterMap.bin",
    "GUI/APPS/SYSINFO.BIN": "GUI/Apps/SystemInfo.bin",
    "GUI/CORE/COMPOSIT.BIN": "GUI/Core/Compositor.bin",
    "GUI/CORE/WALLPAPR.BIN": "GUI/Core/Wallpaper.bin",
    "PICTURES/WALLPAPR": "Pictures/Wallpapers",
    "PICTURES/SCREENS": "Pictures/Screenshots",
    "SYSTEM/LANG": "System/Languages",
}
for _old, _new in LEGACY.items():
    RENAMES[_old] = _new.rsplit("/", 1)[-1]
# Folders whose files get a capital first letter and a lower case type: AURORA.BMP -> Aurora.bmp
TITLE_FOLDERS = ("PICTURES/WALLPAPR", "GUI/THEMES", "GUI/SOUNDS", "MUSIC", "VIDEOS")


def long_path(path):
    """The new spelling of a path written with 8.3 names: "/PICTURES/WALLPAPR/AURORA.BMP" ->
    "/Pictures/Wallpapers/Aurora.bmp". Components the table does not know stay as they are."""
    lead = "/" if path.startswith("/") else ""
    parts = path.strip("/").split("/") if path.strip("/") else []
    result = []
    for index, part in enumerate(parts):
        old = "/".join(parts[:index + 1]).upper()
        name = RENAMES.get(old)
        if name is None and index and "/".join(parts[:index]).upper() in TITLE_FOLDERS and part == part.upper():
            stem, dot, kind = part.rpartition(".")
            name = (stem.capitalize() + dot + kind.lower()) if dot else part.capitalize()
        result.append(name if name is not None and part.upper() == part else part)
    tail = "/" if path.endswith("/") and result else ""
    return lead + "/".join(result) + tail
