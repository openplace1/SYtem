#!/usr/bin/env python3
"""python3 tools/check_store_disk.py DEMO_DISK SMOKE_DISK: where SYStore's apps are (README: SYStore).

SYtem's disk (the demo disk, the USB image's data) comes with no apps in /Store: its
/Store/REPOS.CFG is tools/store-repos.cfg, the signed repository on GitHub, and the drivers of
the Drivers tab stay in /Store/Drivers. The smoke disk has every app of build/store in /Store and
no REPOS.CFG, so the tests never need the internet."""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from smoke.helpers import read_disk_file  # noqa: E402


def has(disk, path):
    try:
        read_disk_file(disk, path)
        return True
    except AssertionError:
        return False


def main(demo, smoke):
    built = ROOT / "build" / "store"
    apps = sorted(path.name for path in built.iterdir() if (path / "APP.CFG").is_file())
    if len(apps) < 10:
        raise SystemExit(f"check_store_disk: build/store has only {apps}")
    repos = (ROOT / "tools" / "store-repos.cfg").read_bytes()
    lines = [line for line in repos.decode().splitlines() if line and not line.startswith("#")]
    if len(lines) != 1 or not re.fullmatch(
            r"SYStore=https://raw\.githubusercontent\.com/openplace1/SYStore/main/pc/ key=04[0-9a-f]{128}", lines[0]):
        raise SystemExit(f"check_store_disk: tools/store-repos.cfg does not name the GitHub repository: {lines}")
    if read_disk_file(demo, "/Store/REPOS.CFG") != repos:
        raise SystemExit("check_store_disk: the demo disk's /Store/REPOS.CFG is not tools/store-repos.cfg")
    local = [app for app in apps if has(demo, f"/Store/{app}/APP.CFG")]
    if local:
        raise SystemExit(f"check_store_disk: the demo disk still has apps in /Store: {local}")
    drivers = sorted(path.name for path in (ROOT / "tools" / "store-drivers").iterdir())
    if not drivers or any(not has(demo, f"/Store/Drivers/{driver}/DRIVER.CFG") for driver in drivers):
        raise SystemExit("check_store_disk: the demo disk lacks the drivers of /Store/Drivers")
    missing = [app for app in apps if not has(smoke, f"/Store/{app}/APP.CFG")]
    if missing or has(smoke, "/Store/REPOS.CFG"):
        raise SystemExit(f"check_store_disk: the smoke disk lacks {missing} or names a repository")
    print(f"store disks: SYtem's disk takes {len(apps)} apps from GitHub, keeps {len(drivers)} drivers; "
          "the smoke disk has them in /Store")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    main(sys.argv[1], sys.argv[2])
