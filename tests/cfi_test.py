#!/usr/bin/env python3
"""cfi_test.py FILE.s...: the unwinder's notes held to what the code does.

Reads assembly lowend wrote for x86-64 (System V) or aarch64. Of each function it follows every way
through the code, keeping where the stack pointer and the frame register are from the frame address
and where each register to give back is kept; and, apart from that, the .cfi notes in the order they
are written, as an unwinder reads them. Before every instruction the two must say the same: the frame
address, and for each register to give back, that it is untouched or where it is. At a return all of
them are back, and at a call the stack pointer is a multiple of 16.

A function's name may say more (tests/golden/late.gir): one named bare_... makes no whole frame, one
named late_... makes one, but not before its first instructions, one named top_... has it at the top.
"""
import re
import sys

X64 = dict(sp="rsp", fp="rbp", start=8, keep={"rbx", "rbp", "r12", "r13", "r14", "r15"})
A64 = dict(sp="sp", fp="x29", start=0, keep={"x%d" % k for k in range(19, 31)})
BRANCHES = ("b", "cbz", "cbnz", "tbz", "tbnz")  # and b.CC
PARTS = {"ebx": "rbx", "bx": "rbx", "bl": "rbx", "ebp": "rbp", "bp": "rbp", "bpl": "rbp"}


class Bad(Exception):
    pass


def reg(t, r):
    r = r.strip().lstrip("%")
    if t is A64:
        return "x" + r[1:] if re.fullmatch(r"w\d+", r) else r
    return PARTS.get(r) or re.sub(r"^(r1[2-5])[dwb]$", r"\1", r)


def args(s):
    out, depth, cur = [], 0, ""
    for c in s:
        depth += (c in "([") - (c in ")]")
        if c == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += c
    return out + [cur.strip()] if cur.strip() else out


def notes(t, lines):
    """By line of code: (register, offset, {register: place}) as an unwinder has it there."""
    now, kept, first, at = (t["sp"], t["start"], {}), [], None, {}
    first = now
    for n, s in lines:
        if not s.startswith(".cfi_"):
            at[n] = now
            continue
        op, _, rest = s.partition(" ")
        a = args(rest)
        r, o, w = now
        if op == ".cfi_def_cfa":
            now = (reg(t, a[0]), int(a[1]), w)
        elif op == ".cfi_def_cfa_offset":
            now = (r, int(a[0]), w)
        elif op == ".cfi_def_cfa_register":
            now = (reg(t, a[0]), o, w)
        elif op == ".cfi_offset":
            now = (r, o, {**w, reg(t, a[0]): int(a[1])})
        elif op == ".cfi_remember_state":
            kept.append(now)
        elif op == ".cfi_restore_state":
            if not kept:
                raise Bad((n, "a state taken back that was not kept"))
            now = kept.pop()
        else:
            raise Bad((n, "a note not known here: " + op))
    return at


def place(t, s):
    """(base, displacement) of a memory operand with no index, else None."""
    m = re.fullmatch(r"(-?\d*)\(%(\w+)\)", s) if t is X64 else re.fullmatch(r"\[(\w+)(?:, #(-?\d+))?\]", s)
    if not m:
        return None
    return (m[2], int(m[1] or 0)) if t is X64 else (m[1], int(m[2] or 0))


def step(t, s, st):
    """The state after instruction s: sp and fp as frame address minus them (None: unknown), where
    each register to give back is kept (`own`: untouched), and the places written once."""
    sp, fp, where, saved = st
    where, saved = dict(where), dict(saved)
    op, _, rest = s.partition(" ")
    a = args(rest)

    def off(b):
        return sp if b == t["sp"] else fp if b == t["fp"] else None

    def store(r, b, d):
        r = reg(t, r)
        if off(b) is not None and r in t["keep"] and where[r] == "own" and r not in saved:
            saved[r] = d - off(b)

    def load(r, b, d):
        nonlocal fp
        r = reg(t, r)
        if r in t["keep"]:
            where[r] = "own" if off(b) is not None and saved.get(r) == d - off(b) else "lost"
        if r == t["fp"]:
            fp = None

    def write(r):
        nonlocal sp, fp
        r = reg(t, r)
        if r in t["keep"]:
            where[r] = "lost"
        if r == t["sp"]:
            sp = None
        if r == t["fp"]:
            fp = None

    if t is X64:
        if op == "pushq":
            sp += 8
            store(a[0], "rsp", 0)
        elif op == "popq":
            load(a[0], "rsp", 0)
            sp -= 8
        elif op == "movq" and a[0] == "%rsp":
            write(a[1])
            if a[1] == "%rbp":
                fp = sp
        elif op == "movq" and a == ["%rbp", "%rsp"]:
            sp = fp
        elif op in ("subq", "addq") and a[1] == "%rsp" and a[0][0] == "$" and sp is not None:
            sp += int(a[0][1:]) * (1 if op == "subq" else -1)
        elif op == "movq" and place(t, a[1]):
            store(a[0], *place(t, a[1]))
        elif op == "movq" and place(t, a[0]):
            load(a[1], *place(t, a[0]))
        elif op.startswith(("cmp", "test", "ucomis", "comis", "j", "call", "ret", "ud2", "bt")) and not op.startswith("bts"):
            pass
        elif a and a[-1].startswith("%"):
            write(a[-1])
            if op.startswith("xchg"):
                write(a[0])
    else:
        if op == "stp" and a[2] == "[sp, #-16]!":
            sp += 16
            store(a[0], "sp", 0)
            store(a[1], "sp", 8)
        elif op == "ldp" and len(a) == 4 and a[2] == "[sp]":
            load(a[0], "sp", 0)
            load(a[1], "sp", 8)
            sp -= int(a[3].lstrip("#"))
        elif op == "mov" and a == ["x29", "sp"]:
            write("x29")
            fp = sp
        elif op == "mov" and a == ["sp", "x29"]:
            sp = fp
        elif op in ("sub", "add") and a[0] == "sp" and a[1] == "sp" and sp is not None and a[2][0] == "#":
            n = int(a[2][1:]) << (12 if len(a) == 4 else 0)
            sp += n if op == "sub" else -n
        elif op in ("stp", "str", "stur") and place(t, a[-1]):
            b, d = place(t, a[-1])
            for k, r in enumerate(a[:-1]):
                store(r, b, d + 8 * k)
        elif op in ("ldp", "ldr", "ldur") and place(t, a[-1]):
            b, d = place(t, a[-1])
            for k, r in enumerate(a[:-1]):
                load(r, b, d + 8 * k)
        elif op in ("bl", "blr"):
            write("x30")
        elif op.startswith(("st", "cmp", "cmn", "tst", "ccmp", "fcmp", "b.", "ret", "brk", "udf", "dmb", "prfm")) or op in BRANCHES:
            pass
        elif a:
            write(a[0])
            if op.startswith("ld") and op[2:3] in ("p", "x") and len(a) > 2:
                write(a[1])
    return sp, fp, where, saved


def agree(t, note, st):
    r, o, w = note
    sp, fp, where, saved = st
    have = sp if r == t["sp"] else fp if r == t["fp"] else None
    if have != o:
        return "the frame address is %s from %s, the notes say %s" % (have, r, o)
    for q in t["keep"]:
        if q in w and saved.get(q) != w[q]:
            return "the notes say %s is kept where it is not" % q
        if q not in w and where[q] != "own":
            return "%s was changed and the notes do not say where it is" % q
    return None


def check(name, t, lines):
    at = notes(t, lines)
    code = [(n, s) for n, s in lines if not s.startswith(".cfi_")]
    label = {s[:-1]: k for k, (n, s) in enumerate(code) if s.endswith(":")}
    seen, todo, points = {}, [(0, (t["start"], None, {r: "own" for r in t["keep"]}, {}))], 0
    while todo:
        k, st = todo.pop()
        while k < len(code):
            n, s = code[k]
            key = (st[0], st[1], tuple(sorted(st[2].items())), tuple(sorted(st[3].items())))
            if key in seen.setdefault(k, set()):
                break
            seen[k].add(key)
            if s.endswith(":"):
                k += 1
                continue
            points += 1
            why = agree(t, at[n], st)
            if why:
                raise Bad((n, why))
            op, _, rest = s.partition(" ")
            a = args(rest)
            to = a[-1] if a and a[-1] in label else None
            goes = op.startswith("j") if t is X64 else op in BRANCHES or op.startswith("b.")
            if goes and a[-1].startswith((".-", ".+")):  # within the instructions of one atomic operation
                goes = False
            if op.startswith("call") or op in ("bl", "blr"):
                # with slots aligned past 16 the place is known only at run time
                if st[0] is not None and st[0] % 16:
                    raise Bad((n, "a call with the stack pointer not at a multiple of 16"))
            if op == "ret" or (goes and to is None):
                if st[0] != t["start"] or any(v != "own" for v in st[2].values()):
                    raise Bad((n, "left without the caller's stack pointer or registers"))
                break
            if op in ("ud2", "udf", "brk"):
                break
            if goes and to:
                todo.append((label[to], st))
                if op in ("jmp", "b"):
                    break
            st = step(t, s, st)
            k += 1
        else:
            raise Bad((lines[-1][0], "the code runs past its end"))
    unseen = [n for k, (n, s) in enumerate(code) if k not in seen]
    if unseen:
        raise Bad((unseen[0], "code nothing reaches"))
    return points


def named(t, name, lines):
    whole = [k for k, (_, s) in enumerate(lines) if s.startswith(".cfi_def_cfa_register")]
    code = [k for k, (_, s) in enumerate(lines) if not s.startswith(".cfi_") and not s.endswith(":")]
    first = not lines[code[0]][1].startswith(("pushq %rbp", "stp x29"))
    if (name.startswith("bare_") and whole) or (name.startswith("late_") and not (whole and first)) or (name.startswith("top_") and first):
        raise Bad((lines[0][0], "the frame is not made where the name says"))


def functions(path):
    text = open(path).read().split("\n")
    t = A64 if re.search(r"^\tstp x29|^\tret\n.*\bx\d|\[sp|\bx0\b", "\n".join(text), re.M) else X64
    name, lines = None, None
    for n, s in enumerate(text, 1):
        s = s.strip()
        if lines is None and s.endswith(":") and not s.startswith(".L"):
            name = s[:-1]
        if s == ".cfi_startproc":
            lines = []
        elif s == ".cfi_endproc":
            yield name, t, lines
            lines = None
        elif lines is not None and s and not s.startswith((".loc", "//", "#")):
            lines.append((n, " ".join(s.split())))


def main():
    bad = nf = points = bare = 0
    for path in sys.argv[1:]:
        for name, t, lines in functions(path):
            nf += 1
            bare += not any(s.startswith(".cfi_def_cfa_register") for _, s in lines)
            try:
                points += check(name, t, lines)
                named(t, name, lines)
            except Bad as e:
                n, why = e.args[0]
                bad += 1
                if bad <= 20:
                    print("cfi_test: FAIL %s:%d: %s: %s" % (path, n, name, why))
    print("cfi_test: %d functions, %d without a whole frame, %d points where the notes and the code agree, %d wrong" % (nf, bare, points, bad))
    return 1 if bad or not nf else 0


if __name__ == "__main__":
    sys.exit(main())
