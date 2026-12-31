#!/usr/bin/env python3
"""a64_ops.py - a G-IR module in which every operation meets every pair of edge values.

Usage: python3 tests/a64_ops.py OUT.gir ints|wide|isel TRAPS.gir

ints: the integer operations to 64 bits, atomics too (what they leave beside them as well). wide: those of i128 and of f32 and f64, and every
conversion between floats and integers, and of lanes, every pair in every lane; a NaN counts as
one value. An fcvt gets the values that
are in its range, and those around it one a run (@fcvt_...), where it traps.
isel: what instruction selection takes into an instruction: every operation with each edge value as
its constant, on either side; comparisons and overflows read from the flags by a select and an if;
products and shifts added and subtracted; addresses of every form and size (@mem_..., in TRAPS.gir).

For each type, @all_TYPE($) -> (i64 x n, st) gives one number per operation, folded from
its answers over all pairs of the type's edge values, which it reads from data so that no pass
knows them; a division gets a pair on which it does not trap. @trap_OP_TYPE(a, b, $) divides
what it is given; the functions that trap are in TRAPS.gir. Prints the functions to run: the name, then its arguments, a line each.
"""
import struct
import sys

BITS = {"i1": 1, "i8": 8, "i16": 16, "i32": 32, "i64": 64}
BIN = "add sub mul mulhi.s mulhi.u and or xor shl shr.s shr.u rotl".split()
OVF = "addo.s addo.u subo.s subo.u mulo.s mulo.u".split()
UN = "clz ctz popcnt bswap".split()
FCMP = "oeq one olt ole ogt oge ord ueq une ult ule ugt uge uno".split()
CMP = "eq ne slt sle sgt sge ult ule ugt uge".split()
ORDERS = "relaxed acquire release acq_rel seq_cst".split()
DIV = "div.s div.u rem.s rem.u".split()


def edges(bits):
    m = (1 << bits) - 1
    v = [0, 1, 2, 3, m, m - 1, m >> 1, (m >> 1) + 1, (m >> 1) + 2, 7, bits - 1, bits, bits + 1, 0x5A5A5A5A5A5A5A5A,
         0x8001020304050607, 0x5A5A5A5A5A5A5A5A << 60, 0x80010203040506078899AABBCCDDEEFF, 1 << 64, (1 << 64) - 1, 64, 65, 1 << (bits // 2), (1 << (bits // 2)) - 1]
    return sorted({x & m for x in v})


def f64(x) -> int:
    return struct.unpack("<Q", struct.pack("<d", x))[0]


def f32(x) -> int:
    return struct.unpack("<I", struct.pack("<f", x))[0]


def floats(t):
    """Edge values as bits: zeros, ties, subnormals, the ends of the integers' ranges, infinities, NaNs."""
    bits_of, m, top = (f32, 23, 127) if t == "f32" else (f64, 52, 1023)
    v = [bits_of(x) for x in (0.0, 0.5, 1.0, 1.5, 2.5, 1 / 3, 3.0, 100.75, 2.0 ** 24 + 2, 2.0 ** -20, 2.0 ** top)]
    v += [1, (1 << m) - 1, 1 << m, bits_of(1.0) - 1, bits_of(1.0) + 1, bits_of(2.0 ** top) | ((1 << m) - 1)]
    for e in (7, 8, 15, 16, 31, 32, 63, 64, 127) + ((128,) if t == "f64" else ()):
        v += [bits_of(2.0 ** e) - 1, bits_of(2.0 ** e), bits_of(2.0 ** e) + 1]
    if t == "f64":  # what ftrunc rounds: ties, overflow, underflow
        v += [f64(1 + 2.0 ** -24), f64(1 + 3 * 2.0 ** -24), f64(2.0 ** 128 - 2.0 ** 103), f64(2.0 ** 128 - 2.0 ** 104), f64(2.0 ** -150), f64(1.5 * 2.0 ** -149)]
    inf = (top * 2 + 1) << m
    v += [inf, inf | 1, inf | 1 << (m - 1) | 5]
    sign = 1 << (m + (8 if t == "f32" else 11))
    return sorted({x | s for x in v for s in (0, sign)})


def value(t, b):
    return struct.unpack("<f", struct.pack("<I", b))[0] if t == "f32" else struct.unpack("<d", struct.pack("<Q", b))[0]


def text(x):
    """A float as .gir text has it."""
    m, e = x.hex().split("p")
    return m.rstrip("0").rstrip(".") + "p" + e if "." in m else x.hex()


def rounding(bits):
    """Integers around what a mantissa of 24 or 53 bits holds: ties, one off them, all ones."""
    v = edges(bits)
    for m in (24, 53):
        for top in range(m, bits + 1, 1 if bits < 128 else 7):
            u = 1 << (top - m)  # the place of the mantissa's last bit
            v += [(1 << (top - 1)) + k for k in (u // 2, u // 2 + 1, u // 2 - 1, u + u // 2, u + u // 2 - 1)] + [(1 << top) - 1]
    m = (1 << bits) - 1
    return sorted({x & m for y in v for x in (y, -y)})


out, runs, traps = ['gir 1 ptrbits=64'], [], ['gir 1 ptrbits=64']
more = sys.argv[2] == "wide"
ALL = dict(BITS, i128=128)


def op_func(t, name, body, results, tab=None, count=None):
    """@name: over all pairs, body gives the lines from %a and %b; results: (value, its type).
    A body that takes the state takes $bs and gives $v."""
    nb = {"f32": 4, "f64": 8}.get(t) or max(ALL[t], 8) // 8
    n = count or (len(floats(t)) if t[0] == "f" else len(edges(ALL[t])))
    mt = "i8" if t == "i1" else t
    load = lambda r, i, s: [f"%{r}o: i64 = mul %{i}, %size", f"%{r}p: ptr = ptradd %tab, %{r}o",
                         f"%{r}m: {mt}, ${r}s = load %{r}p, ${s} align={nb}"] + \
        ([f"%{r}: i1 = trunc %{r}m"] if t == "i1" else
         [f"%{r}t: i1 = icmp.eq %i, %i", f"%{r}: {t} = select %{r}t, %{r}m, %{r}m"] if t[0] == "f" else [f"%{r}: {t} = or %{r}m, %{r}m"])
    fold, h = [], "h"
    for k, (v, vt) in enumerate(results):
        if vt[0] == "f":  # a NaN's bits are open: one stands for all
            it = "i" + vt[1:]
            fold += [f"%n{k}: i1 = fcmp.uno %{v}, %{v}", f"%c{k}: {it} = bitcast %{v}", f"%q{k}: {it} = const {0x7FC00000 if vt == 'f32' else 0x7FF8 << 48}",
                     f"%b{k}: {it} = select %n{k}, %q{k}, %c{k}"]
            v, vt = f"b{k}", it
        if vt == "i128":
            fold += [f"%w{k}: i128 = const 64", f"%u{k}: i128 = shr.u %{v}, %w{k}", f"%y{k}: i64 = trunc %u{k}", f"%x{k}: i64 = trunc %{v}",
                     f"%g{k}: i64 = mul %{h}, %k", f"%p{k}: i64 = add %g{k}, %y{k}"]
            v, vt, h = f"x{k}", "i64", f"p{k}"
        if vt != "i64":
            fold.append(f"%z{k}: i64 = zext %{v}")
            v = f"z{k}"
        fold += [f"%m{k}: i64 = mul %{h}, %k", f"%h{k}: i64 = add %m{k}, %{v}"]
        h = f"h{k}"
    out.append(f"""
func @{name}($0) -> (i64, st) {{
  %tab: ptr = symaddr @tab_{tab or t}
  %zero: i64 = const 0
  %one: i64 = const 1
  %n: i64 = const {n}
  %size: i64 = const {nb}
  %k: i64 = const 6364136223846793005
  %r: i64, $r = loop (%i: i64 = %zero, %j: i64 = %zero, %h: i64 = %zero, $s = $0) {{
    %done: i1 = icmp.uge %i, %n
    if %done {{
      exit 1, %h, $s
    }} else {{
      yield
    }}
    """ + "\n    ".join(load("a", "i", "s") + load("b", "j", "as") + body + fold) + f"""
    %j1: i64 = add %j, %one
    %wrap: i1 = icmp.uge %j1, %n
    %jn: i64 = select %wrap, %zero, %j1
    %i1: i64 = add %i, %one
    %in: i64 = select %wrap, %i1, %i
    next %in, %jn, %{h}, ${"v" if any("$bs" in b for b in body) else "bs"}
  }}
  return %r, $r
}}""")


def table(name, vals, nb):
    data = b"".join(v.to_bytes(nb, "little") for v in vals).hex()
    out.append(f'\ndata @tab_{name} x"{data}" align={nb}')


def all_of(t, fs):
    calls = "\n".join(f"  %r{k}: i64, $s{k} = call @{f}($s{k - 1})" for k, f in enumerate(fs, 1))
    res = ", ".join(f"%r{k}" for k in range(1, len(fs) + 1))
    out.append(f"\nfunc @all_{t}($s0) -> ({'i64, ' * len(fs)}st) {{\n{calls}\n  return {res}, $s{len(fs)}\n}}")
    runs.append(f"all_{t}")



def immediates(t):
    bits = BITS[t]
    m = (1 << bits) - 1
    return sorted(set(edges(bits)) | {x & m for v in (4095, 4096, 4097, 0xFFF000, 0xFFF001, 0x1000000, 0xFF00, 0xF0F0F0F0, 0x7FFFFFF8, 255, 100) for x in (v, -v)})


def isel_ops():
    for t in ("i8", "i16", "i32", "i64"):
        ks, fs = immediates(t), []
        table(t, edges(BITS[t]), BITS[t] // 8)

        def add(name, line, results, extra=()):  # one function, a line per constant k
            body, res = list(extra), []
            for j, k in enumerate(ks):
                body += [f"%k{j}: {t} = const {k}"] + [x.replace("#", str(j)) for x in line]
                res += [(v + str(j), vt) for v, vt in results]
            fs.append(f"{name.replace('.', '_')}_{t}")
            op_func(t, fs[-1], body, res)

        for op in BIN:
            add("k_" + op, [f"%v#: {t} = {op} %a, %k#", f"%w#: {t} = {op} %k#, %a"], [("v", t), ("w", t)])
        for op in OVF:
            for side, args in (("r", "%a, %k#"), ("l", "%k#, %a")):
                add(f"k{side}_{op}", [f"%v#: {t}, %o#: i1 = {op} {args}", f"%w#: {t} = if %o# {{", "  yield %b", "} else {", f"  yield %v#", "}"], [("v", t), ("w", t)])
        for p in CMP:
            add("k_" + p, [f"%c#: i1 = icmp.{p} %a, %k#", f"%v#: {t} = select %c#, %b, %k#", f"%d#: i1 = icmp.{p} %k#, %a",
                           f"%w#: {t} = if %d# {{", "  yield %a", "} else {", "  yield %b", "}"], [("v", t), ("w", t)])
        for p in ("eq", "ne"):
            add("tst_" + p, [f"%x#: {t} = and %a, %k#", f"%c#: i1 = icmp.{p} %x#, %zz", f"%v#: {t} = select %c#, %b, %k#"], [("v", t)], [f"%zz: {t} = const 0"])
            fs.append(f"tstr_{p}_{t}")
            op_func(t, fs[-1], [f"%zz: {t} = const 0", f"%x: {t} = and %a, %b", f"%c: i1 = icmp.{p} %x, %zz", f"%v: {t} = select %c, %a, %b"], [("v", t)])
        more_fs = []
        nb, zz = BITS[t], [f"%zz: {t} = const 0"]  # functions short enough for tbz
        for lot in range(0, nb, 8):
            body, res = list(zz), []
            for j in range(lot, lot + 8):
                p = "eq" if j % 3 else "ne"
                body += [f"%k{j}: {t} = const {1 << j}", f"%x{j}: {t} = and %a, %k{j}", f"%c{j}: i1 = icmp.{p} %x{j}, %zz",
                         f"%v{j}: {t} = if %c{j} {{", f"  %y{j}: {t} = add %b, %k{j}", f"  yield %y{j}", "} else {", "  yield %b", "}"]
                res.append((f"v{j}", t))
            more_fs.append(f"bits{lot}_{t}")
            op_func(t, more_fs[-1], body, res)
        for p in CMP:
            more_fs.append(f"sign_{p}_{t}")
            op_func(t, more_fs[-1], zz + [f"%c: i1 = icmp.{p} %a, %zz", f"%v: {t} = if %c {{", f"  %y: {t} = mul %b, %b", "  yield %y", "} else {", "  yield %b", "}"], [("v", t)])
        for s in sorted({1, nb // 2, nb - 2, nb - 1}):
            body, res = [f"%s: {t} = const {s}"], []
            for j in sorted({1, 2, nb // 2 - 1, nb // 2, nb - 2, nb - 1}):
                body += [f"%k{j}: {t} = const {(1 << j) - 1}", f"%x{j}: {t} = shr.u %{'ab'[j % 2]}, %s", f"%v{j}: {t} = and {'%k' if j % 3 else '%x'}{j}, {'%x' if j % 3 else '%k'}{j}"]
                res.append((f"v{j}", t))
                if j > 2:  # a mask with a hole is no field
                    body += [f"%hk{j}: {t} = const {(1 << j) - 3}", f"%hx{j}: {t} = shr.u %b, %s", f"%hv{j}: {t} = and %hx{j}, %hk{j}"]
                    res.append((f"hv{j}", t))
            more_fs.append(f"field{s}_{t}")
            op_func(t, more_fs[-1], body, res)
        all_of("bits_" + t, more_fs)
        for op in ("mul", "shl"):
            # one use of each product, or passes make them one and nothing takes it in
            add("add_" + op, [f"%x#: {t} = {op} %a, %k#", f"%v#: {t} = add %b, %x#", f"%y#: {t} = {op} %b, %k#", f"%w#: {t} = add %y#, %a"], [("v", t), ("w", t)])
            add("sub_" + op, [f"%x#: {t} = {op} %b, %k#", f"%v#: {t} = sub %a, %x#", f"%y#: {t} = {op} %a, %k#", f"%w#: {t} = sub %y#, %b"], [("v", t), ("w", t)])
        fs.append(f"madd_{t}")
        op_func(t, fs[-1], [f"%x: {t} = mul %a, %b", f"%v: {t} = add %x, %a", f"%y: {t} = mul %b, %b", f"%z: {t} = mul %a, %a", f"%w: {t} = sub %y, %z"], [("v", t), ("w", t)])
        for op in DIV:
            ok = [k for k in ks if k not in (0, (1 << BITS[t]) - 1)]
            body = [x for j, k in enumerate(ok) for x in (f"%k{j}: {t} = const {k}", f"%v{j}: {t}, $v{j} = {op} %a, %k{j}, {'$bs' if j == 0 else f'$v{j - 1}'}")]
            fs.append(f"k_{op.replace('.', '_')}_{t}")
            op_func(t, fs[-1], body + ["$v = store %cell, %kc, $v" + str(len(ok) - 1) + " align=8"], [(f"v{j}", t) for j in range(len(ok))])
            i = out[-1].index("  %zero:")
            out[-1] = out[-1][:i] + "  %cell: ptr = symaddr @cell\n  %kc: i64 = const 1\n" + out[-1][i:]
        all_of(t, fs)
    for t in ("f32", "f64"):
        fs = []
        table(t, floats(t), int(t[1:]) // 8)
        for p in FCMP:
            fs.append(f"sel_{p}_{t}")
            op_func(t, fs[-1], [f"%c: i1 = fcmp.{p} %a, %b", f"%v: {t} = select %c, %a, %b", f"%d: i1 = fcmp.{p} %b, %a", "%y: i64 = const 7",
                                "%w: i64 = if %d {", "  yield %y", "} else {", "  yield %i", "}"], [("v", t), ("w", "i64")])
        all_of(t, fs)


def isel_mem():
    """@mem_BASE_TYPE(b, i, $): stores by one form of address, loads by another. b and i are not known when
    the code is made: b is 256, i is 1 to 3."""
    out.append(f'\ndata @big x"{"00" * 45000}" align=16')
    for base in ("data", "slot"):
        for t, size in (("i8", 1), ("i16", 2), ("i32", 4), ("i64", 8), ("f32", 4), ("f64", 8), ("v2xi64", 16)):
            L, n, st = [], [0], ["$0"]

            def new(text):
                n[0] += 1
                L.append(f"  %n{n[0]}: {text}")
                return f"%n{n[0]}"

            def effect(text):  # @ stands for the state before
                n[0] += 1
                L.append(f"  $s{n[0]} = " + text.replace("@", st[0]))
                st[0] = f"$s{n[0]}"

            def value(v):  # an i64 as a t
                if t == "v2xi64":
                    return new(f"v2xi64 = splat {v}")
                it = {"f32": "i32", "f64": "i64"}.get(t, t)
                v = v if it == "i64" else new(f"{it} = trunc {v}")
                return v if it == t else new(f"{t} = bitcast {v}")

            def load(p):
                n[0] += 1
                k = n[0]
                L.append(f"  %l{k}: {t}, $s{k} = load {p}, {st[0]} align={size}")
                st[0] = f"$s{k}"
                v = f"%l{k}"
                if t == "v2xi64":
                    return new(f"i64 = extract {v} lane=1")
                it = {"f32": "i32", "f64": "i64"}.get(t, t)
                v = v if it == t else new(f"{it} = bitcast {v}")
                return v if it == "i64" else new(f"i64 = zext {v}")

            if base == "data":
                root = new("ptr = symaddr @big")
                p = new(f"ptr = ptradd {root}, %b")
            else:
                L.append("  %root: ptr, $r = slot $0 size=45000 align=16")
                st[0], p, root = "$r", new("ptr = ptradd %root, %b"), "%root"
            k6, h = new("i64 = const 6364136223846793005"), new("i64 = const 1")
            one = new("i64 = sub %i, %i")
            one = new(f"i64 = add {one}, {new('i64 = const 1')}")
            ds = sorted({d // size * size for d in (0, 1, 8, 16, 255, 256, 257, 4095, 4096, 4097, 8190, 8192, 16380, 16384, 32760, 32768, 40000, -1, -8, -16, -255, -256)})
            for bp in (p, root):
                for q, d in enumerate(ds):
                    if bp == root and d < 0:
                        continue
                    near = new(f"ptr = ptradd {bp}, {new(f'i64 = const {d}')}")
                    far = new(f"i64 = xor {one}, {new(f'i64 = const {d ^ 1}')}")  # d, as nothing but a run knows
                    unknown = new(f"ptr = ptradd {bp}, {far}")
                    val = value(new(f"i64 = add {h}, {new(f'i64 = const {q + 3}')}"))
                    effect(f"store {near if q % 2 else unknown}, {val}, @ align={size}")
                    h = new(f"i64 = add {new(f'i64 = mul {h}, {k6}')}, {load(unknown if q % 2 else near)}")
                for s in range(4):
                    for d in (0, 16, -16, 4096, 32768):
                        if (bp == root and d < 0) or 1 << s < size:
                            continue
                        idx = new(f"i64 = shl %i, {new(f'i64 = const {s}')}") if s else "%i"
                        off = new(f"i64 = add {idx}, {new(f'i64 = const {d}')}") if d else idx
                        a = new(f"ptr = ptradd {bp}, {off}")
                        inner = new(f"i64 = add %i, {new(f'i64 = const {d >> s}')}")
                        b = new(f"ptr = ptradd {bp}, {new(f'i64 = mul {inner}, {new(f'i64 = const {1 << s}')}')}")
                        effect(f"store {a}, {value(h)}, @ align={size}")
                        h = new(f"i64 = add {new(f'i64 = mul {h}, {k6}')}, {load(b)}")
                        if s % 2:
                            h = new(f"i64 = xor {h}, {load(a)}")
                for d in (size, 2048 * size):  # a ptradd of a ptradd, which passes would make one
                    c = new(f"ptr = ptradd {new(f'ptr = ptradd {bp}, {new(f"i64 = const {d}")}')}, {new(f'i64 = const {2 * size}')}")
                    effect(f"store {c}, {value(h)}, @ align={size}")
                    h = new(f"i64 = add {new(f'i64 = mul {h}, {k6}')}, {load(new(f'ptr = ptradd {bp}, ' + new(f'i64 = const {d + 2 * size}')))}")
                for m in (24, 48):
                    c = new(f"ptr = ptradd {bp}, {new(f'i64 = mul %i, {new(f'i64 = const {m * 2}')}')}")
                    effect(f"store {c}, {value(k6)}, @ align={size}")
                    h = new(f"i64 = add {new(f'i64 = mul {h}, {k6}')}, {load(c)}")
                zero = new("i64 = const 0")
                four = new("i64 = const 4")
                z = new(f"ptr = ptradd {bp}, {new(f'i64 = shl %i, {four}')}")
                effect(f"store {z}, {value(zero)}, @ align={size}")
                h = new(f"i64 = add {new(f'i64 = mul {h}, {k6}')}, {load(z)}")
            out.append(f"\nfunc @mem_{base}_{t}(%b: i64, %i: i64, $0) -> (i64, st) {{\n" + "\n".join(L) + f"\n  return {h}, {st[0]}\n}}")
            runs.extend(f"mem_{base}_{t} 256 {i}" for i in (1, 2, 3))


def isel_pairs():
    """@pair_TYPE(b, i, $): stores and loads next to each other, at every end of what one instruction reaches."""
    for t, size in (("i32", 4), ("i64", 8), ("f32", 4), ("f64", 8), ("v2xi64", 16)):
        L, s = ["  %root: ptr = symaddr @big", "  %half: i64 = const 2048", "  %c: ptr = ptradd %root, %half", "  %h0: i64 = add %b, %i", "  %k: i64 = const 6364136223846793005"], "$0"
        it = {"f32": "i32", "f64": "i64"}.get(t, t)
        ds = [d * size for d in (-66, -65, -64, -63, -1, 0, 1, 61, 62, 63, 64)] + [size // 2]
        for q, d in enumerate(ds):
            for w, at in enumerate((d, d + size) if q % 2 else (d + size, d)):
                n = f"{q}_{w}"
                L += [f"  %d{n}: i64 = const {at}", f"  %p{n}: ptr = ptradd %c, %d{n}", f"  %m{n}: i64 = const {2 * q + w + 3}", f"  %x{n}: i64 = mul %h{q}, %m{n}"]
                L += [f"  %v{n}: {t} = splat %x{n}"] if t == "v2xi64" else [f"  %u{n}: {it} = {'trunc' if it == 'i32' else 'xor'} %x{n}" + (", %b" if it == "i64" else ""), f"  %v{n}: {t} = " + (f"bitcast %u{n}" if it != t else f"or %u{n}, %u{n}")]
            L += [f"  $s{q}_0 = store %p{q}_0, %v{q}_0, {s} align={min(4, size // 2)}", f"  $s{q}_1 = store %p{q}_1, %v{q}_1, $s{q}_0 align={min(4, size // 2)}",
                  f"  %l{q}_0: {t}, $l{q}_0 = load %p{q}_1, $s{q}_1 align={min(4, size // 2)}", f"  %l{q}_1: {t}, $l{q}_1 = load %p{q}_0, $l{q}_0 align={min(4, size // 2)}"]
            s = f"$l{q}_1"
            for w in range(2):
                n = f"{q}_{w}"
                L += [f"  %e{n}: i64 = extract %l{n} lane=1"] if t == "v2xi64" else ([f"  %e{n}: {it} = bitcast %l{n}"] if it != t else [f"  %e{n}: {it} = or %l{n}, %l{n}"])
                L += [f"  %z{n}: i64 = {'zext' if it == 'i32' else 'or'} %e{n}" + ("" if it == "i32" else f", %e{n}")]
            L += [f"  %a{q}: i64 = mul %z{q}_0, %k", f"  %g{q}: i64 = add %a{q}, %z{q}_1", f"  %h{q + 1}: i64 = xor %g{q}, %h{q}"]
        out.append(f"\nfunc @pair_{t}(%b: i64, %i: i64, $0) -> (i64, st) {{\n" + "\n".join(L) + f"\n  return %h{len(ds)}, {s}\n}}")
        runs.extend(f"pair_{t} 256 {i}" for i in (1, 2))
    # a bit asked in a function longer than tbz reaches (passes halve it)
    body = "\n".join(f"    %x{j + 1}: i64 = {'mul' if j % 2 else 'add'} %x{j}, %{'bi'[j % 3 == 0]}" for j in range(20000))
    for name, arms in (("far_then", (body + "\n    yield %x20000", "    yield %i")), ("far_else", ("    yield %i", body + "\n    yield %x20000"))):
        out.append(f"\nfunc @{name}(%b: i64, %i: i64, $0) -> (i64, st) {{\n  %x0: i64 = add %b, %i\n  %two: i64 = const 2\n  %zero: i64 = const 0\n  %m: i64 = and %i, %two\n"
                   f"  %c: i1 = icmp.eq %m, %zero\n  %r: i64 = if %c {{\n{arms[0]}\n  }} else {{\n{arms[1]}\n  }}\n  return %r, $0\n}}")
        runs.extend(f"{name} 257 {i}" for i in (1, 2, 3))


if sys.argv[2] == "isel":
    out.append(f'\ndata @cell x"{"00" * 8}" align=8')
    isel_ops()
    open(sys.argv[1], "w", encoding="utf-8").write("\n".join(out) + "\n")
    del out[1:]
    isel_mem()
    isel_pairs()
    for t in ("i8", "i16", "i32", "i64"):  # a constant divisor that can trap
        low = 1 << (BITS[t] - 1)
        for op in DIV:
            for k in (0, -1):
                f = f"by{'0' if k == 0 else 'm1'}_{op.replace('.', '_')}_{t}"
                out.append(f"\nfunc @{f}(%a: {t}, $0) -> ({t}, st) {{\n  %k: {t} = const {k}\n  %v: {t}, $1 = {op} %a, %k, $0\n  return %v, $1\n}}")
                runs.extend(f"{f} {x}" for x in (low, low + 1, 7))
    open(sys.argv[3], "w", encoding="utf-8").write("\n".join(out) + "\n")
    print("\n".join(runs))
    sys.exit(0)

out.append(f'\ndata @cell x"{"00" * 8}" align=8')
for t, bits in {"i128": 128}.items() if more else BITS.items():
    nb = max(bits, 8) // 8
    table(t, edges(bits), nb)
    fs = []

    def add(op, body, results):
        fs.append(f"{op.replace('.', '_')}_{t}")
        op_func(t, fs[-1], body, results)

    for op in BIN:
        add(op, [f"%v: {t} = {op} %a, %b"], [("v", t)])
    for op in OVF:
        add(op, [f"%v: {t}, %o: i1 = {op} %a, %b"], [("v", t), ("o", "i1")])
    for op in UN:
        add(op, [f"%v: {t} = {op} %a"], [("v", t)])
    for p in CMP:
        add("icmp." + p, [f"%v: i1 = icmp.{p} %a, %b"], [("v", "i1")])
    add("select", [f"%c: i1 = icmp.ult %a, %b", f"%v: {t} = select %c, %a, %b"], [("v", t)])
    for op in DIV:
        add(op, [f"%k0: {t} = const 0", f"%k1: {t} = const 1", f"%km: {t} = const {(1 << bits) - 1}",
                 f"%lo: {t} = const {1 << (bits - 1)}", f"%b0: i1 = icmp.eq %b, %k0", f"%d: {t} = select %b0, %k1, %b",
                 f"%x: i1 = icmp.eq %a, %lo", f"%y: i1 = icmp.eq %d, %km", "%xy: i1 = and %x, %y",
                 f"%c: {t} = select %xy, %k0, %a", f"%v: {t}, $v = {op} %c, %d, $bs"], [("v", t)])
    for u, ub in ALL.items() if more else BITS.items():
        if ub > bits:
            add("zext_" + u, [f"%v: {u} = zext %a"], [("v", u)])
            add("sext_" + u, [f"%v: {u} = sext %a"], [("v", u)])
        if ub < bits:
            add("trunc_" + u, [f"%v: {u} = trunc %a"], [("v", u)])
    if t[1:] in ("8", "16", "32", "64"):  # in the second place of a cell, all of which is read back
        place = ["%cell: ptr = symaddr @cell", "%full: i64 = const 0x25b6c7d8e9fa0b1c", "$c0 = store %cell, %full, $bs align=8",
                 f"%off: i64 = const {nb % 8}", "%at: ptr = ptradd %cell, %off"]
        back = "%all: i64, $v = load %cell, $c2 align=8"
        for k, op in enumerate("add sub and or xor xchg".split()):
            for o in (ORDERS[k % 5], ORDERS[(k + 2) % 5]):
                add(f"armw.{op}.{o}", place + [f"$c1 = astore.{('relaxed', 'release', 'seq_cst')[k % 3]} %at, %a, $c0",
                    f"%v: {t}, $c2 = armw.{op}.{o} %at, %b, $c1", back], [("v", t), ("all", "i64")])
        for o in ORDERS:
            add("acas." + o, place + [f"$c1 = astore.relaxed %at, %a, $c0", f"%new: {t} = mul %a, %b",
                f"%v: {t}, %o: i1, $ca = acas.{o} %at, %b, %new, $c1", f"%now: {t}, $c2 = aload.{('relaxed', 'acquire', 'seq_cst')[len(o) % 3]} %at, $ca", back],
                [("v", t), ("o", "i1"), ("now", t), ("all", "i64")])
    all_of(t, fs)
    for op in DIV:
        f = f"trap_{op.replace('.', '_')}_{t}"
        traps.append(f"\nfunc @{f}(%a: {t}, %b: {t}, $s) -> ({t}, st) {{\n  %v: {t}, $v = {op} %a, %b, $s\n  return %v, $v\n}}")
        lo, m = 1 << (bits - 1), (1 << bits) - 1
        for a, b in [(1, 0), (lo, m), (lo, 1), (lo - 1, m)]:
            runs.append(f"{f} {a:#x} {b:#x}")

if more:
    for t, bits in ALL.items():  # to i128, and to floats
        nb, fs = max(bits, 8) // 8, []
        vals = rounding(bits)
        table("r_" + t, vals, nb)
        for op in ("itof.s", "itof.u"):
            for f in ("f32", "f64"):
                fs.append(f"{op.replace('.', '_')}_{t}_{f}")
                op_func(t, fs[-1], [f"%v: {f} = {op} %a"], [("v", f)], "r_" + t, len(vals))
        for op in ("zext", "sext"):
            if bits < 128:
                fs.append(f"{op}_{t}_i128")
                op_func(t, fs[-1], [f"%v: i128 = {op} %a"], [("v", "i128")], "r_" + t, len(vals))
        all_of("from_" + t, fs)
    for t in ("f32", "f64"):
        nb, fs, it, o = int(t[1:]) // 8, [], "i" + t[1:], "f64" if t == "f32" else "f32"
        table(t, floats(t), nb)
        for op in "fadd fsub fmul fdiv fmin fmax".split():
            fs.append(f"{op}_{t}")
            op_func(t, fs[-1], [f"%v: {t} = {op} %a, %b"], [("v", t)])
        for op in "fsqrt fneg fabs".split():
            fs.append(f"{op}_{t}")
            op_func(t, fs[-1], [f"%v: {t} = {op} %a"], [("v", t)])
        for p in FCMP:
            fs.append(f"fcmp_{p}_{t}")
            op_func(t, fs[-1], [f"%v: i1 = fcmp.{p} %a, %b"], [("v", "i1")])
        fs.append(f"select_{t}")
        op_func(t, fs[-1], ["%c: i1 = fcmp.ult %a, %b", f"%v: {t} = select %c, %a, %b"], [("v", t)])
        fs.append(f"resize_{t}")
        op_func(t, fs[-1], [f"%v: {o} = {'fext' if t == 'f32' else 'ftrunc'} %a"], [("v", o)])
        fs.append(f"cast_{t}")  # a float's bits as they lie, but for a NaN's
        op_func(t, fs[-1], [f"%u: i1 = fcmp.uno %a, %a", f"%z: {t} = const 0x0p+0", f"%s: {t} = select %u, %z, %a", f"%i0: {it} = bitcast %s",
                            f"%i9: {it} = add %i0, %i0", f"%v: {t} = bitcast %i9"], [("i0", it), ("v", t)])
        for i, bits in ALL.items():
            for sg in "su":
                lo, hi = (-(1 << (bits - 1)), 1 << (bits - 1)) if sg == "s" else (0, 1 << bits)
                near = [value(t, b) for b in floats(t)]
                near += [float(lo)] + ([float(hi)] if t == "f64" or bits < 128 else [])
                bits_of = f32 if t == "f32" else f64
                every = sorted({c for x in near if x == x and abs(x) != float("inf") for c in
                                [bits_of(x)] + ([bits_of(x) - 1, bits_of(x) + 1] if x in (lo, hi, -1.0) and x else [])})
                ok = [b for b in every if abs(value(t, b)) != float("inf") and lo <= int(value(t, b)) < hi]
                bad = [b for b in every if b not in ok and abs(value(t, b)) != float("inf")]
                name = f"{t}_{sg}_{i}"
                table(name, ok, nb)
                fs.append("to_" + name)
                op_func(t, fs[-1], [f"%v: {i}, $v = fcvt.{sg} %a, $bs"], [("v", i)], name, len(ok))
                traps.append(f"\nfunc @fcvt_{name}(%a: {t}, $s) -> ({i}, st) {{\n  %v: {i}, $v = fcvt.{sg} %a, $s\n  return %v, $v\n}}")
                above, below = [b for b in bad if value(t, b) > 0], [b for b in bad if value(t, b) < 0]
                for b in (min(above, key=lambda b: value(t, b), default=None), max(below, key=lambda b: value(t, b), default=None)):
                    if b is not None:
                        runs.append(f"fcvt_{name} {text(value(t, b))}")
                runs.append(f"fcvt_{name} nan")
                runs.append(f"fcvt_{name} {'-' if sg == 's' else ''}inf")
        all_of(t, fs)

    LANES = {"i8": 16, "i16": 8, "i32": 4, "i64": 2, "f32": 4, "f64": 2}
    for e, n in LANES.items():  # vector r holds edge value r + l in lane l: over all pairs, every pair in every lane
        nb, fl, v, fs = 16 // n, e[0] == "f", f"v{n}x{e}", []
        it = f"v{n}xi{8 * nb}"
        vals = floats(e) if fl else edges(BITS[e])
        table("v_" + v, [sum(vals[(r + k) % len(vals)] << (8 * nb * k) for k in range(n)) for r in range(len(vals))], 16)
        nan = {"f32": 0x7FC00000, "f64": 0x7FF8 << 48}.get(e, 0)

        def lanes(name, body, results):  # results: lanes of v or it, or scalars
            body = [f"%va: {v} = bitcast %a", f"%vb: {v} = bitcast %b", f"%nk: i128 = const {sum(nan << (8 * nb * k) for k in range(n))}"] + body
            res = []
            for k, (r, t) in enumerate(results):
                if t == v and fl:
                    body += [f"%un{k}: {it} = vfcmp.uno %{r}, %{r}", f"%nv{k}: {v} = bitcast %nk", f"%cl{k}: {v} = vsel %un{k}, %nv{k}, %{r}"]
                    r = f"cl{k}"
                if t[0] == "v":
                    body.append(f"%all{k}: i128 = bitcast %{r}")
                    r, t = f"all{k}", "i128"
                res.append((r, t))
            fs.append(f"{name}_{v}")
            op_func("i128", fs[-1], body, res, "v_" + v, len(vals))

        for op in ("fadd fsub fmul fdiv fmin fmax" if fl else "add sub mul and or xor").split():
            lanes(op, [f"%v: {v} = {op} %va, %vb"], [("v", v)])
        for op in "fsqrt fneg fabs".split() if fl else ():
            lanes(op, [f"%v: {v} = {op} %va"], [("v", v)])
        for p in FCMP if fl else CMP:
            lanes("cmp_" + p, [f"%v: {it} = {'vfcmp' if fl else 'vicmp'}.{p} %va, %vb"], [("v", it)])
        lanes("vsel", [f"%m: {it} = bitcast %a", f"%mb: {it} = bitcast %b", f"%x: {it} = xor %m, %mb", f"%v: {v} = vsel %x, %va, %vb"], [("v", v)])
        lanes("select", ["%c: i1 = icmp.ult %a, %b", f"%v: {v} = select %c, %va, %vb"], [("v", v)])
        lanes("extract", [f"%e{k}: {e} = extract %va lane={k}" for k in range(n)], [(f"e{k}", e) for k in range(n)])
        lanes("insert", [f"%s: {e} = extract %va lane={n - 1}"] + [f"%in{k}: {v} = insert %vb, %s lane={k}" for k in range(n)],
              [(f"in{k}", v) for k in range(n)])
        lanes("splat", [f"%s: {e} = extract %va lane={n - 1}", f"%v: {v} = splat %s"], [("v", v)])
        if e == "i8":
            lanes("shuffle", [f"%five: i128 = const {0x1F1F1F1F1F1F1F1F1F1F1F1F1F1F1F1F}", "%low: i128 = and %b, %five", f"%vi: {v} = bitcast %low",
                              f"%v: {v} = shuffle %va, %vi", f"%w: {v} = shuffle %va, %vb"], [("v", v), ("w", v)])
        all_of(v, fs)

for path, lines in (sys.argv[1], out), (sys.argv[3], traps):
    with open(path, "w") as f:
        f.write("\n".join(lines) + "\n")
print("\n".join(runs))
