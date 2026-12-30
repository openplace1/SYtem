"""python3 tools/smoke [--stress] KERNEL.iso DEMO_DISK.img: the smoke tests (suite.py)."""

import sys

from suite import main, stress

if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "--stress":
        stress(sys.argv[2], sys.argv[3])
    elif len(sys.argv) == 3:
        main(sys.argv[1], sys.argv[2])
    else:
        raise SystemExit("usage: tools/smoke [--stress] KERNEL.iso DEMO_DISK.img")
