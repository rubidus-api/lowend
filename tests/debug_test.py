#!/usr/bin/env python3
"""debug_test.py - what a debugger reads in lowend's objects is so, under either assembler.

  1. for modules with source places, both targets, -O0 and -O1: the unit names its first file, and its
     functions are those of the symbol table, each with its name, its range and whether it is global;
     GNU as and llvm-mc give the same lines (but for line 0, which GNU as leaves out); every function
     that has lines has one at its entry; no object holds the working directory;
  2. an executable says of a function that only its module sees that it is not global;
  3. a module without places has no debug information;
  4. gdb stops at a function by its name and at a line, under every assembler and linker (skipped, and
     said so, where gdb cannot run a program).
Usage: debug_test.py LOWEND DIR
"""
import os
import re
import shutil
import subprocess
import sys

tool, out = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
os.makedirs(out, exist_ok=True)
bad = checks = units = 0
AS = {"x86-64": {"as": ["as", "--64"], "llvm-mc": ["llvm-mc", "-triple=x86_64-linux-gnu", "-filetype=obj"]},
      "aarch64": {"as": ["aarch64-linux-gnu-as"], "llvm-mc": ["llvm-mc", "-triple=aarch64-linux-gnu", "-filetype=obj"]}}


def check(ok, what):
    global bad, checks
    checks += 1
    if not ok:
        bad += 1
        print(f"debug_test: FAIL {what}")


def sh(*argv, **k):
    return subprocess.run(argv, capture_output=True, text=True, timeout=90, errors="replace", **k)


def functions(obj):
    """The functions of the unit: name, start, size, global; and the unit's name and range."""
    unit, funcs, cur = {}, [], None
    for line in sh("readelf", "--debug-dump=info", obj).stdout.splitlines():
        if m := re.match(r" <\d+><\w+>: Abbrev Number: \d+ \(DW_TAG_(\w+)\)", line):
            cur = unit if m[1] == "compile_unit" else {}
            if m[1] == "subprogram":
                funcs.append(cur)
        elif (m := re.match(r"\s+<\w+>\s+DW_AT_(\w+)\s*: (.*)", line)) and cur is not None:
            cur[m[1]] = m[2].rstrip("\t")
    return unit, [(f["name"], int(f["low_pc"], 0), int(f["high_pc"], 0), "external" in f) for f in funcs]


def symbols(obj):
    r = []
    for line in sh("readelf", "-sW", obj).stdout.splitlines():
        w = line.split(None, 7)
        if len(w) == 8 and w[3] == "FUNC" and w[6] != "UND":
            r.append((w[7], int(w[1], 16), int(w[2], 0), w[4] == "GLOBAL"))
    return r


def lines(obj):
    """(address, file, line) of the line table; the end of the code has line None."""
    r, name = [], None
    for line in sh("llvm-dwarfdump", "--debug-line", obj).stdout.splitlines():
        if m := re.match(r"0x([0-9a-f]+)\s+(\d+)\s+\d+\s+(\d+)(.*)", line):
            r.append((int(m[1], 16), int(m[3]), None if "end_sequence" in m[4] else int(m[2])))
    return r


need = ["readelf", "llvm-dwarfdump", "llvm-mc", "as"]
if missing := [t for t in need if not shutil.which(t)]:
    print(f"debug_test: skipped (no {' '.join(missing)})")
    sys.exit(0)
targets = [t for t in AS if shutil.which(AS[t]["as"][0])]
MIXED = """gir 1 ptrbits=64
file 0 "m.low"

func @seen(%0: i64, $1) -> (i64, st) export {
  %2: i64, $3 = call @hidden(%0, $1) !0:3
  return %2, $3 !0:4
}

func @hidden(%0: i64, $1) -> (i64, st) {
  %2: i64 = const 0
  %3: i1 = icmp.eq %0, %2 !0:7
  %4: i64, $5 = if %3 {
    yield %2, $1
  } else {
    %6: i64 = shr.u %0, %0 !0:8
    %7: i64, $8 = call @hidden(%6, $1) !0:8
    %9: i64 = add %7, %0 !0:8
    yield %9, $8
  }
  return %4, $5 !0:9
}
"""
open(os.path.join(out, "mixed.gir"), "w", encoding="utf-8").write(MIXED)
for a in ("as", "llvm-mc"):  # asm makes every function global, build the exported ones and the entry
    exe = os.path.join(out, f"mixed.{a}")
    r = sh(tool, "build", os.path.join(out, "mixed.gir"), "@seen", "-o", exe, env={**os.environ, "LOWEND_AS": a})
    check(r.returncode == 0, f"build of mixed with {a}: {r.stderr}")
    if r.returncode == 0:
        funcs, syms = ({n: g for n, _, _, g in f if n in ("seen", "hidden")} for f in (functions(exe)[1], symbols(exe)))
        check(funcs == syms == {"seen": True, "hidden": False}, f"build of mixed with {a}: functions {funcs}, symbols {syms}")
for mod in ("traps", "asm", "inline", "native", "isel"):
    src = f"tests/golden/{mod}.gir"
    text = open(src, encoding="utf-8").read()
    placed = re.search(r" !\d+:\d+$", text, re.M) is not None
    for target in targets:
        for level in ("-O0", "-O1"):
            at = f"{mod} {target} {level}"
            s = os.path.join(out, f"{mod}.{target}{level}")
            r = sh(tool, "asm", "--target", target, level, src, "-o", s + ".s")
            if r.returncode == 1 and "not compiled" in r.stderr:
                continue
            check(r.returncode == 0, f"{at}: {r.stderr}")
            table = {}
            for a, cmd in AS[target].items():
                o = f"{s}.{a}.o"
                r = sh(*cmd, "-o", o, s + ".s")
                check(r.returncode == 0, f"{at} {a}: {r.stderr}")
                if not placed:
                    check(".debug" not in sh("readelf", "-SW", o).stdout, f"{at} {a}: debug information without a place")
                    continue
                units += 1
                r = sh("llvm-dwarfdump", "--verify", o)
                check(r.returncode == 0 and "No errors" in r.stdout, f"{at} {a}: {r.stdout[-400:]}")
                unit, funcs = functions(o)
                want = symbols(o)
                first = re.search(r'^\t\.file 1 "(.*)"$', open(s + ".s", encoding="utf-8").read(), re.M)
                check(first and unit.get("name") == first[1] and unit.get("producer") == "lowend", f"{at} {a}: the unit is {unit}")
                check(funcs and sorted(funcs) == sorted(want), f"{at} {a}: functions {funcs}, symbols {want}")
                table[a] = lines(o)
                known = {x for x, _, _ in table[a]}
                for name, lo, size, _ in funcs:
                    if any(lo <= x < lo + size and n for x, _, n in table[a]):
                        check(lo in known, f"{at} {a}: no line at the entry of {name}")
                check(os.getcwd().encode() not in open(o, "rb").read(), f"{at} {a}: the working directory in the object")
            if placed:
                gnu, llvm = ([x for x in table[a] if x[2] != 0] for a in ("as", "llvm-mc"))
                check(len(gnu) > 2 and gnu == llvm, f"{at}: lines of GNU as {gnu}, of llvm-mc {llvm}")

GDB = ["gdb", "-batch", "-nx", "-iex", "set debuginfod enabled off"]
stops = "not run: gdb cannot run a program here"
if shutil.which("gdb") and sh(*GDB, "-ex", "run", "--args", "/bin/true").returncode == 0 and "exited normally" in sh(*GDB, "-ex", "run", "--args", "/bin/true").stdout:
    stops = "gdb stops at a function and at a line"
    for a in ("as", "llvm-mc"):
        for ld in ("ld", "ld.lld"):
            exe = os.path.join(out, f"traps.{a}.{ld}")
            r = sh(tool, "build", "tests/golden/traps.gir", "@traps", "-o", exe, env={**os.environ, "LOWEND_AS": a, "LOWEND_LD": ld})
            r = sh(*GDB, "-ex", "break traps", "-ex", "break t.low:20", "-ex", "run", "-ex", "continue", "-ex", "frame", "--args", exe, "2", "5")
            got = re.findall(r"^(?:Breakpoint \d+, )?(?:#0 +)?(?:0x\w+ in )?(\w+ \(\)) at (t\.low:\d+)$", r.stdout, re.M)
            check(got == [("traps ()", "t.low:10"), ("traps ()", "t.low:20"), ("traps ()", "t.low:20")], f"gdb with {a} and {ld}: {got}\n{r.stdout[-800:]}{r.stderr[-300:]}")
check(units >= 8 * len(targets) // 2, f"only {units} units read")
if bad:
    print(f"debug_test: {bad} of {checks} checks failed")
    sys.exit(1)
print(f"debug_test: ok ({checks} checks, {units} units for {' and '.join(targets)}; {stops})")
