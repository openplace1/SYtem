#!/usr/bin/env python3
"""make_store_drivers.py OUT SOURCE DRIVERS

The drivers of SYStore's repository: OUT/ID gets SOURCE/ID/DRIVER.CFG and the driver file it
names (File=) from DRIVERS, the folder of built drivers; the disk places OUT/ID at
/Store/Drivers/ID. OUT/STORE.CFG is /Drivers/STORE.CFG, the kernel's record of the drivers
the store installed: SYtem comes with all of them, so each can be updated or removed.

DRIVER.CFG: Name=, Developer=, Version=, File=NAME.DRV, Description= and one or more Line=,
the lines of /Drivers/DRIVERS.CFG it adds (each starts File)."""
import pathlib
import shutil
import sys


def main():
    out, source, drivers = (pathlib.Path(arg) for arg in sys.argv[1:4])
    out.mkdir(parents=True, exist_ok=True)
    record = ["# The drivers SYStore installed (the kernel writes it): ID=VERSION FILE NAME,NAME"]
    for folder in sorted(p for p in source.iterdir() if p.is_dir()):
        values, lines = {}, []
        for line in (folder / "DRIVER.CFG").read_text().splitlines():
            key, _, value = line.partition("=")
            if key.lower() == "line":
                lines.append(value)
            elif key:
                values[key.lower()] = value
        file = values["file"]
        names = [line.split("=", 1)[0].upper() for line in lines]
        if not lines or any(f"/Drivers/{file}".upper() not in line.upper() for line in lines):
            raise SystemExit(f"{folder}: every Line= must start /Drivers/{file}")
        target = out / folder.name.upper()
        target.mkdir(exist_ok=True)
        shutil.copyfile(folder / "DRIVER.CFG", target / "DRIVER.CFG")
        shutil.copyfile(drivers / file.lower(), target / file.upper())
        record.append(f"{folder.name.upper()}={values['version']} {file.upper()} {','.join(names)}")
    (out / "STORE.CFG").write_text("\r\n".join(record) + "\r\n")


if __name__ == "__main__":
    main()
