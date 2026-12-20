#!/usr/bin/env python3
"""Minimal QR code encoder (ISO/IEC 18004 model 2): byte mode, EC level L or M, versions 1-10,
Reed-Solomon over GF(256)/0x11D, all 8 masks with the four penalty rules, format and version info.
Renders to text with Unicode half blocks.

    qrtext.py TEXT [--ec L|M] [--invert]
"""
import argparse
import sys

# Per version: (total codewords, {level: (ec codewords per block, [(blocks, data codewords per block), ...])})
_BLOCKS = {
    1: (26, {"L": (7, [(1, 19)]), "M": (10, [(1, 16)])}),
    2: (44, {"L": (10, [(1, 34)]), "M": (16, [(1, 28)])}),
    3: (70, {"L": (15, [(1, 55)]), "M": (26, [(1, 44)])}),
    4: (100, {"L": (20, [(1, 80)]), "M": (18, [(2, 32)])}),
    5: (134, {"L": (26, [(1, 108)]), "M": (24, [(2, 43)])}),
    6: (172, {"L": (18, [(2, 68)]), "M": (16, [(4, 27)])}),
    7: (196, {"L": (20, [(2, 78)]), "M": (18, [(4, 31)])}),
    8: (242, {"L": (24, [(2, 97)]), "M": (22, [(2, 38), (2, 39)])}),
    9: (292, {"L": (30, [(2, 116)]), "M": (22, [(3, 36), (2, 37)])}),
    10: (346, {"L": (18, [(2, 68), (2, 69)]), "M": (26, [(4, 43), (1, 44)])}),
}
for _v, (_total, _lv) in _BLOCKS.items():   # table self-check: blocks add up to the version's capacity
    for _ec, _groups in _lv.values():
        assert sum(n * (d + _ec) for n, d in _groups) == _total, _v
_ALIGN = {1: [], 2: [6, 18], 3: [6, 22], 4: [6, 26], 5: [6, 30], 6: [6, 34],
          7: [6, 22, 38], 8: [6, 24, 42], 9: [6, 26, 46], 10: [6, 28, 50]}
_EC_BITS = {"L": 1, "M": 0, "Q": 3, "H": 2}
MAX_VERSION = max(_BLOCKS)

# ---- GF(256) and Reed-Solomon ---------------------------------------------------------------------------
_EXP = [0] * 512
_LOG = [0] * 256
_x = 1
for _i in range(255):
    _EXP[_i] = _x
    _LOG[_x] = _i
    _x <<= 1
    if _x & 0x100:
        _x ^= 0x11D
for _i in range(255, 512):
    _EXP[_i] = _EXP[_i - 255]


def _gmul(a, b):
    return 0 if a == 0 or b == 0 else _EXP[_LOG[a] + _LOG[b]]


def rs_generator(n):
    """Coefficients (highest degree first, leading 1) of prod_{i<n} (x - a^i)."""
    g = [1]
    for i in range(n):
        g = [a ^ _gmul(b, _EXP[i]) for a, b in zip(g + [0], [0] + g)]
    return g


def rs_ecc(data, n):
    """The n error-correction codewords for data (polynomial remainder of data * x^n by the generator)."""
    gen = rs_generator(n)
    rem = list(data) + [0] * n
    for i in range(len(data)):
        c = rem[i]
        if c:
            for j in range(1, n + 1):
                rem[i + j] ^= _gmul(gen[j], c)
    return rem[len(data):]


# ---- BCH-coded format and version information -----------------------------------------------------------
def format_bits(ec, mask):
    data = _EC_BITS[ec] << 3 | mask
    rem = data
    for _ in range(10):
        rem = (rem << 1) ^ ((rem >> 9) * 0x537)
    return (data << 10 | rem) ^ 0x5412


def version_bits(version):
    rem = version
    for _ in range(12):
        rem = (rem << 1) ^ ((rem >> 11) * 0x1F25)
    return version << 12 | rem


# ---- symbol construction --------------------------------------------------------------------------------
def _data_codewords(data, version, ec):
    total, (ecn, groups) = _BLOCKS[version][0], _BLOCKS[version][1][ec]
    ndata = total - ecn * sum(n for n, _ in groups)
    bits = []

    def put(val, n):
        bits.extend((val >> i) & 1 for i in range(n - 1, -1, -1))
    put(0b0100, 4)
    put(len(data), 8 if version <= 9 else 16)
    for b in data:
        put(b, 8)
    cap = ndata * 8
    if len(bits) > cap:
        raise ValueError("data too long for this version")
    put(0, min(4, cap - len(bits)))
    put(0, -len(bits) % 8)
    cw = [int("".join(map(str, bits[i:i + 8])), 2) for i in range(0, len(bits), 8)]
    cw += [0xEC, 0x11] * ((ndata - len(cw)) // 2 + 1)
    cw = cw[:ndata]
    # split into blocks, append EC, interleave
    blocks, k = [], 0
    for n, d in groups:
        for _ in range(n):
            blocks.append(cw[k:k + d])
            k += d
    eccs = [rs_ecc(b, ecn) for b in blocks]
    out = [b[i] for i in range(max(map(len, blocks))) for b in blocks if i < len(b)]
    out += [e[i] for i in range(ecn) for e in eccs]
    assert len(out) == total
    return out


def capacity(version, ec):
    total, (ecn, groups) = _BLOCKS[version][0], _BLOCKS[version][1][ec]
    ndata = total - ecn * sum(n for n, _ in groups)
    return (ndata * 8 - 4 - (8 if version <= 9 else 16)) // 8


class _Symbol:
    def __init__(self, version):
        self.v = version
        self.n = n = 17 + 4 * version
        self.m = [[False] * n for _ in range(n)]
        self.func = [[False] * n for _ in range(n)]

    def set(self, r, c, dark, func=True):
        self.m[r][c] = bool(dark)
        if func:
            self.func[r][c] = True

    def draw_function_patterns(self):
        n = self.n
        for r0, c0 in ((0, 0), (0, n - 7), (n - 7, 0)):        # finders + separators
            for dr in range(-1, 8):
                for dc in range(-1, 8):
                    r, c = r0 + dr, c0 + dc
                    if 0 <= r < n and 0 <= c < n:
                        d = max(abs(dr - 3), abs(dc - 3))
                        self.set(r, c, d != 2 and d != 4)
        for i in range(8, n - 8):                              # timing
            self.set(6, i, i % 2 == 0)
            self.set(i, 6, i % 2 == 0)
        pos = _ALIGN[self.v]
        for r in pos:
            for c in pos:
                if (r, c) in ((6, 6), (6, pos[-1]), (pos[-1], 6)):
                    continue
                for dr in range(-2, 3):
                    for dc in range(-2, 3):
                        self.set(r + dr, c + dc, max(abs(dr), abs(dc)) != 1)
        self.draw_format(0)                                    # reserve (real bits drawn later)
        if self.v >= 7:
            bits = version_bits(self.v)
            for i in range(18):
                a, b, bit = n - 11 + i % 3, i // 3, (bits >> i) & 1
                self.set(b, a, bit)
                self.set(a, b, bit)

    def draw_format(self, bits):
        n, bit = self.n, lambda i: (bits >> i) & 1
        for i in range(6):
            self.set(i, 8, bit(i))
        self.set(7, 8, bit(6))
        self.set(8, 8, bit(7))
        self.set(8, 7, bit(8))
        for i in range(9, 15):
            self.set(8, 14 - i, bit(i))
        for i in range(8):
            self.set(8, n - 1 - i, bit(i))
        for i in range(8, 15):
            self.set(n - 15 + i, 8, bit(i))
        self.set(n - 8, 8, 1)                                   # dark module

    def data_positions(self):
        """Module positions in codeword placement order (two-column zigzag, skipping the timing column)."""
        n, right = self.n, self.n - 1
        while right >= 1:
            if right == 6:
                right = 5
            for vert in range(n):
                for j in range(2):
                    c = right - j
                    r = n - 1 - vert if ((right + 1) & 2) == 0 else vert
                    if not self.func[r][c]:
                        yield r, c
            right -= 2

    def place(self, codewords):
        pos = list(self.data_positions())
        bits = [(cw >> (7 - i)) & 1 for cw in codewords for i in range(8)]
        assert 0 <= len(pos) - len(bits) <= 7       # remainder bits (0 or 7 for versions 1-10)
        for (r, c), b in zip(pos, bits + [0] * (len(pos) - len(bits))):
            self.m[r][c] = bool(b)


MASKS = [
    lambda r, c: (r + c) % 2 == 0,
    lambda r, c: r % 2 == 0,
    lambda r, c: c % 3 == 0,
    lambda r, c: (r + c) % 3 == 0,
    lambda r, c: (r // 2 + c // 3) % 2 == 0,
    lambda r, c: (r * c) % 2 + (r * c) % 3 == 0,
    lambda r, c: ((r * c) % 2 + (r * c) % 3) % 2 == 0,
    lambda r, c: ((r + c) % 2 + (r * c) % 3) % 2 == 0,
]

_FINDER_LIKE = ([1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0], [0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1])


def penalty(m):
    n = len(m)
    score = 0
    lines = [row for row in m] + [[m[r][c] for r in range(n)] for c in range(n)]
    for line in lines:
        run, prev = 0, None                                     # rule 1: runs of >= 5
        for x in line:
            if x == prev:
                run += 1
            else:
                if run >= 5:
                    score += 3 + run - 5
                run, prev = 1, x
        if run >= 5:
            score += 3 + run - 5
        bits = [int(x) for x in line]                           # rule 3: 1:1:3:1:1 with 4 light modules
        for i in range(n - 10):
            if bits[i:i + 11] in _FINDER_LIKE:
                score += 40
    for r in range(n - 1):                                      # rule 2: 2x2 blocks
        for c in range(n - 1):
            if m[r][c] == m[r][c + 1] == m[r + 1][c] == m[r + 1][c + 1]:
                score += 3
    dark = sum(map(sum, m))                                     # rule 4: dark proportion
    score += abs(dark * 20 - n * n * 10) // (n * n) * 10
    return score


def encode(data, ec="M", version=None, mask=None):
    """Return the module matrix (list of rows, True = dark) for data (bytes or str, UTF-8)."""
    if isinstance(data, str):
        data = data.encode("utf-8")
    if ec not in ("L", "M"):
        raise ValueError("ec must be 'L' or 'M'")
    if version is None:
        version = next((v for v in _BLOCKS if capacity(v, ec) >= len(data)), None)
        if version is None:
            raise ValueError(f"{len(data)} bytes do not fit in version {MAX_VERSION}-{ec}")
    cws = _data_codewords(data, version, ec)
    best = None
    for k in (range(8) if mask is None else [mask]):
        s = _Symbol(version)
        s.draw_function_patterns()
        s.place(cws)
        for r in range(s.n):
            for c in range(s.n):
                if not s.func[r][c] and MASKS[k](r, c):
                    s.m[r][c] = not s.m[r][c]
        s.draw_format(format_bits(ec, k))
        p = penalty(s.m)
        if best is None or p < best[0]:
            best = (p, s.m)
    return best[1]


def render(matrix, quiet=4, invert=False):
    """Text rendering, two module rows per line. By default light modules are drawn with block characters,
    which gives a correct-looking code on dark-background terminals; invert=True for light backgrounds."""
    n = len(matrix)
    size = n + 2 * quiet

    def light(r, c):
        if r >= size:                      # below the symbol: terminal background
            return invert
        r, c = r - quiet, c - quiet
        lit = not (0 <= r < n and 0 <= c < n and matrix[r][c])
        return lit != invert
    chars = {(True, True): "\u2588", (True, False): "\u2580", (False, True): "\u2584", (False, False): " "}
    return "\n".join("".join(chars[light(r, c), light(r + 1, c)] for c in range(size))
                     for r in range(0, size, 2))


def main(argv=None):
    ap = argparse.ArgumentParser(description="Print a QR code as text")
    ap.add_argument("text")
    ap.add_argument("--ec", default="M", choices=["L", "M"])
    ap.add_argument("--invert", action="store_true", help="for light-background terminals")
    a = ap.parse_args(argv)
    print(render(encode(a.text, a.ec), invert=a.invert))


if __name__ == "__main__":
    sys.exit(main())
