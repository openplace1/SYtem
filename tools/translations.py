#!/usr/bin/env python3
"""Untranslated texts of the desktop: the English texts that programs show through tr() or
that the desktop library translates (labels, buttons, checks, headings of Setup...) must have
a line in lang/PL.TXT. Texts that were untranslated before this test are listed in
tools/untranslated.txt; a new text missing from PL.TXT fails, and a listed text that has been
translated must leave the list. The other languages (lang/DE.TXT, FR, ES, IT) must translate
every text of PL.TXT and nothing else, keeping the new lines, tabs and the spaces at the ends
that join texts.

    python3 tools/translations.py           check
    python3 tools/translations.py --list    print the texts that are missing
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCES = ["apps/gui"]
# files whose string arrays are shown translated (radio groups)
ARRAY_FILES = {"setup.c", "composit.c"}
# texts that are the same in every language: names of languages in their own language
SAME = {"Polski", "English", "Deutsch", "Italiano"}  # Fran\xC3\xA7ais and Espa\xC3\xB1ol have escapes
OTHERS = ("DE", "FR", "ES", "IT")
# Calls whose first string is shown translated: tr() and the widgets and helpers that call it
CALLS = r"(?:tr|show_toast|ui_button|ui_label|ui_check|ui_radio|ui_tool|ui_status|ui_dialog|gui_toast|heading|text_line|check|button|subheading|section_title|section|pill|empty_state|pill_button)"
LITERAL = r'"((?:[^"\\\n]|\\.)*)"'
CALL = re.compile(r"\b" + CALLS + r"\s*\((?:[^;\"()]|\([^()]*\))*?((?:" + LITERAL + r"\s*)+)")


def texts_in(source):
    text = source.read_text(encoding="utf-8", errors="replace")
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    # adjacent literals are one text: "a " "b"
    found = {"".join(re.findall(LITERAL, match.group(1))) for match in CALL.finditer(text)}
    # the choices of radio groups and lists that Setup shows
    if source.name in ARRAY_FILES:
        for match in re.finditer(r"static const char \*const \w+\[\w*\] = \{([^;]*)\};", text):
            # page names of the command line (setup display) are lowercase words, not shown
            # and pictures drawn with letters (the pointer's X and .) are no texts
            found |= {t for t in re.findall(LITERAL, match.group(1))
                      if not re.fullmatch(r"[a-z]+", t) and re.search(r"[a-z]", t)}
    return found


def wanted(text):
    """Only words people read: not empty, with letters, not a path, key or format"""
    if text in SAME or not re.search(r"[A-Za-z]{2}", text) or text.startswith(("/", "%")) or "\\x" in text:
        return False
    if re.fullmatch(r"[A-Z0-9_.]+", text) or re.fullmatch(r"[\w.-]+\.[A-Za-z0-9]{1,4}", text):
        return False
    return True


KEY_END = re.compile(r"(?<!\\)=")


def split_line(line):
    """A line's key and value: the first '=' without a backslash ends the key, and "\\=" in the
    key is an equals sign of the text (apps/lib/region.c)"""
    end = KEY_END.search(line)
    if not end or not end.start():
        return None
    return line[:end.start()].replace("\\=", "="), line[end.end():]


def translated():
    keys = set()
    for line in (ROOT / "lang/PL.TXT").read_text(encoding="utf-8").splitlines():
        if line and not line.startswith("#") and split_line(line):
            keys.add(split_line(line)[0])
    return keys


def missing():
    keys = translated()
    texts = set()
    for folder in SOURCES:
        for source in sorted((ROOT / folder).rglob("*.c")):
            texts |= {t for t in texts_in(source) if wanted(t)}
    return sorted(t for t in texts if t.replace('\\"', '"') not in keys), texts


def too_large():
    """Languages that do not fit the buffer of apps/lib/region.c: read_file fails on them and
    every program silently speaks English"""
    source = (ROOT / "apps/lib/region.c").read_text(encoding="utf-8")
    found = re.search(r"#define TEXT_CAPACITY \((\d+)u \* 1024u\)", source)
    capacity = int(found.group(1)) * 1024
    return [(path.name, path.stat().st_size, capacity) for path in sorted((ROOT / "lang").glob("*.TXT"))
            if not path.name.startswith("HELP") and path.stat().st_size >= capacity]


DUPLICATES = []


def lines_of(path):
    found = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if line and not line.startswith("#") and split_line(line):
            key, value = split_line(line)
            if key in found:
                DUPLICATES.append(f"lang/{path.name} has {key!r} twice; only the first counts")
            found.setdefault(key, value)
    return found


def other_languages():
    """What the other languages lack or have too many, or translate with lost ends"""
    polish = lines_of(ROOT / "lang/PL.TXT")
    wrong = []
    for code in OTHERS:
        path = ROOT / f"lang/{code}.TXT"
        if not path.exists():
            wrong.append(f"lang/{code}.TXT is missing")
            continue
        own = lines_of(path)
        wrong += [f"lang/{code}.TXT lacks {key!r}" for key in polish if key not in own]
        wrong += [f"lang/{code}.TXT has {key!r}, which PL.TXT has not" for key in own if key not in polish]
        for key, value in own.items():
            # what the English has must stay (French may add a space before ? and :)
            ends = zip([key.endswith("\\n"), key.endswith(" "), key.startswith(" "), "\t" in key],
                       [value.endswith("\\n"), value.endswith(" "), value.startswith(" "), "\t" in value])
            if not value.strip() or any(english and not own for english, own in ends):
                wrong.append(f"lang/{code}.TXT: {key!r}={value!r} loses an end, tab or the text")
    return wrong


def main():
    large = too_large()
    for name, size, capacity in large:
        print(f"lang/{name} has {size} bytes; apps/lib/region.c reads at most {capacity - 1} (TEXT_CAPACITY)")
    if large:
        return 1
    absent, texts = missing()
    if "--list" in sys.argv:
        print("\n".join(absent))
        return 0
    known_file = ROOT / "tools/untranslated.txt"
    known = {line for line in known_file.read_text(encoding="utf-8").splitlines()
             if line and not line.startswith("#")} if known_file.exists() else set()
    new = [t for t in absent if t not in known]
    done = sorted(t for t in known if t not in absent)
    if new:
        print("Texts without a Polish line in lang/PL.TXT:")
        for t in new:
            print(f"  {t}")
    if done:
        print("Translated or gone, remove from tools/untranslated.txt:")
        for t in done:
            print(f"  {t}")
    others = other_languages() + DUPLICATES
    for line in others[:40]:
        print(line)
    if new or done or others:
        return 1
    print(f"translations: {len(texts)} texts, {len(absent)} listed as not yet translated; "
          f"{', '.join(OTHERS)} complete")
    return 0


if __name__ == "__main__":
    sys.exit(main())
