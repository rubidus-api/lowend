#!/usr/bin/env python3
"""check-order.py - no call takes two arguments that each make a node, a register or an instruction.

C leaves the order in which arguments are evaluated to the compiler, so such a call numbers what it
makes one way under gcc and another under clang, and lowend's output would depend on what built it.
Usage: check-order.py FILE.c...
"""
import re
import sys

# What the files' own helpers are made of: each of these adds something to the module being built.
SEEDS = {"g_vec_push", "g_b_op", "g_b_pure", "g_b_iconst", "g_b_icmp", "g_b_conv", "m_vreg", "m_emit", "ae_intern", "newreg", "emit",
         "arg", "l_reg", "l_pair", "l_regs_of", "l_trap_record", "l_trap_when", "cond", "force",
         "newblock", "to_block", "mem_at"}  # the last two lines: l_ctx.h


def blank(text: str) -> str:
    """Comments, strings and character constants as spaces, line ends kept."""
    return re.sub(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])+\'',
                  lambda m: re.sub(r"[^\n]", " ", m[0]), text, flags=re.S)


def close(text: str, at: int) -> int:
    depth = 0
    for i in range(at, len(text)):
        depth += (text[i] in "([{") - (text[i] in ")]}")
        if depth == 0:
            return i
    return len(text)


def split(text: str) -> list[str]:
    out, depth, last = [], 0, 0
    for i, c in enumerate(text):
        depth += (c in "([{") - (c in ")]}")
        if c == "," and depth == 0:
            out.append(text[last:i])
            last = i + 1
    return [*out, text[last:]]


def main() -> int:
    bad = 0
    for path in sys.argv[1:]:
        text = blank(open(path, encoding="utf-8").read())
        bodies = {m[1]: text[m.end() - 1:close(text, m.end() - 1)]
                  for m in re.finditer(r"^[a-z][^\n;=]*?\b(\w+)\([^;{]*\)\s*\{", text, re.M)}
        makes = set(SEEDS)
        while True:  # and whatever calls one of them
            more = {n for n, b in bodies.items() if n not in makes and set(re.findall(r"\b(\w+)\(", b)) & makes}
            if not more:
                break
            makes |= more
        for m in re.finditer(r"\b(\w+)\(|\[\]\)\{", text):
            if m[1] in ("if", "while", "for", "switch", "return", "sizeof"):
                continue
            args = split(text[m.end():close(text, m.end() - 1)])
            made = [a for a in args if set(re.findall(r"\b(\w+)\(", a)) & makes]
            if len(made) > 1:
                line = text.count("\n", 0, m.start()) + 1
                print(f"check-order: FAIL {path}:{line}: {len(made)} arguments of {m[1] or 'a list'} each make something")
                bad += 1
    if not bad:
        print(f"check-order: ok    ({len(sys.argv) - 1} files)")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
