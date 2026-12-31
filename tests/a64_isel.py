#!/usr/bin/env python3
"""a64_isel.py - what aarch64 code at -O1 is made of, where instruction selection should do well.

Usage: python3 tests/a64_isel.py LOWEND OUT.gir [show]

Selection never changes an answer, so runs do not show that it stopped working: this holds the text
of small functions against the instructions a person would write. `show` prints what lowend writes.
Left out of the comparison: the frame, moves of registers and constants to where a result or an
argument must be, and the code of the traps.
"""
import re
import subprocess
import sys

CASES = [  # name, parameters, results, body, the instructions
    ("add_k", "%a: i64", "i64", "%k: i64 = const 4095; %v: i64 = add %a, %k", "add x0, x0, #4095"),
    ("add_neg", "%a: i32", "i32", "%k: i32 = const -5; %v: i32 = add %k, %a", "sub w0, w0, #5"),
    ("sub_neg", "%a: i64", "i64", "%k: i64 = const -4096; %v: i64 = sub %a, %k", "add x0, x0, #4096"),
    ("and_k", "%a: i64", "i64", "%k: i64 = const 0xff00ff00ff00ff; %v: i64 = and %a, %k", "and x0, x0, #71777214294589695"),
    ("neg", "%a: i64", "i64", "%k: i64 = const 0; %v: i64 = sub %k, %a", "neg x0, x0"),
    ("cmp_twice", "%a: i64, %b: i64", "i64", "%c: i1 = icmp.slt %a, %b; %w: i64 = select %c, %a, %b; %x: i64 = mul %w, %w; %v: i64 = select %c, %x, %w",
     "cmp x0, x1; csel x2, x0, x1, lt; mul x3, x2, x2; cmp x0, x1; csel x0, x3, x2, lt"),
    ("not", "%a: i64", "i64", "%k: i64 = const -1; %v: i64 = xor %a, %k", "mvn x0, x0"),
    ("shl_k", "%a: i32", "i32", "%k: i32 = const 7; %v: i32 = shl %a, %k", "lsl w0, w0, #7"),
    ("rotl_k", "%a: i64", "i64", "%k: i64 = const 7; %v: i64 = rotl %a, %k", "ror x0, x0, #57"),
    ("madd", "%a: i64, %b: i64, %c: i64", "i64", "%m: i64 = mul %a, %b; %v: i64 = add %m, %c", "madd x0, x0, x1, x2"),
    ("msub", "%a: i32, %b: i32, %c: i32", "i32", "%m: i32 = mul %a, %b; %v: i32 = sub %c, %m", "msub w0, w0, w1, w2"),
    ("add_shl", "%a: i64, %b: i64", "i64", "%k: i64 = const 5; %s: i64 = shl %b, %k; %v: i64 = add %a, %s", "add x0, x0, x1, lsl #5"),
    ("sub_shl", "%a: i64, %b: i64", "i64", "%k: i64 = const 5; %s: i64 = shl %b, %k; %v: i64 = sub %a, %s", "sub x0, x0, x1, lsl #5"),
    ("select_cmp", "%a: i64, %b: i64", "i64", "%c: i1 = icmp.slt %a, %b; %v: i64 = select %c, %a, %b", "cmp x0, x1; csel x0, x0, x1, lt"),
    ("select_cmn", "%a: i64, %b: i64", "i64", "%k: i64 = const -3; %c: i1 = icmp.sgt %a, %k; %v: i64 = select %c, %a, %b", "cmn x0, #3; csel x0, x0, x1, gt"),
    ("select_cmn32", "%a: i32, %b: i32", "i32", "%k: i32 = const -3; %c: i1 = icmp.sgt %a, %k; %v: i32 = select %c, %a, %b", "cmn w0, #3; csel w0, w0, w1, gt"),
    ("select_tst", "%a: i64, %b: i64", "i64", "%k: i64 = const 8; %z: i64 = const 0; %t: i64 = and %a, %k; %c: i1 = icmp.eq %t, %z; %v: i64 = select %c, %a, %b",
     "tst x0, #8; csel x0, x0, x1, eq"),
    ("select_fcmp", "%a: f64, %b: f64", "f64", "%c: i1 = fcmp.olt %a, %b; %v: f64 = select %c, %a, %b", "fcmp d0, d1; fcsel d0, d0, d1, mi"),
    ("trap_cmp", "%a: i64", "i64", "%k: i64 = const 100; %c: i1 = icmp.uge %a, %k; $e = trapif %c, $s code=1; %v: i64 = add %a, %a", "cmp x0, #100; b.hs; add x0, x0, x0"),
    ("trap_ovf", "%a: i64", "i64", "%k: i64 = const 100; %v: i64, %o: i1 = addo.s %a, %k; $e = trapif %o, $s code=1", "adds x0, x0, #100; b.vs"),
    ("load_field", "%p: ptr", "i32", "%k: i64 = const 12; %q: ptr = ptradd %p, %k; %v: i32, $e = load %q, $s align=4", "ldr w0, [x0, #12]"),
    ("load_index", "%p: ptr, %i: i64", "i64", "%k: i64 = const 3; %o: i64 = shl %i, %k; %q: ptr = ptradd %p, %o; %v: i64, $e = load %q, $s align=8",
     "ldr x0, [x0, x1, lsl #3]"),
    ("load_byte", "%p: ptr, %i: i64", "i8", "%q: ptr = ptradd %p, %i; %v: i8, $e = load %q, $s align=1", "ldrb w0, [x0, x1]"),
    ("load_both", "%p: ptr, %i: i64", "i64", "%k: i64 = const 3; %m: i64 = const 16; %o: i64 = shl %i, %k; %n: i64 = add %o, %m; %q: ptr = ptradd %p, %n; "
     "%v: i64, $e = load %q, $s align=8", "add x0, x0, x1, lsl #3; ldr x0, [x0, #16]"),
    ("load_struct", "%p: ptr, %i: i64", "i64", "%k: i64 = const 24; %o: i64 = mul %i, %k; %q: ptr = ptradd %p, %o; %v: i64, $e = load %q, $s align=8",
     "madd x0, x1, x2, x0; ldr x0, [x0]"),
    ("load_f64", "%p: ptr, %i: i64", "f64", "%k: i64 = const 8; %o: i64 = mul %i, %k; %q: ptr = ptradd %p, %o; %v: f64, $e = load %q, $s align=8",
     "ldr d0, [x0, x1, lsl #3]"),
    ("load_store", "%p: ptr, %i: i64", "i64", "%k: i64 = const 3; %n: i64 = const 1; %o: i64 = shl %i, %k; %q: ptr = ptradd %p, %o; %w: i64, $d = load %q, $s align=8; "
     "%v: i64 = add %w, %n; $e = store %q, %v, $d align=8", "ldr x2, [x0, x1, lsl #3]; add x2, x2, #1; str x2, [x0, x1, lsl #3]"),
    ("store_0", "%p: ptr", "", "%k: i64 = const 0; $e = store %p, %k, $s align=8", "str xzr, [x0]"),
    ("field", "%a: i64", "i64", "%k: i64 = const 5; %m: i64 = const 1023; %s: i64 = shr.u %a, %k; %v: i64 = and %s, %m", "ubfx x0, x0, #5, #10"),
    ("field_top", "%a: i32", "i32", "%k: i32 = const 22; %m: i32 = const 1023; %s: i32 = shr.u %a, %k; %v: i32 = and %m, %s", "lsr w0, w0, #22"),
    ("branch_0", "%a: i64", "", "%k: i64 = const 0; %c: i1 = icmp.eq %a, %k; $e = trapif %c, $s code=1", "cbz"),
    ("branch_sign", "%a: i64", "", "%k: i64 = const 0; %c: i1 = icmp.slt %a, %k; $e = trapif %c, $s code=1", "tbnz"),
    ("branch_bit", "%a: i64", "", "%m: i64 = const 256; %k: i64 = const 0; %b: i64 = and %a, %m; %c: i1 = icmp.eq %b, %k; $e = trapif %c, $s code=1", "tbz"),
    ("load_two", "%p: ptr", "i64", "%k: i64 = const 8; %q: ptr = ptradd %p, %k; %x: i64, $d = load %p, $s align=8; %y: i64, $e = load %q, $d align=8; %v: i64 = mul %x, %y",
     "ldp x1, x0, [x0]; mul x0, x1, x0"),
    ("store_two", "%p: ptr, %a: i64", "", "%k: i64 = const 8; %q: ptr = ptradd %p, %k; $d = store %q, %a, $s align=8; $e = store %p, %a, $d align=8", "stp x1, x1, [x0]"),
    ("slot", "%i: i64", "i64", "%p: ptr, $a = slot $s size=16 align=8; %m: i64 = const 1; %x: i64 = and %i, %m; %k: i64 = const 3; %o: i64 = shl %x, %k; "
     "%q: ptr = ptradd %p, %o; $b = store %q, %i, $a align=8; %e8: i64 = const 8; %r: ptr = ptradd %p, %e8; %v: i64, $e = load %r, $b align=8",
     "add x1, sp, #0; stp xzr, xzr, [sp]; and x2, x0, #1; str x0, [x1, x2, lsl #3]; ldr x0, [sp, #8]"),
]

out = ['gir 1 ptrbits=64\ntrap 1 "no" exit=9']
for name, params, res, body, _ in CASES:
    e = "$e" if "$e" in body else "$s"
    out.append(f"\nfunc @{name}({params}, $s) -> ({res}{', ' if res else ''}st) {{\n  " + body.replace("; ", "\n  ") + f"\n  return {'%v, ' if res else ''}{e}\n}}")
open(sys.argv[2], "w", encoding="utf-8").write("\n".join(out) + "\n")
r = subprocess.run([sys.argv[1], "asm", "-O1", "--target", "aarch64", sys.argv[2]], capture_output=True, text=True)
if r.returncode:
    sys.exit(f"a64_isel: FAIL lowend asm: {r.stderr[:400]}")
FRAME = re.compile(r"(stp|ldp) x29|mov (x29, sp|sp, x29)|sub sp, sp|ret$|mov [xw]\d+, [xw]\d+$|mov[zkn] ")
got, name = {}, None
for line in r.stdout.splitlines():
    if m := re.fullmatch(r"(\w+):", line):
        name, on = m[1], True
        got[name] = []
    elif line.startswith("\t") and not line.startswith("\t.") and name:
        text = re.sub(r"^(b\.\w+|cbn?z|tbn?z) .*", r"\1", line.strip())
        on = on and not text.startswith("adrp")  # the traps come last
        if on and not FRAME.match(text):
            got[name].append(text)
bad = 0
FRAMED = r.stdout.count("x29, x30, [sp, #-16]!")
if FRAMED != sum("trapif" in body or "slot" in body for _, _, _, body, _ in CASES):  # the others call nothing and keep nothing on the stack
    bad += 1
    print(f"a64_isel: FAIL {FRAMED} functions with a frame")
for name, _, _, _, want in CASES:
    text = "; ".join(got.get(name, []))
    if len(sys.argv) > 3:
        print(f"{name}: {text}")
    elif text != want:
        bad += 1
        print(f"a64_isel: FAIL @{name}: `{text}`, want `{want}`")
if bad:
    sys.exit(1)
print(f"a64_isel: ok ({len(CASES)} functions made of the instructions they should be)")
