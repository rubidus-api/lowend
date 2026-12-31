#!/usr/bin/env python3
"""rt_test.py - programs `lowend build` makes with nothing but an assembler and a linker.

Usage: python3 tests/rt_test.py LOWEND DIR [TARGET]

The runtime inside lowend (src/rt/) against `lowend run`: every way to spell an argument of every
type, right and wrong, must be read or refused alike, and every result printed alike, byte for byte;
so must a trap's text and exit value be. Then a program with a main of its own, one that brings its
own trap routine, stdio written before a trap, more arguments than fit in registers, functions without a state
token, no compiler to be found, musl shared and static, no libc at all, and what build refuses. For x86-64 on such a host, for aarch64 under qemu, for Windows under wine, by each
assembler and linker; what is missing here is said and left out.
"""
import concurrent.futures
import os
import platform
import random
import re
import shutil
import subprocess
import sys

tool, out = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
os.makedirs(out, exist_ok=True)
bad, count = [], 0


def sh(argv, **kw):
    r = subprocess.run(argv, capture_output=True, timeout=60, **kw)
    return r.returncode, r.stdout, r.stderr


def check(ok, what):
    global count
    count += 1
    if not ok:
        bad.append(what)


def write(name, text):
    path = os.path.join(out, name)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)
    return path


def build(cfg, src, exe, fn=None, objs=(), env=None):
    target, a, l, _, *libc = cfg
    exe = os.path.join(out, f"{exe}.{target}.{a}.{l}{'.' + libc[0] if libc else ''}".replace("/", "_"))
    objs = [*objs]
    e = dict(os.environ if env is None else env, LOWEND_AS=a, LOWEND_LD=l)
    r = sh([tool, "build", "--target", target, *(["--libc", libc[0]] if libc else []), src] + ([f"@{fn}"] if fn else []) + ["-o", exe, *objs], env=e)
    left = [x for x in (exe + s for s in (".lw.s", ".lw.o", ".lw.a")) if r[0] == 0 and os.path.exists(x)]
    check(not left, f"{exe}: build left {left}")
    return exe, r


configs = []
if platform.machine() == "x86_64":
    configs += [("x86-64", a, l, []) for a, l in (("as", "ld"), ("llvm-mc", "ld.lld"), ("as", "ld.lld"), ("llvm-mc", "ld"))]
P = "aarch64-linux-gnu"
if os.path.isdir(f"/usr/{P}") and shutil.which("qemu-aarch64"):
    q = ["qemu-aarch64", "-L", f"/usr/{P}"]
    configs += [("aarch64", a, l, q) for a, l in ((f"{P}-as", f"{P}-ld"), ("llvm-mc", "ld.lld"), (f"{P}-as", "ld.lld"), ("llvm-mc", f"{P}-ld"))]
W = "x86_64-w64-mingw32"
if shutil.which("wine"):
    configs += [("x86-64-windows", a, l, ["sh", "tests/wine.sh", "--"]) for a, l in ((f"{W}-as", f"{W}-ld"), ("llvm-mc", "ld.lld"), (f"{W}-as", "ld.lld"), ("llvm-mc", f"{W}-ld"))]
if len(sys.argv) > 3:
    configs = [c for c in configs if c[0] == sys.argv[3]]
missing = sorted({t for c in configs for t in c[1:3] if not shutil.which(t)})
configs = [c for c in configs if shutil.which(c[1]) and shutil.which(c[2])]
if not configs:
    print("rt_test: skipped (no assembler and linker)")
    sys.exit(0)

# ---- spellings ------------------------------------------------------------------------------------
rng = random.Random(5)
WIDTHS = {"i1": 1, "i8": 8, "i16": 16, "i32": 32, "i64": 64, "i128": 128, "f32": 32, "f64": 64}


def ints(bits):
    v = {0, 1, 2, 9, 10, 99, 100, 9999, 10000, 65535, 65536, 65537}
    for b in {bits - 1, bits, 8, 16, 32, 64} & set(range(0, bits + 1)):
        v |= {(1 << b) + d for d in (-1, 0, 1)}
    v |= {rng.getrandbits(rng.randint(1, bits)) for _ in range(12)}
    s = [str(x) for x in v] + [str(-x) for x in v] + [hex(x) for x in v]
    s += ["-0", "00", "01", "-01", "+1", "", "-", "0x", "-0x1", "0X1", "0xF", "0xf", "0x00f", " 1", "1 ", "1x", "x", "--1", "1.0", "0b1", "0xg",
          "0x" + "0" * ((bits + 3) // 4 - 1) + "1", "0x" + "0" * ((bits + 3) // 4) + "1", "0x" + "f" * 33, "9" * 39, "9" * 60, str(2**128), str(2**128 - 1),
          "x" * 200, "\u00e9", "'"]
    return s


def floats(bits):
    fw, top = (23, 127) if bits == 32 else (52, 1023)
    ew = bits - 1 - fw
    v = [0, 1, 2, 3, (1 << fw) - 1, 1 << fw, (1 << fw) + 1, ((1 << ew) - 2) << fw | ((1 << fw) - 1), top << fw, (top - 1) << fw, (top + 1) << fw]
    v += [rng.getrandbits(bits - 1) for _ in range(40)] + [top + rng.randint(-9, 9) << fw | 1 << rng.randrange(fw) for _ in range(10)]
    s = []
    for x in v:  # as lowend spells it: printed by a run of the same bits
        e, f = x >> fw, x & ((1 << fw) - 1)
        if e == (1 << ew) - 1:
            s.append("inf" if f == 0 else f"nan:0x{f:x}")
            continue
        d = (fw + 3) // 4
        h = f"{f << (d * 4 - fw):0{d}x}".rstrip("0")
        s.append(f"0x{int(e > 0)}{'.' * bool(h)}{h}p{(e or 1) - top if x else 0:+d}")
        s.append(f"0x{(f | (e > 0) << fw):x}p{(e or 1) - top - fw:+d}")  # the same number another way
    s += ["inf", "nan", "nan:0x1", f"nan:0x{1 << (fw - 1):x}", f"nan:0x{(1 << fw) - 1:x}", f"nan:0x{1 << fw:x}", "nan:0x0", "nan:0x01", "nan:0x", "nan:",
          "nan:0xF", "nan:0x" + "1" * 17, "nan:0x" + "0" * 16 + "1", "nan:1x1", "infinity", "in", "i", "na", "INF", "0", "1", "3", "10", "007", "16777216", "16777217",
          "9007199254740992", "9007199254740993", str(2**127), str(2**128 - 1), str(2**128), "0x10", "0xff", "0x", "0x.", "0x.8", "0x1.", "0x1.p+0", "0x.p+0", "0x.8p+1",
          "0x1p", "0x1p+", "0x1p1", "0x1p+0", "0x1.0p+0", "0x1p+000001", "0x1p+0000001", "0x1p+127", "0x1p+128", "0x1p-149", "0x1p-150", "0x3p-150", "0x1p+1023",
          "0x1p+1024", "0x1p-1074", "0x1p-1075", "0x1p-126", "0x1p-127", "0x1p-1022", "0x0p+5", "0x1.8q+0", "0x1p+x", "0x1p+1x", "0x1P+0", "0X1p+0", "0x1.Ap+0",
          "1.5", "1e5", "", " 1", "+1", "0x1p+999999", "0x1p-999999", "0x" + "f" * 32, "0x1" + "0" * 32, "0x" + "0" * 40 + "1", "0x1." + "0" * 40, "x" * 100]
    return s + ["-" + x for x in s]


idents = write("idents.gir", "gir 1 ptrbits=64\n" + "".join(
    f"\nfunc @{t}(%a: {t}, $s) -> ({t}, st) {{\n  return %a, $s\n}}\n" for t in WIDTHS))
spelled = [(t, s) for t, b in WIDTHS.items() for s in dict.fromkeys((floats if t[0] == "f" else ints)(b)) if not s.startswith("-O") and "\0" not in s]
pool = concurrent.futures.ThreadPoolExecutor(min(12, os.cpu_count() or 1))
wanted = dict(zip(spelled, pool.map(lambda x: sh([tool, "run", idents, "@" + x[0], x[1]]), spelled)))
taken = sum(r[0] == 0 for r in wanted.values())
check(taken > 300 and len(spelled) - taken > 300, f"the spellings: {taken} of {len(spelled)} taken")


def spellings(cfg):
    exes = {}
    for t in WIDTHS:
        exes[t], r = build(cfg, idents, "id_" + t, t)
        check(r[0] == 0, f"{cfg[:3]} build @{t}: {r}")

    def one(x):
        got, want = sh([*cfg[3], exes[x[0]], x[1]]), wanted[x]
        return got == (want[0], want[1], want[2].replace(f"lowend: @{x[0]}: ".encode(), b"lowend: ")), x, got, want

    # the C library of Windows gives main its arguments in the code page of the machine, not in UTF-8
    for ok, x, got, want in pool.map(one, [x for x in spelled if cfg[0] != "x86-64-windows" or cfg[4:] or x[1].isascii()]):
        check(ok, f"{cfg[:3]} @{x[0]} {x[1]!r}: {got}, lowend run {want}")


for c in configs[0:1] + [c for c in configs if c[0] == "aarch64"][0:1] + [c for c in configs if c[0] == "x86-64-windows"][0:1]:  # the text is one for all four tools
    spellings(c)

# ---- whole programs ---------------------------------------------------------------------------------
many = [("i8", "-1"), ("f64", "0x1.8p+0"), ("i128", "-5"), ("i64", "7"), ("f32", "-inf"), ("i1", "1"), ("i32", "70000")] * 3
# Lines of every length up to the last one, two files, a function's own name and another's, a reason used twice.
PLACES = [(1, "!0:1"), (1, "!0:9"), (2, "!0:10"), (1, "!1:99 @other"), (2, "!1:100 @\"a b\""), (1, "!0:4294967295"), (1, "")]
progs = write("progs.gir", "gir 1 ptrbits=64\ntrap 1 \"no, \\\"that\\\"\" exit=9\ntrap 2 \"\" exit=300\nfile 0 \"dir/a.low\"\nfile 1 \"b\"\n"
              "extern @puts(ptr, st) -> (i32, st)\nextern @printf(ptr, st) -> (i32, st)\n"
              "data @text x\"68656c6c6f00\" align=1\n"
              f"\nfunc @many({', '.join(f'%a{k}: {t}' for k, (t, _) in enumerate(many))}, $s) -> ({', '.join(t for t, _ in many)}, st) {{\n"
              f"  return {', '.join(f'%a{k}' for k in reversed(range(len(many))))}, $s\n}}\n".replace(
                  f"-> ({', '.join(t for t, _ in many)}", f"-> ({', '.join(t for t, _ in reversed(many))}") +
              "\nfunc @none($s) -> (st) {\n  return $s\n}\n"
              "\nfunc @stop(%c: i1, $s) -> (i64, st) {\n  $a = trapif %c, $s code=1\n  %v: i64 = const 5\n  return %v, $a\n}\n"
              "\nfunc @two($s) -> (st) {\n  trap $s code=2\n}\n"
              "\nfunc @placed(%k: i64, $s) -> (i64, st) {\n" + "".join(
                  f"  %c{k}: i64 = const {k}\n  %e{k}: i1 = icmp.eq %k, %c{k}\n  $a{k} = trapif %e{k}, {f'$a{k - 1}' if k else '$s'} code={code} {place}\n"
                  for k, (code, place) in enumerate(PLACES)) + f"  %z: i64, $z = div.s %k, %k, $a{len(PLACES) - 1} !1:10\n  return %z, $z\n}}\n"
              "\nfunc @div(%a: i32, %b: i32, $s) -> (i32, st) {\n  %q: i32, $a = div.s %a, %b, $s\n  return %q, $a\n}\n"
              "\nfunc @noisy(%c: i1, $s) -> (st) {\n  %t: ptr = symaddr @text\n  %n: i32, $a = call @printf(%t, $s)\n  $b = trapif %c, $a code=1\n  return $b\n}\n"
              "\nfunc @clamp(%a: i128, %x: f64, %c: i1) -> (i128, f64, i1) {\n  %z: i128 = const 0\n  %m: i128 = const 1000\n  %lo: i1 = icmp.slt %a, %z\n"
              "  if %lo {\n    return %z, %x, %lo\n  } else {\n    %hi: i1 = icmp.sgt %a, %m\n    if %hi {\n      return %m, %x, %c\n    } else {\n      yield\n    }\n    yield\n  }\n"
              "  %y: f64 = fneg %x\n  return %a, %y, %c\n}\n"
              "\nfunc @half(%a: i64) -> (i64) export {\n  %k: i64 = const 2\n  %q: i64 = div.s.nt %a, %k\n  return %q\n}\n"
              "\nfunc @nothing() -> () {\n  return\n}\n"
              "\nfunc @said($s) -> (i32, st) {\n  %t: ptr = symaddr @text\n  %n: i32, $a = call @printf(%t, $s)\n  return %n, $a\n}\n"
              "\nfunc @where($s) -> (ptr, st) {\n  %t: ptr = symaddr @text\n  return %t, $s\n}\n")
mains = write("main.gir", "gir 1 ptrbits=64\ntrap 1 \"three\" exit=3\nextern @puts(ptr, st) -> (i32, st)\n"
              "\nfunc @main(%n: i32, %v: ptr, $s) -> (i32, st) export {\n  %three: i32 = const 3\n  %c: i1 = icmp.eq %n, %three\n  $t = trapif %c, $s code=1\n"
              "  %eight: i64 = const 8\n  %p: ptr = ptradd %v, %eight\n  %one: i32 = const 1\n  %some: i1 = icmp.sgt %n, %one\n"
              "  $u = if %some {\n    %a: ptr, $x = load %p, $t align=8\n    %r: i32, $y = call @puts(%a, $x)\n    yield $y\n  } else {\n    yield $t\n  }\n  return %n, $u\n}\n")
trap = write("mytrap.gir", "gir 1 ptrbits=64\nextern @_exit(i32, st) -> (st)\n"
             "\nfunc @__lw_trap(%r: ptr, $s) -> (st) export {\n  %k: i32 = const 77\n  $a = call @_exit(%k, $s)\n  return $a\n}\n")
hidden = write("hidden.gir", "gir 1 ptrbits=64\n\nfunc @main($s) -> (st) {\n  return $s\n}\n")


def programs(cfg):
    progs, mains, trap = (of_none[cfg[0]] if cfg[4:] == ("none",) else of_libc).values()
    name = " ".join(cfg[:3]) + "".join(cfg[4:])

    def same(fn, *args):
        exe, r = build(cfg, progs, "p_" + fn, fn)
        got, want = sh([*cfg[3], exe, *args]), sh([tool, "run", of_libc_progs, "@" + fn, *args])
        check(r[0] == 0 and got == want, f"{name} @{fn} {args}: {got}, lowend run {want}; {r}")

    same("many", *(v for _, v in many))
    same("none")
    same("stop", "0")
    same("stop", "1")
    same("two")
    for k in range(-1, len(PLACES) + 1):
        same("placed", str(k))
    same("placed", "0")
    same("div", "7", "0")
    same("div", "-7", "2")
    exe, r = build(cfg, progs, "p_noisy", "noisy")
    check(sh([*cfg[3], exe, "1"]) == (9, b"hello", b'lowend: trap 1: no, "that"\n'), f"{name}: stdio before a trap: {sh([*cfg[3], exe, '1'])}")
    check(sh([*cfg[3], exe, "0"]) == (0, b"hello", b""), f"{name}: stdio at the end")
    for a in ("-5", "5", "5000"):  # without a state token, and with returns inside
        same("clamp", a, "0x1.8p+0", "0")
    same("half", "-7")
    same("nothing")
    exe, r = build(cfg, progs, "p_said", "said")
    check(sh([*cfg[3], exe]) == (0, b"hello5\n", b""), f"{name}: stdio before the results: {sh([*cfg[3], exe])}")
    exe, r = build(cfg, progs, "p_where", "where")
    got = sh([*cfg[3], exe])
    check(got[0] == 0 and len(got[1]) == 19 and got[1].startswith(b"0x0000") and got[1] != b"0x" + b"0" * 16 + b"\n", f"{name}: a ptr result: {got}")
    exe, r = build(cfg, progs, "p_stop", "stop")
    for args, n in (([], 0), (["1", "2"], 2)):
        got = sh([*cfg[3], exe, *args])
        check(got == (2, b"", b"lowend: the function takes 1 argument(s), %d given\n" % n), f"{name}: {n} arguments: {got}")
    exe, r = build(cfg, mains, "m")
    for args, want in (([], (1, b"", b"")), (["hey"], (2, b"hey\n", b"")), (["a", "b"], (3, b"", b"lowend: trap 1: three\n"))):
        got = sh([*cfg[3], exe, *args])
        check(got == want, f"{name}: a main of its own {args}: {got}, want {want}; {r}")
    text, obj = os.path.join(out, f"t.{name}.s".replace(" ", "_").replace("/", "_")), os.path.join(out, f"t.{name}.o".replace(" ", "_").replace("/", "_"))
    r = sh([tool, "asm", "--target", cfg[0], trap, "-o", text])
    as_ = ["-triple=" + {"aarch64": "aarch64-linux-gnu", "x86-64": "x86_64-linux-gnu"}.get(cfg[0], "x86_64-w64-windows-gnu"), "-filetype=obj"] if cfg[1] == "llvm-mc" else []
    r2 = sh([cfg[1], *as_, text, "-o", obj])
    exe, r3 = build(cfg, progs, "p_mytrap", "stop", [obj])
    got = sh([*cfg[3], exe, "1"])
    check(got == (77, b"", b""), f"{name}: a trap routine of its own: {got}; {r} {r2} {r3}")


# Without libc a program has its own functions of those names, which must not disturb lowend's: puts,
# printf (here of a text without %) and _exit, by system calls: x86-64's numbers, or aarch64's in their place; for
# Windows by kernel32.dll.
NUMBERS = {"read": (0, 63), "write": (1, 64), "exit": (60, 93), "memfd_create": (319, 279), "ftruncate": (77, 46), "pwrite64": (18, 68), "mmap": (9, 222), "close": (3, 57)}
LONE = ("@__lw_syscall(i64, i64, i64, i64, i64, i64, i64, st) -> (i64, st)\n", """
func @out(%p: ptr, %end: i64, $s) -> (i32, st) {
  %zero: i64 = const 0
  %one: i64 = const 1
  %write: i64 = const 1
  %nul: i8 = const 0
  %f: ptr = symaddr @__lw_syscall
  %n: i64, $a = loop (%k: i64 = %zero, $b = $s) {
    %q: ptr = ptradd %p, %k
    %c: i8, $c = load %q, $b align=1
    %last: i1 = icmp.eq %c, %nul
    if %last {
      exit 1, %k, $c
    } else {
      yield
    }
    %j: i64 = add %k, %one
    next %j, $c
  }
  %line: ptr, $d = slot $a size=8 align=8
  %nl: i8 = const 10
  $e = store %line, %nl, $d align=1
  %w: i64, $g = calli.c %f(%write, %one, %p, %n, %zero, %zero, %zero, $e)
  %x: i64, $h = calli.c %f(%write, %one, %line, %end, %zero, %zero, %zero, $g)
  %r: i32 = trunc %w
  return %r, $h
}

func @puts(%p: ptr, $s) -> (i32, st) export {
  %one: i64 = const 1
  %r: i32, $a = call @out(%p, %one, $s)
  return %r, $a
}

func @printf(%p: ptr, $s) -> (i32, st) export {
  %zero: i64 = const 0
  %r: i32, $a = call @out(%p, %zero, $s)
  return %r, $a
}

func @write(%x: i64, $s) -> (i64, st) export {
  %minus: i64 = const -1
  return %minus, $s
}

func @strlen(%x: i64, $s) -> (i64, st) export {
  %zero: i64 = const 0
  return %zero, $s
}

func @exit($s) -> (st) export {
  trap $s code=1
}
""")
EXIT = """
func @_exit(%v: i32, $s) -> (st) export {
  %zero: i64 = const 0
  %exit: i64 = const 60
  %w: i64 = sext %v
  %r: i64, $a = call @__lw_syscall(%exit, %w, %zero, %zero, %zero, %zero, %zero, $s)
  return $a
}
"""

WIN = """extern @GetStdHandle(i32, st) -> (i64, st)
extern @WriteFile(i64, ptr, i32, ptr, i64, st) -> (i32, st)
extern @ExitProcess(i32, st) -> (st)
"""
WIN_OUT = """
func @to_stdout(%p: ptr, %n: i64, $s) -> (i64, st) {
  %zero: i64 = const 0
  %which: i32 = const -11
  %k: i32 = trunc %n
  %h: i64, $a = call @GetStdHandle(%which, $s)
  %at: ptr, $b = slot $a size=4 align=4
  %ok: i32, $c = call @WriteFile(%h, %p, %k, %at, %zero, $b)
  %got: i32, $d = load %at, $c align=4
  %r: i64 = zext %got
  return %r, $d
}
"""
WIN_EXIT = """
func @_exit(%v: i32, $s) -> (st) export {
  $a = call @ExitProcess(%v, $s)
  return $a
}
"""


def numbered(text, target):
    for name, (x64, a64) in NUMBERS.items():
        text = text.replace(f"%{name}: i64 = const {x64}\n", f"%{name}: i64 = const {a64 if target == 'aarch64' else x64}\n")
    return text


def alone(path, target):
    """The module at path with what it asks of libc written in it."""
    with open(path, encoding="utf-8") as f:
        text = f.read()
    win = target == "x86-64-windows"
    own = (LONE[1] if "@puts" in text else "") + ((WIN_EXIT if win else EXIT) if "@_exit" in text else "")
    if win:
        own = own.replace("  %f: ptr = symaddr @__lw_syscall\n", "")
        own = re.sub(r"calli\.c %f\(%write, %one, (%\w+), (%\w+), %zero, %zero, %zero, ", r"call @to_stdout(\1, \2, ", own) + (WIN_OUT if own else "")
    text = "".join(x for x in text.splitlines(True) if not x.startswith("extern"))
    head, _, rest = text.partition("\ndata" if "\ndata" in text else "\nfunc")
    return write(f"alone_{target}_" + os.path.basename(path), numbered(head + "\n" + (WIN if win else "extern " + LONE[0]) + ("\ndata" if "\ndata" in text else "\nfunc") + rest + own, target))


of_libc = {p: p for p in (progs, mains, trap)}
of_libc_progs = progs
of_none = {t: {p: alone(p, t) for p in of_libc} for t in ("x86-64", "aarch64", "x86-64-windows")}

MUSL = "/usr/lib/x86_64-linux-musl/libc."
musl = [(*c[:3], [], MUSL + k) for c in configs if c[0] == "x86-64" for k in ("so", "a") if os.path.exists(MUSL + k)]
none = [(*c[:4], "none") for c in configs]
list(pool.map(programs, configs + musl + none))
for t in ("x86-64", "aarch64", "x86-64-windows"):
    for c in [c for c in none if c[0] == t][:1]:
        spellings(c)

# ---- the kernel of Linux: by __lw_syscall, with libc and without -----------------------------------
with open("tests/golden/floor.gir", encoding="utf-8") as f:
    text = f.read()
FLOOR = {t: write(f"floor_{t}.gir", numbered(text, t)) for t in ("x86-64", "aarch64")}
ENV = write("env.gir", """gir 1 ptrbits=64

func @main(%n: i32, %v: ptr, %env: ptr, $s) -> (i32, st) export {
  %p: ptr, $a = load %env, $s align=8
  %c: i8, $b = load %p, $a align=1
  %r: i32 = zext %c
  return %r, $b
}
""")
BIG = write("big.gir", """gir 1 ptrbits=64

func @big(%byte: i8, $s) -> (i64, st) {
  %n: i64 = const 100000
  %at: i64 = const 99999
  %x: ptr, $a = slot $s size=100003 align=1
  %y: ptr, $b = slot $a size=100003 align=1
  %last: ptr = ptradd %x, %at
  $c = store %last, %byte, $b align=1
  $d = memcpy %y, %x, %n, $c
  %got: ptr = ptradd %y, %at
  %v: i8, $e = load %got, $d align=1
  %past: ptr = ptradd %y, %n
  %w: i8, $f = load %past, $e align=1
  %a: i64 = zext %v
  %b: i64 = zext %w
  %r: i64 = add %a, %b
  return %r, $f
}
""")
SLIDE = write("slide.gir", """gir 1 ptrbits=64

extern @memmove(ptr, ptr, i64, st) -> (ptr, st)
data @text x"30313233343536373839" align=8

func @slide($s) -> (i64, st) {
  %t: ptr = symaddr @text
  %two: i64 = const 2
  %n: i64 = const 8
  %to: ptr = ptradd %t, %two
  %p: ptr, $a = call @memmove(%to, %t, %n, $s)
  %r: i64, $b = load %t, $a align=8
  return %r, $b
}
""")
SLID = b"0x%016x\n" % int.from_bytes(b"01012345", "little")
OWN_MOVE = write("own_move.gir", open(SLIDE, encoding="utf-8").read().replace("extern @memmove(ptr, ptr, i64, st) -> (ptr, st)\n", "") + """
func @memmove(%to: ptr, %from: ptr, %n: i64, $s) -> (ptr, st) export {
  $a = store %from, %n, $s align=8
  return %to, $a
}
""")


def slide(cfg, name):
    """memmove of the C library, of lowend without one, and of the module itself."""
    for src, want in ((SLIDE, SLID), (OWN_MOVE, b"8\n")):
        exe, r = build(cfg, src, "f_slide", "slide")
        got = sh([*cfg[3], exe])
        check(got == (0, want, b""), f"{name}: memmove: {got}, want {want}; {r}")


def kernel(cfg):
    name = " ".join([*cfg[:3], *cfg[4:]])
    exe, r = build(cfg, FLOOR[cfg[0]], "f_cat", "cat")
    data = random.Random(7).randbytes(3_000_001)
    got = sh([*cfg[3], exe], input=data)
    check(got == (0, data + b"0x00000000002dc6c1\n", b""), f"{name}: 3 MB through read and write: {got[0]} {len(got[1])} {got[2]}; {r}")
    for fn, want in (("six", b"1\n102\n"), ("gives", b"1\n1\n254\n"), ("close", b"-9\n")):
        exe, r = build(cfg, FLOOR[cfg[0]], "f_" + fn, fn)
        got = sh([*cfg[3], exe])
        check(got == (0, want, b""), f"{name}: @{fn}: {got}, want {want}; {r}")
    exe, r = build(cfg, ENV, "f_env")
    check(sh([shutil.which(cfg[3][0]), *cfg[3][1:], exe] if cfg[3] else [exe], env={"Q": "1"})[0] == ord("Q"), f"{name}: the environment as main's third argument; {r}")
    exe, r = build(cfg, BIG, "f_big", "big")
    check(sh([*cfg[3], exe, "77"]) == (0, b"77\n", b""), f"{name}: a copy of 100000 bytes: {sh([*cfg[3], exe, '77'])}; {r}")
    slide(cfg, name)
    exe, r = build(cfg, idents, "f_full", "i64")  # a result that cannot be written
    ends = []
    for to in ("/dev/full", None):
        with open(to or os.devnull, "wb") as f:
            ends.append(subprocess.run([*cfg[3], exe, "7"] if to else ["sh", "-c", 'exec "$@" 7 >&-', "sh", *cfg[3], exe], stdout=f, stderr=subprocess.PIPE, timeout=60))
    full.setdefault(cfg[0], set()).add(tuple((e.returncode, e.stderr) for e in ends))
    if cfg[4:]:
        data = open(exe, "rb").read()
        heads = [int.from_bytes(data[64 + 56 * k : 68 + 56 * k], "little") for k in range(int.from_bytes(data[56:58], "little"))]
        check(1 in heads and not {2, 3} & set(heads), f"{name}: a dynamic part or an interpreter: {heads}")  # PT_LOAD, PT_DYNAMIC, PT_INTERP
        r = sh(["nm", "-u", exe]) if shutil.which("nm") else (0, b"", b"")
        check(r == (0, b"", b""), f"{name}: names left open: {r}")
        exe, r = build(cfg, os.path.join(out, "progs.gir"), "no", "noisy")
        check(r[0] == 4 and b"with --libc none a program has none of libc's functions" in r[2] and b"printf" in r[2] and not os.path.exists(exe), f"{name}: printf without libc: {r}")


full = {}
list(pool.map(kernel, [c for c in configs + none if c[0] != "x86-64-windows"]))
check(all(len(v) == 1 for v in full.values()), f"results that cannot be written: {full}")

# ---- Windows: kernel32.dll, with the C library and without ---------------------------------------------
with open("tests/golden/floor_win.gir", encoding="utf-8") as f:
    win_text = f.read()
FLOOR_WIN = write("floor_win.gir", win_text + "\nextern @memcpy(ptr, ptr, i64, st) -> (ptr, st)\nextern @memset(ptr, i32, i64, st) -> (ptr, st)\n\n" + text[text.index("func @gives"):text.index("; An error comes")])


def windows(cfg):
    name = " ".join([*cfg[:3], *cfg[4:]])
    sh([*cfg[3]])  # makes the Windows of the tests, should it not be there
    prefix = os.environ.get("LOWEND_WINE") or f"/tmp/lowend-wine-{os.getuid()}"
    env = {k: v for k, v in os.environ.items() if k != "TMPDIR"} | {"WINEPREFIX": prefix, "WINEDEBUG": "-all", "DISPLAY": "", "XDG_RUNTIME_DIR": prefix, "LC_ALL": "C.UTF-8"}
    exe, r = build(cfg, FLOOR_WIN, "f_cat", "cat")
    data = random.Random(7).randbytes(1_000_001)
    got = sh(["wine", exe], input=data, env=env)  # not by wine.sh, which gives no input and takes the CR out of the output
    end = b"" if cfg[4:] else b"\r"
    check(got == (0, data + b"0x00000000000f4241" + end + b"\n", b""), f"{name}: 1 MB through ReadFile and WriteFile: {got[0]} {len(got[1])} {got[1][-30:]} {got[2]}; {r}")
    for fn, want in (("six", b"102\n8192\n"), ("thread", b"0\n42\n1042\n"), ("gives", b"1\n1\n254\n"), ("close", b"0\n6\n")):
        exe, r = build(cfg, FLOOR_WIN, "f_" + fn, fn)
        got = sh([*cfg[3], exe])
        check(got == (0, want, b""), f"{name}: @{fn}: {got}, want {want}; {r}")
    exe, r = build(cfg, BIG, "f_big", "big")
    check(sh([*cfg[3], exe, "77"]) == (0, b"77\n", b""), f"{name}: a copy of 100000 bytes: {sh([*cfg[3], exe, '77'])}; {r}")
    slide(cfg, name)
    exe, r = build(cfg, idents, "f_full", "i64")  # a result that cannot be written
    with open("/dev/full", "wb") as f:
        e = subprocess.run(["wine", exe, "7"], stdin=subprocess.DEVNULL, stdout=f, stderr=subprocess.PIPE, timeout=60, env=env)
    full.setdefault(cfg[0], set()).add((e.returncode, e.stderr))
    if cfg[4:]:
        r = sh([f"{W}-objdump", "-p", exe])
        dlls = [x.split()[-1] for x in r[1].decode().splitlines() if "DLL Name:" in x]
        check(dlls == ["KERNEL32.dll"], f"{name}: the DLLs it needs: {dlls} {r[0]}")
        exe, r = build(cfg, os.path.join(out, "progs.gir"), "no", "noisy")
        check(r[0] == 4 and b"with --libc none a program has none of libc's functions, only memcpy, memmove, memset and those of kernel32.dll" in r[2] and b"printf" in r[2] and not os.path.exists(exe),
              f"{name}: printf without libc: {r}")


list(pool.map(windows, [c for c in configs + none if c[0] == "x86-64-windows"]))
check(all(len(v) == 1 for v in full.values()), f"results that cannot be written: {full}")

# ---- no compiler, and refusals ------------------------------------------------------------------------
for cfg in configs[:1] + [c for c in configs if c[0] == "x86-64-windows"][:1]:
    lone = os.path.join(out, "tools")
    shutil.rmtree(lone, ignore_errors=True)
    os.mkdir(lone)
    for t in cfg[1:3]:
        os.symlink(shutil.which(t), os.path.join(lone, t))
    exe, r = build(cfg, progs, "lone", "stop", env={"PATH": lone})
    check(r[0] == 0 and sh([*cfg[3], exe, "0"]) == (0, b"5\n", b""), f"with only {cfg[1:3]} on PATH: {r}")
    exe, r = build(cfg, hidden, "no")
    check(r[0] == 2 and b"@main is not marked export" in r[2] and not os.path.exists(exe), f"a main not exported: {r}")
    exe, r = build(cfg, idents, "no")
    check(r[0] == 2 and b"no function @main" in r[2], f"no main: {r}")
    for sig in ("(%r: ptr, $s) -> (st)", "(%r: i64, $s) -> (st) export", "($s) -> (st) export"):
        p = write("badtrap.gir", f"gir 1 ptrbits=64\n\nfunc @__lw_trap{sig} {{\n  return $s\n}}\n")
        r = sh([tool, "asm", p])
        check(r[0] == 1 and b"the module defines __lw_trap" in r[2], f"__lw_trap{sig}: {r}")

for cfg in musl:  # it asks for its library by name, not by this machine's path
    exe, r = build(cfg, progs, "p_stop", "stop")
    data = open(exe, "rb").read()
    check(b"x86_64-linux-musl/" not in data and (b"/lib/ld-musl-x86_64.so.1" in data) == cfg[4].endswith("so"), f"{cfg}: the library's path in the program")
for cfg in [c for c in configs if c[0] != "x86-64-windows"][:1]:
    script = write("libc.so", "GROUP ( libc.so.6 )\n")
    for f in (script, os.path.join(out, "nothing.a")):
        exe, r = build((*cfg[:4], f), progs, "no", "stop")
        check(r[0] == 4 and b"--libc is not a shared or static library" in r[2], f"--libc {f}: {r}")
    glibc = "/usr/lib/x86_64-linux-gnu/libc.a"
    if cfg[0] == "x86-64" and os.path.exists(glibc):
        exe, r = build((*cfg[:4], glibc), progs, "no", "stop")
        check(r[0] == 4 and b"also asks for parts of a C compiler" in r[2] and not os.path.exists(exe), f"glibc's static library: {r[0]} {r[2][-300:]}")

for b in bad[:12]:
    print("rt_test: FAIL", b[:600])
if bad:
    print(f"rt_test: {len(bad)} of {count} checks failed")
    sys.exit(1)
print(f"rt_test: ok ({count} checks, {len(spelled)} spellings of which {taken} are taken; {', '.join(' '.join(c[:3]) for c in configs)}{", musl shared and static" if musl else "; without musl"}{"; and no libc" if none else ""}{'; without ' + ' '.join(missing) if missing else ''})")
