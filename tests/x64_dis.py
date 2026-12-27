#!/usr/bin/env python3
"""x64_dis.py - what the x86-64 text says is what the assemblers built.

Usage: x64_dis.py FORMS.s OBJ...

Disassembles each object with objdump and compares it, instruction by instruction, with the
text lowend wrote: the same mnemonic (up to a size suffix one side leaves implicit), the same
registers in the same places, the same immediates within the operation's width, the same
memory form (displacement, base, index, scale). Labels and symbols are relocations in the
object, so only their place is compared. xchg may come back with its operands swapped; a lock
prefix is part of the mnemonic. This
catches text an assembler takes but reads as another instruction (a bare movsb is a string
move, not a widening one). Exit 1 on any difference, 2 when objdump is missing.
"""
import re
import shutil
import subprocess
import sys

SUFFIX_BYTES = {"b": 1, "w": 2, "l": 4, "q": 8}


def split_ops(s):
    ops, depth, cur = [], 0, ""
    for ch in s:
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        if ch == "," and depth == 0:
            ops.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip():
        ops.append(cur.strip())
    return ops


def num(s):
    s = s.strip()
    neg = s.startswith("-")
    if neg:
        s = s[1:]
    v = int(s, 16) if s.startswith("0x") else int(s or "0")
    return -v if neg else v


MEM = re.compile(r"^(?P<disp>[^()]*)\((?P<inner>[^)]*)\)$")


def operand(tok, width):
    """A comparable form of one operand."""
    tok = tok.strip()
    if tok.startswith("*"):
        return ("ind",) + operand(tok[1:], width)
    if tok.startswith("%"):
        return ("reg", tok)
    if tok.startswith("$"):
        return ("imm", num(tok[1:]) & ((1 << (8 * width)) - 1))
    m = MEM.match(tok)
    if m:
        parts = [p.strip() for p in m.group("inner").split(",")]
        if parts[0] == "%rip":
            return ("rip",)  # the displacement is a relocation
        base = parts[0] or None
        index = parts[1] if len(parts) > 1 and parts[1] else None
        scale = int(parts[2]) if len(parts) > 2 else (1 if index else None)
        return ("mem", num(m.group("disp")) if m.group("disp") else 0, base, index, scale)
    return ("target",)  # a label, a symbol, or an address objdump resolved


def parse(line):
    line = re.sub(r"<[^>]*>", "", line).split("#")[0].strip()
    if not line:
        return None
    mn, _, rest = line.partition(" ")
    if mn == "lock":  # a prefix: part of the mnemonic
        mn2, _, rest = rest.partition(" ")
        mn = "lock " + mn2
    return mn, split_ops(rest)


def same_mnemonic(a, b):
    if a == b:
        return True
    lo, hi = sorted((a, b), key=len)
    return len(hi) == len(lo) + 1 and hi.startswith(lo) and hi[-1] in SUFFIX_BYTES


def width_of(mn):
    return SUFFIX_BYTES.get(mn[-1], 8) if mn[-1] in SUFFIX_BYTES and len(mn) > 2 else 8


def ours(path):
    out = []
    for line in open(path):
        if line.startswith("\t") and not line.startswith("\t."):
            out.append(line.strip())
    return out


def disassembly(obj):
    r = subprocess.run(["objdump", "-d", "--no-show-raw-insn", "-M", "suffix", obj],
                       capture_output=True, text=True, check=True)
    out = []
    for line in r.stdout.splitlines():
        m = re.match(r"^\s*[0-9a-f]+:\t(.*)$", line)
        if m:
            out.append(re.sub(r"\s+", " ", m.group(1)).strip())
    return out


# objdump names cmpss / cmpsd (and cmpps / cmppd) by their predicate (cmpltsd %xmm1,%xmm0 for cmpsd $1, ...)
CMP_PRED = ["eq", "lt", "le", "unord", "neq", "nlt", "nle", "ord"]
CMP_NAMED = re.compile(r"^cmp(" + "|".join(CMP_PRED) + r")([sp][sd])$")


def unname(p):
    m = CMP_NAMED.match(p[0])
    if m:
        return "cmp" + m.group(2), ["$" + str(CMP_PRED.index(m.group(1)))] + p[1]
    return p


def compare(want, got):
    pw, pg = parse(want), parse(got)
    if pg is not None:
        pg = unname(pg)
    if pw is None or pg is None or not same_mnemonic(pw[0], pg[0]):
        return False
    width = width_of(pw[0])
    a = [operand(t, width) for t in pw[1]]
    b = [operand(t, width) for t in pg[1]]
    if pw[0].startswith("xchg") and len(a) == 2 and a == b[::-1]:
        return True
    return a == b


def main():
    if len(sys.argv) < 3:
        print("usage: x64_dis.py FORMS.s OBJ...", file=sys.stderr)
        return 2
    if shutil.which("objdump") is None:
        print("x64_dis: skipped (objdump not installed)")
        return 2
    text = ours(sys.argv[1])
    bad = 0
    for obj in sys.argv[2:]:
        dis = disassembly(obj)
        if len(dis) != len(text):
            print(f"x64_dis: FAIL {obj}: {len(dis)} instructions, the text has {len(text)}")
            bad += 1
            continue
        wrong = [(w, g) for w, g in zip(text, dis) if not compare(w, g)]
        for w, g in wrong[:10]:
            print(f"x64_dis: FAIL {obj}: wrote '{w}', it reads '{g}'")
        if wrong:
            bad += 1
        else:
            print(f"x64_dis: {len(text)} instructions read back as written ({obj.rsplit('/', 1)[-1]})")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
