"""Draws SYtem's colour icons as SVG in the style of icons/File Manager.svg (a squircle with a
diagonal gradient, white symbols, a glass shine over the top half and a fine light edge):

    python3 tools/make_icon_svgs.py icons

Files.svg and logo.svg are cut from the drawings of icons/ by hand. tools/make_sic.py turns
the SVGs into the .SIC files the desktop draws."""
import sys
from pathlib import Path

W = "#fff"
def squircle(name, top, bottom, symbol, symbol_shadow=True):
    shadow = ""
    if symbol_shadow:
        # a soft darker copy under the white symbol gives it depth, like the pocket's shade
        shadow = f'<g transform="translate(0 4)" opacity="0.16">{symbol.replace(W, "#000")}</g>'
    return f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256">
<title>{name}</title>
<defs>
<linearGradient id="bg" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="{top}"/><stop offset="1" stop-color="{bottom}"/></linearGradient>
<linearGradient id="gl" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#fff" stop-opacity="0.35"/><stop offset="1" stop-color="#fff" stop-opacity="0"/></linearGradient>
<clipPath id="cp"><rect x="16" y="16" width="224" height="224" rx="51"/></clipPath>
</defs>
<rect x="16" y="16" width="224" height="224" rx="51" fill="url(#bg)"/>
<g clip-path="url(#cp)">
{shadow}
{symbol}
<rect x="16" y="16" width="224" height="112" fill="url(#gl)"/>
</g>
<rect x="17" y="17" width="222" height="222" rx="50" fill="none" stroke="#fff" stroke-opacity="0.4" stroke-width="1.5"/>
</svg>
'''

def page(name, top, bottom, symbol):
    """A file: a page with a folded corner in a gradient, white symbol, glass shine"""
    outline = "M64 24 H156 L208 76 V212 Q208 232 188 232 H64 Q44 232 44 212 V44 Q44 24 64 24 Z"
    return f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256">
<title>{name}</title>
<defs>
<linearGradient id="bg" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="{top}"/><stop offset="1" stop-color="{bottom}"/></linearGradient>
<linearGradient id="gl" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#fff" stop-opacity="0.35"/><stop offset="1" stop-color="#fff" stop-opacity="0"/></linearGradient>
<clipPath id="cp"><path d="{outline}"/></clipPath>
</defs>
<path d="{outline}" fill="url(#bg)"/>
<g clip-path="url(#cp)">
{symbol}
<path d="M156 24 V64 Q156 76 168 76 H208 Z" fill="#fff" opacity="0.55"/>
<rect x="44" y="24" width="164" height="104" fill="url(#gl)"/>
</g>
<path d="{outline}" fill="none" stroke="#fff" stroke-opacity="0.4" stroke-width="1.5"/>
</svg>
'''

def stroke(d, width=16, opacity=None):
    o = f' opacity="{opacity}"' if opacity else ""
    return f'<path d="{d}" fill="none" stroke="{W}" stroke-width="{width}" stroke-linecap="round" stroke-linejoin="round"{o}/>'

def fill(d, opacity=None):
    o = f' opacity="{opacity}"' if opacity else ""
    return f'<path d="{d}" fill="{W}"{o}/>'

def rect(x, y, w, h, r, opacity=None):
    o = f' opacity="{opacity}"' if opacity else ""
    return f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{r}" fill="{W}"{o}/>'

def circle(cx, cy, r, opacity=None, ring=None):
    o = f' opacity="{opacity}"' if opacity else ""
    if ring:
        return f'<circle cx="{cx}" cy="{cy}" r="{r}" fill="none" stroke="{W}" stroke-width="{ring}"{o}/>'
    return f'<circle cx="{cx}" cy="{cy}" r="{r}" fill="{W}"{o}/>'

def gear(cx, cy, outer, inner, teeth=8):
    import math
    points = []
    for i in range(teeth * 2):
        a0 = math.pi * i / teeth - math.pi / (teeth * 2)
        r = outer if i % 2 == 0 else outer - 22
        for k in (0, 1):
            a = a0 + (math.pi / teeth) * (0.18 + 0.64 * k)
            points.append((cx + r * math.cos(a), cy + r * math.sin(a)))
    d = "M" + " L".join(f"{x:.1f} {y:.1f}" for x, y in points) + " Z"
    hole = f"M{cx + inner} {cy} A{inner} {inner} 0 1 0 {cx - inner} {cy} A{inner} {inner} 0 1 0 {cx + inner} {cy} Z"
    return f'<path d="{d} {hole}" fill="{W}" fill-rule="evenodd"/>'

ICONS = {
    "2048": ("#FFC46B", "#F0650A", rect(60, 60, 62, 62, 14) + rect(134, 60, 62, 62, 14, 0.6) + rect(60, 134, 62, 62, 14, 0.6) + rect(134, 134, 62, 62, 14, 0.85)),
    "Accounts": ("#63E6BE", "#0B7A66", circle(128, 98, 36) + fill("M60 196 Q60 142 128 142 Q196 142 196 196 Q196 206 186 206 H70 Q60 206 60 196 Z")),
    "Browser": ("#74C0FC", "#1554B3", circle(128, 128, 72, ring=14) + stroke("M56 128 H200", 12) + stroke("M128 56 Q92 128 128 200 Q164 128 128 56", 12)),
    "Calculator": ("#8E98A8", "#2A303A", rect(64, 52, 128, 40, 10) + "".join(rect(64 + c * 46, 108 + r * 34, 36, 26, 7, 0.9 if (r, c) != (2, 2) else None) for r in range(3) for c in range(3))),
    "Calendar": ("#FF8A8A", "#C8262B", rect(52, 64, 152, 140, 22) + '<rect x="52" y="64" width="152" height="44" rx="22" fill="#000" opacity="0.18"/>' + stroke("M92 48 V78 M164 48 V78", 14) + "".join(rect(72 + c * 30, 124 + r * 26, 20, 16, 4, None) .replace(W, "#E03131") for r in range(3) for c in range(4))),
    "Character map": ("#A3B0FF", "#4632C8", stroke("M72 196 L118 64 L164 196 M88 152 H148", 16) + stroke("M170 92 Q194 80 196 104 V196 M196 132 Q168 128 166 160 Q168 196 196 180", 12)),
    "Clock": ("#5CB8FF", "#1556A0", circle(128, 128, 78, ring=14) + stroke("M128 82 V130 L162 152", 16) + circle(128, 128, 10)),
    "Controls": ("#D29BFF", "#7A1FCB", stroke("M64 92 H192 M64 164 H192", 12, 0.6) + circle(104, 92, 22) + circle(160, 164, 22)),
    "Disks": ("#A7B4C6", "#2E3A4D", rect(52, 60, 152, 136, 24) + circle(128, 118, 38).replace(W, "#3B4A60") + circle(128, 118, 10) + rect(76, 172, 40, 8, 4).replace(W, "#3B4A60")),
    "Downloads": ("#69DB7C", "#23803A", stroke("M128 52 V146 M88 108 L128 148 L168 108", 18) + stroke("M60 168 V184 Q60 200 76 200 H180 Q196 200 196 184 V168", 16)),
    "Drivers": ("#4FD3E6", "#0A6A7D", "".join(stroke(f"M{x} 48 V68 M{x} 188 V208", 10) for x in (100, 128, 156)) + "".join(stroke(f"M48 {y} H68 M188 {y} H208", 10) for y in (100, 128, 156)) + rect(68, 68, 120, 120, 22) + rect(100, 100, 56, 56, 10).replace(W, "#0E7D90")),
    "Files": None,  # from the user's File Manager.svg
    "Glass Lab": ("#A8EEF7", "#0E87A0", stroke("M104 52 V112 L64 186 Q58 202 76 204 H180 Q198 202 192 186 L152 112 V52", 14) + stroke("M92 52 H164", 14) + fill("M84 160 H172 L188 190 Q190 198 180 198 H76 Q66 198 68 190 Z", 0.7) + circle(116, 178, 6).replace(W, "#0E87A0") + circle(146, 168, 9).replace(W, "#0E87A0")),
    "Hex Viewer": ("#5C6670", "#1B1F24", stroke("M98 70 L58 128 L98 186", 16) + stroke("M158 70 L198 128 L158 186", 16) + stroke("M140 64 L116 192", 12, 0.7)),
    "Install SYtem": ("#7CC6FF", "#1A5FBF", rect(56, 150, 144, 52, 16) + circle(176, 176, 8).replace(W, "#1A5FBF") + stroke("M128 50 V122 M96 92 L128 124 L160 92", 18)),
    "Minesweeper": ("#B8E65A", "#4E8A0B", stroke("M128 52 V204 M52 128 H204 M74 74 L182 182 M182 74 L74 182", 12) + circle(128, 128, 52) + circle(112, 112, 12).replace(W, "#6AA312")),
    "Notepad": ("#FFC48A", "#E8590C", rect(64, 48, 128, 160, 18) + "".join(rect(84, 84 + i * 26, 88 if i % 3 != 2 else 56, 8, 4).replace(W, "#F08C3C") for i in range(5))),
    "Notes": ("#FFE57A", "#E8A400", fill("M60 60 Q60 52 68 52 H188 Q196 52 196 60 V160 L148 204 H68 Q60 204 60 196 Z") + fill("M148 204 V168 Q148 160 156 160 H196 Z", 0.6).replace(W, "#B87F00") + "".join(rect(82, 82 + i * 26, 92 - i * 14, 8, 4).replace(W, "#E8A400") for i in range(3))),
    "Paint": ("#FF94BC", "#C01F5D", fill("M128 48 Q204 48 208 120 Q210 156 176 152 Q156 150 156 170 Q158 204 124 206 Q52 206 50 130 Q50 48 128 48 Z") + "".join(circle(x, y, 13).replace(W, c) for x, y, c in ((96, 100, "#FF6B6B"), (136, 82, "#FFD43B"), (174, 106, "#4DABF7"), (88, 146, "#69DB7C")))),
    "Pairs": ("#BFA8FF", "#5B34D6", '<g transform="rotate(-12 106 128)">' + rect(62, 66, 84, 120, 16, 0.7) + '</g><g transform="rotate(10 150 128)">' + rect(110, 68, 84, 120, 16) + '</g>' + fill("M152 104 L162 124 L184 126 L168 140 L172 162 L152 151 L132 162 L136 140 L120 126 L142 124 Z").replace(W, "#6A45DE")),
    "Player": ("#FF8A8A", "#D11F3A", circle(128, 128, 78, 0.25) + fill("M108 84 L176 128 L108 172 Z")),
    "Run": ("#6EE7C0", "#0A7A5C", rect(48, 64, 160, 128, 22, 0.3) + stroke("M84 106 L114 128 L84 150", 14) + stroke("M128 154 H170", 14)),
    "Settings": ("#B3BAC3", "#3E454D", gear(128, 128, 82, 26, 8)),
    "Snake": ("#8EEB9C", "#1F8A3A", stroke("M64 180 H156 Q190 180 190 150 Q190 120 156 120 H100 Q66 120 66 90 Q66 62 100 62 H170", 22) + circle(178, 62, 18) + circle(184, 58, 4).replace(W, "#1F8A3A")),
    "System info": ("#8CCBFF", "#1A64C4", circle(128, 128, 78, ring=14) + circle(128, 88, 11) + rect(118, 112, 20, 64, 10)),
    "SYStore": ("#8199FF", "#2F49C9", fill("M64 92 H192 L182 196 Q180 208 168 208 H88 Q76 208 74 196 Z") + stroke("M100 96 V78 Q100 50 128 50 Q156 50 156 78 V96", 14) + circle(128, 150, 22).replace(W, "#3D58D6")),
    "Tasks": ("#E9A6FA", "#8E2BAE", rect(52, 60, 152, 136, 22, 0.3) + stroke("M64 152 L98 152 L114 108 L140 176 L158 128 L192 128", 14)),
    "Terminal": ("#3A4049", "#0B0D10", stroke("M64 96 L104 128 L64 160", 18) + stroke("M124 168 H188", 18)),
    "Tour": ("#FFB46B", "#E0560C", circle(128, 128, 78, ring=14) + fill("M128 64 L148 128 L128 192 L108 128 Z", 0.55) + fill("M128 64 L148 128 H108 Z")),
    "Units": ("#DACBFF", "#6A3FE0", '<g transform="rotate(-35 128 128)">' + rect(40, 100, 176, 56, 12) + "".join(rect(56 + i * 20, 100, 6, 18 if i % 2 else 30, 3).replace(W, "#7650E4") for i in range(8)) + '</g>'),
    "Focus": ("#FF9A8A", "#D1283A", circle(128, 132, 72, 0.3, ring=16) + stroke("M128 60 A72 72 0 1 1 60 150", 16) + stroke("M128 92 V132 L152 148", 14) + fill("M112 44 Q128 30 144 44 Z", 0.8)),
    "To-do": ("#8FA8FF", "#2C48C4", "".join(circle(78, 80 + i * 48, 14, None if i < 2 else None, ring=None if i < 2 else 8) for i in range(3)) + "".join(stroke(f"M71 {80 + i * 48} L77 {86 + i * 48} L87 {74 + i * 48}", 6).replace(W, "#3552D0") for i in range(2)) + "".join(rect(108, 74 + i * 48, 96 - i * 18, 12, 6, 0.55 if i < 2 else None) for i in range(3))),
    "Colors": ("#FFD3A8", "#E0569C", "".join(circle(x, y, 30).replace(W, c) for x, y, c in ((100, 96, "#E5484D"), (156, 96, "#FFC53D"), (184, 146, "#30A46C"), (128, 186, "#0090FF"), (72, 146, "#8E4EC6"))) + circle(128, 136, 26)),
    "Disk Space": ("#7CC4FF", "#1F5FC8", circle(128, 128, 76, 0.35) + fill("M128 128 V52 A76 76 0 0 1 202 146 Z") + fill("M128 128 L202 146 A76 76 0 0 1 150 201 Z", 0.7)),
    "Archives": ("#FFD08A", "#C9731A", rect(52, 76, 152, 128, 20) + rect(44, 56, 168, 40, 14, 0.75) + "".join(rect(120 + (i % 2) * 8, 96 + i * 12, 8, 8, 2).replace(W, "#C9731A") for i in range(6)) + rect(112, 168, 32, 26, 8).replace(W, "#C9731A") + rect(120, 174, 16, 10, 4)),
    "Reader": ("#7FE0C8", "#0E7C66", rect(64, 52, 128, 152, 16) + rect(84, 78, 60, 12, 6).replace(W, "#0E7C66") + "".join(rect(84, 104 + i * 22, 88 - (i % 2) * 24, 8, 4).replace(W, "#9AB8B0") for i in range(4))),
    "Passwords": ("#9DB4FF", "#2F49C9", stroke("M92 112 V88 Q92 52 128 52 Q164 52 164 88 V112", 18) + rect(64, 108, 128, 100, 22) + "".join(circle(92 + i * 24, 158, 8).replace(W, "#3552D0") for i in range(4)) + rect(156, 180, 24, 8, 4).replace(W, "#FFC53D")),
    "Reversi": ("#7EE2A8", "#14794A", "".join(rect(48 + i * 56, 44, 4, 168, 2, 0.35) for i in range(1, 3)) + "".join(rect(44, 48 + i * 56, 168, 4, 2, 0.35) for i in range(1, 3)) + circle(100, 100, 36).replace(W, "#1B1F23") + circle(156, 156, 36) + circle(156, 100, 36, 0.45) + circle(100, 156, 36, 0.45)),
    "Viewer": ("#66C6F0", "#1563B8", rect(48, 64, 160, 128, 20, 0.3) + fill("M60 180 L106 118 L140 160 L160 136 L196 180 Z") + circle(160, 96, 16)),
    "logo": None,
    # file kinds
    "type-folder": None,
    "type-text": ("page", "#9DB4CF", "#4D6A8C", "".join(rect(76, 104 + i * 24, 104 if i % 3 != 2 else 64, 10, 5) for i in range(5))),
    "type-image": ("page", "#7FD5F5", "#1D7FC4", fill("M64 200 L108 138 L140 178 L158 156 L192 200 Z") + circle(152, 120, 16)),
    "type-program": ("page", "#6B7480", "#22272E", stroke("M76 124 L104 146 L76 168", 14) + stroke("M118 176 H160", 14)),
    "type-link": ("page", "#C3CAD3", "#6C7684", stroke("M96 180 L156 120 M120 116 H160 V156", 18)),
    "type-file": ("page", "#D5DAE0", "#8A939E", ""),
}

def folder(name):
    """A folder like the pocket of Files"""
    return f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256">
<title>{name}</title>
<defs>
<linearGradient id="bk" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#FFE27A"/><stop offset="1" stop-color="#E89400"/></linearGradient>
<linearGradient id="pk" x1="0" y1="0" x2="0.6" y2="1"><stop offset="0" stop-color="#FFE98F"/><stop offset="1" stop-color="#F5A400"/></linearGradient>
<linearGradient id="gl" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#fff" stop-opacity="0.35"/><stop offset="1" stop-color="#fff" stop-opacity="0"/></linearGradient>
</defs>
<path d="M24 64 Q24 44 44 44 H96 Q108 44 116 54 L126 66 H212 Q232 66 232 86 V196 Q232 216 212 216 H44 Q24 216 24 196 Z" fill="url(#bk)"/>
<rect x="52" y="74" width="152" height="60" rx="8" fill="#fff" opacity="0.9"/>
<rect x="24" y="98" width="208" height="118" rx="22" fill="#B36B00" opacity="0.18" transform="translate(0 -3)"/>
<rect x="24" y="98" width="208" height="118" rx="22" fill="url(#pk)"/>
<rect x="24" y="98" width="208" height="118" rx="22" fill="none" stroke="#fff" stroke-opacity="0.5" stroke-width="1.5"/>
<rect x="24" y="98" width="208" height="58" rx="22" fill="url(#gl)"/>
</svg>
'''

def main():
    out = Path(sys.argv[1]); out.mkdir(parents=True, exist_ok=True)
    for name, spec in ICONS.items():
        if spec is None:
            continue
        if spec[0] == "page":
            text = page(name, spec[1], spec[2], spec[3])
        else:
            text = squircle(name, *spec)
        (out / f"{name}.svg").write_text(text)
    (out / "type-folder.svg").write_text(folder("type-folder"))

if __name__ == "__main__":
    main()
