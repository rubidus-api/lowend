#!/usr/bin/env python3
"""The integer and floating-point operations of the interpreter against Python's own
arithmetic.

    python3 tests/op_oracle.py <run_test>

Builds a table of every integer and float operation of src/g_ops.inc: integers at every
width on boundary values (0, 1, 2, the width and the width +-1, MIN, MAX, all ones and their
neighbours), floats at both widths on boundary values (zeros, subnormals, the smallest and
largest normals, infinities, NaNs, and the floats around each integer width's limits). It
computes each answer itself: integers with Python's unbounded integers, floats with exact
fractions rounded here to nearest, ties to even, so no float answer comes from the host's
floating point. It gives the inputs to `run_test --op-table` (which runs each line as .gir
text through the reader, the verifier and the interpreter) and compares the whole table line
by line; operations on 128-bit lanes are computed lane by lane by the same scalar arithmetic,
every pair of bytes in some lane and every pair of boundary values of the wider elements;
a NaN answer matches any NaN, since NaN bits are free. An operation of an integer
or float shape that this file does not model fails the check, so a new row in the table
needs its meaning here too.
"""
import itertools
import math
import os
import re
import subprocess
import sys
from fractions import Fraction

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
WIDTHS = [1, 8, 16, 32, 64, 128]
INT_SIGS = {"G_SIG_INT_BIN", "G_SIG_INT_OVF", "G_SIG_INT_UN", "G_SIG_ICMP", "G_SIG_SELECT",
            "G_SIG_EXT", "G_SIG_TRUNC", "G_SIG_CONST"}
FLT_SIGS = {"G_SIG_FLT_BIN", "G_SIG_FLT_UN", "G_SIG_FCMP", "G_SIG_FTOI", "G_SIG_ITOF", "G_SIG_FRESIZE",
            "G_SIG_BITCAST"}
LANE_SIGS = {"G_SIG_LICMP", "G_SIG_LFCMP", "G_SIG_VSEL", "G_SIG_SPLAT", "G_SIG_EXTRACT", "G_SIG_INSERT", "G_SIG_SHUFFLE"}


def table_ops():
    """(name, sig, flags) of every row of g_ops.inc."""
    text = open(os.path.join(ROOT, "src", "g_ops.inc"), encoding="utf-8").read()
    rows = re.findall(r'^G_OP\(\s*\w+,\s*"([^"]+)",\s*\w+,\s*(\w+),\s*\w+,\s*([^,]+),', text, re.M)
    return [(name, sig, flags) for name, sig, flags in rows]


def preds(macro):
    text = open(os.path.join(ROOT, "src", "g_ops.h"), encoding="utf-8").read()
    body = text[text.index("#define " + macro):]
    body = body[:body.index("\n#define", 1)]
    return re.findall(r'X\(\w+, "(\w+)"\)', body)


def signed(x, w):
    return x - (1 << w) if x >> (w - 1) & 1 else x


def boundary(w):
    m = (1 << w) - 1
    smin, smax = 1 << (w - 1), (1 << (w - 1)) - 1
    vals = {0, 1, 2, 3, w - 1, w, w + 1, smax, smax - 1, smin, smin + 1, m, m - 1, 0x5555555555555555 << 64 | 0x5555555555555555}
    return sorted({v & m for v in vals if v >= 0})


class Trap(Exception):
    pass


def tdiv(a, b):
    q = abs(a) // abs(b)
    return q if (a < 0) == (b < 0) else -q


def bin_op(op, a, b, w):
    m = (1 << w) - 1
    sa, sb = signed(a, w), signed(b, w)
    s = b % w
    if op == "add": return (a + b) & m
    if op == "sub": return (a - b) & m
    if op == "mul": return (a * b) & m
    if op == "mulhi.u": return (a * b) >> w & m
    if op == "mulhi.s": return (sa * sb) >> w & m
    if op in ("div.u", "rem.u"):
        if b == 0: raise Trap()
        return a // b if op == "div.u" else a % b
    if op in ("div.s", "rem.s"):
        if b == 0 or (sa == -(1 << (w - 1)) and sb == -1): raise Trap()
        q = tdiv(sa, sb)
        return (q if op == "div.s" else sa - sb * q) & m
    if op == "and": return a & b
    if op == "or": return a | b
    if op == "xor": return a ^ b
    if op == "shl": return (a << s) & m
    if op == "shr.u": return a >> s
    if op == "shr.s": return (sa >> s) & m
    if op == "rotl": return ((a << s) | (a >> (w - s))) & m if s else a
    raise KeyError(op)


def ovf_op(op, a, b, w):
    m = (1 << w) - 1
    base, kind = op.split(".")
    if kind == "s":
        x, y, lo, hi = signed(a, w), signed(b, w), -(1 << (w - 1)), (1 << (w - 1)) - 1
    else:
        x, y, lo, hi = a, b, 0, m
    exact = {"addo": x + y, "subo": x - y, "mulo": x * y}[base]
    return exact & m, int(not lo <= exact <= hi)


def un_op(op, a, w):
    if op == "clz": return w - a.bit_length()
    if op == "ctz": return w if a == 0 else (a & -a).bit_length() - 1
    if op == "popcnt": return bin(a).count("1")
    if op == "bswap": return a if w < 8 else int.from_bytes(a.to_bytes(w // 8, "little"), "big")
    raise KeyError(op)


def icmp(pred, a, b, w):
    sa, sb = signed(a, w), signed(b, w)
    return int({"eq": a == b, "ne": a != b, "slt": sa < sb, "sle": sa <= sb, "sgt": sa > sb,
                "sge": sa >= sb, "ult": a < b, "ule": a <= b, "ugt": a > b, "uge": a >= b}[pred])


def h(x):
    return "0x%x" % x


def int_lines(ops):
    """(input line, expected answer) for the integer operations."""
    ipreds = preds("G_ICMP_PREDS")
    seen = set()
    out = []

    def add(inp, fn):
        try:
            r = fn()
            ans = " ".join(h(v) for v in (r if isinstance(r, tuple) else (r,)))
        except Trap:
            ans = "trapped"
        out.append((inp, ans))

    for name, sig, flags in ops:
        if sig not in INT_SIGS:
            continue
        seen.add(name)
        forms = [name] + ([name + ".nt"] if "G_OPF_NT" in flags else [])
        for w in WIDTHS:
            t = "i%d" % w
            vals = boundary(w)
            for form in forms:
                nt = form.endswith(".nt")
                if sig == "G_SIG_INT_BIN":
                    for a, b in itertools.product(vals, vals):
                        def f(a=a, b=b):
                            try:
                                return bin_op(name, a, b, w)
                            except Trap:
                                if nt:
                                    return None
                                raise
                        r = None
                        try:
                            r = f()
                            ans = "nt_false" if r is None else h(r)
                        except Trap:
                            ans = "trapped"
                        out.append(("%s %s %s %s" % (form, t, h(a), h(b)), ans))
                elif sig == "G_SIG_INT_OVF":
                    for a, b in itertools.product(vals, vals):
                        add("%s %s %s %s" % (form, t, h(a), h(b)), lambda a=a, b=b: ovf_op(name, a, b, w))
                elif sig == "G_SIG_INT_UN":
                    for a in vals:
                        add("%s %s %s" % (form, t, h(a)), lambda a=a: un_op(name, a, w))
                elif sig == "G_SIG_ICMP":
                    for p in ipreds:
                        for a, b in itertools.product(vals, vals):
                            add("icmp.%s %s %s %s" % (p, t, h(a), h(b)), lambda a=a, b=b, p=p: icmp(p, a, b, w))
                elif sig == "G_SIG_SELECT":
                    for c in (0, 1):
                        for a, b in itertools.product(vals[:4], vals[-3:]):
                            add("%s %s %s %s %s" % (form, t, h(c), h(a), h(b)), lambda a=a, b=b, c=c: a if c else b)
                elif sig == "G_SIG_CONST":
                    for a in vals:
                        add("%s %s %s" % (form, t, h(a)), lambda a=a: a)
                elif sig in ("G_SIG_EXT", "G_SIG_TRUNC"):
                    for w2 in WIDTHS:
                        if (sig == "G_SIG_EXT") != (w2 > w) or w2 == w:
                            continue
                        for a in vals:
                            if sig == "G_SIG_TRUNC":
                                r = a & ((1 << w2) - 1)
                            elif name == "sext":
                                r = signed(a, w) & ((1 << w2) - 1)
                            else:
                                r = a
                            out.append(("%s %s i%d %s" % (form, t, w2, h(a)), h(r)))
    modelled = {"add", "sub", "mul", "mulhi.u", "mulhi.s", "div.u", "div.s", "rem.u", "rem.s", "and", "or",
                "xor", "shl", "shr.u", "shr.s", "rotl", "addo.s", "addo.u", "subo.s", "subo.u", "mulo.s",
                "mulo.u", "clz", "ctz", "popcnt", "bswap", "icmp", "select", "const", "zext", "sext", "trunc"}
    missing = seen - modelled
    if missing:
        sys.exit("op_oracle: integer operations with no meaning here: %s" % ", ".join(sorted(missing)))
    return out


# ---- floats ----------------------------------------------------------------------------
#
# A float is its bits; its value is ("nan",), ("inf", sign) or (Fraction, sign), the sign
# kept apart so -0 is not lost. Answers are bits, or "nan:<width>" for any NaN.

FMT = {32: (24, 8, 127), 64: (53, 11, 1023)}  # significand bits with the hidden one, exponent bits, bias
FTYPES = {32: "f32", 64: "f64"}


def pow2(e):
    return Fraction(2) ** e


def fdecode(x, w):
    p, eb, bias = FMT[w]
    neg = x >> (w - 1) & 1
    be, frac = x >> (p - 1) & ((1 << eb) - 1), x & ((1 << (p - 1)) - 1)
    if be == (1 << eb) - 1:
        return ("nan",) if frac else ("inf", neg)
    m, e = (frac | 1 << (p - 1), be - bias - (p - 1)) if be else (frac, 1 - bias - (p - 1))
    return (m * pow2(e), neg)


def fround(q, w, neg=None):
    """The float nearest the exact q (ties to even); a zero q gives a zero of sign neg."""
    p, eb, bias = FMT[w]
    if neg is None:
        neg = int(q < 0)
    sign = neg << (w - 1)
    a = abs(q)
    if a == 0:
        return sign
    top = a.numerator.bit_length() - a.denominator.bit_length()
    while pow2(top) > a:
        top -= 1
    while pow2(top + 1) <= a:
        top += 1
    qe = max(top - (p - 1), 1 - bias - (p - 1))
    scaled = a / pow2(qe)
    k = scaled.numerator // scaled.denominator
    rest = scaled - k
    if rest > Fraction(1, 2) or (rest == Fraction(1, 2) and k & 1):
        k += 1
    if k >> p:
        k >>= 1
        qe += 1
    if k == 0:
        return sign
    if k >> (p - 1):
        be = qe + (p - 1) + bias
        if be >= (1 << eb) - 1:
            return sign | ((1 << eb) - 1) << (p - 1)
        return sign | be << (p - 1) | (k & ((1 << (p - 1)) - 1))
    return sign | k


def finf(w, neg):
    p, eb, _ = FMT[w]
    return neg << (w - 1) | ((1 << eb) - 1) << (p - 1)


def fnum(v):
    """A value for comparing: Fraction or +-inf."""
    if v[0] == "inf":
        return float("-inf") if v[1] else float("inf")
    return -v[0] if v[1] else v[0]


class Nan(Exception):
    pass


def fbin(op, a, b, w):
    x, y = fdecode(a, w), fdecode(b, w)
    if op in ("fmin", "fmax"):
        if x[0] == "nan" or y[0] == "nan":
            raise Nan()
        fx, fy = fnum(x), fnum(y)
        if fx == fy:
            an = a >> (w - 1) & 1
            return (b if an else a) if op == "fmax" else (a if an else b)
        return a if (fx < fy) != (op == "fmax") else b
    if x[0] == "nan" or y[0] == "nan":
        raise Nan()
    if op == "fsub":
        y = (y[0], 1 - y[1]) if y[0] != "inf" else ("inf", 1 - y[1])
        op = "fadd"
    xs, ys = x[1], y[1]
    if op == "fadd":
        if x[0] == "inf" and y[0] == "inf":
            if xs != ys:
                raise Nan()
            return finf(w, xs)
        if x[0] == "inf":
            return finf(w, xs)
        if y[0] == "inf":
            return finf(w, ys)
        xv = -x[0] if xs else x[0]
        yv = -y[0] if ys else y[0]
        s = xv + yv
        if s == 0:
            return fround(s, w, int(xs and ys and x[0] == 0 and y[0] == 0))
        return fround(s, w)
    sign = xs ^ ys
    if op == "fmul":
        if x[0] == "inf" or y[0] == "inf":
            if (x[0] != "inf" and x[0] == 0) or (y[0] != "inf" and y[0] == 0):
                raise Nan()
            return finf(w, sign)
        return fround(x[0] * y[0] * (-1 if sign else 1), w, sign)
    if op == "fdiv":
        if x[0] == "inf":
            if y[0] == "inf":
                raise Nan()
            return finf(w, sign)
        if y[0] == "inf":
            return sign << (w - 1)
        if y[0] == 0:
            if x[0] == 0:
                raise Nan()
            return finf(w, sign)
        return fround(x[0] / y[0] * (-1 if sign else 1), w, sign)
    raise KeyError(op)


def isqrt_frac(q, w):
    """sqrt(q) for q > 0, as a fraction that rounds as the root does."""
    p = FMT[w][0]
    k = 0
    while q * pow2(2 * k) < pow2(2 * (p + 3)) or (q * pow2(2 * k)).denominator != 1:
        k += 1
    n = int(q * pow2(2 * k))
    s = math.isqrt(n)
    return Fraction(s, 1) / pow2(k) if s * s == n else Fraction(2 * s + 1, 2) / pow2(k)


def fun(op, a, w):
    if op == "fneg":
        return a ^ 1 << (w - 1)
    if op == "fabs":
        return a & ~(1 << (w - 1))
    if op == "fsqrt":
        x = fdecode(a, w)
        if x[0] == "nan":
            raise Nan()
        if x[0] == "inf":
            if x[1]:
                raise Nan()
            return a
        if x[0] == 0:
            return a
        if x[1]:
            raise Nan()
        return fround(isqrt_frac(x[0], w), w)
    raise KeyError(op)


def fcmp(pred, a, b, w):
    x, y = fdecode(a, w), fdecode(b, w)
    uno = x[0] == "nan" or y[0] == "nan"
    if pred == "ord":
        return int(not uno)
    if pred == "uno":
        return int(uno)
    if uno:
        return int(pred[0] == "u")
    fx, fy = fnum(x), fnum(y)
    rel = {"eq": fx == fy, "ne": fx != fy, "lt": fx < fy, "le": fx <= fy, "gt": fx > fy, "ge": fx >= fy}[pred[1:]]
    return int(rel)


def fcvt(sgn, a, fw, w):
    x = fdecode(a, fw)
    if x[0] in ("nan", "inf"):
        raise Trap()
    v = -x[0] if x[1] else x[0]
    t = int(v)  # toward zero
    lo, hi = (-(1 << (w - 1)), (1 << (w - 1)) - 1) if sgn else (0, (1 << w) - 1)
    if not lo <= t <= hi:
        raise Trap()
    return t & ((1 << w) - 1)


def itof(sgn, a, w, fw):
    v = signed(a, w) if sgn else a
    return fround(Fraction(v), fw) if v else 0


def fresize(op, a):
    fw, tw = (32, 64) if op == "fext" else (64, 32)
    x = fdecode(a, fw)
    if x[0] == "nan":
        raise Nan()
    if x[0] == "inf":
        return finf(tw, x[1])
    return fround(-x[0] if x[1] else x[0], tw, x[1])


def fvals(w):
    """Boundary floats of width w, as bits."""
    p, eb, bias = FMT[w]
    sign = 1 << (w - 1)
    inf = ((1 << eb) - 1) << (p - 1)
    base = [0, 1, (1 << (p - 1)) - 1, 1 << (p - 1), inf - 1, inf, inf | 1 << (p - 2), inf | 1,
            fround(Fraction(1), w), fround(Fraction(1), w) + 1, fround(Fraction(3, 2), w), fround(Fraction(2), w),
            fround(Fraction(1, 2), w), fround(Fraction(1, 3), w), fround(Fraction(10), w)]
    if w == 64:  # halfway between two f32 values: 1 + 2^-24 and 1 + 3 * 2^-24, and below the smallest f32
        base += [fround(1 + q, 64) for q in (Fraction(1, 1 << 24), Fraction(3, 1 << 24))]
        base += [fround(pow2(-150), 64), fround(3 * pow2(-150), 64)]
    vals = set(base) | {v | sign for v in base}
    return sorted(vals)


def itof_vals(w):
    """Boundary integers of width w and integers halfway between two floats of each width."""
    vals = set(boundary(w))
    for p in (24, 53):
        for tie in ((1 << p) + 1, (1 << p) + 3):  # rounds down to even, rounds up to even
            k = 0
            while tie << (k + 1) < 1 << (w - 1):
                k += 1
            if tie < 1 << (w - 1):
                vals |= {tie, tie << k, (-tie) & ((1 << w) - 1), (-(tie << k)) & ((1 << w) - 1)}
    return sorted(vals)


def fcvt_vals(fw):
    """Floats at and around the limits of each integer width, both signs, and fractions."""
    vals = set()
    for w in WIDTHS:
        for lim in (1 << (w - 1), 1 << w):
            f = fround(Fraction(lim), fw)
            for v in (f - 1, f, f + 1):
                vals |= {v, v | 1 << (fw - 1)}
    for q in (Fraction(1, 2), Fraction(-1, 2), Fraction(-99, 100), Fraction(7, 2), Fraction(-7, 2)):
        vals.add(fround(q, fw))
    return sorted(vals | set(fvals(fw)))


def float_lines(ops):
    """(input line, expected answer) for the float operations."""
    fpreds = preds("G_FCMP_PREDS")
    seen = set()
    out = []

    def add(inp, fn, nanw=None, trap_as=None):
        try:
            ans = h(fn())
        except Nan:
            ans = "nan:%d" % nanw
        except Trap:
            ans = trap_as or "trapped"
        out.append((inp, ans))

    for name, sig, flags in ops:
        if sig not in FLT_SIGS:
            continue
        seen.add(name)
        forms = [name] + ([name + ".nt"] if "G_OPF_NT" in flags else [])
        for form in forms:
            nt = form.endswith(".nt")
            for fw in (32, 64):
                t = FTYPES[fw]
                vals = fvals(fw)
                if sig == "G_SIG_FLT_BIN":
                    for a, b in itertools.product(vals, vals):
                        add("%s %s %s %s" % (form, t, h(a), h(b)), lambda a=a, b=b: fbin(name, a, b, fw), fw)
                elif sig == "G_SIG_FLT_UN":
                    for a in vals:
                        add("%s %s %s" % (form, t, h(a)), lambda a=a: fun(name, a, fw), fw)
                elif sig == "G_SIG_FCMP":
                    for pr in fpreds:
                        for a, b in itertools.product(vals, vals):
                            add("fcmp.%s %s %s %s" % (pr, t, h(a), h(b)), lambda a=a, b=b, pr=pr: fcmp(pr, a, b, fw))
                elif sig == "G_SIG_FTOI":
                    for w in WIDTHS:
                        for a in fcvt_vals(fw):
                            add("%s %s i%d %s" % (form, t, w, h(a)), lambda a=a, w=w: fcvt(name == "fcvt.s", a, fw, w),
                                trap_as="nt_false" if nt else None)
                elif sig == "G_SIG_ITOF":
                    for w in WIDTHS:
                        for a in itof_vals(w):
                            add("%s i%d %s %s" % (form, w, t, h(a)), lambda a=a, w=w: itof(name == "itof.s", a, w, fw))
                elif sig == "G_SIG_FRESIZE":
                    if (name == "fext") != (fw == 32):
                        continue
                    for a in vals:
                        add("%s %s %s %s" % (form, t, FTYPES[96 - fw], h(a)), lambda a=a: fresize(name, a), 96 - fw)
                elif sig == "G_SIG_BITCAST":
                    for a in vals:
                        add("%s %s i%d %s" % (form, t, fw, h(a)), lambda a=a: a)
                        add("%s i%d %s %s" % (form, fw, t, h(a)), lambda a=a: a)
    for fw in (32, 64):  # float constants go through the text's float spelling
        for a in fvals(fw):
            out.append(("const %s %s" % (FTYPES[fw], h(a)), "nan:%d" % fw if fdecode(a, fw)[0] == "nan" else h(a)))
    modelled = {"fadd", "fsub", "fmul", "fdiv", "fmin", "fmax", "fsqrt", "fneg", "fabs", "fcmp", "fcvt.s", "fcvt.u",
                "itof.s", "itof.u", "fext", "ftrunc", "bitcast"}
    missing = seen - modelled
    if missing:
        sys.exit("op_oracle: float operations with no meaning here: %s" % ", ".join(sorted(missing)))
    return out


# ---- lanes -------------------------------------------------------------------------------
#
# Lanes are 128 bits, lane 0 lowest. An answer is "lanes:<w>:<hex>,...", lane 0 first, a NaN
# lane written "nan".

LANES = {"v16xi8": (8, False), "v8xi16": (16, False), "v4xi32": (32, False), "v2xi64": (64, False),
         "v4xf32": (32, True), "v2xf64": (64, True)}


def split(x, w):
    return [x >> k & ((1 << w) - 1) for k in range(0, 128, w)]


def join(v, w):
    return sum(x << (k * w) for k, x in enumerate(v))


def lane_pairs(vals, w):
    """Vectors a, b that put every pair of vals into some lane."""
    n = 128 // w
    pairs = list(itertools.product(vals, vals))
    for i in range(0, len(pairs), n):
        p = [pairs[(i + k) % len(pairs)] for k in range(n)]
        k = (i // n) % n  # the pairs of a row stand in other lanes from one row to the next
        p = p[k:] + p[:k]
        yield join([x for x, _ in p], w), join([y for _, y in p], w)


def lane_lines(ops):
    out = []

    def ans(v, w, fl):
        return "lanes:%d:%s" % (w, ",".join("nan" if fl and fdecode(x, w)[0] == "nan" else h(x) for x in v))

    def each(fn, w, fl, *xs):
        r = []
        for q in zip(*[split(x, w) for x in xs]):
            try:
                r.append(fn(*q))
            except Nan:
                r.append(int("7fc00000" if w == 32 else "7ff8000000000000", 16))
        return ans(r, w, fl)

    seen = {name for name, sig, _ in ops if sig in LANE_SIGS}
    for ty, (w, fl) in LANES.items():
        n = 128 // w
        vals = list(range(256)) if w == 8 else fvals(w) if fl else boundary(w)
        pairs = list(lane_pairs(vals, w))
        few = pairs[:: max(1, len(pairs) // 40)]
        for op in ("fadd", "fsub", "fmul", "fdiv", "fmin", "fmax") if fl else ("add", "sub", "mul", "and", "or", "xor"):
            for a, b in pairs:
                out.append(("%s %s %s %s" % (op, ty, h(a), h(b)),
                            each(lambda x, y: (fbin if fl else bin_op)(op, x, y, w), w, fl, a, b)))
        if fl:
            for op in ("fsqrt", "fneg", "fabs"):
                for a, _ in pairs:
                    out.append(("%s %s %s" % (op, ty, h(a)), each(lambda x: fun(op, x, w), w, True, a)))
        for p in preds("G_FCMP_PREDS" if fl else "G_ICMP_PREDS"):
            for a, b in pairs:
                out.append(("%s.%s %s %s %s" % ("vfcmp" if fl else "vicmp", p, ty, h(a), h(b)),
                            each(lambda x, y: (fcmp if fl else icmp)(p, x, y, w) * ((1 << w) - 1), w, False, a, b)))
        full = (1 << 128) - 1
        for i, (a, b) in enumerate(few):
            for m in (0, full, 0x0123456789abcdef5a5aa5a5ff00ff00, few[-1 - i][0]):  # bit by bit
                out.append(("vsel %s %s %s %s" % (ty, h(m), h(a), h(b)), ans(split((m & a) | (~m & full & b), w), w, fl)))
            for k in range(n):
                x, y = split(a, w), split(b, w)
                out.append(("extract@%d %s %s" % (k, ty, h(a)), "nan:%d" % w if fl and fdecode(x[k], w)[0] == "nan" else h(x[k])))
                out.append(("insert@%d %s %s %s" % (k, ty, h(a), h(y[0])), ans(x[:k] + [y[0]] + x[k + 1:], w, fl)))
        for x in vals:
            out.append(("splat %s %s" % (ty, h(x)), ans([x] * n, w, fl)))
        if ty == "v16xi8":
            for a, b in pairs:
                x = split(a, 8)
                out.append(("shuffle %s %s %s" % (ty, h(a), h(b)), ans([x[k] if k < 16 else 0 for k in split(b, 8)], 8, False)))
        for to, (w2, fl2) in LANES.items():
            if to == ty:
                continue
            for a, _ in few:
                if not (fl or fl2) or "nan" not in ans(split(a, w), w, fl) + ans(split(a, w2), w2, fl2):
                    out.append(("bitcast %s %s %s" % (ty, to, h(a)), h(a)))
    missing = seen - {"vicmp", "vfcmp", "vsel", "splat", "extract", "insert", "shuffle"}
    if missing:
        sys.exit("op_oracle: lane operations with no meaning here: %s" % ", ".join(sorted(missing)))
    return out


def same_lanes(want, got):
    _, w, v = want.split(":")
    w = int(w)
    if not re.fullmatch(r"0x[0-9a-f]{1,32}", got):
        return False
    return all(fdecode(g, w)[0] == "nan" if x == "nan" else int(x, 16) == g for x, g in zip(v.split(","), split(int(got, 16), w)))


def is_nan_hex(tok, w):
    if not tok.startswith("0x"):
        return False
    x = int(tok, 16)
    return x >> w == 0 and fdecode(x, w)[0] == "nan"


def same(want, got):
    """want and got are the answers after "->": NaN answers match any NaN of their width."""
    if want.startswith("lanes:"):
        return same_lanes(want, got)
    wt, gt = want.split(), got.split()
    if len(wt) != len(gt):
        return False
    for a, b in zip(wt, gt):
        if a.startswith("nan:"):
            if not is_nan_hex(b, int(a[4:])):
                return False
        elif a != b:
            return False
    return True


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: op_oracle.py <run_test>")
    ops = table_ops()
    ints, floats = int_lines(ops), float_lines(ops)
    lanes = lane_lines(ops)
    table = ints + floats + lanes
    inp = "".join(i + "\n" for i, _ in table)
    p = subprocess.run([sys.argv[1], "--op-table"], input=inp, capture_output=True, text=True)
    got = p.stdout.splitlines()
    bad = 0
    if p.returncode != 0 or len(got) != len(table):
        print("op_oracle: run_test answered %d of %d lines (exit %d)\n%s" % (len(got), len(table), p.returncode,
              p.stderr[:2000]))
        bad += 1
    for (i, want), line in zip(table, got):
        head, _, ans = line.partition(" -> ")
        if head != i or not same(want, ans):
            bad += 1
            if bad <= 20:
                print("op_oracle: %s\n  want %s\n  got  %s" % (i, want, line))
    nops = len({i.split()[0] for i, _ in table})
    print("op_oracle: %d lines (%d integer, %d float, %d of lanes), %d operation forms, %d differ" % (
        len(table), len(ints), len(floats), len(lanes), nops, bad))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
