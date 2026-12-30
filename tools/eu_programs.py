"""The EU programs of the kernel's 3D pipeline (src/include/gpu_3d.h), assembled by eu_asm.py.

    python3 tools/eu_programs.py src/include/gpu_programs.h          writes the header
    python3 tools/eu_programs.py --check src/include/gpu_programs.h  fails when it is stale
                                                                     (make check)

The header is kept in the tree so the kernel builds without Python; make check makes sure it
is what these programs assemble to, and tests the assembler on a few instructions whose bits
are worked out by hand below."""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from eu_asm import (FILE_GRF, FILE_MRF, Program, Reg, SAMPLE_MSG_SAMPLE, SAMPLE_SIMD16, SFID_DP_WRITE,
                    SFID_MATH, SFID_SAMPLER, SFID_URB, URB_SWIZZLE_TRANSPOSE, MATH_INV, c_array, f2u, g, imm,
                    math_desc, null, rt_write_desc, RT_SIMD16_SINGLE_SOURCE, sampler_desc, urb_desc)


def r(nr, sub, vstride, width, hstride, type="F"):
    """A region of a general register: sub in bytes"""
    return Reg(FILE_GRF, nr, sub, type, vstride, width, hstride)


def mrf(nr):
    return Reg(FILE_MRF, nr, 0, "F")


def sf_program():
    """Setup of a rectangle's attribute (one: the texture coordinates u, v). The SF unit gives
    the three vertices in g3, g4, g5 (u, v of each, from the URB) and in g1 the vertex
    position deltas; the program writes the plane of the attribute, as the WM unit wants it,
    into the URB: m1 the change along x, m2 along y, m3 the value at the first vertex."""
    p = Program("sf")
    # g6 = 1 / the deltas of the triangle (g1.3 .. g1.6): the math unit's reciprocal
    p.send(4, Reg(FILE_GRF, 6, 0, "F"), r(1, 12, 4, 4, 1), SFID_MATH, 1, 1, math_desc(MATH_INV))
    # m3 = the attribute at vertex 0
    p.emit("mov", 8, mrf(3), r(3, 0, 4, 4, 1))
    # m1 = (vertex 1 - vertex 2) * 1 / dx
    p.emit("add", 8, g(7), r(4, 0, 4, 4, 1), -r(5, 0, 4, 4, 1))
    p.emit("mul", 8, mrf(1), r(7, 0, 8, 8, 1), r(6, 0, 0, 1, 0))
    # m2 = (vertex 2 - vertex 0) * 1 / dy
    p.emit("add", 8, g(7), r(5, 0, 4, 4, 1), -r(3, 0, 4, 4, 1))
    p.emit("mul", 8, mrf(2), r(7, 0, 8, 8, 1), r(6, 8, 0, 1, 0))
    # header g0 and m1..m3 into the URB entry, and the thread ends
    p.send(8, null("F"), r(0, 0, 8, 8, 1), SFID_URB, 4, 0,
           urb_desc(swizzle=URB_SWIZZLE_TRANSPOSE, used=True, complete=True), eot=True, header=True)
    return p


def ps_program():
    """The pixel shader: 16 pixels per thread. It works out each pixel's u, v from the plane
    of g3 (Cx, Cy, C0 for u at g3.0, g3.4, g3.12; for v at g3.16, g3.20, g3.28), samples the
    texture of binding table entry 1 and writes the four channels to the render target of
    entry 0; the colour calculator blends them (CC state)."""
    p = Program("ps")
    # x and y of the 16 pixels: the four 2x2 subspans' corners (g1.4 .. g1.7 as words) plus
    # 0, 1, 0, 1 (x) and 0, 0, 1, 1 (y), the V immediates
    p.emit("add", 16, g(30, type="UW"), r(1, 8, 2, 4, 0, "UW"), imm(0x10101010, "V"))
    p.emit("add", 16, g(28, type="UW"), r(1, 10, 2, 4, 0, "UW"), imm(0x11001100, "V"))
    # relative to the primitive's origin (g1.0, g1.1 as floats)
    p.emit("add", 16, g(8), r(30, 0, 8, 8, 1, "UW"), -r(1, 0, 0, 1, 0), qtr=2)
    p.emit("add", 16, g(10), r(28, 0, 8, 8, 1, "UW"), -r(1, 4, 0, 1, 0), qtr=2)
    # u = Cx * x + C0 (LINE into the accumulator), then + Cy * y (MAC) into m2/m3
    p.emit("line", 16, null("F"), r(3, 0, 0, 1, 0), r(8, 0, 8, 8, 1), qtr=2)
    p.emit("mac", 16, mrf(2), r(3, 4, 0, 1, 0), r(10, 0, 8, 8, 1), qtr=2)
    # v the same into m4/m5
    p.emit("line", 16, null("F"), r(3, 16, 0, 1, 0), r(8, 0, 8, 8, 1), qtr=2)
    p.emit("mac", 16, mrf(4), r(3, 20, 0, 1, 0), r(10, 0, 8, 8, 1), qtr=2)
    # sample: header g0 into m1, u, v; red, green, blue, alpha come back in g12 .. g19
    p.send(16, g(12, type="UW"), r(0, 0, 8, 8, 1), SFID_SAMPLER, 5, 8,
           sampler_desc(1, 0, SAMPLE_MSG_SAMPLE, SAMPLE_SIMD16), header=True, base_mrf=1)
    # the channels into the render target write (m2 .. m9: m130 is m2 and m6 for both halves)
    for k, reg in enumerate((12, 14, 16, 18)):
        p.emit("mov", 16, mrf(130 + k), r(reg, 0, 8, 8, 1), qtr=2)
    # its header: g0 (by SEND into m0) and g1
    p.emit("mov", 8, mrf(1), r(1, 0, 8, 8, 1), nomask=True)
    p.send(16, null("UW"), r(0, 0, 8, 8, 1, "UW"), SFID_DP_WRITE, 10, 0,
           rt_write_desc(0, RT_SIMD16_SINGLE_SOURCE, last=True), eot=True, header=True)
    return p


def coordinates(p):
    """u and v of the 16 pixels from the plane of g3, into g20/g21 (u) and g22/g23 (v), as
    ps_program works them out"""
    p.emit("add", 16, g(30, type="UW"), r(1, 8, 2, 4, 0, "UW"), imm(0x10101010, "V"))
    p.emit("add", 16, g(28, type="UW"), r(1, 10, 2, 4, 0, "UW"), imm(0x11001100, "V"))
    p.emit("add", 16, g(8), r(30, 0, 8, 8, 1, "UW"), -r(1, 0, 0, 1, 0), qtr=2)
    p.emit("add", 16, g(10), r(28, 0, 8, 8, 1, "UW"), -r(1, 4, 0, 1, 0), qtr=2)
    p.emit("line", 16, null("F"), r(3, 0, 0, 1, 0), r(8, 0, 8, 8, 1), qtr=2)
    p.emit("mac", 16, g(20), r(3, 4, 0, 1, 0), r(10, 0, 8, 8, 1), qtr=2)
    p.emit("line", 16, null("F"), r(3, 16, 0, 1, 0), r(8, 0, 8, 8, 1), qtr=2)
    p.emit("mac", 16, g(22), r(3, 20, 0, 1, 0), r(10, 0, 8, 8, 1), qtr=2)


def blur_head():
    """The start of a blur pass (README: Grafika na GPU, G4b): the pixels' u and v"""
    p = Program("blur_head")
    coordinates(p)
    return p


def blur_tap(columns, first):
    """One tap of a blur pass: the texture sampled offset texels along the row (or down the
    column) from the pixel, bilinear, times weight, added to the sums in g40 .. g47. The
    kernel writes offset (dword BLUR_TAP_OFFSET) and weight (BLUR_TAP_WEIGHTS) of each tap as
    floats: the offset times the plane's change of u along x (or of v along y) is one texel."""
    p = Program("blur_tap")
    # g24.0 = the change of a texel times the offset (one value: no channel may mask it)
    p.emit("mul", 1, g(24), r(3, 20 if columns else 0, 0, 1, 0), imm(0, "F"), nomask=True)
    if columns:
        p.emit("mov", 16, mrf(2), r(20, 0, 8, 8, 1), qtr=2)
        p.emit("add", 16, mrf(4), r(22, 0, 8, 8, 1), r(24, 0, 0, 1, 0), qtr=2)
    else:
        p.emit("add", 16, mrf(2), r(20, 0, 8, 8, 1), r(24, 0, 0, 1, 0), qtr=2)
        p.emit("mov", 16, mrf(4), r(22, 0, 8, 8, 1), qtr=2)
    p.send(16, g(12, type="UW"), r(0, 0, 8, 8, 1), SFID_SAMPLER, 5, 8,
           sampler_desc(1, 0, SAMPLE_MSG_SAMPLE, SAMPLE_SIMD16), header=True, base_mrf=1)
    for k in range(4):
        p.emit("mul", 16, g(40 + 2 * k) if first else g(32 + 2 * k), r(12 + 2 * k, 0, 8, 8, 1), imm(0, "F"), qtr=2)
    if not first:
        for k in range(4):
            p.emit("add", 16, g(40 + 2 * k), r(40 + 2 * k, 0, 8, 8, 1), r(32 + 2 * k, 0, 8, 8, 1), qtr=2)
    return p


BLUR_TAP_OFFSET = 3  # dword of the offset's immediate in a tap
BLUR_TAP_WEIGHTS = (4 * 4 + 3, 5 * 4 + 3, 6 * 4 + 3, 7 * 4 + 3)  # the four muls after mul, add, mov, send


def blur_tail():
    """The sums into the render target write, as ps_program writes its colour"""
    p = Program("blur_tail")
    for k in range(4):
        p.emit("mov", 16, mrf(130 + k), r(40 + 2 * k, 0, 8, 8, 1), qtr=2)
    p.emit("mov", 8, mrf(1), r(1, 0, 8, 8, 1), nomask=True)
    p.send(16, null("UW"), r(0, 0, 8, 8, 1, "UW"), SFID_DP_WRITE, 10, 0,
           rt_write_desc(0, RT_SIMD16_SINGLE_SOURCE, last=True), eot=True, header=True)
    return p


# The constants of the lens program (README: Grafika na GPU, G4c), patched by the kernel for
# each lens as float immediates: where the map is (u, v of the source to the map's), how far a
# map texel moves a sample, dispersion, saturation and the tint
LENS_CONSTANTS = ("MAP_U_SCALE", "MAP_U_ADD", "MAP_V_SCALE", "MAP_V_ADD", "MOVE_U_SCALE", "MOVE_U_ADD",
                  "MOVE_V_SCALE", "MOVE_V_ADD", "MORE", "LESS", "GREY_PART", "SATURATION", "KEEP", "TINT_RED",
                  "TINT_GREEN", "TINT_BLUE")


def lens_program(dispersion):
    """The lens of liquid glass: each pixel reads its texel of the lens's map (binding table
    entry 2, the nearest sampler 1): red and green are how far the sample moves along x and y
    (128 is none, in 1/4 target pixels), alpha how much of the pixel the glass covers. Then it
    samples the blurred backdrop (entry 1, bilinear) that far off, three times with dispersion
    (red further, blue less), makes the colours stronger or weaker around their grey (clamped
    to 0..1 as the processor's glass does), mixes in the tint and writes alpha = cover, which
    the colour calculator blends as RENDER_OVER. Returns the program and its constant slots:
    (dword, index into LENS_CONSTANTS)."""
    p = Program("lens")
    slots = []

    def constant(name):
        slots.append((len(p.code) * 4 - 1, LENS_CONSTANTS.index(name)))

    def f(nr):
        return r(nr, 0, 8, 8, 1)

    coordinates(p)  # u in g20/g21, v in g22/g23
    # the map's texel: m2 = u * scale + add, m4 = v * scale + add
    p.emit("mul", 16, g(24), f(20), imm(0, "F"), qtr=2)
    constant("MAP_U_SCALE")
    p.emit("add", 16, mrf(2), f(24), imm(0, "F"), qtr=2)
    constant("MAP_U_ADD")
    p.emit("mul", 16, g(26), f(22), imm(0, "F"), qtr=2)
    constant("MAP_V_SCALE")
    p.emit("add", 16, mrf(4), f(26), imm(0, "F"), qtr=2)
    constant("MAP_V_ADD")
    p.send(16, g(12, type="UW"), r(0, 0, 8, 8, 1), SFID_SAMPLER, 5, 8,
           sampler_desc(2, 1, SAMPLE_MSG_SAMPLE, SAMPLE_SIMD16), header=True, base_mrf=1)
    # the move in u (g24) and v (g26), the cover (g54)
    p.emit("mul", 16, g(24), f(12), imm(0, "F"), qtr=2)
    constant("MOVE_U_SCALE")
    p.emit("add", 16, g(24), f(24), imm(0, "F"), qtr=2)
    constant("MOVE_U_ADD")
    p.emit("mul", 16, g(26), f(14), imm(0, "F"), qtr=2)
    constant("MOVE_V_SCALE")
    p.emit("add", 16, g(26), f(26), imm(0, "F"), qtr=2)
    constant("MOVE_V_ADD")
    p.emit("mov", 16, g(54), f(18), qtr=2)

    def sample_moved(factor):
        if factor is None:
            p.emit("add", 16, mrf(2), f(20), f(24), qtr=2)
            p.emit("add", 16, mrf(4), f(22), f(26), qtr=2)
        else:
            p.emit("mul", 16, g(28), f(24), imm(0, "F"), qtr=2)
            constant(factor)
            p.emit("add", 16, mrf(2), f(20), f(28), qtr=2)
            p.emit("mul", 16, g(28), f(26), imm(0, "F"), qtr=2)
            constant(factor)
            p.emit("add", 16, mrf(4), f(22), f(28), qtr=2)
        p.send(16, g(12, type="UW"), r(0, 0, 8, 8, 1), SFID_SAMPLER, 5, 8,
               sampler_desc(1, 0, SAMPLE_MSG_SAMPLE, SAMPLE_SIMD16), header=True, base_mrf=1)

    sample_moved(None)
    if dispersion:
        p.emit("mov", 16, g(42), f(14), qtr=2)  # green
        sample_moved("MORE")
        p.emit("mov", 16, g(40), f(12), qtr=2)  # red
        sample_moved("LESS")
        p.emit("mov", 16, g(44), f(16), qtr=2)  # blue
    else:
        for k in range(3):
            p.emit("mov", 16, g(40 + 2 * k), f(12 + 2 * k), qtr=2)
    # grey (77, 150, 29 in 1/256, as the processor's glass) times 1 - saturation into g46
    p.emit("mul", 16, g(46), f(40), imm(f2u(77 / 256), "F"), qtr=2)
    p.emit("mul", 16, g(48), f(42), imm(f2u(150 / 256), "F"), qtr=2)
    p.emit("add", 16, g(46), f(46), f(48), qtr=2)
    p.emit("mul", 16, g(48), f(44), imm(f2u(29 / 256), "F"), qtr=2)
    p.emit("add", 16, g(46), f(46), f(48), qtr=2)
    p.emit("mul", 16, g(46), f(46), imm(0, "F"), qtr=2)
    constant("GREY_PART")
    # each channel: c * saturation + that, clamped; times 1 - tint, plus the tint's part
    for k, name in enumerate(("TINT_RED", "TINT_GREEN", "TINT_BLUE")):
        p.emit("mul", 16, g(48), f(40 + 2 * k), imm(0, "F"), qtr=2)
        constant("SATURATION")
        p.emit("add", 16, g(48), f(48), f(46), qtr=2, saturate=True)
        p.emit("mul", 16, g(48), f(48), imm(0, "F"), qtr=2)
        constant("KEEP")
        p.emit("add", 16, mrf(130 + k), f(48), imm(0, "F"), qtr=2)
        constant(name)
    p.emit("mov", 16, mrf(133), f(54), qtr=2)
    p.emit("mov", 8, mrf(1), r(1, 0, 8, 8, 1), nomask=True)
    p.send(16, null("UW"), r(0, 0, 8, 8, 1, "UW"), SFID_DP_WRITE, 10, 0,
           rt_write_desc(0, RT_SIMD16_SINGLE_SOURCE, last=True), eot=True, header=True)
    return p, slots


def lens_layout_errors():
    """Every slot is the float immediate of a mul or add"""
    errors = []
    for dispersion in (False, True):
        p, slots = lens_program(dispersion)
        words = p.words()
        for at, _ in slots:
            op = words[at - 3]
            if op & 0x7F not in (0x40, 0x41) or (words[at - 2] >> 10 & 3) != 3 or (words[at - 2] >> 12 & 7) != 7:
                errors.append(f"lens: dword {at} is not a float immediate")
    return errors


def slot_array(name, slots):
    return (f"static const uint16_t {name}[][2] = {{" + ", ".join(f"{{{a}u, {b}u}}" for a, b in slots) + "};")


def blur_layout_errors():
    """The dwords the kernel writes must be the immediates of the right instructions"""
    errors = []
    for columns in (False, True):
        for first in (False, True):
            words = blur_tap(columns, first).words()
            if words[0] & 0x7F != 0x41 or (words[1] >> 10 & 3) != 3 or (words[1] >> 12 & 7) != 7:
                errors.append("blur: the offset is not the first instruction's float immediate")
            for at in BLUR_TAP_WEIGHTS:
                op = words[at - 3]
                if op & 0x7F != 0x41 or (words[at - 2] >> 10 & 3) != 3 or (words[at - 2] >> 12 & 7) != 7:
                    errors.append(f"blur: dword {at} is not a weight")
    return errors


def self_test():
    """A few instructions whose bits are worked out by hand from the instruction format"""
    p = Program("t")
    # mov(8) g2<1>:F g3<8;8,1>:F : opcode 1, exec size 8 (3 << 21); dst GRF (1 << 32), F (7 << 34),
    # register 2 (2 << 53), hstride 1 (1 << 61); src0 GRF (1 << 37), F (7 << 39), register 3
    # (3 << 69), width 8 (3 << 82), hstride 1 (1 << 80), vstride 8 (4 << 85)
    p.emit("mov", 8, g(2), g(3))
    want = [0x00600001,
            1 | 7 << 2 | 1 << 5 | 7 << 7 | 2 << 21 | 1 << 29,  # bits 32..63
            3 << 5 | 1 << 16 | 3 << 18 | 4 << 21,  # bits 64..95
            0]
    got = p.words()
    errors = []
    if got != want:
        errors.append(f"mov: {[hex(w) for w in got]} instead of {[hex(w) for w in want]}")
    # send of the URB with end of thread: sfid 6 at bits 95:92, eot at 127 and 90, mlen 4 at
    # 124:121, header at 115, the descriptor's used (14) and complete (15) bits
    s = Program("s")
    s.send(8, null("F"), g(0), SFID_URB, 4, 0, urb_desc(used=True, complete=True), eot=True, header=True)
    w = s.words()
    if w[2] >> 28 != 6 or not w[2] >> 26 & 1 or w[3] != (1 << 31 | 4 << 25 | 1 << 19 | 1 << 15 | 1 << 14):
        errors.append(f"send: {[hex(x) for x in w]}")
    # immediates: add(16) with a V immediate keeps its 32 bits in dword 3 and type 6 at 46:44
    v = Program("v")
    v.emit("add", 16, g(30, type="UW"), r(1, 8, 2, 4, 0, "UW"), imm(0x10101010, "V"))
    w = v.words()
    if w[3] != 0x10101010 or (w[1] >> 10 & 3) != 3 or (w[1] >> 12 & 7) != 6:
        errors.append(f"immediate: {[hex(x) for x in w]}")
    # a value too large for its field is refused
    try:
        Program("x").emit("mov", 8, g(300), g(1))
        errors.append("register 300 was taken")
    except ValueError:
        pass
    return errors


def header():
    sf, ps = sf_program(), ps_program()
    taps = {(c, f): blur_tap(c, f).words() for c in (False, True) for f in (False, True)}
    out = ["/* Made by tools/eu_programs.py from its programs (tools/eu_asm.py): do not edit. */",
           "#ifndef SYTEM_GPU_PROGRAMS_H", "#define SYTEM_GPU_PROGRAMS_H", "#include <stdint.h>", "",
           "/* SF: the plane of the texture coordinates of a rectangle */", c_array("gpu_sf_program", sf.words()), "",
           "/* WM: sample binding table entry 1, write the render target of entry 0 (16 pixels) */",
           c_array("gpu_ps_program", ps.words()), "",
           "/* Blur passes (G4b): the head, then one tap per sample (rows or columns; the first one",
           "   starts the sums), then the tail; the kernel writes each tap's offset and weight */",
           c_array("gpu_blur_head", blur_head().words()),
           c_array("gpu_blur_first_rows", taps[(False, True)]),
           c_array("gpu_blur_tap_rows", taps[(False, False)]),
           c_array("gpu_blur_first_columns", taps[(True, True)]),
           c_array("gpu_blur_tap_columns", taps[(True, False)]),
           c_array("gpu_blur_tail", blur_tail().words()),
           f"#define GPU_BLUR_TAP_OFFSET {BLUR_TAP_OFFSET}u",
           "static const uint8_t gpu_blur_tap_weights[4] = {" + ", ".join(f"{w}u" for w in BLUR_TAP_WEIGHTS) + "};",
           "",
           "/* The lens (G4c), without and with dispersion; the kernel writes the constants of each",
           "   lens into the slots: {dword, GPU_LENS_* constant} */"]
    for k, name in enumerate(LENS_CONSTANTS):
        out.append(f"#define GPU_LENS_{name} {k}u")
    out.append(f"#define GPU_LENS_CONSTANTS {len(LENS_CONSTANTS)}u")
    for dispersion, name in ((False, "plain"), (True, "dispersion")):
        p, slots = lens_program(dispersion)
        out.append(c_array(f"gpu_lens_{name}", p.words()))
        out.append(slot_array(f"gpu_lens_{name}_slots", slots))
    out += ["", "#endif", ""]
    return "\n".join(out)


def main(argv):
    errors = self_test() + blur_layout_errors() + lens_layout_errors()
    if errors:
        for e in errors:
            print("eu_programs:", e)
        return 1
    check = argv[1:2] == ["--check"]
    path = argv[2] if check else argv[1]
    text = header()
    if check:
        with open(path) as f:
            if f.read() != text:
                print(f"eu_programs: {path} is not what the programs assemble to: run python3 tools/eu_programs.py {path}")
                return 1
        print("eu_programs: assembler self-test passed, gpu_programs.h is up to date")
        return 0
    with open(path, "w") as f:
        f.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
