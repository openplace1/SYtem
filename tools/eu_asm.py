"""An assembler for the execution units (EU) of Intel Ironlake (Gen5) graphics: the programs of
the 3D pipeline's SF and WM (pixel shader) stages that the kernel runs (README: Grafika na GPU).

Instructions are built in Python (tools/eu_programs.py) from registers and the fields below and
come out as four dwords each, little-endian bits 0..127 of the instruction:

    dword 0   opcode, access mode, mask, dependency, quarter, thread, predicate, execution
              size, condition (on SEND: the first message register), saturate
    dword 1   files and types of the destination and the sources, the destination's register
    dword 2   source 0; on SEND of Gen5 also the shared function (bits 95:92) and a
              second copy of end-of-thread (bit 90)
    dword 3   source 1 or an immediate; on SEND the message descriptor

The bit positions are those of the Gen4/5 instruction format (as Mesa's elk_inst.h gives them
for Gen5). make check runs tools/eu_programs.py --check: it assembles instructions whose bits
are worked out by hand and makes sure src/include/gpu_programs.h is what the programs give."""

FILE_ARF, FILE_GRF, FILE_MRF, FILE_IMM = 0, 1, 2, 3
TYPES = {"UD": 0, "D": 1, "UW": 2, "W": 3, "UB": 4, "B": 5, "F": 7}
IMM_TYPES = {"UD": 0, "D": 1, "UW": 2, "W": 3, "V": 6, "F": 7}
OPCODES = {"mov": 0x01, "sel": 0x02, "not": 0x04, "and": 0x05, "or": 0x06, "xor": 0x07, "shr": 0x08,
           "shl": 0x09, "cmp": 0x10, "jmpi": 0x20, "send": 0x31, "add": 0x40, "mul": 0x41, "avg": 0x42,
           "frc": 0x43, "rndu": 0x44, "rndd": 0x45, "rnde": 0x46, "rndz": 0x47, "mac": 0x48, "mach": 0x49,
           "lzd": 0x4A, "sad2": 0x50, "sada2": 0x51, "dp4": 0x54, "dph": 0x55, "dp3": 0x56, "dp2": 0x57,
           "line": 0x59, "pln": 0x5A, "nop": 0x7E}
EXEC_SIZES = {1: 0, 2: 1, 4: 2, 8: 3, 16: 4, 32: 5}
WIDTHS = {1: 0, 2: 1, 4: 2, 8: 3, 16: 4}
STRIDES = {0: 0, 1: 1, 2: 2, 4: 3, 8: 4, 16: 5, 32: 6}
DST_STRIDES = {1: 1, 2: 2, 4: 3}
# shared functions (SEND's target) of Gen5
SFID_NULL, SFID_MATH, SFID_SAMPLER, SFID_GATEWAY, SFID_DP_READ, SFID_DP_WRITE, SFID_URB = 0, 1, 2, 3, 4, 5, 6
# conditions
COND = {"": 0, "z": 1, "e": 1, "nz": 2, "ne": 2, "g": 3, "ge": 4, "l": 5, "le": 6}
SWIZZLE_XYZW = 0xE4  # x y z w


class Reg:
    """A register region. sub is in bytes. For align1 sources the region is <vstride;width,hstride>;
    for the destination only hstride counts. Align16 operands use swizzle and writemask."""

    def __init__(self, file, nr, sub=0, type="F", vstride=8, width=8, hstride=1, swizzle=SWIZZLE_XYZW,
                 writemask=0xF, negate=False, absolute=False, value=None):
        self.file, self.nr, self.sub, self.type = file, nr, sub, type
        self.vstride, self.width, self.hstride = vstride, width, hstride
        self.swizzle, self.writemask, self.negate, self.absolute, self.value = (swizzle, writemask, negate,
                                                                               absolute, value)

    def region(self, vstride, width, hstride):
        return Reg(self.file, self.nr, self.sub, self.type, vstride, width, hstride, self.swizzle, self.writemask,
                   self.negate, self.absolute)

    def retype(self, type):
        return Reg(self.file, self.nr, self.sub, type, self.vstride, self.width, self.hstride, self.swizzle,
                   self.writemask, self.negate, self.absolute)

    def __neg__(self):
        r = self.retype(self.type)
        r.negate = not self.negate
        return r


def g(nr, sub=0, type="F", vstride=8, width=8, hstride=1):
    """A general register; sub counts elements of type, not bytes"""
    size = {"UD": 4, "D": 4, "F": 4, "UW": 2, "W": 2, "UB": 1, "B": 1}[type]
    return Reg(FILE_GRF, nr, sub * size, type, vstride, width, hstride)


def m(nr, type="F"):
    """A message register"""
    return Reg(FILE_MRF, nr, 0, type)


def null(type="UD"):
    return Reg(FILE_ARF, 0, 0, type, 8, 8, 1)


def imm(value, type="UD"):
    return Reg(FILE_IMM, 0, 0, type, value=value)


def f2u(value):
    import struct
    return struct.unpack("<I", struct.pack("<f", value))[0]


class Inst:
    def __init__(self):
        self.bits = 0

    def set(self, hi, lo, value):
        width = hi - lo + 1
        if value < 0 or value >= 1 << width:
            raise ValueError(f"{value} does not fit bits {hi}:{lo}")
        self.bits &= ~(((1 << width) - 1) << lo)
        self.bits |= value << lo

    def dwords(self):
        return [(self.bits >> (32 * i)) & 0xFFFFFFFF for i in range(4)]


class Program:
    def __init__(self, name):
        self.name = name
        self.code = []

    def emit(self, op, size, dst, src0=None, src1=None, align16=False, nomask=False, saturate=False, cond="",
             qtr=0, thread=0, pred=0, pred_inv=False, dep=0, mask_ex=False):
        i = Inst()
        i.set(6, 0, OPCODES[op])
        i.set(8, 8, 1 if align16 else 0)
        i.set(9, 9, 1 if nomask else 0)
        i.set(11, 10, dep)
        i.set(13, 12, qtr)
        i.set(15, 14, thread)
        i.set(19, 16, pred)
        i.set(20, 20, 1 if pred_inv else 0)
        i.set(23, 21, EXEC_SIZES[size])
        i.set(27, 24, COND[cond])
        i.set(28, 28, 1 if mask_ex else 0)
        i.set(31, 31, 1 if saturate else 0)
        self.dst(i, dst, align16)
        if src0 is not None:
            self.src(i, 0, src0, align16)
        if src1 is not None:
            self.src(i, 1, src1, align16)
        self.code.append(i)
        return i

    @staticmethod
    def dst(i, r, align16):
        i.set(33, 32, r.file)
        i.set(36, 34, TYPES[r.type])
        i.set(63, 63, 0)  # direct
        if align16:
            i.set(51, 48, r.writemask)
            i.set(52, 52, r.sub // 16)
        else:
            i.set(52, 48, r.sub)
        i.set(60, 53, r.nr)
        i.set(62, 61, DST_STRIDES[r.hstride])

    @staticmethod
    def src(i, n, r, align16):
        if n == 0:
            file_bits, type_bits = (38, 37), (41, 39)
        else:
            file_bits, type_bits = (43, 42), (46, 44)
        i.set(*file_bits, r.file)
        if r.file == FILE_IMM:
            i.set(*type_bits, IMM_TYPES[r.type])
            i.set(127, 96, r.value & 0xFFFFFFFF)
            return
        i.set(*type_bits, TYPES[r.type])
        base = 64 if n == 0 else 96
        if align16:
            i.set(base + 3, base + 0, (r.swizzle & 0xF))  # x (1:0), y (3:2)
            i.set(base + 4, base + 4, r.sub // 16)
            i.set(base + 19, base + 16, r.swizzle >> 4)  # z (17:16), w (19:18)
        else:
            i.set(base + 4, base + 0, r.sub)
            i.set(base + 17, base + 16, STRIDES[r.hstride])
            i.set(base + 20, base + 18, WIDTHS[r.width])
        i.set(base + 12, base + 5, r.nr)
        i.set(base + 13, base + 13, 1 if r.absolute else 0)
        i.set(base + 14, base + 14, 1 if r.negate else 0)
        i.set(base + 15, base + 15, 0)  # direct
        i.set(base + 24, base + 21, STRIDES[r.vstride] if r.vstride != 0xF else 0xF)

    def send(self, size, dst, src0, sfid, mlen, rlen, function, eot=False, header=False, base_mrf=0, qtr=0,
             nomask=False, thread=0, dst_hstride=1):
        """SEND: src0 is moved into message register base_mrf first (Gen4/5); function is the
        message descriptor's low 19 bits"""
        i = self.emit("send", size, dst, src0, imm(0, "D"), qtr=qtr, nomask=nomask, thread=thread)
        i.set(27, 24, base_mrf)
        i.set(95, 92, sfid)
        i.set(127, 96, 0)
        i.set(114, 96, function)
        i.set(115, 115, 1 if header else 0)
        i.set(120, 116, rlen)
        i.set(124, 121, mlen)
        i.set(127, 127, 1 if eot else 0)
        i.set(90, 90, 1 if eot else 0)  # Gen5 repeats end-of-thread next to the shared function
        return i

    def words(self):
        out = []
        for i in self.code:
            out += i.dwords()
        return out


# Message descriptors of Gen5 (the function bits of SEND)
def math_desc(function, saturate=False, precision=0, signed=0, data_type=0):
    return function | signed << 4 | precision << 5 | (1 if saturate else 0) << 6 | data_type << 7


MATH_INV, MATH_LOG, MATH_EXP, MATH_SQRT, MATH_RSQ, MATH_SIN, MATH_COS = 1, 2, 3, 4, 5, 6, 7


def urb_desc(opcode=0, offset=0, swizzle=0, allocate=False, used=False, complete=False):
    return (opcode | offset << 4 | swizzle << 10 | (1 if allocate else 0) << 13 | (1 if used else 0) << 14
            | (1 if complete else 0) << 15)


URB_SWIZZLE_NONE, URB_SWIZZLE_INTERLEAVE, URB_SWIZZLE_TRANSPOSE = 0, 1, 2


def sampler_desc(binding, sampler, msg_type, simd_mode):
    return binding | sampler << 8 | msg_type << 12 | simd_mode << 16


SAMPLE_SIMD16 = 2  # sampler SIMD mode of Gen5: 0 SIMD4x2, 1 SIMD8, 2 SIMD16, 3 SIMD32/64
SAMPLE_MSG_SAMPLE = 0
SAMPLE_MSG_LD = 7


def rt_write_desc(binding, msg_type, last=True, commit=False):
    """Render target write of the data port (Gen5): message type 4 is the write"""
    return binding | msg_type << 8 | (1 if last else 0) << 11 | 4 << 12 | (1 if commit else 0) << 15


RT_SIMD16_SINGLE_SOURCE = 0
RT_SIMD8_SINGLE_SOURCE_LOW = 4


def c_array(name, words):
    lines = [f"static const uint32_t {name}[] = {{"]
    for k in range(0, len(words), 4):
        lines.append("    " + ", ".join(f"0x{w:08X}u" for w in words[k:k + 4]) + ",")
    lines.append("};")
    return "\n".join(lines)
