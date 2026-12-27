#!/usr/bin/env python3
"""a64_order.py - each atomic, order and type on aarch64 is made of the instructions that give the order.

Usage: python3 tests/a64_order.py LOWEND OUT.gir

A weaker instruction gives the same answers under qemu on an x86-64 host, and mostly on real
hardware, so no run shows it. This compares the text with the mapping of C11's atomics to ARMv8.0
(ldar and stlr, ldaxr and stlxr loops, dmb), written out here by hand. It is no proof of the mapping.
"""
import re
import subprocess
import sys

SUFFIX = {"i8": "b", "i16": "h", "i32": "", "i64": "", "ptr": ""}
LOAD = {"relaxed": "ldr", "acquire": "ldar", "seq_cst": "ldar"}
STORE = {"relaxed": "str", "release": "stlr", "seq_cst": "stlr"}
LOOP = {"relaxed": ("ldxr", "stxr"), "acquire": ("ldaxr", "stxr"), "release": ("ldxr", "stlxr"),
        "acq_rel": ("ldaxr", "stlxr"), "seq_cst": ("ldaxr", "stlxr")}
FENCE = {"relaxed": [], "acquire": ["dmb ishld"], "release": ["dmb ish"], "acq_rel": ["dmb ish"], "seq_cst": ["dmb ish"]}
RMW = {"add": ["add"], "sub": ["sub"], "and": ["and"], "or": ["orr"], "xor": ["eor"], "xchg": []}
ATOMIC = re.compile(r"(ldr|str|ldar|stlr|ldxr|ldaxr|stxr|stlxr)[bh]?$|dmb$|cbnz$|b\.ne$")

out, want = ["gir 1 ptrbits=64"], {}


def func(name, params, results, body, instructions):
    ps = ", ".join(f"%{p}: {t}" for p, t in params)
    rs = ", ".join([t for _, t in results] + ["st"])
    vs = ", ".join([f"%{v}" for v, _ in results] + ["$e"])
    out.append(f"\nfunc @{name}({ps}{', ' if ps else ''}$s) -> ({rs}) {{\n  {body}\n  return {vs}\n}}")
    want[name] = instructions


for t, s in SUFFIX.items():
    for o, i in LOAD.items():
        func(f"load_{o}_{t}", [("p", "ptr")], [("v", t)], f"%v: {t}, $e = aload.{o} %p, $s", [i + s])
    for o, i in STORE.items():
        func(f"store_{o}_{t}", [("p", "ptr"), ("v", t)], [], f"$e = astore.{o} %p, %v, $s", [i + s])
    for o, (ld, st) in LOOP.items():
        func(f"cas_{o}_{t}", [("p", "ptr"), ("a", t), ("b", t)], [("v", t), ("c", "i1")],
             f"%v: {t}, %c: i1, $e = acas.{o} %p, %a, %b, $s", [ld + s, "b.ne", st + s, "cbnz"])
        for r, mid in RMW.items():
            if t != "ptr" or r == "xchg":
                func(f"{r}_{o}_{t}", [("p", "ptr"), ("a", t)], [("v", t)], f"%v: {t}, $e = armw.{r}.{o} %p, %a, $s", [ld + s] + mid + [st + s, "cbnz"])
for o, i in FENCE.items():
    func(f"fence_{o}", [], [], f"$e = fence.{o} $s", i)

open(sys.argv[2], "w", encoding="utf-8").write("\n".join(out) + "\n")
bad = 0
for level in ("-O0", "-O1"):
    r = subprocess.run([sys.argv[1], "asm", level, "--target", "aarch64", sys.argv[2]], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"a64_order: FAIL lowend asm {level}: {r.stderr[:400]}")
    got, name = {}, None
    for line in r.stdout.splitlines():
        if m := re.fullmatch(r'"?(\w+)"?:', line):
            name = m[1]
            got[name] = []
        elif line.startswith("\t") and not line.startswith("\t.") and name:
            mn = line.split()[0]
            if ATOMIC.fullmatch(mn):
                got[name].append(line.strip() if mn == "dmb" else mn)
            elif len(got[name]) and re.match(r"lda?xr", got[name][-1]) and mn in ("add", "sub", "and", "orr", "eor"):
                got[name].append(mn)
    for f, w in want.items():
        if got.get(f) != w:
            bad += 1
            if bad <= 10:
                print(f"a64_order: FAIL {level} @{f}: {got.get(f)}, want {w}")
if bad:
    sys.exit(1)
print(f"a64_order: ok ({len(want)} atomics and fences at two levels)")
