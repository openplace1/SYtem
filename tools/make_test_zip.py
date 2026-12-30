#!/usr/bin/env python3
"""make_test_zip.py OUT.ZIP: the archive tools/tests/test_zip.c reads (Python's zipfile writes it)"""
import sys
import zipfile

with zipfile.ZipFile(sys.argv[1], "w") as z:
    z.writestr(zipfile.ZipInfo("docs/"), b"")
    z.writestr("docs/readme.txt", b"Hello from a stored file.\n", compress_type=zipfile.ZIP_STORED)
    z.writestr("docs/long.txt", b"SYtem " * 5000, compress_type=zipfile.ZIP_DEFLATED)
    z.writestr("empty.txt", b"", compress_type=zipfile.ZIP_DEFLATED)
    z.writestr("../evil.txt", b"outside", compress_type=zipfile.ZIP_STORED)
    z.writestr("zażółć.txt", "gęślą jaźń".encode(), compress_type=zipfile.ZIP_DEFLATED)
    z.comment = b"an archive comment"
