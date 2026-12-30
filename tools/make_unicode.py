#!/usr/bin/env python3
"""Writes the Unicode tables of the JavaScript engine (apps/js/unicode.c reads them).

The file is little-endian: "SYUC", a version, the number of sections, then sections of a
u32 kind, a u32 size in bytes of what follows, and the data.

  1 ID_Start and 2 ID_Continue: pairs of first and last code points
  3 upper and 4 lower case: records of a code point and three results (0 for none)
  5 simple case folding: pairs of a code point and its folding
  6 a property of regular expressions: a u32 length of its names, the names separated by
    "|" and padded to 4 bytes, then pairs of first and last code points

Python has no Script property, so scripts come from the names of characters; they cover
the letters of the common scripts, not every character of the standard.
"""

import struct
import sys
import unicodedata

MAX = 0x110000

CATEGORIES = {
    "Lu": "Uppercase_Letter", "Ll": "Lowercase_Letter", "Lt": "Titlecase_Letter",
    "Lm": "Modifier_Letter", "Lo": "Other_Letter", "Mn": "Nonspacing_Mark",
    "Mc": "Spacing_Mark", "Me": "Enclosing_Mark", "Nd": "Decimal_Number",
    "Nl": "Letter_Number", "No": "Other_Number", "Pc": "Connector_Punctuation",
    "Pd": "Dash_Punctuation", "Ps": "Open_Punctuation", "Pe": "Close_Punctuation",
    "Pi": "Initial_Punctuation", "Pf": "Final_Punctuation", "Po": "Other_Punctuation",
    "Sm": "Math_Symbol", "Sc": "Currency_Symbol", "Sk": "Modifier_Symbol",
    "So": "Other_Symbol", "Zs": "Space_Separator", "Zl": "Line_Separator",
    "Zp": "Paragraph_Separator", "Cc": "Control", "Cf": "Format", "Cs": "Surrogate",
    "Co": "Private_Use", "Cn": "Unassigned",
}
GROUPS = {
    "L": ("Letter", "Lu Ll Lt Lm Lo"), "LC": ("Cased_Letter", "Lu Ll Lt"),
    "M": ("Mark", "Mn Mc Me"), "N": ("Number", "Nd Nl No"),
    "P": ("Punctuation", "Pc Pd Ps Pe Pi Pf Po"), "S": ("Symbol", "Sm Sc Sk So"),
    "Z": ("Separator", "Zs Zl Zp"), "C": ("Other", "Cc Cf Cs Co Cn"),
}
EXTRA_GROUP_NAMES = {"M": ["Combining_Mark"], "P": ["punct"], "Nd": ["digit"], "Cc": ["cntrl"]}

# Scripts by the first words of character names: (long name, short name, prefixes)
SCRIPTS = [
    ("Latin", "Latn", ["LATIN"]), ("Greek", "Grek", ["GREEK"]),
    ("Cyrillic", "Cyrl", ["CYRILLIC"]), ("Armenian", "Armn", ["ARMENIAN"]),
    ("Hebrew", "Hebr", ["HEBREW"]), ("Arabic", "Arab", ["ARABIC"]),
    ("Syriac", "Syrc", ["SYRIAC"]), ("Thaana", "Thaa", ["THAANA"]),
    ("Devanagari", "Deva", ["DEVANAGARI"]), ("Bengali", "Beng", ["BENGALI"]),
    ("Gurmukhi", "Guru", ["GURMUKHI"]), ("Gujarati", "Gujr", ["GUJARATI"]),
    ("Oriya", "Orya", ["ORIYA"]), ("Tamil", "Taml", ["TAMIL"]),
    ("Telugu", "Telu", ["TELUGU"]), ("Kannada", "Knda", ["KANNADA"]),
    ("Malayalam", "Mlym", ["MALAYALAM"]), ("Sinhala", "Sinh", ["SINHALA"]),
    ("Thai", "Thai", ["THAI"]), ("Lao", "Laoo", ["LAO"]), ("Tibetan", "Tibt", ["TIBETAN"]),
    ("Myanmar", "Mymr", ["MYANMAR"]), ("Georgian", "Geor", ["GEORGIAN"]),
    ("Hangul", "Hang", ["HANGUL"]), ("Ethiopic", "Ethi", ["ETHIOPIC"]),
    ("Cherokee", "Cher", ["CHEROKEE"]), ("Khmer", "Khmr", ["KHMER"]),
    ("Mongolian", "Mong", ["MONGOLIAN"]), ("Hiragana", "Hira", ["HIRAGANA"]),
    ("Katakana", "Kana", ["KATAKANA"]), ("Bopomofo", "Bopo", ["BOPOMOFO"]),
    ("Han", "Hani", ["CJK UNIFIED IDEOGRAPH", "CJK COMPATIBILITY IDEOGRAPH", "IDEOGRAPHIC"]),
    ("Yi", "Yiii", ["YI SYLLABLE", "YI RADICAL"]), ("Runic", "Runr", ["RUNIC"]),
    ("Ogham", "Ogam", ["OGHAM"]), ("Braille", "Brai", ["BRAILLE"]),
    ("Coptic", "Copt", ["COPTIC"]), ("Gothic", "Goth", ["GOTHIC"]),
    ("Tifinagh", "Tfng", ["TIFINAGH"]), ("Vai", "Vaii", ["VAI"]),
]


def ranges(predicate):
    out = []
    start = None
    for c in range(MAX):
        if predicate(c):
            if start is None:
                start = c
        elif start is not None:
            out.append((start, c - 1))
            start = None
    if start is not None:
        out.append((start, MAX - 1))
    return out


def pack_ranges(rs):
    return b"".join(struct.pack("<II", a, b) for a, b in rs)


def category(c):
    return unicodedata.category(chr(c))


def section(kind, data):
    return struct.pack("<II", kind, len(data)) + data


def property_section(names, rs):
    text = "|".join(names).encode("ascii")
    text += b"\0" * (-len(text) % 4)
    return section(6, struct.pack("<I", len(text)) + text + pack_ranges(rs))


def case_records(mapping):
    out = []
    for c in range(MAX):
        if 0xD800 <= c <= 0xDFFF:
            continue
        s = chr(c)
        m = mapping(s)
        if m != s and len(m) <= 3:
            codes = [ord(x) for x in m] + [0] * (3 - len(m))
            out.append(struct.pack("<IIII", c, *codes))
    return b"".join(out)


def main():
    target = sys.argv[1]
    sections = []
    sections.append(section(1, pack_ranges(ranges(lambda c: c > 127 and chr(c).isidentifier()))))
    sections.append(section(2, pack_ranges(ranges(lambda c: c > 127 and ("a" + chr(c)).isidentifier()))))
    sections.append(section(3, case_records(str.upper)))
    sections.append(section(4, case_records(str.lower)))
    folds = []
    for c in range(MAX):
        if 0xD800 <= c <= 0xDFFF:
            continue
        f = chr(c).casefold()
        # Simple folding: one code point; full ones like ß -> ss keep the character
        if len(f) == 1 and f != chr(c):
            folds.append(struct.pack("<II", c, ord(f)))
        elif len(f) != 1:
            lower = chr(c).lower()
            if len(lower) == 1 and lower != chr(c):
                folds.append(struct.pack("<II", c, ord(lower)))
    sections.append(section(5, b"".join(folds)))

    cats = [category(c) for c in range(MAX)]

    def gc_names(short, long, extra=()):
        names = []
        for value in [short, long, *extra]:
            names += [value, "gc=" + value, "General_Category=" + value]
        return names

    for short, long in CATEGORIES.items():
        sections.append(property_section(gc_names(short, long, EXTRA_GROUP_NAMES.get(short, ())),
                                         ranges(lambda c, s=short: cats[c] == s)))
    for short, (long, members) in GROUPS.items():
        members = set(members.split())
        sections.append(property_section(gc_names(short, long, EXTRA_GROUP_NAMES.get(short, ())),
                                         ranges(lambda c, m=members: cats[c] in m)))

    binary = [
        (["Any"], lambda c: True),
        (["ASCII"], lambda c: c < 128),
        (["Assigned"], lambda c: cats[c] != "Cn"),
        (["ASCII_Hex_Digit", "AHex"], lambda c: chr(c) in "0123456789abcdefABCDEF"),
        (["Alphabetic", "Alpha"], lambda c: cats[c] in ("Lu", "Ll", "Lt", "Lm", "Lo", "Nl")
         or (cats[c] in ("Mn", "Mc") and "VOWEL SIGN" in unicodedata.name(chr(c), ""))),
        (["Lowercase", "Lower"], lambda c: cats[c] == "Ll" or (c > 127 and chr(c).islower())),
        (["Uppercase", "Upper"], lambda c: cats[c] == "Lu" or (c > 127 and chr(c).isupper())),
        (["White_Space", "space"], lambda c: chr(c).isspace() and c not in (0x1C, 0x1D, 0x1E, 0x1F)
         or c == 0x85),
        (["ID_Start", "IDS"], lambda c: chr(c).isidentifier()),
        (["ID_Continue", "IDC"], lambda c: ("a" + chr(c)).isidentifier()),
        (["XID_Start", "XIDS"], lambda c: chr(c).isidentifier()),
        (["XID_Continue", "XIDC"], lambda c: ("a" + chr(c)).isidentifier()),
        (["Noncharacter_Code_Point", "NChar"], lambda c: (c & 0xFFFE) == 0xFFFE or 0xFDD0 <= c <= 0xFDEF),
        (["Bidi_Mirrored", "Bidi_M"], lambda c: unicodedata.mirrored(chr(c)) == 1),
        (["Emoji_Presentation", "EPres"], lambda c: 0x1F300 <= c <= 0x1FAFF and cats[c] == "So"),
        (["Extended_Pictographic", "ExtPict"], lambda c: (0x1F000 <= c <= 0x1FAFF or 0x2600 <= c <= 0x27BF)
         and cats[c] in ("So", "Cn")),
        (["Emoji"], lambda c: (0x1F300 <= c <= 0x1FAFF or 0x2600 <= c <= 0x27BF) and cats[c] == "So"),
        (["Math"], lambda c: cats[c] == "Sm"),
        (["Dash"], lambda c: cats[c] == "Pd"),
        (["Hex_Digit", "Hex"], lambda c: chr(c) in "0123456789abcdefABCDEF" or 0xFF10 <= c <= 0xFF19
         or 0xFF21 <= c <= 0xFF26 or 0xFF41 <= c <= 0xFF46),
    ]
    for names, predicate in binary:
        sections.append(property_section(names, ranges(predicate)))

    names_of = [unicodedata.name(chr(c), "") for c in range(MAX)]
    for long, short, prefixes in SCRIPTS:
        rs = ranges(lambda c, p=prefixes: any(names_of[c].startswith(x + " ") or names_of[c].startswith(x + "-")
                                              or names_of[c] == x for x in p) and cats[c] != "Cn")
        names = []
        for key in ("Script", "sc", "Script_Extensions", "scx"):
            names += [key + "=" + long, key + "=" + short]
        sections.append(property_section(names, rs))
    common = ranges(lambda c: cats[c] != "Cn" and cats[c][0] in "PSZNC" and c < 0x2E80
                    and not any(names_of[c].startswith(p) for _, _, ps in SCRIPTS for p in ps))
    sections.append(property_section(["Script=Common", "sc=Common", "Script=Zyyy", "sc=Zyyy",
                                      "Script_Extensions=Common", "scx=Common"], common))

    data = b"SYUC" + struct.pack("<II", 1, len(sections)) + b"".join(sections)
    with open(target, "wb") as f:
        f.write(data)


if __name__ == "__main__":
    main()
