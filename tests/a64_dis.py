#!/usr/bin/env python3
"""a64_dis.py - what the aarch64 text says is what the assemblers built.

Usage: a64_dis.py FORMS.s OBJ...

Disassembles each object and compares it, instruction by instruction, with the text lowend wrote:
the same mnemonic, registers, immediates (as numbers within the register's width) and memory form.
movz, movn and mov of an immediate are compared by the value they make. Labels and symbols are
relocations in the object, so only their place is compared; a branch over a number of bytes (.-12)
by that number. The objects must hold the same bytes
and relocations: an aarch64 instruction has one encoding. Exit 1 on any difference, 2 when there
is no objdump.
"""
import re
import shutil
import subprocess
import sys

CC = {"cs": "hs", "cc": "lo"}
SYMBOLIC = {"b", "bl", "adrp"}


def near(want, got, at):
    """A branch written as .+N or .-N: got with the address objdump names turned into that."""
    m = re.search(r"\.([+-]\d+)$", want)
    t = re.search(r"\b([0-9a-f]+)(?=\s*(<|$))", got)
    return got if not m or not t else "%s.%+d" % (got[:t.start()], int(t[1], 16) - at)


def norm(line):
    line = re.sub(r"\s*(//|<).*", "", line).replace("\t", " ").strip()
    mn, _, rest = line.partition(" ")
    mn, rest = mn.strip(), rest.strip()
    if re.search(r"\.[+-]\d+$", rest):
        return mn, rest
    if mn.startswith("b."):
        return "b." + CC.get(mn[2:], mn[2:]), "TARGET"
    if mn in ("cbz", "cbnz", "tbz", "tbnz"):
        return mn, re.sub(r"#(\w+)", r"\1", rest.rpartition(",")[0]) + ", TARGET"
    if mn in SYMBOLIC:
        return mn, rest.split(",")[0] if mn == "adrp" else "TARGET"
    if ":lo12:" in rest or ":got_lo12:" in rest:  # the offset is a relocation
        rest = re.sub(r"\[(\w+), :got_lo12:[^\]]*\]", r"[\1]", rest)
        rest = re.sub(r", :lo12:.*", ", #0", rest)
    bits = 32 if re.match(r"w(\d|sp|zr)", rest) else 64
    rest = re.sub(r"#(-?(?:0x)?[0-9a-f]+)", lambda m: str(int(m[1], 0)), rest)
    if mn in ("add", "sub", "adds", "subs", "cmp", "cmn", "movz", "movn", "mov"):
        rest = re.sub(r"\b(\d+), lsl (\d+)$", lambda m: str(int(m[1]) << int(m[2])), rest)
    ops = [o.strip() for o in re.split(r",\s*(?![^\[]*\])", rest)]
    if mn in ("movz", "movn", "mov") and re.fullmatch(r"-?\d+", ops[-1]):
        v = int(ops[-1])
        mn, ops[-1] = "mov", str((~v if mn == "movn" else v) % (1 << bits))
    ops = [str(int(o) % (1 << bits)) if re.fullmatch(r"-?\d+", o) else CC.get(o, o) for o in ops]
    return mn, ", ".join(ops)


def main():
    text, objs = sys.argv[1], sys.argv[2:]
    tool = next((t for t in ("aarch64-linux-gnu-objdump", "llvm-objdump") if shutil.which(t)), None)
    if not tool:
        print("a64_dis: no objdump that knows aarch64")
        return 2
    want = []
    for line in open(text, encoding="utf-8"):
        if line.startswith("\t.data"):
            break
        if line.startswith("\t") and not line.startswith("\t."):
            want.append(line.strip())
    bad, first = 0, None
    for obj in objs:
        out = subprocess.run([tool, "-d", "-z", "--no-show-raw-insn", obj], capture_output=True, text=True, check=True).stdout
        got = [(m[2], int(m[1], 16)) for m in re.finditer(r"^\s*([0-9a-f]+):\s+(.*)$", out, re.M)]
        rel = subprocess.run([tool, "-r", obj], capture_output=True, text=True, check=True).stdout
        code = re.findall(r"^\s*[0-9a-f]+ .*$", subprocess.run([tool, "-s", "-j", ".text", obj], capture_output=True, text=True, check=True).stdout, re.M)
        whole = (sorted(re.findall(r"^[0-9a-f]{8,} .*$", rel, re.M)), code)
        if first is None:
            first = whole
        elif whole != first:
            print(f"a64_dis: FAIL {obj} differs from {objs[0]} in its bytes or relocations")
            bad += 1
        if len(got) != len(want):
            print(f"a64_dis: FAIL {obj}: {len(want)} instructions written, {len(got)} read back")
            bad += 1
        for k, (w, (g, at)) in enumerate(zip(want, got)):
            g = near(w, g, at)
            if norm(w) != norm(g):
                bad += 1
                if bad <= 10:
                    print(f"a64_dis: FAIL {obj} instruction {k}: wrote `{w}`, read back `{g}`")
    if not bad:
        print(f"a64_dis: {len(want)} instructions read back as written from {len(objs)} objects with the same bytes")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
