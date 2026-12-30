#!/usr/bin/env python3
"""Writes the named character references of HTML for the browser: one "name code [code]" line
each, sorted by name, with the semicolon where the name has one."""
import html.entities
import sys


def main():
    lines = []
    for name, text in sorted(html.entities.html5.items()):
        codes = " ".join(str(ord(character)) for character in text)
        lines.append(f"{name} {codes}\n")
    with open(sys.argv[1], "w", encoding="ascii", newline="\n") as out:
        out.writelines(lines)


if __name__ == "__main__":
    main()
